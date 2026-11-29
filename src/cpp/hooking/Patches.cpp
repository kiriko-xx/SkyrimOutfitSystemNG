//
// Created by m on 9/11/2022.
//

#include "hooking/Patches.hpp"
#include "hooking/Hooks.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <bit>
#include <chrono>
#include <mutex>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

#include "GameState.h"
#include "MorphRefresh.h"
#include "OutfitSystem.h"
#include "Utility.h"
#include "bindings.h"
#include "core/Settings.h"

#include "RE/N/NiNode.h"

#include <SKSE/SKSE.h>

// 1.5.116: the memory budget reads the process footprint and the machine's RAM,
// then writes a normal save and shows a message box when the budget is spent.
#include "RE/B/BGSSaveLoadManager.h"
#include "RE/M/Misc.h"
#include <Windows.h>
#include <psapi.h>
#include <cstdio>

namespace Hooking {
    SKSE::Trampoline* g_localTrampoline = nullptr;
    SKSE::Trampoline* g_branchTrampoline = nullptr;

    namespace {
        // Off until the hook installer reports which halves are in place. A failed install
        // must never leave the real armour hidden behind an illusion that nobody applies:
        // that shows up as a nude actor. See IllusionMode in Patches.hpp.
        std::atomic<IllusionMode> g_illusionMode{ IllusionMode::off };

        // The skinning trampoline hands us the actor register as-is, so a hook that
        // ends up on a relocated call site must not dereference a pointer that is not
        // backed by readable memory. Cheap enough to run once per skinning pass.
        bool IsReadableObject(const void* a_pointer) {
            const auto address = reinterpret_cast<std::uintptr_t>(a_pointer);
            if (address < 0x10000 || (address & 0x7) != 0) return false;
            MEMORY_BASIC_INFORMATION info{};
            if (::VirtualQuery(a_pointer, &info, sizeof(info)) == 0) return false;
            if (info.State != MEM_COMMIT) return false;
            if ((info.Protect & (PAGE_NOACCESS | PAGE_GUARD)) != 0) return false;
            const auto regionEnd = reinterpret_cast<std::uintptr_t>(info.BaseAddress) + info.RegionSize;
            return address + 0x20 <= regionEnd;
        }
    }

    void SetIllusionMode(IllusionMode a_mode) {
        g_illusionMode.store(a_mode, std::memory_order_relaxed);
    }

    IllusionMode IllusionState() {
        return g_illusionMode.load(std::memory_order_relaxed);
    }

    void SetIllusionDisplayEnabled(bool a_enabled) {
        SetIllusionMode(a_enabled ? IllusionMode::full : IllusionMode::off);
    }

    bool IllusionDisplayEnabled() {
        return IllusionState() != IllusionMode::off;
    }

    // 1.5.114: a piece the armour pass was told to build in place of a worn piece.
    // It is recorded when the decision is made and read by CustomOne at the end of
    // the same pass, so the piece is not attached a second time; the window only
    // filters out entries from a previous pass, the two run milliseconds apart.
    struct NativeSubstitution {
        RE::FormID actor;
        RE::FormID piece;
        std::int64_t whenMs;
    };

    thread_local std::vector<NativeSubstitution> t_nativeSubstitutions;

    // 1.5.115: which pieces the pass has been asked to build so far. The crash budget is
    // spent per distinct piece (~5 MB of engine geometry that is never returned), so this
    // number, not the rebuild counter, is what the memory line has to be read against.
    std::unordered_set<RE::FormID> g_distinctNativePieces;

    // 1.5.116: the session memory budget. The engine keeps the geometry of every
    // distinct piece it built for the session (4.8 MB per build, ~12 MB per new
    // piece - 3rd and 1st person are built separately, a repeated piece is free),
    // and nothing in CommonLibSSE-NG can hand it back: BSModelDB only offers Demand,
    // and the release queue those nodes eventually feed is the very queue the last
    // dozen crash logs die in. So the plugin stops building instead of cleaning up.
    std::atomic_bool g_budgetSpent{ false };
    std::atomic_bool g_budgetAnnounced{ false };
    std::atomic<unsigned long long> g_budgetBaseline{ 0 };
    std::atomic<unsigned long long> g_budgetLimit{ 0 };
    std::atomic<unsigned long long> g_budgetGated{ 0 };
    std::atomic<std::int64_t> g_budgetNextCheckMs{ 0 };

    constexpr unsigned long long kBudgetMegabyte = 1024ull * 1024ull;
    // Measured 1.5.115: 688 distinct pieces grew private memory by 8.0 GB.
    constexpr double kMbPerNewPiece = 12.0;

    std::int64_t SubstituteNowMs() {
        using namespace std::chrono;
        return duration_cast<milliseconds>(steady_clock::now().time_since_epoch()).count();
    }

    void RecordNativeSubstitution(RE::FormID a_actor, RE::FormID a_piece) {
        const auto now = SubstituteNowMs();
        for (auto it = t_nativeSubstitutions.begin(); it != t_nativeSubstitutions.end();) {
            if (now - it->whenMs > 5000) {
                it = t_nativeSubstitutions.erase(it);
            } else {
                ++it;
            }
        }
        t_nativeSubstitutions.push_back({a_actor, a_piece, now});
        g_distinctNativePieces.insert(a_piece);
    }

    bool WasBuiltNatively(RE::FormID a_actor, RE::FormID a_piece) {
        const auto now = SubstituteNowMs();
        for (const auto& entry : t_nativeSubstitutions) {
            if (entry.actor == a_actor && entry.piece == a_piece && now - entry.whenMs <= 5000) return true;
        }
        return false;
    }

    bool ShouldOverrideSkinning(RE::TESObjectREFR* target) {
        // Keeps the vanilla skinning pass untouched unless the illusion can actually be
        // applied; see SetIllusionDisplayEnabled.
        if (!IllusionDisplayEnabled()) {
            LOG(debug, "ShouldOverrideSkinning: the illusion is switched off for this session, so {:08X} is left alone.", target ? target->GetFormID() : 0);
            return false;
        }
        // Never touch actors while a save is being loaded: the biped data is
        // half constructed there and a refresh at that point hangs the game.
        if (SOS::GameState::IsLoading()) {
            return false;
        }
        if (SOS::Settings::Get().pureEngineRebuild) {
            // 1.5.99 diagnostic, see pureEngineRebuild in Settings.h: hide nothing and
            // attach nothing, so the engine rebuilds the biped from the real gear. The
            // rebuild requests keep running, which is the point - this is the control
            // that separates "repeated real rebuilds" from "the clones we attach".
            return false;
        }
        LogExit exitPrint("ShouldOverrideSkinning"sv);
        auto service = outfit_service_get_singleton_ptr();
        if (!target) {
            LOG(warn, "Target was null");
            return false;
        }
        if (!IsReadableObject(target)) {
            LOG(warn, "ShouldOverrideSkinning: 0x{:X} is not a readable object; ignoring the call.",
                reinterpret_cast<std::uintptr_t>(target));
            return false;
        }
        if (!service->inner().enabled_c()) {
            LOG(debug, "ShouldOverrideSkinning: the outfit service is disabled, so {:08X} is left alone.", target->GetFormID());
            return false;
        }
            auto actor = skyrim_cast<RE::Actor*>(target);
        if (!actor) {
            LOG(warn, "Target failed to cast to RE::Actor");
            return false;
        }
        if (!service->inner().should_override(actor->GetFormID())) {
            // The state that used to be invisible: an actor with no outfit assigned is
            // neither hidden nor filled, and nothing anywhere said so.
            LOG(debug, "ShouldOverrideSkinning: no outfit is assigned to {:08X}, so nothing is hidden and nothing is attached for it.", actor->GetFormID());
            return false;
        }
        return true;
    }

    class EquippedArmorVisitor: public RE::IItemChangeVisitorAugment {
        //
        // If the player has a shield equipped, and if we're not overriding that
        // shield, then we need to grab the equipped shield's worn-flags.
        //
    public:
        EquippedArmorVisitor()
        {
            equipped.reserve(32);
        }

        virtual VisitorReturn Visit(RE::InventoryEntryData* data) override {
            auto form = data ? data->object : nullptr;
            if (form && form->formType == RE::FormType::Armor) {
                equipped.push_back(skyrim_cast<RE::TESObjectARMO*>(form));
            }
            return VisitorReturn::kContinue;// Return true to "continue visiting".
        };

        std::vector<const RE::TESObjectARMO*> equipped;
    };

    template<typename F>
    class EquippedVisitorFn: public RE::IItemChangeVisitorAugment {
        //
        // If the player has a shield equipped, and if we're not overriding that
        // shield, then we need to grab the equipped shield's worn-flags.
        //
    public:
        explicit EquippedVisitorFn(F callable) : callable(callable){};
        virtual VisitorReturn Visit(RE::InventoryEntryData* data) override {
            auto form = data ? data->object : nullptr;
            if (form) {
                callable(data->object);
            }
            return VisitorReturn::kContinue;// Return true to "continue visiting".
        };

        F callable;
    };

    namespace {
        // Whatever is hidden has to be replaced by something, and the two halves of that
        // live in different places: the pieces are hidden in DontVanillaSkinPlayer below,
        // the display set is put on the biped in CustomSkinPlayer::CustomOne. When only
        // the first half works the actor is nude and every line in the log still says the
        // hooks are fine (1.5.82 hid the skin as well and the player saw a head only).
        // These counters make that state visible: pieces hidden, passes that had outfit
        // pieces to attach, and pieces that really landed in a biped. If pieces keep
        // being hidden, passes keep having something to attach, and nothing has landed,
        // the illusion is switched off and the real armour comes back - a box says so and
        // the log says why.
        std::atomic<std::uint32_t> g_hiddenPieces{ 0 };
        std::atomic<std::uint32_t> g_attachPasses{ 0 };
        std::atomic<std::uint32_t> g_attachedPieces{ 0 };
        // 1.5.90: the first two counters above only move inside CustomOne, and CustomOne only
        // runs once a pass has been recognised as the one that fills the biped. On a build
        // where that recognition never succeeds the health check below can therefore never
        // fire, exactly in the situation it exists for (audit of 1.5.89, 2026-11-27). These
        // two count at the entry of the hook instead: every pass it is handed, and the ones
        // recognised as the filling pass.
        std::atomic<std::uint32_t> g_hookPasses{ 0 };
        std::atomic<std::uint32_t> g_recognizedPasses{ 0 };
        std::atomic_bool g_brokenIllusionReported{ false };
        inline constexpr std::uint32_t kHiddenBeforeHealthCheck = 10;
        inline constexpr std::uint32_t kPassesBeforeHealthCheck = 60;

        // 1.5.87: the actor of a skinning pass used to be found only through
        // BipedAnim::actorRef - one structure offset that a build nobody has looked at may
        // place elsewhere. A player log from 2026-11-27 showed the hook installed and the
        // pass running on a repacked 1.6.1170 executable, yet no piece was ever hidden, so
        // the illusion stayed invisible while every line of the log was green. Every actor
        // this plugin has seen now registers its two biped pointers here; a weight model
        // handed to the hook is matched by comparing pointers, and actorRef is only the
        // fallback for an actor this plugin has never seen.
        std::mutex g_bipedOwnerMutex;
        std::unordered_map<const void*, RE::FormID> g_bipedOwner;

        void RememberBipeds(RE::Actor* a_actor) {
            if (!a_actor) return;
            const auto id = a_actor->GetFormID();
            std::lock_guard lock(g_bipedOwnerMutex);
            if (g_bipedOwner.size() > 2048) g_bipedOwner.clear();
            for (const bool firstPerson : { false, true }) {
                const auto* biped = reinterpret_cast<const void*>(a_actor->GetBiped(firstPerson).get());
                if (biped) g_bipedOwner[biped] = id;
            }
        }

        RE::Actor* ActorOfBiped(const void* a_biped) {
            if (!a_biped) return nullptr;
            RE::FormID id = 0;
            {
                std::lock_guard lock(g_bipedOwnerMutex);
                const auto it = g_bipedOwner.find(a_biped);
                if (it == g_bipedOwner.end()) return nullptr;
                id = it->second;
            }
            auto* actor = RE::TESForm::LookupByID<RE::Actor>(id);
            if (!actor) return nullptr;
            // The pointer has to still be one of this actor's bipeds: a recreated biped
            // leaves a stale entry behind, and a wrong actor here would hide the wrong
            // pieces.
            if (reinterpret_cast<const void*>(actor->GetBiped(false).get()) != a_biped &&
                reinterpret_cast<const void*>(actor->GetBiped(true).get()) != a_biped) {
                return nullptr;
            }
            return actor;
        }

        // Actors for which the armour pass hook has actually run with a known model. Until
        // that happens the deferred pass has to use the external fill: asking the engine to
        // rebuild a biped only helps when the hook fills it, and on a build where it does
        // not, the refresh is invisible work (1.5.86: the log was clean and the illusion
        // never appeared).
        std::mutex g_provenMutex;
        std::unordered_set<RE::FormID> g_provenActors;

        void MarkHookProven(RE::FormID a_actor) {
            std::lock_guard lock(g_provenMutex);
            if (g_provenActors.size() > 1024) g_provenActors.clear();
            g_provenActors.insert(a_actor);
        }

        bool HookProven(RE::FormID a_actor) {
            std::lock_guard lock(g_provenMutex);
            return g_provenActors.contains(a_actor);
        }

        // A pass that runs but never hides anything is the one failure the 1.5.86 log could
        // not show: no hook error, no exception, no health-check trip - just real armour
        // where the outfit should be. Either nothing is assigned to the player or the pass
        // on this build does not build the pieces this plugin hides; both leave the log
        // without a single line, so say it once.
        inline constexpr RE::FormID kPlayerFormID = 0x14;

        void NoteArmourPass(RE::Actor* a_actor) {
            if (!a_actor || a_actor->GetFormID() != kPlayerFormID) return;
            static std::atomic<std::uint32_t> passes{ 0 };
            static std::atomic_bool reported{ false };
            const auto seen = passes.fetch_add(1, std::memory_order_relaxed) + 1;
            if (seen < 120) return;
            if (g_hiddenPieces.load(std::memory_order_relaxed) != 0) return;
            // 1.5.88: an actor that wears nothing has nothing to hide either - that is not
            // the fault this line is about. Only a pass that neither hid nor attached
            // anything is worth a warning.
            if (g_attachedPieces.load(std::memory_order_relaxed) != 0) return;
            if (reported.exchange(true, std::memory_order_relaxed)) return;
            LOG(warn, "CustomSkinPlayer: the armour pass has run {} time(s) for the player and not one piece of real armour was hidden. Either no outfit is assigned to the player, or on this game build the pass does not build the pieces this plugin hides. If an outfit is assigned and the illusion still does not show, report this line together with your game version.", seen);
        }

