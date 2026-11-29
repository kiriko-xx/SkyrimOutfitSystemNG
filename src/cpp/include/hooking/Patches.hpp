//
// Created by m on 9/11/2022.
//

#ifndef SKYRIMOUTFITSYSTEMSE_INCLUDE_HOOKING_PATCHES_HPP
#define SKYRIMOUTFITSYSTEMSE_INCLUDE_HOOKING_PATCHES_HPP

#include <cstdint>

#include "RE/REAugments.h"

namespace Hooking {
    // What the illusion is allowed to do this session. Its two halves sit on different
    // functions and fail for different reasons, so they are reported and degraded
    // separately instead of one switch that turns everything off:
    //   off        - nothing is hidden, nothing is attached, the real armour shows;
    //   attachOnly - the display set is attached inside the skinning pass, but the hook
    //                that hides the real armour is missing, so the illusion is drawn on top
    //                of the real armour instead of replacing it;
    //   full       - both halves are in place.
    // There is deliberately no "hide only": hiding the real armour with nothing to put in
    // its place shows a nude actor, so an attach half that fails while the hide half is
    // installed still means off.
    enum class IllusionMode : std::uint8_t { off = 0, attachOnly = 1, full = 2 };

    void SetIllusionMode(IllusionMode a_mode);
    IllusionMode IllusionState();

    // Convenience for the callers that only know "on" and "off" (the health check switching
    // the illusion off, and anything that reads the switch as a boolean).
    void SetIllusionDisplayEnabled(bool a_enabled);
    bool IllusionDisplayEnabled();

    bool ShouldOverrideSkinning(RE::TESObjectREFR* target);

    namespace DontVanillaSkinPlayer {
        // The register-level gate, called from inside the hooked armour pass with the
        // pieces the game itself passed (armour, weight model). It resolves the actor from
        // the weight model, attaches the display set at the start of the pass and answers
        // whether this piece is to be hidden.
        // 1.5.114: returns the armour the pass should build - the argument to keep it,
        // an outfit piece to build instead, or null to hide the piece.
        RE::TESObjectARMO* ShouldHideForModel(RE::TESObjectARMO* armor, RE::ActorWeightModel* model);

        // The same question in terms of an actor, used by the deferred path.
        bool ShouldOverride(RE::TESObjectARMO* armor, RE::TESObjectREFR* target);
    }

    namespace ShimWornFlags {
        // Called from inside the game's worn-mask query with the inventory it is being
        // asked about, so the owner is taken from the inventory instead of a register.
        // Returns the vanilla mask when the actor has no illusion to report.
        std::uint32_t OverrideWornFlags(RE::InventoryChanges* inventory);
    }

    namespace CustomSkinPlayer {
        // Entry point used by the hook: the visitation runs for one inventory, and the
        // actor plus both of its weight models are resolved from it.
        void CustomFromInventory(RE::InventoryChanges* inventory);

        // Entry point of the worn-visitor hook: the injected stub runs the game's own pass
        // first and then calls this with the same inventory and visitor, so the biped holds
        // the real armour and the routine that called the pass finishes the parts after
        // this returns. This is the only place the display set is written.
        void CustomFromWornPass(RE::InventoryChanges* inventory, RE::InventoryChanges::IItemChangeVisitor* visitor);

        // The vtable of the visitor the pass that fills the biped is handed, so a visitor
        // belonging to another pass is recognised instead of read.
        void SetWornVisitorVTable(std::uintptr_t a_vtable);

        // actorWeightModel may be null, in which case both of the actor's weight models
        // (third person, then first person) are attached.
        void Custom(RE::Actor* target, RE::ActorWeightModel* actorWeightModel);

        // Whether the installer managed to hook the worn pass. The deferred queue below
        // never writes a biped itself - it only asks the game to rebuild one, so that the
        // pass (and this hook) runs again.
        void SetSiteHookInstalled(bool a_installed);
        bool SiteHookInstalled();

        // Asks for one attach pass for this actor at the end of the frame. Cheap to call
        // repeatedly: an actor that is already queued is ignored.
        void MarkAttachPending(RE::Actor* a_actor);

        // Slots of the display set this plugin last applied whose clone is no longer in
        // the third person biped: the illusion was thrown away without a skinning pass
        // this plugin could attach from. Main thread only; 0 when nothing is missing.
        std::uint32_t IllusionMissingSlots(RE::Actor* a_actor);