        // Two ways for the illusion to hide real armour and show nothing, both watched here
        // and both ending in the real armour coming back:
        //  1. not one pass is recognised as the one that fills the biped - the visitor this
        //     build hands over is not the one recorded for it, so nothing can ever be
        //     attached (the failure an audit of 1.5.89 found unguarded, 2026-11-27);
        //  2. passes are recognised and keep having outfit pieces to attach, yet not one
        //     piece ever landed on a biped.
        // A pass with nothing to attach says nothing about attaching, which is why case 2
        // counts those passes separately and a working build never trips it.
        void CheckIllusionHealth() {
            if (g_brokenIllusionReported.load(std::memory_order_relaxed)) return;
            // 1.5.110 bisect: both halves are asked for on purpose here, so the
            // "hidden but nothing attached" fallback would end the run early.
            if (SOS::Settings::Get().debugSkipAttach || SOS::Settings::Get().debugSkipHide) return;
            const auto hidden = g_hiddenPieces.load(std::memory_order_relaxed);
            if (hidden < kHiddenBeforeHealthCheck) return;
            if (g_attachedPieces.load(std::memory_order_relaxed) != 0) return;
            const auto passes = g_hookPasses.load(std::memory_order_relaxed);
            if (passes < kPassesBeforeHealthCheck) return;
            const auto recognized = g_recognizedPasses.load(std::memory_order_relaxed);
            const auto attachPasses = g_attachPasses.load(std::memory_order_relaxed);
            const bool neverRecognized = recognized == 0;
            if (!neverRecognized && attachPasses < kPassesBeforeHealthCheck) return;
            if (g_brokenIllusionReported.exchange(true, std::memory_order_relaxed)) return;
            // Hiding without attaching is worse than no illusion at all, so fall back to
            // the real gear instead of leaving the actor naked.
            SetIllusionDisplayEnabled(false);
            if (neverRecognized) {
                LOG(critical, "CustomSkinPlayer: {} piece(s) of real armour were hidden over {} skinning pass(es), but not one of those passes was recognised as the pass that fills the biped, so the display set could never be attached and the actor would have been left nude. The illusion is switched off for this session and the real armour comes back. Report this line together with your game version and your plugin list.",
                    hidden, passes);
            } else {
                LOG(critical, "CustomSkinPlayer: {} piece(s) of real armour were hidden over {} skinning pass(es) that had outfit pieces to attach, but not one piece of the display set was ever put on a biped, so the actor would have been left nude. The illusion is switched off for this session and the real armour comes back. Report this line together with your game version and your plugin list.",
                    hidden, attachPasses);
            }
            ShowIllusionUnavailableBox(false);
        }
    }// namespace

    namespace DontVanillaSkinPlayer {
        bool ShouldOverride(RE::TESObjectARMO* armor, RE::TESObjectREFR* target) {
            LogExit exitPrint("DontVanillaSkinPlayer.ShouldOverride"sv);
            if (!ShouldOverrideSkinning(target)) { return false; }
            auto svc = outfit_service_get_singleton_ptr();
            auto actor = skyrim_cast<RE::Actor*>(target);
            if (!actor) {
                // Not hiding anything for a target that cannot be shown to be an actor:
                // hiding without being able to attach the display set is how a player ends
                // up in their underwear.
                LOG(warn, "ShouldOverride: the target is not an actor, so nothing is hidden for it.");
                return false;
            }
            auto outfit = svc->inner().current_outfit_ptr(actor->GetFormID());
            if (!outfit) return false;
            auto inventory = target->GetInventoryChanges();
            EquippedArmorVisitor visitor;
            if (inventory) {
                RE::InventoryChangesAugments::ExecuteAugmentVisitorOnWorn(inventory, &visitor);
            } else {
                LOG(warn, "ShouldOverride: the worn items of the target cannot be read, so nothing is hidden for it.");
                return false;
            }
            // Block the item (return true) if the item isn't in the display set.
                        auto displaySet = outfit->compute_display_set_c(rust::Slice{visitor.equipped.data(), visitor.equipped.size()});
            for (const auto displayItem: displaySet) {
                if (displayItem.ptr == armor) return false;
            }
            // This piece is being hidden; the display set is attached from inside the same
            // pass, and the deferred pass stays as the fallback for actors whose skinning
            // routine never reaches ApplyArmorAddon again.
            CustomSkinPlayer::MarkAttachPending(actor);
            g_hiddenPieces.fetch_add(1, std::memory_order_relaxed);
            return true;
        }
    }// namespace DontVanillaSkinPlayer

    namespace ShimWornFlags {
        // The hook replaces the game's own call to InventoryChanges::GetWornMask, so a
        // mask has to come back on every path: the displayed slots while this actor is
        // being drawn with an illusion, and the untouched vanilla mask otherwise. The
        // owner comes from the inventory the game asked about, which is why this no
        // longer needs the actor to sit in a particular register.
        std::uint32_t OverrideWornFlags(RE::InventoryChanges* a_inventory) {
            LogExit exitPrint("ShimWornFlags.OverrideWornFlags"sv);
            if (!a_inventory) return 0;
            // Also covers the cases where the illusion is switched off for this session
            // or the actor has no outfit: those must see the real mask, not zero.
            if (!ShouldOverrideSkinning(a_inventory->owner)) return a_inventory->GetWornMask();
            auto* actor = skyrim_cast<RE::Actor*>(a_inventory->owner);
            if (!actor) return a_inventory->GetWornMask();
            auto svc = outfit_service_get_singleton_ptr();
            auto outfit = svc->inner().current_outfit_ptr(actor->GetFormID());
            if (!outfit) return a_inventory->GetWornMask();
            EquippedArmorVisitor visitor;
            RE::InventoryChangesAugments::ExecuteAugmentVisitorOnWorn(a_inventory, &visitor);
            auto displaySet = outfit->compute_display_set_c(rust::Slice{visitor.equipped.data(), visitor.equipped.size()});
            std::uint32_t mask = 0;
            for (const auto& item : displaySet) {
                if (item.ptr) mask |= item.ptr->GetSlotMask().underlying();
            }
            if (mask != 0) {
                // The engine just asked what this actor wears while it was drawing it:
                // on a build without a call site to hook, this is the moment the attach
                // pass gets scheduled for.
                CustomSkinPlayer::MarkAttachPending(actor);
            }
            return mask;
        }
    }// namespace ShimWornFlags

    namespace CustomSkinPlayer {
        // ApplyArmorAddon stores the *outfit* armour in BipedAnim::objects[slot].item.
        // Mods that look at the biped to decide what can be damaged (Procedural Armor
        // Damage collects the worn armours from the inventory and only keeps slots
        // whose item is one of them) therefore never see the illusion. The mesh comes
        // from partClone/addon, so writing the real armour back into item keeps the
        // appearance while the bookkeeping stays honest.
        void RestoreRealItems(RE::Actor* a_actor, const RE::TESObjectARMO* a_applied, const std::array<const RE::TESForm*, 32>& a_wornBySlot) {
            if (!a_actor || !a_applied) return;
            const auto mask = a_applied->GetSlotMask().underlying();
            if (mask == 0) return;

            for (const bool firstPerson : { false, true }) {
                auto& biped = a_actor->GetBiped(firstPerson);
                auto* anim = biped.get();
                if (!anim) continue;
                for (std::uint32_t bit = 0; bit < 32; ++bit) {
                    if ((mask & (1u << bit)) == 0) continue;
                    auto& slot = anim->objects[bit];
                    // Only undo our own write: if the same armour is genuinely worn in
                    // the slot the item already points at it and must stay untouched.
                    if (slot.item == a_applied && a_wornBySlot[bit]) {
                        slot.item = const_cast<RE::TESForm*>(a_wornBySlot[bit]);
                    }
                }
            }
        }

        // ActorWeightModel is an opaque engine struct (CommonLibSSE-NG only forward
        // declares it), but its first field is the BipedAnim the skinning pass fills.
        // Reading it blindly is not safe - a bogus pointer would take the game down -
        // so the candidate is only accepted when it is one of the two biped models the
        // actor itself reports. That check also covers the deferred path, where the
        // "model" really is the address of the actor's BSTSmartPointer<BipedAnim>.
        RE::BipedAnim* ModelBiped(RE::Actor* a_actor, RE::ActorWeightModel* a_model) {
            if (!a_actor || !a_model) return nullptr;
            auto* candidate = reinterpret_cast<RE::BipedAnim* const*>(a_model)[0];
            if (!candidate) return nullptr;
            for (const bool firstPerson : { false, true }) {
                if (a_actor->GetBiped(firstPerson).get() == candidate) return candidate;
            }
            static std::atomic_bool warned{ false };
            if (!warned.exchange(true, std::memory_order_relaxed)) {
                LOG(warn, "Custom: the weight model 0x{:X} does not point at a biped model of {:08X}; leftover slots are left alone. Report this line together with the game version.", reinterpret_cast<std::uintptr_t>(a_model), a_actor->GetFormID());
            }
            return nullptr;
        }

        // One clone can be reachable from more than one slot: the same ModelDB entry is
        // handed out again when an armature covers several of them, and the buffered
        // (first person) copy mirrors the third person one. Releasing such a clone from
        // one slot leaves the other slot - and any list the renderer kept for it -
        // pointing at freed memory, which is a use after free on the next cull pass.
        // Such a clone is therefore never released here; the engine drops it with the
        // rest of the biped when the slot is rebuilt.
        bool CloneSharedWithOtherSlot(const RE::BipedAnim* a_anim, std::uint32_t a_bit) {
            const auto* clone = a_anim->objects[a_bit].partClone.get();
            if (!clone) return false;
            for (std::uint32_t other = 0; other < RE::BIPED_OBJECTS::kTotal; ++other) {
                if (other == a_bit) continue;
                if (a_anim->objects[other].partClone.get() == clone) return true;
                if (a_anim->bufferedObjects[other].partClone.get() == clone) return true;
            }
            return false;
        }

        // Reads back what the skinning pass put in a slot, so the log shows whether a
        // piece really landed: addon 0 means no ARMA was resolved for this race/sex,
        // and clone 1 means the geometry exists (partClone is filled in by the engine
        // right after ApplyArmorAddon returns, which is why it used to read as 0).
        void LogSlotState(RE::Actor* a_actor, RE::ActorWeightModel* a_model, const RE::TESObjectARMO* a_armor, std::uint32_t a_bit) {
            auto* anim = ModelBiped(a_actor, a_model);
            if (!anim || a_bit >= 32) return;
            const auto& slot = anim->objects[a_bit];
            LOG(debug, "Custom: {:08X} slot {:02} item {:08X} addon {:08X} part {} clone {}", a_armor->GetFormID(), a_bit, slot.item ? slot.item->GetFormID() : 0, slot.addon ? slot.addon->GetFormID() : 0, slot.part ? 1 : 0, slot.partClone ? 1 : 0);
        }

        // 1.5.106 probe. 1.5.105 measured the process memory across 824 real swaps and
        // found no monotonic growth (private bytes wandered 21.0-25.6 GB and 194 of the
        // 824 rebuilds gave memory back), so a leak is not what kills the engine here.
        // What the two harmless runs have in common is that they never call
        // ApplyArmorAddon from inside the worn pass; only the real illusion run does, and
        // it replaces whichever part the engine already built for that slot. This probe
        // records, per piece, whether the slot was already occupied when the illusion
        // took it over - i.e. whether the engine's freshly built geometry is being torn
        // out in the middle of its own pass.
        std::atomic<unsigned long long> g_probeBuiltSlots{ 0 };
        std::atomic<unsigned long long> g_probeEmptySlots{ 0 };
        std::atomic<unsigned long long> g_probeEvents{ 0 };

        void ProbePreoccupancy(RE::Actor* a_actor, RE::ActorWeightModel* a_model, const RE::TESObjectARMO* a_armor, const std::array<const RE::TESForm*, 32>& a_wornBySlot) {
            auto* anim = ModelBiped(a_actor, a_model);
            if (!anim || !a_armor) return;
            const auto mask = a_armor->GetSlotMask().underlying();
            std::uint32_t built = 0;
            std::uint32_t worn = 0;
            std::uint32_t empty = 0;
            for (std::uint32_t bit = 0; bit < 32; ++bit) {
                if ((mask & (1u << bit)) == 0) continue;
                const auto& slot = anim->objects[bit];
                if (slot.part || slot.partClone) {
                    ++built;
                    if (a_wornBySlot[bit] && slot.item == a_wornBySlot[bit]) ++worn;
                } else {
                    ++empty;
                }
            }
            g_probeBuiltSlots += built;
            g_probeEmptySlots += empty;
            LOG(debug, "Probe: {:08X} replaces {} slot(s) the engine had already built ({} still holding the worn item) and {} empty slot(s) for {:08X}.", a_armor->GetFormID(), built, worn, empty, a_actor->GetFormID());
            const auto events = ++g_probeEvents;
            if (events % 500 == 0) {
                LOG(debug, "Probe: {} piece(s) replaced so far; {} slot(s) were already built by the engine, {} were empty.", events, g_probeBuiltSlots.load(), g_probeEmptySlots.load());
            }
        }

        // 1.5.107 probe. 1.5.106 showed which slots the illusion takes over: the skin
        // pieces the engine built for them, never the worn armour (ShouldOverride keeps
        // that one out of the pass). It also showed the pass that builds them has already
        // returned when CustomOne runs, so this replaces geometry after the fact rather
        // than re-entering the pass. What is still open is what becomes of the displaced
        // geometry: 1.5.100 held every clone forever and stopped the crash at 13 GB and
        // 99 s per rebuild, so freed geometry is what the engine later walks into. This
        // probe records, for each displaced clone, its reference count before and after
        // the replacement and whether a node tree still reaches it - which separates
        // "released while the tree still points at it" (detach first, then release) from
        // "still owned but a consumer kept a stale copy" (refresh the consumers).
        struct SlotOwnerSnapshot {
            const RE::TESObjectARMO* armor{ nullptr };
            const RE::NiAVObject*    clone[32]{};
            std::uint32_t            ref[32]{};
            bool                     inTree[32]{};
            std::uint32_t            bits{ 0 };
        };

        constexpr int           kOwnerStackDepth = 8;
        constexpr int           kOwnerWalkDepth = 24;
        constexpr std::uint32_t kOwnerWalkBudget = 8192;

        // The skinning pass is not re-entered from here (g_attachDepth keeps the hook
        // quiet for our own calls), but CustomOne can be reached again through a nested
        // model, so the snapshots are a small stack rather than one slot.
        thread_local SlotOwnerSnapshot t_ownerStack[kOwnerStackDepth];
        thread_local int               t_ownerDepth = 0;

        std::atomic<unsigned long long> g_ownerPieces{ 0 };
        std::atomic<unsigned long long> g_ownerDisplaced{ 0 };
        std::atomic<unsigned long long> g_ownerReleased{ 0 };
        std::atomic<unsigned long long> g_ownerStillInTree{ 0 };
        std::atomic<unsigned long long> g_ownerOutsideTree{ 0 };

        // Addresses only: a displaced clone may already be freed when this runs, so no
        // target is dereferenced. One walk marks every look-up for the piece, because
        // walking per slot would traverse the same skeleton once per slot.
        void MarkReachableInTree(const RE::NiAVObject* a_object, const RE::NiAVObject* const* a_targets, bool* a_found, std::uint32_t& a_budget, int a_depth) {
            if (!a_object || a_depth > kOwnerWalkDepth || a_budget == 0) return;
            --a_budget;
            for (std::uint32_t slot = 0; slot < 32; ++slot) {
                if (a_targets[slot] == a_object) a_found[slot] = true;
            }
            // AsNode is not const, and the object is only walked, never changed.
            auto* node = const_cast<RE::NiAVObject*>(a_object)->AsNode();
            if (!node) return;
            for (const auto& child : node->GetChildren()) {
                MarkReachableInTree(child.get(), a_targets, a_found, a_budget, a_depth + 1);
            }
        }

        // Both roots: the pieces are reachable from the actor's 3D, and anim->root is the
        // node the biped owns. Searching only one would report a survivor as gone.
        void MarkReachable(const RE::NiAVObject* a_actorRoot, const RE::NiAVObject* a_bipedRoot, const RE::NiAVObject* const* a_targets, bool* a_found) {
            std::uint32_t budget = kOwnerWalkBudget;
            MarkReachableInTree(a_actorRoot, a_targets, a_found, budget, 0);
            budget = kOwnerWalkBudget;
            MarkReachableInTree(a_bipedRoot, a_targets, a_found, budget, 0);
        }

        void ProbeSlotOwnershipBefore(RE::Actor* a_actor, RE::ActorWeightModel* a_model, const RE::TESObjectARMO* a_armor) {
            if (t_ownerDepth >= kOwnerStackDepth) return;
            auto* anim = ModelBiped(a_actor, a_model);
            if (!anim || !a_actor || !a_armor) return;
            auto& snapshot = t_ownerStack[t_ownerDepth++];
            snapshot = SlotOwnerSnapshot{};
            snapshot.armor = a_armor;
            const auto mask = a_armor->GetSlotMask().underlying();
            const RE::NiAVObject* targets[32]{};
            for (std::uint32_t bit = 0; bit < 32; ++bit) {
                if ((mask & (1u << bit)) == 0) continue;
                const auto* clone = anim->objects[bit].partClone.get();
                if (!clone) continue;
                snapshot.clone[bit] = clone;
                snapshot.ref[bit] = clone->GetRefCount();
                snapshot.bits |= (1u << bit);
                targets[bit] = clone;
            }
            if (snapshot.bits == 0) return;
            bool found[32]{};
            MarkReachable(a_actor->Get3D(), anim->root, targets, found);
            for (std::uint32_t bit = 0; bit < 32; ++bit) {
                if (snapshot.clone[bit]) snapshot.inTree[bit] = found[bit];
            }
        }

        void ProbeSlotOwnershipAfter(RE::Actor* a_actor, RE::ActorWeightModel* a_model, const RE::TESObjectARMO* a_armor) {
            if (t_ownerDepth == 0) return;
            auto snapshot = t_ownerStack[--t_ownerDepth];
            if (snapshot.armor != a_armor || snapshot.bits == 0) return;
            auto* anim = ModelBiped(a_actor, a_model);
            if (!anim || !a_actor) return;
            const RE::NiAVObject* targets[32]{};
            bool                  displaced[32]{};
            bool                  replaced[32]{};
            for (std::uint32_t bit = 0; bit < 32; ++bit) {
                if ((snapshot.bits & (1u << bit)) == 0) continue;
                targets[bit] = snapshot.clone[bit];
                const auto* current = anim->objects[bit].partClone.get();
                if (current == snapshot.clone[bit]) continue;
                displaced[bit] = true;
                replaced[bit] = current != nullptr;
            }
            bool found[32]{};
            MarkReachable(a_actor->Get3D(), anim->root, targets, found);
            for (std::uint32_t bit = 0; bit < 32; ++bit) {
                if (!displaced[bit]) continue;
                const auto* old = snapshot.clone[bit];
                // A freed object is exactly what this probe is for: the header word at
                // +0x08 still reads, and the answer is whether the count fell to zero.
                const auto after = old->GetRefCount();
                LOG(debug, "Owner: {:08X} slot {:02} displaced clone 0x{:X}: ref {} -> {}, in a node tree {} -> {}, a replacement {}.",
                    a_armor->GetFormID(), bit, reinterpret_cast<std::uintptr_t>(old), snapshot.ref[bit], after,
                    snapshot.inTree[bit] ? 1 : 0, found[bit] ? 1 : 0, replaced[bit] ? 1 : 0);
                ++g_ownerDisplaced;
                if (after == 0) ++g_ownerReleased;
                if (found[bit]) ++g_ownerStillInTree;
                if (after != 0 && !found[bit]) ++g_ownerOutsideTree;
            }
            const auto pieces = ++g_ownerPieces;
            if (pieces % 500 == 0) {
                LOG(debug, "Owner: {} piece(s) so far displaced {} clone(s); {} dropped to ref count 0, {} were still in a node tree, {} outlived the tree.",
                    pieces, g_ownerDisplaced.load(), g_ownerReleased.load(), g_ownerStillInTree.load(), g_ownerOutsideTree.load());
            }
        }

        // A refused ApplyArmorAddon leaves the slot empty - the actor renders nude in
        // that slot while the real armour stays hidden. That is the one failure mode
        // that must never pass silently, so it is logged (throttled: the skinning pass
        // runs many times per second).
        void LogApplyRefused(const RE::TESObjectARMO* a_armor, const RE::ActorWeightModel* a_model, bool a_firstPerson) {
            static std::mutex mutex;
            static std::unordered_map<std::uint64_t, std::chrono::steady_clock::time_point> seen;
            const auto now = std::chrono::steady_clock::now();
            const auto key = (static_cast<std::uint64_t>(a_armor->GetFormID()) << 8);
            {
                std::lock_guard lock(mutex);
                if (seen.size() > 512) seen.clear();
                const auto it = seen.find(key);
                if (it != seen.end() && now < it->second) return;
                seen[key] = now + std::chrono::seconds(5);
            }
            if (a_firstPerson) {
                // The first person biped only builds the body (the hands); hair, feet and
                // jewellery have no armature in it at all, so a refusal there is what the
                // pass is supposed to do. Warning about it made a healthy session look
                // broken - every one of the 21 lines in the 1.5.61 log came from this pass.
                LOG(debug, "Custom: {:08X} (slot mask 0x{:08X}) has no armature in the first person biped, as expected.", a_armor->GetFormID(), a_armor->GetSlotMask().underlying());
                return;
            }
            LOG(warn, "Custom: ApplyArmorAddon refused {:08X} (slot mask 0x{:08X}) for weight model 0x{:X}; that slot stays empty. Report this line together with the game version.", a_armor->GetFormID(), a_armor->GetSlotMask().underlying(), reinterpret_cast<std::uintptr_t>(a_model));
        }

        void CustomOne(RE::Actor* a_actor, RE::ActorWeightModel* a_model);
        void RecordSiteHookHit(RE::FormID a_actor);

        // How deep the display set is being attached. CustomOne itself calls
        // ApplyArmorAddon, which comes back through the hook this file installs, and
        // those calls must never be hidden - they are the pieces being put on.
        thread_local int g_attachDepth = 0;

        // Something inside a hook threw. MSVC's dynamic_cast throws
        // std::__non_rtti_object when the pointer is readable but carries no RTTI - the
        // shape one player's stack had when 1.5.81 read an actor from a register of a
        // relocated call site - and an exception that leaves a hook frame takes the game
        // down. Every entry point below catches, and this makes sure it is not silent.
        void LogThrown(const char* a_where) {
            static std::atomic<std::uint32_t> count{ 0 };
            const auto seen = count.fetch_add(1, std::memory_order_relaxed) + 1;
            if (seen == 1 || seen % 100 == 0) {
                LOG(err, "{}: an exception was caught inside this hook ({} time(s) so far); the call was ignored so the game keeps running.", a_where, seen);
            }
        }

        // The actor a weight model is being built for. The engine keeps the handle of the
        // owner in the biped itself (checked in both executables: written right after the
        // skinning setup, read back by the engine's own lookup), so nothing here depends on
        // a caller's registers. The model is only accepted when its biped really is one of
        // this actor's two bipeds, which rules out preview models and actors whose biped is
        // somewhere else.
        RE::Actor* ResolveModelOwner(RE::ActorWeightModel* a_model) {
            if (!a_model || !IsReadableObject(a_model)) return nullptr;
            auto* biped = reinterpret_cast<RE::BipedAnim* const*>(a_model)[0];
            if (!biped || !IsReadableObject(biped)) return nullptr;
            // 1.5.87: an actor this plugin already knows is matched by the biped pointer
            // itself, so a build that lays BipedAnim out differently still resolves.
            if (auto* known = ActorOfBiped(biped)) return known;
            auto* owner = biped->actorRef.get().get();
            if (!owner || !IsReadableObject(owner)) return nullptr;
            if (owner->formType != RE::FormType::ActorCharacter) return nullptr;
            auto* actor = skyrim_cast<RE::Actor*>(owner);
            if (!actor) return nullptr;
            if (actor->GetBiped(false).get() != biped && actor->GetBiped(true).get() != biped) return nullptr;
            RememberBipeds(actor);// the fallback worked, so use the cache from now on
            return actor;
        }

        void DiagnoseMissingOwner(RE::ActorWeightModel* a_model) {
            static std::atomic<std::uint32_t> count{ 0 };
            const auto seen = count.fetch_add(1, std::memory_order_relaxed) + 1;
            if (seen == 1) {
                LOG(warn, "ShouldHideForModel: the weight model 0x{:X} does not belong to an actor this plugin can identify, so it is left alone. Report this line together with the game version.", reinterpret_cast<std::uintptr_t>(a_model));
            } else if (seen % 100 == 0) {
                LOG(debug, "ShouldHideForModel: {} call(s) for weight models this plugin cannot attribute to an actor so far.", seen);
            }
        }

        // What ApplyArmorAddon put in the biped for one piece. The bool it returns is not
        // a render signal: it is false for every piece whose armatures cover fewer slots
        // than the ARMO advertises, and on AE the function does not write its return
        // register at all. So the slots are read back instead - a slot counts as staged
        // when it holds one of this ARMO's own armatures.
        std::uint32_t StagedSlots(RE::BipedAnim* a_anim, const RE::TESObjectARMO* a_armor) {
            if (!a_anim || !a_armor) return 0;
            const auto mask = a_armor->GetSlotMask().underlying();
            if (mask == 0) return 0;
            const auto& addons = a_armor->armorAddons;
            std::uint32_t staged = 0;
            for (std::uint32_t bit = 0; bit < 32; ++bit) {
                if ((mask & (1u << bit)) == 0) continue;
                const auto* addon = a_anim->objects[bit].addon;
                if (!addon) continue;
                for (std::uint32_t i = 0; i < addons.size(); ++i) {
                    if (addons[i] == addon) {
                        staged |= (1u << bit);
                        break;
                    }
                }
            }
            return staged;
        }

        // When the skinning pass this hook sits in last ran for an actor. The hook is
        // only reached on the path the engine takes for that actor - AE 1.6.1170 returns
        // from the skinning routine before the hooked call whenever the actor already has
        // buffered objects - so "the hook is installed" is not the same as "this actor
        // comes through it", and the deferred pass has to stay available per actor.
        std::mutex g_hitMutex;
        std::unordered_map<RE::FormID, std::chrono::steady_clock::time_point> g_siteHookHit;

        void RecordSiteHookHit(RE::FormID a_actor) {
            const auto now = std::chrono::steady_clock::now();
            std::lock_guard lock(g_hitMutex);
            if (g_siteHookHit.size() > 512) g_siteHookHit.clear();
            g_siteHookHit[a_actor] = now;
        }

        bool SiteHookHitRecently(RE::FormID a_actor) {
            const auto now = std::chrono::steady_clock::now();
            std::lock_guard lock(g_hitMutex);
            const auto it = g_siteHookHit.find(a_actor);
            return it != g_siteHookHit.end() && now - it->second < std::chrono::milliseconds(400);
        }

        void ForgetSiteHookHit(RE::FormID a_actor) {
            std::lock_guard lock(g_hitMutex);
            g_siteHookHit.erase(a_actor);
        }

        // The visitor the worn pass is handed starts with its vtable and keeps the biped
        // being filled as its fourth member; SE 1.5.97 and AE 1.6.1170 lay it out the same
        // way. Checking the vtable first keeps a visitor of another pass from being read.
        std::atomic<std::uintptr_t> g_wornVisitorVTable{ 0 };

        void SetWornVisitorVTable(std::uintptr_t a_vtable) {
            g_wornVisitorVTable.store(a_vtable, std::memory_order_relaxed);
        }

        RE::BipedAnim* PassBiped(RE::InventoryChanges::IItemChangeVisitor* a_visitor) {
            if (!a_visitor) return nullptr;
            const auto vtable = g_wornVisitorVTable.load(std::memory_order_relaxed);
            if (vtable == 0) return nullptr;
            if (*reinterpret_cast<const std::uintptr_t*>(a_visitor) != vtable) return nullptr;
            return *reinterpret_cast<RE::BipedAnim**>(reinterpret_cast<std::uintptr_t>(a_visitor) + 0x18);
        }

        // Same blind spot one level deeper: a visitor whose vtable this build does not
        // record means the hook sits on a pass other than the one that fills the biped, and
        // then nothing is displayed without a word. Each unexpected vtable is logged once,
        // so the log names it without growing with every skinning update.
        std::mutex g_foreignVisitorMutex;
        std::unordered_set<std::uintptr_t> g_foreignVisitorVTable{};

        void LogForeignVisitor(RE::InventoryChanges::IItemChangeVisitor* a_visitor) {
            if (!a_visitor) return;
            const auto expected = g_wornVisitorVTable.load(std::memory_order_relaxed);
            if (expected == 0) return;
            const auto actual = *reinterpret_cast<const std::uintptr_t*>(a_visitor);
            if (actual == expected) return;
            {
                std::lock_guard lock(g_foreignVisitorMutex);
                if (g_foreignVisitorVTable.size() > 64) return;
                if (!g_foreignVisitorVTable.insert(actual).second) return;
            }
            LOG(warn, "CustomSkinPlayer: the hooked worn pass was handed a visitor with vtable 0x{:X}, but this build records 0x{:X} for the pass that fills the biped; that pass is left alone. Report this line together with the game version.", actual, expected);
        }

        // Entry point of the worn-visitor hook. The injected stub runs the game's own pass
        // first and then calls this with the same inventory and visitor, so the biped holds
        // the real armour when the display set is written over it - and the routine that
        // called the pass finishes the parts after this returns. That order is the whole
        // reason these pieces get geometry: 1.5.82 wrote them from inside ApplyArmorAddon
        // and 1.5.87/1.5.88 from outside the pass, and every slot written that way stayed
        // "clone 0" - the slot was claimed, the mesh never came (2026-11-27: an empty
        // preset that showed a head only, and a wig slot taken with no hair in it).
        void CustomFromWornPass(RE::InventoryChanges* a_inventory, RE::InventoryChanges::IItemChangeVisitor* a_visitor) {
            static thread_local bool inPass = false;
            struct Reset
            {
                bool& flag;
                ~Reset() { flag = false; }
            };
            if (inPass) return;
            inPass = true;
            Reset reset{ inPass };
            if (!a_inventory || !a_visitor) return;
            g_hookPasses.fetch_add(1, std::memory_order_relaxed);
            {
                static std::atomic_bool logged{ false };
                if (!logged.exchange(true, std::memory_order_relaxed)) {
                    LOG(info, "CustomSkinPlayer: the worn pass hook has been reached, so the display set is attached from inside the pass that fills the biped.");
                }
            }
            try {
                auto* anim = PassBiped(a_visitor);
                if (!anim) {
                    LogForeignVisitor(a_visitor);
                    // Nothing was attached on this one either, and on a build that never
                    // recognises the filling pass this is the only place the health check
                    // can still see how many passes went by (see CheckIllusionHealth).
                    CheckIllusionHealth();
                    return;
                }
                g_recognizedPasses.fetch_add(1, std::memory_order_relaxed);
                auto* owner = a_inventory->owner;
                if (!ShouldOverrideSkinning(owner)) return;
                auto* actor = skyrim_cast<RE::Actor*>(owner);
                if (!actor) return;
                RecordSiteHookHit(actor->GetFormID());
                MarkHookProven(actor->GetFormID());
                ++g_attachDepth;
                struct DepthReset
                {
                    ~DepthReset() { --g_attachDepth; }
                } depth;
                // The engine struct is not declared in CommonLib; the pass hands over its
                // biped, and the first field of a weight model is that same biped, so the
                // address of a BipedAnim pointer stands in for the model. ModelBiped()
                // checks it against the actor's own two bipeds before anything is written.
                RE::BipedAnim* holder = anim;
                CustomOne(actor, reinterpret_cast<RE::ActorWeightModel*>(&holder));
            } catch (...) {
                LogThrown("CustomFromWornPass");
            }
        }