        // 1.5.98 probe, main thread only, called right after an engine rebuild. Reads
        // back both bipeds and logs, per rebuild: how many clones the display set holds,
        // how many of them are the same pointers the previous rebuild left behind, and
        // every clone that is reachable from more than one slot. Nothing is changed -
        // the lines only exist to say who owns the clones the engine's teardown walks
        // over. Grep the log for "Audit:".
        void AuditBipeds(RE::Actor* a_actor, unsigned a_seq);

        // 1.5.108, main thread only, called right after an engine rebuild, next to
        // AuditBipeds. With [Debug] HoldRebuildRounds set, the clones the rebuild left
        // in both bipeds are kept alive for that many rebuilds, so the next rebuild's
        // teardown cannot free a node a reader still points at. Older rounds are
        // released oldest first; 0 holds nothing. Grep the log for "Hold:".
        void HoldRebuildClones(RE::Actor* a_actor, unsigned a_seq);

        // 1.5.109, main thread only, called just before an engine rebuild. With
        // [Debug] DetachBeforeRebuild on, every clone the two bipeds still hold is
        // checked for a parent node and unlinked from it, with its reference count
        // printed first. The count says who else points at the previous generation;
        // the unlink is what stops the next teardown from leaving a node of it
        // reachable from the scene graph. Grep the log for "Detach:".
        void DetachBipedClonesBeforeRebuild(RE::Actor* a_actor, unsigned a_seq);

        // 1.5.101 probe, main thread only, called just before the engine rebuild. With
        // [Debug] HoldDisplacedMs set, the plugin keeps a reference to the clones the biped
        // still holds at that moment - the set the rebuild is about to displace - for that
        // many milliseconds, so a reader that still points at them does not read freed
        // memory. The batch is released afterwards, so the hold stays bounded. Off in
        // normal use; grep the log for "Hold:".
        void HoldDisplacedClones(RE::Actor* a_actor, unsigned a_seq);

        // 1.5.102 probe, main thread only. The displaced set taken above is the biped as it
        // stands before the rebuild; the crash happens inside the rebuild, on the nodes this
        // pass itself replaces. Called right before each ApplyArmorAddon with the piece about
        // to be attached, this adds whatever that piece's slots hold right now - the clone the
        // attach is about to write over - to the same bounded batch. Grep the log for
        // "about to replace".
        void HoldReplacedClones(RE::Actor* a_actor, const RE::TESObjectARMO* a_armor);

        // 1.5.103 probe, main thread only, called right after a piece was attached. Holds the
        // clone the attach just created, so the teardown of the next rebuild cannot destroy a
        // node a reader is still walking. Same bounded batch as the two sets above.
        void HoldAttachedClones(RE::Actor* a_actor, const RE::TESObjectARMO* a_armor);

        // 1.5.115: how many different armour pieces the armour pass has been asked to build
        // in place of a worn piece this session. The memory cost of the crashes turned out
        // to be per distinct piece, not per rebuild: 1826 rebuilds of one piece stayed flat,
        // 1973 distinct pieces cost ten gigabytes. Reading it next to the private bytes in
        // the per-rebuild memory line makes that visible without another test run.
        std::size_t DistinctNativePieces();

        // 1.5.116: true once this session has spent its illusion memory budget. The armour
        // pass then leaves the real armour visible instead of handing the engine a new outfit
        // piece, so no new geometry is built and the process stops growing (see Settings::budgetMb
        // for why the cache cannot be released instead).
        bool MemoryBudgetSpent();

        // 1.5.116: how many armour pass decisions the budget has turned into "show the real
        // piece". Printed on the memory line so a log shows the cap doing its job.
        std::size_t BudgetGatedPieces();

        // 1.5.116: the budget in MB, 0 until the first armour pass has computed it.
        double BudgetLimitMb();

        // 1.5.116: rebuilds the budget from the ini. Called after the settings are reloaded.
        void ResetMemoryBudget();
    }

    namespace FixEquipConflictCheck {
        void Inner(std::uint32_t bodyPartForNewItem, RE::Actor* target);
        bool ShouldOverride(RE::TESForm* item);
    }// namespace FixEquipConflictCheck

    namespace FixSkillLeveling {
        struct Visitor;
        bool Inner(RE::BipedAnim* biped, Visitor* bipedVisitor);
    }// namespace FixSkillLeveling

    namespace RTTIPrinter {
        void Print_RTTI(RE::InventoryChanges::IItemChangeVisitor* target);
    }
}// namespace Hooking

#endif//SKYRIMOUTFITSYSTEMSE_INCLUDE_HOOKING_PATCHES_HPP