        // One line per actor and route: the deferred pass is asked for on every frame an
        // actor is drawn, and the same explanation ten times a second buries the log.
        void LogAttachRoute(RE::FormID a_actor, std::uint32_t a_route, const char* a_text) {
            static std::mutex mutex;
            static std::unordered_set<std::uint64_t> seen;
            const auto key = (static_cast<std::uint64_t>(a_actor) << 8) | a_route;
            {
                std::lock_guard lock(mutex);
                if (seen.size() > 2048) seen.clear();
                if (!seen.insert(key).second) return;
            }
            LOG(debug, "Custom: {:08X} {}", static_cast<std::uint32_t>(a_actor), a_text);
        }

        // The store revision changes whenever an outfit is created, edited or
        // reassigned - including the "wear this outfit again" path the player
        // triggers from the quick picker or a hotkey. Such a re-apply has to
        // rebuild every displayed piece, otherwise the illusion keeps the
        // geometry that was cloned for the previous body shape. The window is
        // per actor and lasts a couple of seconds because Custom runs once per
        // ActorWeightModel (third person, then first person).
        std::mutex g_revisionMutex;
        std::unordered_map<RE::FormID, std::uint64_t> g_seenRevision;
        std::unordered_map<RE::FormID, std::chrono::steady_clock::time_point> g_revisionHot;

        bool RevisionRebuildPending(RE::FormID a_actor, std::uint64_t a_revision) {
            const auto now = std::chrono::steady_clock::now();
            std::lock_guard lock(g_revisionMutex);
            if (g_seenRevision.size() > 512) g_seenRevision.clear();
            const auto [it, inserted] = g_seenRevision.try_emplace(a_actor, a_revision);
            if (!inserted && it->second != a_revision) {
                it->second = a_revision;
                g_revisionHot[a_actor] = now + std::chrono::milliseconds(2000);
            }
            const auto hot = g_revisionHot.find(a_actor);
            if (hot == g_revisionHot.end()) return false;
            if (hot->second <= now) {
                g_revisionHot.erase(hot);
                return false;
            }
            return true;
        }

        // What one pass put into a weight model. displayMask is what the outfit shows;
        // ownedMask is the subset of slots whose piece is not genuinely worn, i.e. the
        // only slots that can be holding a clone this plugin created. Everything else
        // in the biped belongs to the engine and must never be touched.
        struct AppliedState
        {
            std::uint32_t displayMask{ 0 };
            std::uint32_t ownedMask{ 0 };
        };
        std::mutex g_appliedMaskMutex;
        std::unordered_map<std::uintptr_t, AppliedState> g_appliedStates;
        // The last display mask of every actor, for the main-thread check that notices
        // when the engine threw the illusion away without a pass this plugin saw.
        std::unordered_map<RE::FormID, std::uint32_t> g_actorDisplayMask;

        struct StaleSlots
        {
            std::uint32_t stale{ 0 };
            std::uint32_t previousOwned{ 0 };
        };

        StaleSlots TakeStaleSlots(RE::ActorWeightModel* a_model, std::uint32_t a_displayMask, std::uint32_t a_ownedMask, RE::FormID a_actor) {
            std::lock_guard lock(g_appliedMaskMutex);
            if (g_appliedStates.size() > 256) g_appliedStates.clear();
            if (g_actorDisplayMask.size() > 256) g_actorDisplayMask.clear();
            g_actorDisplayMask[a_actor] = a_displayMask;
            const auto key = reinterpret_cast<std::uintptr_t>(a_model);
            const auto [it, inserted] = g_appliedStates.try_emplace(key, AppliedState{ a_displayMask, a_ownedMask });
            StaleSlots result;
            if (!inserted) {
                result.stale = it->second.displayMask & ~a_displayMask;
                result.previousOwned = it->second.ownedMask;
                it->second.displayMask = a_displayMask;
                it->second.ownedMask = a_ownedMask;
            }
            return result;
        }

        // 1.5.111. The bisect closed every lifetime question the wrong way: nothing that
        // only held, unlinked or delayed the clones changed the crash, but the two halves
        // of the pass did. Hiding the real armour through 3549 rebuilds cost 8 ms a round
        // and no memory; attaching a clone on every rebuild cost 205 ms and 34 MB a round
        // and died at the 440th. A rebuild therefore only hurts when it makes the engine
        // build the outfit's geometry again, and the geometry the previous round built is
        // never given back. This cache keeps the clone a piece already got, keyed by
        // armour and biped, and puts it back into the slots on the next switch instead of
        // asking for a new one: nothing new is built, so nothing old is orphaned.
        namespace {
            struct CachedClone {
                RE::NiPointer<RE::NiAVObject> clone;
                RE::NiNode* parent{ nullptr };
                RE::TESModel* part{ nullptr };
                RE::TESObjectARMA* addon{ nullptr };
                std::uint64_t lastUse{ 0 };
            };

            // Game thread only: the attach pass, the audit and the teardown all run there.
            std::unordered_map<std::uint64_t, CachedClone> g_cloneCache;
            std::uint64_t g_cloneCacheClock = 0;
            std::atomic<unsigned long long> g_cloneCacheHits{ 0 };
            std::atomic<unsigned long long> g_cloneCacheMisses{ 0 };

            // A piece attached by a pass has no geometry at that moment (the clones only
            // appear once the pass has returned), so the audit at the end of the rebuild
            // is what reads them out of the finished biped.
            struct PendingClone {
                RE::FormID actor{ 0 };
                RE::FormID armor{ 0 };
                std::uint32_t mask{ 0 };
                bool firstPerson{ false };
            };
            std::vector<PendingClone> g_pendingClones;

            std::uint64_t CloneCacheKey(RE::FormID a_armor, bool a_firstPerson) {
                return (static_cast<std::uint64_t>(a_armor) << 1) | (a_firstPerson ? 1u : 0u);
            }

            void TrimCloneCache() {
                const int cap = std::clamp(SOS::Settings::Get().cloneCacheSize, 16, 4096);
                while (static_cast<int>(g_cloneCache.size()) > cap) {
                    auto oldest = g_cloneCache.begin();
                    for (auto it = g_cloneCache.begin(); it != g_cloneCache.end(); ++it) {
                        if (it->second.lastUse < oldest->second.lastUse) oldest = it;
                    }
                    g_cloneCache.erase(oldest);
                }
            }

            // The node a clone hangs under lives in the actor's 3D, which survives a biped
            // rebuild; a parent that no longer reaches the root means the tree it belonged
            // to is gone and the geometry has to be built again.
            bool StillUnderRoot(const RE::NiAVObject* a_node, const RE::NiAVObject* a_root) {
                int depth = 0;
                while (a_node && depth++ < 64) {
                    if (a_node == a_root) return true;
                    a_node = a_node->parent;
                }
                return false;
            }
        }

        // Remembers the slots a pass attached, so the audit can cache what the engine
        // built for them.
        void RecordForCloneCache(RE::Actor* a_actor, const RE::TESObjectARMO* a_armor, std::uint32_t a_mask, bool a_firstPerson) {
            if (!a_actor || !a_armor || a_mask == 0) return;
            if (!SOS::Settings::Get().cloneCache) return;
            g_pendingClones.push_back(PendingClone{ a_actor->GetFormID(), a_armor->GetFormID(), a_mask, a_firstPerson });
        }

        void CacheAppliedClones(RE::Actor* a_actor, unsigned a_seq) {
            if (!a_actor) return;
            if (!SOS::Settings::Get().cloneCache) {
                g_pendingClones.clear();
                return;
            }
            const auto actor = a_actor->GetFormID();
            std::size_t cached = 0;
            for (const auto& entry : g_pendingClones) {
                if (entry.actor != actor) continue;
                auto* anim = a_actor->GetBiped(entry.firstPerson).get();
                if (!anim) continue;
                CachedClone record;
                for (std::uint32_t bit = 0; bit < 32; ++bit) {
                    if ((entry.mask & (1u << bit)) == 0) continue;
                    const auto& slot = anim->objects[bit];
                    if (!slot.partClone) continue;
                    record.clone = slot.partClone;
                    record.parent = slot.partClone->parent;
                    record.part = slot.part;
                    record.addon = slot.addon;
                    break;
                }
                if (!record.clone) continue;
                record.lastUse = ++g_cloneCacheClock;
                g_cloneCache[CloneCacheKey(entry.armor, entry.firstPerson)] = std::move(record);
                ++cached;
            }
            for (auto it = g_pendingClones.begin(); it != g_pendingClones.end();) {
                if (it->actor == actor) {
                    it = g_pendingClones.erase(it);
                } else {
                    ++it;
                }
            }
            TrimCloneCache();
            if (cached != 0) {
                LOG(debug, "Reuse: rebuild #{} {:08X} cached {} piece clone(s); the cache holds {} clone(s).", a_seq, actor, cached, g_cloneCache.size());
            }
        }

        // Puts a cached clone back into the slots a piece covers instead of letting the
        // engine build the geometry again. False means nothing could be reused.
        bool TryRelinkCachedClone(RE::Actor* a_actor, RE::ActorWeightModel* a_model, const RE::TESObjectARMO* a_armor, bool a_firstPerson, std::uint32_t& a_relinked) {
            a_relinked = 0;
            if (!a_actor || !a_armor) return false;
            if (!SOS::Settings::Get().cloneCache) return false;
            const auto key = CloneCacheKey(a_armor->GetFormID(), a_firstPerson);
            const auto found = g_cloneCache.find(key);
            if (found == g_cloneCache.end()) {
                g_cloneCacheMisses.fetch_add(1, std::memory_order_relaxed);
                return false;
            }
            auto* anim = ModelBiped(a_actor, a_model);
            auto* root = a_actor->Get3D();
            auto* clone = found->second.clone.get();
            auto* parent = found->second.parent;
            if (!anim || !root || !clone || !parent || !StillUnderRoot(parent, root)) {
                g_cloneCache.erase(found);
                g_cloneCacheMisses.fetch_add(1, std::memory_order_relaxed);
                return false;
            }
            const auto mask = a_armor->GetSlotMask().underlying();
            std::uint32_t relinked = 0;
            for (std::uint32_t bit = 0; bit < 32; ++bit) {
                if ((mask & (1u << bit)) == 0) continue;
                auto& slot = anim->objects[bit];
                if (slot.partClone) continue;
                slot.item = const_cast<RE::TESForm*>(static_cast<const RE::TESForm*>(a_armor));
                slot.addon = found->second.addon;
                slot.part = found->second.part;
                slot.partClone = found->second.clone;
                ++relinked;
            }
            if (relinked == 0) {
                g_cloneCacheMisses.fetch_add(1, std::memory_order_relaxed);
                return false;
            }
            // A previous teardown may have unlinked the node (DetachBeforeRebuild); put it
            // back under the node that carried it or nothing draws it.
            if (!clone->parent) parent->AttachChild(clone);
            found->second.lastUse = ++g_cloneCacheClock;
            g_cloneCacheHits.fetch_add(1, std::memory_order_relaxed);
            a_relinked = relinked;
            return true;
        }

        // Attaches the illusion to one weight model. Custom() below resolves the models
        // for an actor and calls this once per model, in the order the game does it
        // (third person, then first person).
        void CustomOne(RE::Actor* actor, RE::ActorWeightModel* actorWeightModel) {
            LogExit exitPrint("CustomSkinPlayer.CustomOne"sv);
            // Get basic actor information (race and sex)
            if (!actor || !actorWeightModel)
                return;
            // The actor's current race and sex, not the NPC record's: SetRace, vampire
            // lord and werewolf forms would otherwise pick the wrong armour addons.
            auto* race = actor->GetRace();
            if (!race)
                return;
            auto* actorBase = actor->GetActorBase();
            if (!actorBase)
                return;
            const bool isFemale = actorBase->GetSex() == RE::SEX::kFemale;
            RememberBipeds(actor);
            //
            auto svc = outfit_service_get_singleton_ptr();
            auto outfit = svc->inner().current_outfit_ptr(actor->GetFormID());

            if (outfit && SOS::Settings::Get().pureEngineRebuild) {
                // 1.5.99 diagnostic (see Settings.h): the display set is ignored, so this
                // pass attaches nothing and the engine keeps the real gear.
                outfit = nullptr;
            }

            // Get actor inventory and equipped items
            auto inventory = actor->GetInventoryChanges();
            EquippedArmorVisitor visitor;
            if (inventory) {
                RE::InventoryChangesAugments::ExecuteAugmentVisitorOnWorn(inventory, &visitor);
            } else {
                LOG(debug, "Custom: Unable to get the actor inventory.");
                return;
            }

            // Map slot -> real armour before anything is applied; used below to put
            // the honest item back after the addon was swapped in, so that mods which
            // read the worn items (procedural armour damage) still see the real gear.
            std::array<const RE::TESForm*, 32> wornBySlot{};
            for (const auto armor : visitor.equipped) {
                if (!armor) continue;
                const auto mask = armor->GetSlotMask().underlying();
                for (std::uint32_t bit = 0; bit < 32; ++bit) {
                    if ((mask & (1u << bit)) != 0) wornBySlot[bit] = armor;
                }
            }
            const bool restoreItems = SOS::Settings::Get().compatProceduralArmorDamage;

            std::uint32_t displayMask = 0;
            bool fullRebuild = false;
            std::vector<const RE::TESObjectARMO*> applySet;
            if (outfit) {
                // Compute the display set.
                auto displaySet = outfit->compute_display_set_c(rust::Slice{visitor.equipped.data(), visitor.equipped.size()});

                // Only the pieces that are *not* genuinely worn have to be applied here:
                // DontVanillaSkinPlayer lets the vanilla pass build the addon of every
                // equipped piece that is part of the display set, and that pass runs on
                // the real ActorWeightModel. Applying those pieces a second time from a
                // clone we built ourselves only produced empty slots (clone 0x0), which
                // is why 1.5.14's "clear the slot and re-apply" route was abandoned.
                applySet.reserve(displaySet.size());
                std::size_t substitutedPieces = 0;
                for (const auto& item : displaySet) {
                    if (std::find(visitor.equipped.begin(), visitor.equipped.end(), item.ptr) != visitor.equipped.end()) continue;
                    if (item.ptr && SOS::Settings::Get().nativeSubstitute && WasBuiltNatively(actor->GetFormID(), item.ptr->GetFormID())) {
                        // 1.5.114: the armour pass already built this piece, from the
                        // replacement it was handed; attaching it again would rebuild
                        // the very geometry this route exists to stop rebuilding.
                        ++substitutedPieces;
                        continue;
                    }
                    applySet.push_back(item.ptr);
                }
                for (const auto& item : displaySet) {
                    if (item.ptr) displayMask |= item.ptr->GetSlotMask().underlying();
                }

                const bool revisionRebuild = RevisionRebuildPending(actor->GetFormID(), svc->inner().revision());
                const bool morphRebuild = SOS::MorphRefresh::ShouldForceRebuild(actor->GetFormID());
                fullRebuild = revisionRebuild || morphRebuild;
                LOG(debug, "Custom: attaching {} outfit-only piece(s) of {} displayed ({} built by the pass itself, mask 0x{:08X}, outfit revision {}, body morph {}) for {:08X}.", applySet.size(), displaySet.size(), substitutedPieces, displayMask, revisionRebuild, morphRebuild, actor->GetFormID());
            }
            // One attach attempt for one biped. A pass with nothing to attach says nothing
            // about whether attaching works, so only passes with a non-empty set count.
            if (!applySet.empty()) {
                g_attachPasses.fetch_add(1, std::memory_order_relaxed);
            }

            // Slots of this pass whose piece is not genuinely worn: the only slots that
            // can be holding a clone of ours.
            std::uint32_t ownedMask = 0;
            for (const auto* armor : applySet) {
                if (!armor) continue;
                const auto mask = armor->GetSlotMask().underlying();
                for (std::uint32_t bit = 0; bit < 32; ++bit) {
                    if ((mask & (1u << bit)) != 0 && wornBySlot[bit] == nullptr) ownedMask |= (1u << bit);
                }
            }
            // The skin armour builds the body/head/hands/feet slots even when nothing is
            // worn there. Those slots belong to the engine no matter what the display set
            // says, which is exactly what 1.5.24 cleared away by mistake.
            const auto* skin = actor->GetSkin();
            const std::uint32_t skinMask = skin ? skin->GetSlotMask().underlying() : 0;

            // A slot that drops out of the display set. When the engine owns the slot it
            // is left alone: the next pass rebuilds it from the real gear or the skin, and
            // tearing it out is what left the body empty for a whole session in 1.5.24.
            // A clone this plugin injected into a slot that has neither real armour nor a
            // skin part behind it is ours to remove, and leaving it is what kept the old
            // outfit on screen after a scene ended.
            const auto stale = TakeStaleSlots(actorWeightModel, displayMask, ownedMask, actor->GetFormID());
            if (stale.stale != 0) {
                auto* anim = ModelBiped(actor, actorWeightModel);
                std::uint32_t detached = 0;
                std::uint32_t shared = 0;
                std::uint32_t left = 0;
                for (std::uint32_t bit = 0; bit < 32; ++bit) {
                    const std::uint32_t flag = 1u << bit;
                    if ((stale.stale & flag) == 0) continue;
                    const bool ours = (stale.previousOwned & flag) != 0 && wornBySlot[bit] == nullptr && (skinMask & flag) == 0;
                    if (!ours || !anim || !anim->objects[bit].partClone) {
                        left |= flag;
                        continue;
                    }
                    if (CloneSharedWithOtherSlot(anim, bit)) {
                        ++shared;
                        left |= flag;
                        continue;
                    }
                    RE::BipedAnimAugments::ClearBipedPart(anim, &anim->objects[bit], true, 0);
                    detached |= flag;
                }
                if (detached != 0) {
                    LOG(debug, "Custom: detached {} illusion clone(s) whose slot left the display set (mask 0x{:08X}) for {:08X}.", std::popcount(detached), detached, actor->GetFormID());
                }
                if (left != 0) {
                    LOG(debug, "Custom: {} slot(s) left the display set (mask 0x{:08X}); left to the engine for {:08X}.", std::popcount(left), left, actor->GetFormID());
                }
                if (shared != 0) {
                    LOG(debug, "Custom: {} slot(s) still share their clone with another slot, so the clone was left to the engine for {:08X}.", shared, actor->GetFormID());
                }
            }

            // The engine runs this once per biped of the actor, third person first and
            // first person after it. Only the third person one is expected to carry every
            // displayed piece, so refusals are judged against that.
            auto* const firstPersonBiped = actor->GetBiped(true).get();
            // 1.5.111: a piece the cache already holds is linked back into the biped
            // instead of being built again (see CachedClone).
            const bool isFirstPersonBiped = (ModelBiped(actor, actorWeightModel) == firstPersonBiped);
            std::uint32_t relinkedSlots = 0;
            std::size_t relinkedPieces = 0;
            std::size_t builtPieces = 0;

            if (SOS::Settings::Get().debugSkipAttach) {
                // 1.5.110 bisect: hiding stays on and nothing is attached, so the actor
                // is nude on purpose. One line per session, because a log from this
                // build must never be read as a working one.
                static std::atomic_bool reportedSkipAttach{ false };
                if (!reportedSkipAttach.exchange(true, std::memory_order_relaxed)) {
                    LOG(warn, "Custom: SkipAttach is on: the real armour is hidden and no piece is attached, so the actor stays nude. Bisect build, not a normal one.");
                }
            }
            for (const auto* armor : applySet) {
                if (SOS::Settings::Get().debugSkipAttach) break;
                if (!armor) continue;
                {
                    std::uint32_t relinked = 0;
                    if (TryRelinkCachedClone(actor, actorWeightModel, armor, isFirstPersonBiped, relinked)) {
                        RecordForCloneCache(actor, armor, relinked, isFirstPersonBiped);
                        ++relinkedPieces;
                        relinkedSlots += relinked;
                        LOG(debug, "Reuse: {:08X} relinked {} cached slot(s) for {:08X} instead of building the piece again.", armor->GetFormID(), relinked, actor->GetFormID());
                        continue;
                    }
                }
                // The return value is not a render signal (see StagedSlots): on AE the
                // function does not even write it, and on every runtime it is false for a
                // piece whose armatures cover fewer slots than the ARMO advertises - which
                // is most head pieces. What landed in the biped is read back instead.
                HoldReplacedClones(actor, armor);
                ProbePreoccupancy(actor, actorWeightModel, armor, wornBySlot);
                ProbeSlotOwnershipBefore(actor, actorWeightModel, armor);
                RE::TESObjectARMOAugments::ApplyArmorAddon(armor, race, actorWeightModel, isFemale);
                ProbeSlotOwnershipAfter(actor, actorWeightModel, armor);
                auto* anim = ModelBiped(actor, actorWeightModel);
                const auto mask = armor->GetSlotMask().underlying();
                const auto staged = StagedSlots(anim, armor);
                if (anim && staged == 0) {
                    LogApplyRefused(armor, actorWeightModel, anim == firstPersonBiped);
                    continue;
                }
                if (restoreItems) {
                    RestoreRealItems(actor, armor, wornBySlot);
                }
                LOG(debug, "Custom: {:08X} put 0x{:08X} of its 0x{:08X} slot(s) on the biped for {:08X}.", armor->GetFormID(), staged, mask, actor->GetFormID());
                ++builtPieces;
                RecordForCloneCache(actor, armor, staged, isFirstPersonBiped);
                g_attachedPieces.fetch_add(1, std::memory_order_relaxed);
                for (std::uint32_t bit = 0; bit < 32; ++bit) {
                    if ((mask & (1u << bit)) == 0) continue;
                    LogSlotState(actor, actorWeightModel, armor, bit);
                }
                HoldAttachedClones(actor, armor);
            }
            if (relinkedPieces != 0 || builtPieces != 0) {
                LOG(debug, "Reuse: {:08X} {} biped relinked {} piece(s) ({} slot(s)) and built {} piece(s) fresh; the cache holds {} clone(s) ({} hit(s), {} miss(es)).", actor->GetFormID(), isFirstPersonBiped ? "first person" : "third person", relinkedPieces, relinkedSlots, builtPieces, g_cloneCache.size(), g_cloneCacheHits.load(std::memory_order_relaxed), g_cloneCacheMisses.load(std::memory_order_relaxed));
            }
            CheckIllusionHealth();

            // Every clone above was created straight through ApplyArmorAddon, so it
            // never went past skee's attach hook and carries no .tri morph target:
            // RaceMenu's ApplyMorphs() walks such a subtree without touching it.
            // Queues one re-morph for the slots just rebuilt (a main-thread task,
            // so nothing is re-entered from inside this hook).
            SOS::MorphRefresh::NotifySlotApplied(actor);
            if (fullRebuild) {
                SOS::MorphRefresh::NotifyRebuilt(actor);
            }
        }

        void Custom(RE::Actor* target, RE::ActorWeightModel* actorWeightModel) {
            if (!actorWeightModel) {
                LogExit exitPrint("CustomSkinPlayer.Custom"sv);
                auto* actor = skyrim_cast<RE::Actor*>(target);
                if (!actor) {
                    LOG(debug, "Custom: Failed to cast target to Actor.");
                RememberBipeds(actor);
                    return;
                }
                // No weight model was handed in (deferred path only - the hook always
                // passes the real one): fall back to the actor's two biped models. The
                // address of the BSTSmartPointer<BipedAnim> holder stands in for the
                // engine struct; ModelBiped() accepts it because its first field is
                // exactly that pointer, but ApplyArmorAddon may refuse it, so this path
                // is never used while the hook is installed.
                for (const bool firstPerson : { false, true }) {
                    auto* holder = const_cast<RE::BSTSmartPointer<RE::BipedAnim>*>(&actor->GetBiped(firstPerson));
                    if (!holder || !holder->get()) continue;
                    CustomOne(actor, reinterpret_cast<RE::ActorWeightModel*>(holder));
                }
                return;
            }
            CustomOne(skyrim_cast<RE::Actor*>(target), actorWeightModel);
        }

        // Entry point used by the hook. It runs once per visitation of an actor's worn
        // items, and everything else - actor, race, weight models - is resolved from the
        // inventory, so the trampoline never depends on which register the game kept the
        // actor in.
        void CustomFromInventory(RE::InventoryChanges* a_inventory) {
            if (!a_inventory) return;
            auto* owner = a_inventory->owner;
            if (!ShouldOverrideSkinning(owner)) return;
            auto* actor = skyrim_cast<RE::Actor*>(owner);
            if (!actor) return;
            Custom(actor, nullptr);
        }

        // Called from the main thread, outside any skinning pass. A pass is not the only
        // thing that can empty the biped: a scene framework that strips the actor edits
        // the biped directly, and then nothing puts the illusion back until the player
        // opens a menu (which is what triggers the equip refresh). Comparing the mask
        // this plugin last displayed with what the third person biped actually holds
        // costs one field read per displayed slot and catches exactly that.
        std::uint32_t IllusionMissingSlots(RE::Actor* a_actor) {
            if (!a_actor) return 0;
            std::uint32_t mask = 0;
            {
                std::lock_guard lock(g_appliedMaskMutex);
                const auto it = g_actorDisplayMask.find(a_actor->GetFormID());
                if (it == g_actorDisplayMask.end()) return 0;
                mask = it->second;
            }
            if (mask == 0) return 0;
            auto& biped = a_actor->GetBiped(false);
            auto* anim = biped.get();
            // No biped yet (the actor's 3D has not been built) is not a lost illusion.
            if (!anim || !anim->root) return 0;
            std::uint32_t missing = 0;
            for (std::uint32_t bit = 0; bit < 32; ++bit) {
                if ((mask & (1u << bit)) != 0 && !anim->objects[bit].partClone) missing |= (1u << bit);
            }
            return missing;
        }

        // 1.5.98 probe. The crash is an illegal free inside the engine's own geometry
        // teardown, so the open question is no longer who rebuilt the biped but who owns
        // the clones the teardown walks over. Two facts nothing in the log shows today:
        //
        //  (a) a clone pointer that is reachable from more than one place (another slot,
        //      or the buffered mirror of this one). Releasing such a clone from one place
        //      leaves the others - and any list the renderer kept - pointing at freed
        //      memory. 1.5.93 already refuses to release it for exactly this reason, so
        //      the probe also says whether the sharing is a rare accident or the norm.
        //  (b) a clone that is still the same pointer the previous rebuild left behind.
        //      The teardown never replaced it, so nobody released it, and the first
        //      teardown that does look at it frees a node it does not own - which is the
        //      shape of the crash in the SMP-off log (aligned free of a pointer that is
        //      not in the pool).
        //
        // Only the two bipeds the actor reports are read, every line starts with "Audit:"
        // so the probe can be grepped out, and nothing here changes game state.
        namespace {
            struct BipedSnapshot {
                bool valid = false;
                const void* objects[32]{};
                const void* buffered[32]{};
            };

            // [0] third person, [1] first person. Main thread only, like the callers.
            BipedSnapshot g_lastBipedSnapshot[2];

            // 1.5.112. 1.5.111 attached 761 pieces and grew private memory by 13736.6 MB,
            // i.e. about 18 MB per piece that is never given back, and the crash is a read
            // of an object that was already released. The question this probe answers is
            // the only one left: who still holds the previous generation of clones. It
            // takes one generation (a handful of nodes) so the pointers stay valid while
            // they are read, reports their reference count at the next rebuild and drops
            // the generation before that.
            struct HeldGeneration {
                bool valid = false;
                unsigned seq = 0;
                std::vector<RE::NiPointer<RE::NiAVObject>> clones;
            };

            // [0] third person, [1] first person. Main thread only, like the snapshot.
            HeldGeneration g_heldGeneration[2];
        }

        // Collects the clones a finished biped holds, once each.
        void CollectBipedClones(RE::BipedAnim* a_anim, std::vector<RE::NiPointer<RE::NiAVObject>>& a_out) {
            if (!a_anim) return;
            for (std::uint32_t bit = 0; bit < 32; ++bit) {
                for (const auto* slot : { &a_anim->objects[bit], &a_anim->bufferedObjects[bit] }) {
                    const auto& clone = slot->partClone;
                    if (!clone) continue;
                    bool seen = false;
                    for (const auto& existing : a_out) {
                        if (existing.get() == clone.get()) {
                            seen = true;
                            break;
                        }
                    }
                    if (!seen) a_out.push_back(clone);
                }
            }
        }

        // How many of the four clone arrays still point at this node: the third person and the
        // first person biped, each with its display set and its buffered mirror.
        std::size_t CountSlotsHolding(RE::Actor* a_actor, const RE::NiAVObject* a_clone) {
            std::size_t count = 0;
            for (const bool firstPerson : { false, true }) {
                auto* anim = a_actor->GetBiped(firstPerson).get();
                if (!anim) continue;
                for (std::uint32_t bit = 0; bit < 32; ++bit) {
                    if (anim->objects[bit].partClone.get() == a_clone) ++count;
                    if (anim->bufferedObjects[bit].partClone.get() == a_clone) ++count;
                }
            }
            return count;
        }

        // Says what happened to the clones the previous rebuild left behind, and how much of
        // their reference count this plugin can account for. A clone that is no longer in any
        // slot and no longer in the tree yet still reports more than the probe's own hold is
        // held by something outside both the biped and the scene graph.
        void ProbeHeldGeneration(RE::Actor* a_actor, unsigned a_seq, bool a_firstPerson) {
            auto& held = g_heldGeneration[a_firstPerson ? 1 : 0];
            if (!held.valid || held.clones.empty()) return;
            const auto* root = a_actor->Get3D();
            std::int32_t minRef = 0;
            std::int32_t maxRef = 0;
            std::size_t counted = 0;
            std::size_t under = 0;
            std::size_t accounted = 0;
            std::size_t unexplained = 0;
            std::size_t shown = 0;
            for (const auto& pointer : held.clones) {
                auto* clone = pointer.get();
                if (!clone) continue;
                const auto ref = clone->GetRefCount();
                if (counted == 0 || ref < minRef) minRef = ref;
                if (counted == 0 || ref > maxRef) maxRef = ref;
                ++counted;
                const bool inTree = root && StillUnderRoot(clone, root);
                if (inTree) ++under;
                const auto slots = CountSlotsHolding(a_actor, clone);
                auto* const parent = clone->parent;
                // This probe's own NiPointer, one reference per slot that still points here,
                // and one for the parent node that owns it.
                const auto known = 1 + static_cast<std::int32_t>(slots) + (parent ? 1 : 0);
                const auto extra = ref - known;
                if (extra > 0) {
                    ++unexplained;
                    if (shown < 3) {
                        ++shown;
                        const auto* rtti = clone->GetRTTI();
                        LOG(debug, "Owner: rebuild #{} {:08X} {} biped: clone 0x{:X} of rebuild #{} is a {} with reference count {}; {} slot(s) and a parent ({}) account for {}, so {} reference(s) come from outside this build.", a_seq, a_actor->GetFormID(), a_firstPerson ? "first person" : "third person", reinterpret_cast<std::uintptr_t>(clone), held.seq, (rtti && rtti->GetName()) ? rtti->GetName() : "node", ref, slots, parent ? "still present" : "none", known, extra);
                    }
                } else {
                    ++accounted;
                }
            }
            held.clones.clear();
            held.valid = false;
            if (counted == 0) return;
            LOG(debug, "Refs: rebuild #{} {:08X} {} biped: the {} clone(s) of rebuild #{} report reference count {}..{} (this probe's own hold counted in), {} accounted for by slots and parents, {} held from outside, {} still reachable from the actor's root.", a_seq, a_actor->GetFormID(), a_firstPerson ? "first person" : "third person", counted, held.seq, minRef, maxRef, accounted, unexplained, under);
        }

        void AuditBipeds(RE::Actor* a_actor, unsigned a_seq) {
            if (!a_actor) return;
            CacheAppliedClones(a_actor, a_seq);
            const auto actor = a_actor->GetFormID();
            for (const bool firstPerson : { false, true }) {
                auto* anim = a_actor->GetBiped(firstPerson).get();
                if (!anim) continue;
                ProbeHeldGeneration(a_actor, a_seq, firstPerson);
                auto& previous = g_lastBipedSnapshot[firstPerson ? 1 : 0];
                BipedSnapshot now;
                now.valid = true;
                std::uint32_t filled = 0;
                std::uint32_t kept = 0;
                std::uint32_t released = 0;
                // Clone pointer -> the places it is reachable from, "3p:07" / "1p:07".
                std::unordered_map<const void*, std::vector<std::uint32_t>> places;
                for (std::uint32_t bit = 0; bit < 32; ++bit) {
                    now.objects[bit] = anim->objects[bit].partClone.get();
                    now.buffered[bit] = anim->bufferedObjects[bit].partClone.get();
                    if (now.objects[bit]) {
                        ++filled;
                        places[now.objects[bit]].push_back(bit);
                    }
                    if (now.buffered[bit]) places[now.buffered[bit]].push_back(100 + bit);
                    if (!previous.valid) continue;
                    if (now.objects[bit] && now.objects[bit] == previous.objects[bit]) {
                        ++kept;
                    } else if (!now.objects[bit] && previous.objects[bit]) {
                        ++released;
                    }
                }
                LOG(debug, "Audit: rebuild #{} {:08X} {} biped: {} clone(s) in the display set, {} still the previous pointer, {} gone since the previous rebuild.", a_seq, actor, firstPerson ? "first person" : "third person", filled, kept, released);
                for (const auto& [clone, slots] : places) {
                    if (slots.size() < 2) continue;
                    std::string where;
                    for (const auto slot : slots) {
                        if (!where.empty()) where += ' ';
                        where += (slot >= 100) ? "1p:" : "3p:";
                        const auto bit = (slot >= 100) ? slot - 100 : slot;
                        if (bit < 10) where += '0';
                        where += std::to_string(bit);
                    }
                    LOG(debug, "Audit: rebuild #{} {:08X} {} biped: clone 0x{:X} is reachable from {} place(s): {}.", a_seq, actor, firstPerson ? "first person" : "third person", reinterpret_cast<std::uintptr_t>(clone), slots.size(), where);
                }
                previous = now;
                auto& held = g_heldGeneration[firstPerson ? 1 : 0];
                held.clones.clear();
                CollectBipedClones(anim, held.clones);
                held.seq = a_seq;
                held.valid = true;
            }
        }

        // 1.5.108. The probes before this one took their snapshot at the wrong moment. Every
        // slot line of the 1.5.107 run reads "part 1 clone 0" - 6777 of 6777 - so at the
        // moment this plugin asks the engine to attach the piece, the biped holds no geometry at all; the
        // clones appear afterwards, and AuditBipeds sees 3 to 4 of them at the end of each
        // rebuild. That is why 1.5.101-1.5.103 held almost nothing and why their result
        // ("a bounded hold does not help") says nothing about holding itself: 1.5.100, the
        // one probe that took the clones at the end of the rebuild, is the only experiment
        // where the crash stopped at all. This holds that set - a handful of nodes per
        // rebuild - for a bounded number of rebuilds:
        //   a burst still crashes with the window at 64 -> the reader outlives 64
        //     rebuilds, so the free has to be prevented further upstream;
        //   the burst survives -> the readers only need the old nodes for a few rebuilds,
        //     and this bounded hold is the fix, not another probe.
        // Cost stays at a few hundred nodes: the whole-session hold of 1.5.100 cost a model
        // set per rebuild (13 GB) and 99 s rebuilds, this cannot, because it is capped.
        namespace {
            struct HeldRound {
                unsigned seq = 0;
                std::vector<RE::NiPointer<RE::NiAVObject>> clones;
            };

            // Oldest first; only the game thread touches these.
            std::vector<HeldRound> g_heldRounds;
            std::size_t g_heldRoundClones = 0;
            // Even a silly setting (10000 rounds) must not turn into the 1.5.100 leak.
            constexpr std::size_t kMaxHeldRoundClones = 4096;

            // Drops the oldest round and reports what the release actually freed: a clone
            // still referenced by the engine or by a renderer list has a reference count
            // above the one this hold contributed.
            void ReleaseOldestHeldRound(unsigned a_seq) {
                if (g_heldRounds.empty()) return;
                auto& oldest = g_heldRounds.front();
                std::size_t stillReferenced = 0;
                for (const auto& clone : oldest.clones) {
                    if (clone && clone->GetRefCount() > 1) ++stillReferenced;
                }
                const auto released = oldest.clones.size();
                const auto seq = oldest.seq;
                g_heldRoundClones -= released;
                g_heldRounds.erase(g_heldRounds.begin());
                LOG(debug, "Hold: rebuild #{} released the {} clone(s) of rebuild #{}; {} of them were still referenced from elsewhere; {} held in {} round(s).", a_seq, released, seq, stillReferenced, g_heldRoundClones, g_heldRounds.size());
            }
        }

        void HoldRebuildClones(RE::Actor* a_actor, unsigned a_seq) {
            if (!a_actor) return;
            const int rounds = std::clamp(SOS::Settings::Get().holdRebuildRounds, 0, 10000);
            if (rounds <= 0) {
                while (!g_heldRounds.empty()) {
                    ReleaseOldestHeldRound(a_seq);
                }
                return;
            }
            HeldRound round;
            round.seq = a_seq;
            std::unordered_set<const void*> seen;
            for (const bool firstPerson : { false, true }) {
                auto* anim = a_actor->GetBiped(firstPerson).get();
                if (!anim) continue;
                for (std::uint32_t bit = 0; bit < 32; ++bit) {
                    const RE::NiPointer<RE::NiAVObject>* slots[2] = {
                        &anim->objects[bit].partClone,
                        &anim->bufferedObjects[bit].partClone,
                    };
                    for (const auto* slot : slots) {
                        if (!*slot) continue;
                        if (!seen.insert(slot->get()).second) continue;
                        // The copy is the point: a NiPointer keeps the node alive past the
                        // teardown that would otherwise free it.
                        round.clones.push_back(*slot);
                    }
                }
            }
            while (!g_heldRounds.empty() && (static_cast<int>(g_heldRounds.size()) >= rounds || g_heldRoundClones + round.clones.size() > kMaxHeldRoundClones)) {
                ReleaseOldestHeldRound(a_seq);
            }
            if (round.clones.empty()) return;
            const auto kept = round.clones.size();
            g_heldRoundClones += kept;
            g_heldRounds.push_back(std::move(round));
            LOG(debug, "Hold: rebuild #{} {:08X} kept {} clone(s) for {} rebuild(s); {} held in {} round(s).", a_seq, a_actor->GetFormID(), kept, rounds, g_heldRoundClones, g_heldRounds.size());
        }

        // 1.5.109. 1.5.108 closed the hold axis with numbers instead of another setting: 64
        // rounds really did keep the clones of 64 rebuilds alive - 449 clones, 8 per rebuild -
        // and private memory went from 20.9 GB to 35.6 GB, about 35 MB per clone, and the burst
        // still died, at rebuild 354. 143 of the 289 releases also reported a clone that
        // something else still referenced 64 rebuilds after its own, so the readers outlive any
        // window this could pay for. That leaves one question: are the nodes they read still
        // reachable from the scene graph? This walks both bipeds just before the rebuild, and
        // for every clone that still has a parent it prints the reference count and unlinks it,
        // so the teardown that follows cannot leave a node of the previous generation hanging
        // under a node the next frame still walks. Nothing is kept alive here.
        namespace {
            std::atomic<unsigned long long> g_detachRounds{ 0 };
            std::atomic<unsigned long long> g_detachSeen{ 0 };
            std::atomic<unsigned long long> g_detachParented{ 0 };
            std::atomic<unsigned long long> g_detachLoose{ 0 };
        }

        void DetachBipedClonesBeforeRebuild(RE::Actor* a_actor, unsigned a_seq) {
            if (!a_actor) return;
            if (!SOS::Settings::Get().detachBeforeRebuild) return;
            // Only when a rebuild really follows: the clones unlinked here are the pieces on
            // screen, and the rebuild is what puts them back.
            if (!a_actor->Is3DLoaded() || !a_actor->GetActorRuntimeData().currentProcess) return;
            unsigned seen = 0;
            unsigned parented = 0;
            unsigned detached = 0;
            for (const bool firstPerson : { false, true }) {
                auto* anim = a_actor->GetBiped(firstPerson).get();
                if (!anim) continue;
                std::unordered_set<const void*> seenClones;
                for (std::uint32_t bit = 0; bit < 32; ++bit) {
                    const RE::NiPointer<RE::NiAVObject>* slots[2] = {
                        &anim->objects[bit].partClone,
                        &anim->bufferedObjects[bit].partClone,
                    };
                    for (const auto* slot : slots) {
                        auto* clone = slot->get();
                        if (!clone) continue;
                        if (!seenClones.insert(clone).second) continue;
                        ++seen;
                        auto* parent = clone->parent;
                        if (!parent) {
                            ++g_detachLoose;
                            continue;
                        }
                        ++parented;
                        const auto refs = clone->GetRefCount();
                        LOG(debug, "Detach: rebuild #{} {:08X} {} biped slot {:02}: clone 0x{:X} still hangs under a node (ref {}) and was unlinked before the rebuild.", a_seq, a_actor->GetFormID(), firstPerson ? "first person" : "third person", bit, reinterpret_cast<std::uintptr_t>(clone), refs);
                        parent->DetachChild(clone);
                        ++detached;
                    }
                }
            }
            g_detachSeen.fetch_add(seen, std::memory_order_relaxed);
            g_detachParented.fetch_add(parented, std::memory_order_relaxed);
            const auto rounds = ++g_detachRounds;
            LOG(debug, "Detach: rebuild #{} {:08X} had {} clone(s), {} still hung under a node, {} unlinked.", a_seq, a_actor->GetFormID(), seen, parented, detached);
            if (rounds % 50 == 0) {
                LOG(debug, "Detach: {} rebuild(s) so far: {} clone(s) seen, {} still hung under a node, {} never had one.", rounds, g_detachSeen.load(), g_detachParented.load(), g_detachLoose.load());
            }
        }

        // 1.5.101 probe. 1.5.100 held every clone a rebuild left behind, forever: the game
        // never crashed again in 165 rebuilds, but it leaked one model set per rebuild (13 GB,
        // then 14 GB) and single rebuilds stretched from 124 ms to 16 s, 23 s and 99 s until the
        // machine froze and had to be rebooted. Two things that settles:
        //   - the nodes the engine frees at a rebuild ARE the biped's clones (keeping them alive
        //     is what stopped the crash), and
        //   - keeping them alive forever is not survivable, so anything that holds them has to
        //     let go.
        // This probe holds only the displaced set - the clones the biped still holds just before
        // the rebuild - and only for a bounded window, then releases them:
        //   a burst still crashes with the window at 1000 ms -> the reader outlives the window,
        //     so raise it;
        //   the burst survives -> the reader only touches the old nodes shortly after the swap,
        //     and a bounded hold is a fix, not just a probe.
        // Nothing the engine is still using is held: the set is taken before the rebuild, and the
        // engine keeps its usual ownership of whatever the pass attaches afterwards.
        namespace {
            struct DisplacedBatch {
                std::int64_t takenMs = 0;
                std::vector<RE::NiPointer<RE::NiAVObject>> clones;
            };

            // Oldest first; only the game thread touches these.
            std::vector<DisplacedBatch> g_displacedBatches;
            std::size_t g_displacedTotal = 0;
            // Every clone a batch currently holds, so a slot captured twice in one rebuild
            // does not take a second reference to the same node.
            std::unordered_set<const void*> g_displacedHeld;
            // A window that misbehaves must not turn into the 1.5.100 leak again.
            constexpr std::size_t kMaxDisplacedClones = 1024;
            bool g_displacedCapLogged = false;

            std::int64_t BipedHoldNowMs() {
                return std::chrono::duration_cast<std::chrono::milliseconds>(
                           std::chrono::steady_clock::now().time_since_epoch())
                    .count();
            }

            void DropOldestDisplacedBatch() {
                if (g_displacedBatches.empty()) return;
                for (const auto& clone : g_displacedBatches.front().clones) {
                    g_displacedHeld.erase(clone.get());
                }
                g_displacedTotal -= g_displacedBatches.front().clones.size();
                g_displacedBatches.erase(g_displacedBatches.begin());
            }

            // Drops the oldest batches until the total fits the cap. The batch the caller is
            // still appending to is never the one dropped, so its reference stays valid.
            void TrimDisplacedToCap() {
                while (g_displacedBatches.size() > 1 && g_displacedTotal > kMaxDisplacedClones) {
                    if (!g_displacedCapLogged) {
                        g_displacedCapLogged = true;
                        LOG(warn, "Hold: the reference cap ({} clones) is reached; the oldest batch is released early.", kMaxDisplacedClones);
                    }
                    DropOldestDisplacedBatch();
                }
            }
        }

        void HoldDisplacedClones(RE::Actor* a_actor, unsigned a_seq) {
            if (!a_actor) return;
            const int window = std::clamp(SOS::Settings::Get().holdDisplacedMs, 0, 60000);
            if (window <= 0 && g_displacedBatches.empty()) return;
            // Release first, so everything the log line reports is what is still held.
            std::size_t released = 0;
            if (window <= 0) {
                while (!g_displacedBatches.empty()) {
                    released += g_displacedBatches.front().clones.size();
                    DropOldestDisplacedBatch();
                }
            } else {
                const auto now = BipedHoldNowMs();
                while (!g_displacedBatches.empty() && now - g_displacedBatches.front().takenMs >= window) {
                    released += g_displacedBatches.front().clones.size();
                    DropOldestDisplacedBatch();
                }
            }
            if (released) {
                LOG(debug, "Hold: released {} displaced clone reference(s) ({} ms window); {} still held in {} batch(es).", released, window, g_displacedTotal, g_displacedBatches.size());
            }
            if (window <= 0) return;
            DisplacedBatch batch;
            batch.takenMs = BipedHoldNowMs();
            std::unordered_set<const void*> seen;
            for (const bool firstPerson : { false, true }) {
                auto* anim = a_actor->GetBiped(firstPerson).get();
                if (!anim) continue;
                for (std::uint32_t bit = 0; bit < 32; ++bit) {
                    const RE::NiPointer<RE::NiAVObject>* slots[2] = {
                        &anim->objects[bit].partClone,
                        &anim->bufferedObjects[bit].partClone,
                    };
                    for (const auto* slot : slots) {
                        if (!*slot) continue;
                        if (!seen.insert(slot->get()).second) continue;
                        g_displacedHeld.insert(slot->get());
                        // The copy is the point of the probe: it is a NiPointer, so the node
                        // survives the teardown that is about to run and cannot be recycled
                        // under a reader that still points at it.
                        batch.clones.push_back(*slot);
                    }
                }
            }
            while (!g_displacedBatches.empty() && g_displacedTotal + batch.clones.size() > kMaxDisplacedClones) {
                if (!g_displacedCapLogged) {
                    g_displacedCapLogged = true;
                    LOG(warn, "Hold: the reference cap ({} clones) is reached; the oldest batch is released early.", kMaxDisplacedClones);
                }
                DropOldestDisplacedBatch();
            }
            g_displacedTotal += batch.clones.size();
            const auto kept = batch.clones.size();
            g_displacedBatches.push_back(std::move(batch));
            LOG(debug, "Hold: rebuild #{} {:08X} kept {} displaced clone reference(s) for {} ms; {} held in {} batch(es).", a_seq, a_actor->GetFormID(), kept, window, g_displacedTotal, g_displacedBatches.size());
        }

        // 1.5.102 probe. The batch above is the biped as it stood before the rebuild, and the
        // crash is inside the rebuild itself: the attach that runs there writes over whatever
        // the slot already holds, and that model is a node SMP's merged skeleton may still
        // point at. Holding the pre-rebuild set cannot cover it, because it is created after
        // that snapshot. This takes the slots of one piece as the pass is about to attach it,
        // so the node the attach displaces is alive for as long as anything might read it.
        void HoldReplacedClones(RE::Actor* a_actor, const RE::TESObjectARMO* a_armor) {
            if (!a_actor || !a_armor) return;
            // Nothing is held unless a rebuild opened a batch (HoldDisplacedMs > 0).
            if (g_displacedBatches.empty()) return;
            const auto mask = a_armor->GetSlotMask().underlying();
            if (mask == 0) return;
            std::size_t kept = 0;
            for (const bool firstPerson : { false, true }) {
                auto* anim = a_actor->GetBiped(firstPerson).get();
                if (!anim) continue;
                for (std::uint32_t bit = 0; bit < 32; ++bit) {
                    if ((mask & (1u << bit)) == 0) continue;
                    const RE::NiPointer<RE::NiAVObject>* slots[2] = {
                        &anim->objects[bit].partClone,
                        &anim->bufferedObjects[bit].partClone,
                    };
                    for (const auto* slot : slots) {
                        if (!*slot) continue;
                        if (!g_displacedHeld.insert(slot->get()).second) continue;
                        g_displacedBatches.back().clones.push_back(*slot);
                        ++g_displacedTotal;
                        ++kept;
                    }
                }
            }
            if (kept == 0) return;
            TrimDisplacedToCap();
            LOG(debug, "Hold: kept {} clone(s) the pass was about to replace for {:08X}.", kept, a_armor->GetFormID());
        }

        // 1.5.103 probe. The attach that just ran created a clone, and the next rebuild's
        // teardown destroys it. That destruction is where the two 1.5.102 crashes landed
        // (tbbmalloc freeing a block whose owner is not that pool, and the pending-release
        // queue draining an entry whose object is already gone). Holding the clone for the
        // window keeps the teardown from destroying it while a reader may still hold it.
        void HoldAttachedClones(RE::Actor* a_actor, const RE::TESObjectARMO* a_armor) {
            if (!a_actor || !a_armor) return;
            if (g_displacedBatches.empty()) return;
            const auto mask = a_armor->GetSlotMask().underlying();
            if (mask == 0) return;
            std::size_t kept = 0;
            for (const bool firstPerson : { false, true }) {
                auto* anim = a_actor->GetBiped(firstPerson).get();
                if (!anim) continue;
                for (std::uint32_t bit = 0; bit < 32; ++bit) {
                    if ((mask & (1u << bit)) == 0) continue;
                    const RE::NiPointer<RE::NiAVObject>* slots[2] = {
                        &anim->objects[bit].partClone,
                        &anim->bufferedObjects[bit].partClone,
                    };
                    for (const auto* slot : slots) {
                        if (!*slot) continue;
                        if (!g_displacedHeld.insert(slot->get()).second) continue;
                        g_displacedBatches.back().clones.push_back(*slot);
                        ++g_displacedTotal;
                        ++kept;
                    }
                }
            }
            if (kept == 0) return;
            TrimDisplacedToCap();
            LOG(debug, "Hold: kept {} clone(s) the pass just attached for {:08X}.", kept, a_armor->GetFormID());
        }

        void ForgetActor(RE::FormID a_actor) {
            ForgetSiteHookHit(a_actor);
            std::lock_guard lock(g_appliedMaskMutex);
            g_actorDisplayMask.erase(a_actor);
        }

        namespace {
            std::atomic_bool g_siteHookInstalled{ false };

            // Actors whose attach pass is owed at the end of the frame, and whether a
            // task is already waiting to run them. Both are only touched on the main
            // thread, but the hooks can be reached from the render thread, so the
            // mutex stays.
            std::mutex g_attachMutex;
            std::unordered_set<RE::FormID> g_attachPending;
            // The last deferred attach of each actor. The engine asks for the worn mask
            // many times per skinning pass, so without this the whole display set would
            // be re-applied several times a frame for no visible gain.
            std::unordered_map<RE::FormID, std::chrono::steady_clock::time_point> g_attachLast;
            std::atomic_bool g_attachTaskQueued{ false };

            void DrainAttachPending() {
                g_attachTaskQueued.store(false, std::memory_order_relaxed);
                std::vector<RE::FormID> ids;
                {
                    std::lock_guard lock(g_attachMutex);
                    ids.assign(g_attachPending.begin(), g_attachPending.end());
                    g_attachPending.clear();
                }
                for (const auto id : ids) {
                    auto* actor = RE::TESForm::LookupByID<RE::Actor>(id);
                    if (!actor) continue;
                    if (!ShouldOverrideSkinning(actor)) continue;
                    try {
                        // The pass attached a moment ago, so the biped already holds the
                        // display set.
                        if (SiteHookInstalled() && SiteHookHitRecently(id)) continue;
                        if (SiteHookInstalled()) {
                            if (HookProven(id)) {
                                // The display set is only ever written from inside the worn
                                // pass: the routine that calls the pass finishes the parts
                                // after it returns. Writing the biped from here is what left
                                // every slot without geometry in 1.5.87 and 1.5.88 (clone 0
                                // for 368 slot lines in one log), and a claimed hair slot
                                // with no mesh in it is a bald actor. So the queue does not
                                // write anything itself - it asks the game to rebuild the
                                // biped, which runs the pass again with the hook in it.
                                LogAttachRoute(id, 2, "has not been through the hooked worn pass in the last moment; asking the engine to rebuild its biped so that the pass can fill it.");
                                ::OutfitSystem::refreshArmorFor(actor);
                                continue;
                            }
                            // The pass never ran for this actor on this build. Attaching
                            // from outside would claim slots and produce no mesh, which is
                            // worse than leaving the real armour in place.
                            LogAttachRoute(id, 3, "has not been through the hooked worn pass at all on this game build, and the display set is never written from outside the pass, so it is left alone.");
                            continue;
                        }
                        LogAttachRoute(id, 3, "is left alone: the worn pass hook is not installed, so nothing can be attached for it.");
                    } catch (...) {
                        LogThrown("DrainAttachPending");
                    }
                }
            }
        }

        void SetSiteHookInstalled(bool a_installed) {
            g_siteHookInstalled.store(a_installed, std::memory_order_relaxed);
        }

        bool SiteHookInstalled() {
            return g_siteHookInstalled.load(std::memory_order_relaxed);
        }

        void MarkAttachPending(RE::Actor* a_actor) {
            if (!a_actor) return;
            // The worn pass hook is the only place the display set is written, but it only
            // runs when the engine rebuilds a biped. While it has not been seen for this
            // actor recently, the deferred queue asks the engine for a rebuild so that the
            // pass runs again - it never writes the biped itself (1.5.89).
            const auto id = a_actor->GetFormID();
            // The biped was filled a moment ago by the hooked pass, so there is nothing to
            // do. A hit only means the pass ran with the hook in it; whether it attached
            // anything is the pass's business (1.5.89).
            if (SiteHookInstalled() && SiteHookHitRecently(id)) return;
            const auto now = std::chrono::steady_clock::now();
            bool firstOfBatch = false;
            {
                std::lock_guard lock(g_attachMutex);
                if (g_attachPending.size() > 512) g_attachPending.clear();
                if (g_attachLast.size() > 512) g_attachLast.clear();
                const auto last = g_attachLast.find(id);
                if (last != g_attachLast.end() && now < last->second) return;
                g_attachLast[id] = now + std::chrono::milliseconds(100);
                firstOfBatch = g_attachPending.empty();
                g_attachPending.insert(id);
            }
            if (firstOfBatch) {
                if (SiteHookInstalled() && HookProven(id)) {
                    LogAttachRoute(id, 2, "has not been through the hooked worn pass in the last moment; asking the engine to rebuild its biped so that the pass can fill it.");
                } else {
                    LogAttachRoute(id, 3, "has not been through the hooked worn pass at all on this game build; the display set is only ever attached inside that pass, so it is left alone.");
                }
            }
            if (g_attachTaskQueued.exchange(true, std::memory_order_relaxed)) return;
            auto* tasks = SKSE::GetTaskInterface();
            if (!tasks) {
                g_attachTaskQueued.store(false, std::memory_order_relaxed);
                return;
            }
            tasks->AddTask([]() { DrainAttachPending(); });
        }
        namespace {
            unsigned long long TotalPhysicalMb() {
                MEMORYSTATUSEX status{};
                status.dwLength = sizeof(status);
                if (GlobalMemoryStatusEx(&status)) {
                    return status.ullTotalPhys / kBudgetMegabyte;
                }
                return 0;
            }

            unsigned long long PrivateBytesNow() {
                PROCESS_MEMORY_COUNTERS_EX counters{};
                counters.cb = sizeof(counters);
                if (K32GetProcessMemoryInfo(GetCurrentProcess(),
                        reinterpret_cast<PROCESS_MEMORY_COUNTERS*>(&counters), sizeof(counters))) {
                    return counters.PrivateUsage;
                }
                return 0;
            }

            std::string BudgetSaveName() {
                SYSTEMTIME now{};
                GetLocalTime(&now);
                char buffer[64]{};
                std::snprintf(buffer, sizeof(buffer), "SOS-Budget-%04u%02u%02u-%02u%02u%02u",
                    static_cast<unsigned>(now.wYear), static_cast<unsigned>(now.wMonth), static_cast<unsigned>(now.wDay),
                    static_cast<unsigned>(now.wHour), static_cast<unsigned>(now.wMinute), static_cast<unsigned>(now.wSecond));
                return std::string(buffer);
            }

            // Runs on a task, never inside the armour pass: the save walks the whole world,
            // and the pass is in the middle of rebuilding a biped.
            void AnnounceMemoryBudget(unsigned long long a_bytes, std::size_t a_distinct) {
                if (g_budgetAnnounced.exchange(true, std::memory_order_relaxed)) {
                    return;
                }
                const auto limitMb = static_cast<double>(g_budgetLimit.load(std::memory_order_relaxed)) / kBudgetMegabyte;
                LOG(warn,
                    "Budget: private {:.1f} MB reached the session illusion budget of {:.1f} MB after {} distinct piece(s). The illusion now shows the real gear, so no new geometry is built and the process stops growing; restart the game for a fresh budget.",
                    static_cast<double>(a_bytes) / kBudgetMegabyte, limitMb, a_distinct);
                if (!SOS::Settings::Get().budgetSave) {
                    LOG(warn, "Budget: BudgetSave is off, so nothing was written; the player has to save by hand.");
                    return;
                }
                auto* tasks = SKSE::GetTaskInterface();
                if (!tasks) {
                    LOG(warn, "Budget: no task interface, so the save and the message box were dropped.");
                    return;
                }
                const auto name = BudgetSaveName();
                tasks->AddTask([name]() {
                    if (auto* manager = RE::BGSSaveLoadManager::GetSingleton()) {
                        LOG(warn, "Budget: writing the normal save \"{}\" before the warning.", name);
                        manager->Save(name.c_str());
                    } else {
                        LOG(warn, "Budget: the save manager was not available, so nothing was written; save by hand before restarting.");
                    }
                    RE::DebugMessageBox(
                        "SkyrimOutfitSystemNG: this session has used up its illusion memory budget.\n"
                        "A normal save has been written to the save list, and the illusion now shows the real gear.\n"
                        "Please restart the game to get a fresh budget.\n\n"
                        "SkyrimOutfitSystemNG\uff1a\u672c\u5c40\u5e7b\u5316\u6a21\u578b\u5185\u5b58\u9884\u7b97\u5df2\u7528\u5b8c\uff0c\u5df2\u5199\u5165\u4e00\u4efd\u6b63\u5f0f\u5b58\u6863\uff1b\u5e7b\u5316\u6682\u65f6\u6539\u56de\u663e\u793a\u539f\u7248\u88c5\u5907\uff0c\u8bf7\u91cd\u542f\u6e38\u620f\u540e\u518d\u7ee7\u7eed\u3002");
                });
            }
        }// namespace

        bool MemoryBudgetSpent() {
            if (g_budgetSpent.load(std::memory_order_relaxed)) {
                return true;
            }
            // Reading the process footprint costs more than the decision, and the armour
            // pass runs once per piece per rebuild, so a quarter of a second is plenty.
            const auto now = SubstituteNowMs();
            if (now < g_budgetNextCheckMs.load(std::memory_order_relaxed)) {
                return false;
            }
            g_budgetNextCheckMs.store(now + 250, std::memory_order_relaxed);

            auto limit = g_budgetLimit.load(std::memory_order_relaxed);
            if (limit == 0) {
                const auto baseline = PrivateBytesNow();
                if (baseline == 0) {
                    return false;
                }
                const auto& settings = SOS::Settings::Get();
                const auto ramMb = TotalPhysicalMb();
                const auto percent = static_cast<unsigned>(std::clamp(settings.ramPercent, 10, 100));
                const auto ramCap = ramMb != 0 ? ramMb * percent / 100ull * kBudgetMegabyte : 0ull;
                const auto allowance = static_cast<unsigned long long>(std::max(0, settings.budgetMb)) * kBudgetMegabyte;
                auto computed = allowance != 0 ? baseline + allowance : ramCap;
                if (ramCap != 0 && computed > ramCap) {
                    computed = ramCap;// never plan past the machine
                }
                const auto floorBytes = baseline + 512ull * kBudgetMegabyte;
                if (computed < floorBytes) {
                    computed = floorBytes;// a handful of pieces, whatever the ini says
                }
                g_budgetBaseline.store(baseline, std::memory_order_relaxed);
                g_budgetLimit.store(computed, std::memory_order_relaxed);
                limit = computed;
                const auto headroomMb = static_cast<double>(computed - baseline) / kBudgetMegabyte;
                LOG(warn,
                    "Budget: this session starts at {:.1f} MB private. The illusion budget is {:.1f} MB ({} MB of headroom, {}% of {} MB of RAM) - about {} more new piece(s) at {:.1f} MB each. Past it the illusion shows the real gear, a normal save is written and a message box asks for a restart.",
                    static_cast<double>(baseline) / kBudgetMegabyte, static_cast<double>(computed) / kBudgetMegabyte, headroomMb,
                    percent, ramMb, static_cast<unsigned long long>(headroomMb / kMbPerNewPiece), kMbPerNewPiece);
            }

            const auto bytes = PrivateBytesNow();
            if (bytes == 0 || bytes < limit) {
                return false;
            }
            if (g_budgetSpent.exchange(true, std::memory_order_relaxed)) {
                return true;
            }
            AnnounceMemoryBudget(bytes, g_distinctNativePieces.size());
            return true;
        }

        std::size_t BudgetGatedPieces() {
            return static_cast<std::size_t>(g_budgetGated.load(std::memory_order_relaxed));
        }

        double BudgetLimitMb() {
            const auto limit = g_budgetLimit.load(std::memory_order_relaxed);
            return limit != 0 ? static_cast<double>(limit) / kBudgetMegabyte : 0.0;
        }

        void ResetMemoryBudget() {
            if (g_budgetSpent.load(std::memory_order_relaxed)) {
                return;// once spent, a reloaded ini must not hand the session a new budget
            }
            g_budgetLimit.store(0, std::memory_order_relaxed);
            g_budgetNextCheckMs.store(0, std::memory_order_relaxed);
        }

            std::size_t DistinctNativePieces() {
            return g_distinctNativePieces.size();
        }

}// namespace CustomSkinPlayer

    // The decision the armour-pass hook makes for one piece: hide it (true) or let the
    // vanilla pass build it normally (false). Nothing is attached from here: the display
    // set belongs to the worn pass hook, because the routine that calls that pass is what
    // finishes the parts (1.5.89).
    //
    // Where this sits is the whole point of 1.5.85. 1.5.81 hooked a call site inside the
    // skinning routine, found by a byte fingerprint, and hooked it anyway when the
    // fingerprint did not match - on one player's machine another plugin had rewritten
    // that call, the register the injected code read the actor from held something else,
    // and the std::__non_rtti_object from the cast came out of the hook and took the game
    // down. Here the game's own arguments are used (the armour and the weight model of the
    // pass that is running), and the actor comes out of the biped itself.
    namespace DontVanillaSkinPlayer {
        // 1.5.114: hand the engine an outfit piece in place of a worn piece that the
        // outfit hides, so the geometry is built inside the engine's own pass.
        // Returns the armour the pass should build: a_armor to keep it, the outfit
        // piece to replace it, or null to hide it (nothing in the outfit covers it).
        RE::TESObjectARMO* SubstituteForModel(RE::TESObjectARMO* a_armor, RE::Actor* a_actor) {
            using namespace CustomSkinPlayer;
            if (!a_armor || !a_actor) return a_armor;
            if (!ShouldOverrideSkinning(a_actor)) return a_armor;
            // 1.5.116: the budget is spent. Handing the pass an outfit piece builds new
            // geometry the engine will keep for the rest of the session, which is what
            // walks the process into the crashes; leaving the worn piece alone builds
            // only what the player already wears, so the session stops growing.
            if (MemoryBudgetSpent()) {
                g_budgetGated.fetch_add(1, std::memory_order_relaxed);
                return a_armor;
            }
            auto svc = outfit_service_get_singleton_ptr();
            auto outfit = svc->inner().current_outfit_ptr(a_actor->GetFormID());
            if (!outfit) return a_armor;
            auto* inventory = a_actor->GetInventoryChanges();
            if (!inventory) return a_armor;
            EquippedArmorVisitor visitor;
            RE::InventoryChangesAugments::ExecuteAugmentVisitorOnWorn(inventory, &visitor);
            auto displaySet = outfit->compute_display_set_c(rust::Slice{visitor.equipped.data(), visitor.equipped.size()});
            for (const auto& item : displaySet) {
                if (item.ptr == a_armor) return a_armor;// the engine builds this one itself
            }
            const auto wornMask = a_armor->GetSlotMask().underlying();
            RE::TESObjectARMO* picked = nullptr;
            for (const auto& item : displaySet) {
                auto* piece = const_cast<RE::TESObjectARMO*>(item.ptr);
                if (!piece || piece == a_armor) continue;
                // A piece that is genuinely worn is built by its own call into this
                // pass; substituting it here would build it twice.
                if (std::find(visitor.equipped.cbegin(), visitor.equipped.cend(), piece) != visitor.equipped.cend()) continue;
                if (WasBuiltNatively(a_actor->GetFormID(), piece->GetFormID())) continue;
                if ((piece->GetSlotMask().underlying() & wornMask) == 0) continue;
                picked = piece;
                break;
            }
            // The display set is attached from this pass for the substituted pieces,
            // so the deferred fallback still has to know this actor was seen.
            MarkAttachPending(a_actor);
            if (!picked) {
                return nullptr;
            }
            RecordNativeSubstitution(a_actor->GetFormID(), picked->GetFormID());
            static std::atomic_uint64_t substituted{ 0 };
            const auto count = substituted.fetch_add(1, std::memory_order_relaxed) + 1;
            if (count <= 20 || (count % 500) == 0) {
                LOG(debug, "Native: the pass builds {:08X} in place of the worn {:08X}; {} piece(s) substituted so far.", picked->GetFormID(), a_armor->GetFormID(), count);
            }
            return picked;
        }

        RE::TESObjectARMO* ShouldHideForModel(RE::TESObjectARMO* a_armor, RE::ActorWeightModel* a_model) {
            using namespace CustomSkinPlayer;
            if (g_attachDepth > 0) return a_armor;// the pieces being attached are not to be hidden
            if (!a_armor || !a_model) return a_armor;
            if (SOS::Settings::Get().debugSkipHide) {
                // 1.5.110 bisect: real armour stays on the biped and the display set is
                // drawn over it, so a run that crashes now blames the attaching half.
                static std::atomic_bool reportedSkipHide{ false };
                if (!reportedSkipHide.exchange(true, std::memory_order_relaxed)) {
                    LOG(warn, "Custom: SkipHide is on: real armour is not hidden and the display set is drawn over it. Bisect build, not a normal one.");
                }
                return a_armor;
            }
            // Hiding is only allowed when the other half is in place as well: with the
            // display set missing the actor would be nude, so attachOnly hides nothing and
            // the outfit is drawn over the real armour instead.
            if (IllusionState() != IllusionMode::full) return a_armor;
            if (SOS::GameState::IsLoading()) return a_armor;
            try {
                auto* actor = ResolveModelOwner(a_model);
                if (!actor) {
                    DiagnoseMissingOwner(a_model);
                    return a_armor;
                }
                // The skin armour builds the body, head, hands and feet of every actor and
                // is never part of an outfit; hiding it leaves a hole in the body. This one
                // line is what 1.5.82 was missing: it hid the skin too, which turned an
                // empty preset into a head-only body and left other presets without hands
                // or feet.
                NoteArmourPass(actor);
                if (a_armor == actor->GetSkin()) {
                    // The skin builds body, head, hands and feet, so it is never hidden.
                    // Nothing is attached here either: the display set is written by the
                    // worn pass hook, which runs whether or not the actor wears anything
                    // (1.5.81 semantics, restored in 1.5.89 - attaching from this pass
                    // writes slots the game never finishes, which is why every piece from
                    // 1.5.82 on was invisible). The deferred queue only asks for a rebuild
                    // if that pass has not been seen for this actor.
                    MarkAttachPending(actor);
                    return a_armor;
                }
                // 1.5.116: see SubstituteForModel; the same gate has to hold for the
                // attaching route, which spends the same engine geometry per piece.
                if (MemoryBudgetSpent()) {
                    g_budgetGated.fetch_add(1, std::memory_order_relaxed);
                    return a_armor;
                }
                if (SOS::Settings::Get().nativeSubstitute) {
                    return SubstituteForModel(a_armor, actor);
                }
                return ShouldOverride(a_armor, actor) ? nullptr : a_armor;
            } catch (...) {
                LogThrown("ShouldHideForModel");
                return a_armor;// never hide a piece on a path that already went wrong
            }
        }
    }// namespace DontVanillaSkinPlayer


    namespace FixEquipConflictCheck {
        //
        // When you try to equip an item, the game loops over the armors in your ActorWeightModel
        // rather than your other worn items. Because we're tampering with what goes into the AWM,
        // this means that conflict checks are run against your outfit instead of your equipment,
        // unless we patch in a fix. (For example, if your outfit doesn't include a helmet, then
        // you'd be able to stack helmets endlessly without this patch.)
        //
        // The loop in question is performed in Actor::Unk_120, which is also generally responsible
        // for equipping items at all.
        //
        class _Visitor: public RE::IItemChangeVisitorAugment {
            //
            // Bethesda used a visitor to add armor-addons to the ActorWeightModel in the first
            // place (see call stack for DontVanillaSkinPlayer patch), so why not use a similar
            // visitor to check for conflicts?
            //
        public:
            virtual VisitorReturn Visit(RE::InventoryEntryData* data) override {
                // TODO: [SlotPassthru] We might be able to leave this as-is.
                auto form = data ? data->object : nullptr;
                if (form && form->formType == RE::FormType::Armor) {
                    auto armor = skyrim_cast<RE::TESObjectARMO*>(form);
                    if (armor && RE::TESObjectARMOAugments::TestBodyPartByIndex(armor, this->conflictIndex)) {
                        auto em = RE::ActorEquipManager::GetSingleton();
                        if (!em) return VisitorReturn::kContinue;
                        //
                        // TODO: The third argument to this call is meant to be a
                        // BaseExtraList*, and Bethesda supplies one when calling from Unk_120.
                        // Can we get away with a nullptr here, or do we have to find the
                        // BaseExtraList that contains an ExtraWorn?
                        //
                        // I'm not sure how to investigate this, but I did run one test, and
                        // that works properly: I gave myself ten Falmer Helmets and applied
                        // different enchantments to two of them (leaving the others
                        // unenchanted). In tests, I was unable to stack the helmets with each
                        // other or with other helmets, suggesting that the BaseExtraList may
                        // not be strictly necessary.
                        //
                        em->UnequipObject(this->target, form, nullptr, 1, nullptr, false, false, true, false, nullptr);
                    }
                }
                return VisitorReturn::kContinue;// True to continue visiting
            };

            RE::Actor* target;
            std::uint32_t conflictIndex = 0;
        };
        void Inner(std::uint32_t bodyPartForNewItem, RE::Actor* target) {
            LogExit exitPrint("FixEquipConflictCheck.Inner"sv);
            if (!target) return;
            auto inventory = target->GetInventoryChanges();
            if (inventory) {
                _Visitor visitor;
                visitor.conflictIndex = bodyPartForNewItem;
                visitor.target = target;
                RE::InventoryChangesAugments::ExecuteAugmentVisitorOnWorn(inventory, &visitor);
            } else {
                LOG(debug, "OverridePlayerSkinning: Conflict check failed: no inventory!");
            }
        }
        bool ShouldOverride(RE::TESForm* item) {
            LogExit exitPrint("FixEquipConflictCheck.ShouldOverride"sv);
            //
            // We only hijack equipping for armors, so I'd like for this patch to only
            // apply to armors as well. It shouldn't really matter -- before I added
            // this check, weapons and the like tested in-game with no issues, likely
            // because they're handled very differently -- but I just wanna be sure.
            // We should use vanilla code whenever we don't need to NOT use it.
            //
            return item && item->formType == RE::FormType::Armor;
        }
    }// namespace FixEquipConflictCheck

    namespace FixSkillLeveling {
        struct Visitor {
            RE::TESObjectARMO** shield;
            RE::TESObjectARMO** torso;
            std::uint32_t light;
            std::uint32_t heavy;
        };
        static_assert(sizeof(Visitor) == 0x18);

        bool Inner(RE::BipedAnim* biped, Visitor* bipedVisitor) {
            LogExit exitPrint("FixSkillLeveling.Inner"sv);
            auto target = biped->actorRef.get();  // NiPointer<TESObjectREFR>, keeps the reference alive.
            if (!target) return false;
            auto actor = skyrim_cast<RE::Actor*>(target.get());
            if (!actor) return false;
            if (!ShouldOverrideSkinning(actor)) return false;
            auto inventory = target->GetInventoryChanges();
            if (!inventory) return false;
            EquippedVisitorFn inventoryVisitor([&](RE::TESBoundObject* form) {
                if (form->formType == RE::FormType::Armor) {
                    auto armor = skyrim_cast<RE::TESObjectARMO*>(form);
                    if (!armor) return;
                    RE::BIPED_MODEL::ArmorType armorType = armor->GetArmorType();
                    auto mask = armor->GetSlotMask().underlying();
                    // Exclude shields.
                    if (armor->IsShield()) return;
                    // Count the number of slots taken by the armor. Body slot counts double.
                    int count = 0;
                    if (mask & static_cast<std::uint32_t>(RE::BIPED_MODEL::BipedObjectSlot::kBody)) count++;
                    count += std::popcount(mask);
                    if (armorType == RE::BIPED_MODEL::ArmorType::kLightArmor) bipedVisitor->light += count;
                    if (armorType == RE::BIPED_MODEL::ArmorType::kHeavyArmor) bipedVisitor->heavy += count;
                }
                return;
            });
            RE::InventoryChangesAugments::ExecuteAugmentVisitorOnWorn(inventory, &inventoryVisitor);
            return true;
        }
    }// namespace FixSkillLeveling

    namespace RTTIPrinter {
        void Print_RTTI(RE::InventoryChanges::IItemChangeVisitor* target) {
            LogExit exitPrint("RTTIPrinter.Print_RTTI"sv);
            void* object = (void*) target;
            void* vtable = *(void**) object;
            void* info_block = ((void**) vtable)[-1];
            uintptr_t id = ((unsigned long*) info_block)[3];
            uintptr_t info = id + REL::Module::get().base();
            char* name = (char*) info + 16;
            LOG(debug, "vtable = {}, typeinfo = {}, typename = {}", vtable, info_block,
                name);
        }
    }// namespace RTTIPrinter
}// namespace Hooking
