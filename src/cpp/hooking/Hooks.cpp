//
// Skinning hooks, single implementation for every supported runtime.
//
// Every game address is declared once as REL::RelocationID(seID, aeID) - the
// CommonLibSSE-NG address table. There is no second copy of the hook code and no
// per-runtime offset table: the address library says which function a hook lives
// in, FindCallInFunction locates the call inside that function, and the trampoline
// is written there. A runtime that recompiled the function only moves the site -
// the hook finds it again instead of disabling itself.
//
// The one remaining per-runtime difference is in the *injected machine code*:
//   * FixSkillLeveling targets a function that was inlined into its caller in AE,
//     so the trampoline needs a different prologue and a different exit.
// Everything else reads the arguments the game itself passes (DontVanillaSkinPlayer
// sits on the entry of TESObjectARMO::ApplyArmorAddon, whose argument layout the same
// on both runtimes), so no hook depends on a caller's register allocation any more.
//

#include "hooking/Hooks.hpp"

#include <cstdint>
#include <string_view>

#include <xbyak/xbyak.h>

#include "hooking/HookSupport.h"
#include "hooking/Patches.hpp"

namespace Hooking {
    namespace {
        void LogResolved(std::string_view a_name, const REL::RelocationID& a_id) {
            LOG(debug, "{} = {:x}", a_name, a_id.address() - REL::Module::get().base());
        }

        // Allocates the trampoline bytes next to the game code and patches the site
        // with a 5-byte branch. Templated so each generator keeps its own type.
        template <class Code>
        bool Install(const char* a_name, std::uintptr_t a_site, Code& a_code) {
            // A full trampoline aborts the process inside do_allocate, so check first and
            // leave the hook uninstalled instead.
            if (g_localTrampoline->free_size() < a_code.getSize()) {
                LOG(critical, "{}: the trampoline has {} free bytes and the hook needs {}; this hook stays disabled.", a_name, g_localTrampoline->free_size(), a_code.getSize());
                return false;
            }
            void* code = g_localTrampoline->allocate(a_code);
            if (!code) {
                LOG(critical, "{}: the trampoline is full; this hook stays disabled.", a_name);
                return false;
            }
            // A hook may end up on code a plugin owns rather than on the game function
            // itself, and that code can sit anywhere: the trampoline sits next to the game
            // executable, while a dll is mapped wherever Windows finds room. CommonLib ends
            // the process when the five-byte branch does not reach, so 1.5.78 refused the
            // hook in that case - and on SE 1.5.97, where another plugin had hooked the worn
            // visitor first, the display half was missing and the illusion stayed off for the
            // whole session. The distance is bridged with a stub next to the site instead, so
            // the hook works no matter where the code it patches is mapped.
            auto branchTarget = reinterpret_cast<std::uintptr_t>(code);
            if (!BranchInRange(a_site, branchTarget)) {
                branchTarget = AllocateFarStub(a_name, a_site, branchTarget);
                if (branchTarget == 0 || !BranchInRange(a_site, branchTarget)) {
                    LOG(critical, "{}: the hook site {} is out of reach of the trampoline stub and no jump stub could be placed next to it; this hook stays disabled so the game keeps running.", a_name, ModuleOwner(a_site));
                    return false;
                }
            }

            LOG(debug, "Patching {} at addr = {:x}. base = {:x}", a_name, a_site, REL::Module::get().base());
            // The branch is written here and not through write_branch: that one routes it
            // through a slot inside its own trampoline next to the executable and ends the
            // process when the site sits farther from that slot than a rel32 reaches
            // (Trampoline.cpp:215, "displacement is out of range"). The distance from the site
            // to the injected code is a different question - on AE 1.6.1170 the worn visitor
            // site is about 14 GB away from the executable, so 1.5.79 passed the check above
            // and the game still refused to start. Both ends are known here, so the branch is
            // written into the site directly.
            if (!WriteBranchTo(a_name, a_site, branchTarget)) {
                return false;
            }
            LOG(debug, "{}: patched.", a_name);
            return true;
        }

        // Allocates trampoline code without patching anything. Used for the prologue copy
        // an entry hook calls before it jumps back into the game function.
        template <class Code>
        void* AllocateCode(const char* a_name, Code& a_code) {
            if (g_localTrampoline->free_size() < a_code.getSize()) {
                LOG(critical, "{}: the trampoline has {} free bytes and the code needs {}; this hook stays disabled.", a_name, g_localTrampoline->free_size(), a_code.getSize());
                return nullptr;
            }
            void* code = g_localTrampoline->allocate(a_code);
            if (!code) {
                LOG(critical, "{}: the trampoline is full; this hook stays disabled.", a_name);
            }
            return code;
        }
    }// namespace

    namespace Detail {
        // The two hooks that have to work as a pair: DontVanillaSkinPlayer suppresses
        // the vanilla apply pass, CustomSkinPlayer attaches the display set in its
        // place. With either one missing the actor would end up with no armour at all,
        // so the illusion stays switched off unless both are installed.
        bool g_dontVanillaSkinPlayerInstalled = false;
        bool g_customSkinPlayerInstalled = false;

        namespace DontVanillaSkinPlayer {
            using Hooking::DontVanillaSkinPlayer::ShouldHideForModel;

            // The one hook the illusion is built on: TESObjectARMO::ApplyArmorAddon, hooked at
            // its own entry.
            //
            // Hooking the function instead of one of the calls inside the skinning routine is
            // what makes this work on a machine where other plugins patch those calls: the
            // address library names the function itself, and the game's own callers keep
            // calling it no matter who rewrote their bytes. 1.5.81 hooked a call site inside
            // the routine, identified by a byte fingerprint, and patched it anyway when the
            // fingerprint did not match ("the only call ... does not match 'vanilla armour
            // pass'; hooking it anyway") - on one player's machine that call sat in a routine
            // whose callee-saved registers held something else, the actor read from r13 was
            // garbage, and the std::__non_rtti_object thrown by the cast came out of the hook
            // and took the game down.
            //
            // The entry is a standard ABI, so nothing here reads a register the caller happens
            // to keep the actor in: rcx is the armour, rdx the race, r8 the weight model and
            // r9d the female flag, and the prologue below proves it (it stores rcx into rdi
            // and r8 into r14 before the first call). Both runtimes start the function the same
            // way, which was checked on SE 1.5.97 (rva 0x228AD0) and AE 1.6.1170 (0x279320).
            REL::RelocationID TESObjectARMO_ApplyArmorAddon(17392, 17792);

            // The opening of the function, 33 bytes: the two stack stores the hook copies,
            // the three pushes, the frame, and the four moves that prove the argument order
            // (ebp<-r9d, r14<-r8, r15<-rdx, rdi<-rcx). The first eight bytes alone are the
            // stock MSVC prologue and occur over a thousand times in either executable, so
            // they identify nothing; these 33 bytes occur once in each of them (checked on
            // SE 1.5.97 rva 0x228AD0 and AE 1.6.1170 rva 0x279320), and they are identical on
            // both runtimes, which is why there is one table and not one per runtime.
            inline constexpr std::uint8_t kArmourPassFingerprint[] = {
                0x48, 0x89, 0x5C, 0x24, 0x10, 0x48, 0x89, 0x6C, 0x24, 0x18,
                0x57, 0x41, 0x56, 0x41, 0x57, 0x48, 0x83, 0xEC, 0x20,
                0x33, 0xDB, 0x41, 0x8B, 0xE9, 0x4D, 0x8B, 0xF0, 0x4C, 0x8B, 0xFA, 0x48, 0x8B, 0xF9
            };

            void Apply() {
                if (!RequireIds("DontVanillaSkinPlayer", { TESObjectARMO_ApplyArmorAddon })) {
                    return;
                }
                LogResolved("TESObjectARMO_ApplyArmorAddon", TESObjectARMO_ApplyArmorAddon);

                const auto declared = TESObjectARMO_ApplyArmorAddon.address();
                // Either the library names this build's function, or the fingerprint finds it
                // a few hundred bytes away (a second library for the same game version), or
                // the hook stays off. Hooking whatever happens to sit at the named address is
                // what wrote five bytes into unrelated code on 1.5.82.
                const auto entry = LocateEntry("DontVanillaSkinPlayer", declared, kArmourPassFingerprint, nullptr, sizeof(kArmourPassFingerprint));
                if (!entry) {
                    return;
                }
                constexpr std::size_t kStolen = 5;
                const auto copied = CopyableEntryLength(entry, kStolen);
                if (copied != kStolen) {
                    LOG(critical, "DontVanillaSkinPlayer: the entry of the armour pass at {} starts with a sequence this hook cannot copy into a trampoline; this hook stays disabled so the game keeps running.", ModuleOwner(entry));
                    LogSiteBytes("DontVanillaSkinPlayer", entry);
                    return;
                }

                struct Code : Xbyak::CodeGenerator {
                    Code(std::uintptr_t a_resume, std::uintptr_t a_stolen, std::size_t a_stolenLength, std::uintptr_t a_decide) {
                        Xbyak::Label j_Run;
                        Xbyak::Label j_Hide;
                        Xbyak::Label f_Decide;

                        // rcx = armour, rdx = race, r8 = weight model, r9d = female flag.
                        // The decision only needs the armour and the weight model, and the
                        // weight model is what identifies the actor it is being built for.
                        push(rcx);
                        push(rdx);
                        push(r8);
                        push(r9);
                        mov(rdx, r8);
                        sub(rsp, 0x28);// shadow space, keeps rsp 16-byte aligned for the call
                        call(ptr[rip + f_Decide]);
                        add(rsp, 0x28);
                        pop(r9);
                        pop(r8);
                        pop(rdx);
                        pop(rcx);
                        // 1.5.114: the decision returns a pointer, not a flag - the armour
                        // this pass should build. Null hides the piece; anything else is
                        // built instead of the worn one, so the engine keeps owning the
                        // geometry it makes. The return register of the game function stays
                        // untouched: all four call sites ignore it.
                        test(rax, rax);
                        jz(j_Hide);
                        mov(rcx, rax);
                        jmp(j_Run);

                        L(j_Hide);
                        xor_(eax, eax);
                        ret();

                        L(j_Run);
                        // Not hidden: the five bytes taken from the entry run here, then the
                        // function continues where they ended. Same stack, same registers.
                        db(reinterpret_cast<const std::uint8_t*>(a_stolen), a_stolenLength);
                        jmp(ptr[rip]);
                        dq(a_resume);

                        L(f_Decide);
                        dq(a_decide);
                    }
                };

                Code gen{ entry + copied, entry, copied, reinterpret_cast<std::uintptr_t>(ShouldHideForModel) };
                g_dontVanillaSkinPlayerInstalled = Install("armour pass", entry, gen);
                if (g_dontVanillaSkinPlayerInstalled) {
                    LOG(info, "DontVanillaSkinPlayer: the armour pass is hooked at {} (declared at {}), so a piece the outfit does not show is never put on the biped.", ModuleOwner(entry), ModuleOwner(TESObjectARMO_ApplyArmorAddon.address()));
                } else {
                    LOG(critical, "DontVanillaSkinPlayer: the armour pass of this game build could not be hooked, so the real armour cannot be hidden and the illusion stays off for this session. The reason is in the lines above.");
                }
            }
        }// namespace DontVanillaSkinPlayer

        namespace CustomSkinPlayer {
            using Hooking::CustomSkinPlayer::CustomFromWornPass;
            using Hooking::CustomSkinPlayer::SetSiteHookInstalled;
            using Hooking::CustomSkinPlayer::SetWornVisitorVTable;

            // The function every skinning pass calls to walk an actor's worn items, hooked
            // at its own entry. This is the only place the display set is written, and the
            // reason is the caller: the routine that calls this function is also the one
            // that finishes the parts of whatever the biped holds when it returns. A biped
            // written from anywhere else keeps its slots (the item, the addon) without ever
            // getting the mesh - 1.5.82 wrote it from inside ApplyArmorAddon and 1.5.87 and
            // 1.5.88 wrote it from outside the pass, and in the 2026-11-27 log all 368 slot
            // lines read "part 1 clone 0": an empty preset that showed only the head, and a
            // hair slot claimed with no hair in it.
            REL::RelocationID InventoryChanges_ExecuteVisitorOnWorn(15856, 16096);
            // The vtable of the visitor the pass that fills the biped is handed. The checker
            // pass of AE 1.6.1170 hands a different object, so the visitor itself - not the
            // order of the calls - tells the two passes apart.
            REL::RelocationID WornVisitorVTable(241890, 195851);

            // The opening of the function that runs the pass, 33 bytes. Bytes 26-29 are the
            // rel32 of the lea that builds the visitor, which points into that build's own
            // .rdata and therefore moves; everything else is identical on SE 1.5.97
            // (rva 0x1E51D0) and AE 1.6.1170 (rva 0x231AA0) and occurs once in each.
            inline constexpr std::uint8_t kVisitorFingerprint[] = {
                0x48, 0x89, 0x5C, 0x24, 0x10, 0x48, 0x89, 0x6C, 0x24, 0x18,
                0x56, 0x41, 0x56, 0x41, 0x57, 0x48, 0x83, 0xEC, 0x20,
                0x48, 0x8B, 0x31, 0x4C, 0x8D, 0x3D, 0x00, 0x00, 0x00, 0x00,
                0x4C, 0x8B, 0xF2, 0x48
            };
            inline constexpr std::uint8_t kVisitorMask[] = {
                0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF,
                0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF,
                0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF,
                0x00, 0x00, 0x00, 0x00,
                0xFF, 0xFF, 0xFF, 0xFF
            };

            void Apply() {
                if (!RequireIds("CustomSkinPlayer", { InventoryChanges_ExecuteVisitorOnWorn })) {
                    return;
                }
                LogResolved("InventoryChanges_ExecuteVisitorOnWorn", InventoryChanges_ExecuteVisitorOnWorn);
                // Tells the C++ side which visitor object marks the filling pass, so the
                // BipedAnim being filled is read out of the visitor instead of a register.
                if (IdExists(WornVisitorVTable)) {
                    SetWornVisitorVTable(WornVisitorVTable.address());
                } else {
                    LOG(critical, "CustomSkinPlayer: this build's address library has no entry for the visitor of the skinning pass, so the display half cannot tell the filling pass from the checking one; the illusion stays off for this session and the real armour shows.");
                }

                const auto declared = InventoryChanges_ExecuteVisitorOnWorn.address();
                // Identify the function before touching it, the same way as the armour pass:
                // the library describes a build of the game version, this executable may be
                // another one, and 1.6.1170 ships two libraries that disagree about where it
                // is. When the entry already holds a branch another plugin wrote, the chain
                // is followed below instead - that path is what keeps the display half
                // working on machines where another plugin hooked this function first (an SE
                // 1.5.97 log shows E9 2B AE D7 FF where the shipped executable has
                // 48 89 5C 24 10, and the pass still ran).
                std::uintptr_t gameEntry = declared;
                if (!EntryLooksBranched(declared)) {
                    gameEntry = LocateEntry("CustomSkinPlayer", declared, kVisitorFingerprint, kVisitorMask, sizeof(kVisitorFingerprint));
                    if (!gameEntry) {
                        LOG(critical, "CustomSkinPlayer: the function that runs the skinning pass could not be identified on this game build, so the display set cannot be attached inside the pass that fills the biped; the illusion stays off for this session and the real armour shows. The reason is in the lines above.");
                        return;
                    }
                }
                const auto entry = FollowEntryJumps("CustomSkinPlayer", gameEntry);
                if (!entry) {
                    LOG(err, "CustomSkinPlayer: the worn visitor at {} could not be reached through the code that sits at its entry; the hook stays disabled.", ModuleOwner(declared));
                    LogSiteBytes("CustomSkinPlayer", declared);
                    return;
                }
                constexpr std::size_t kStolen = 5;
                const auto copied = CopyableEntryLength(entry, kStolen);
                if (copied != kStolen) {
                    LOG(err, "CustomSkinPlayer: the entry of the worn visitor at {} starts with a sequence this hook cannot copy into a trampoline; the hook stays disabled.", ModuleOwner(entry));
                    LogSiteBytes("CustomSkinPlayer", entry);
                    return;
                }

                // The copied prologue of the game function, followed by a jump to the rest of
                // it: the injected code calls this, so the vanilla pass still runs exactly
                // once with the arguments and the stack the game prepared for it.
                struct Prologue : Xbyak::CodeGenerator {
                    Prologue(std::uintptr_t a_entry, std::size_t a_copied) {
                        db(reinterpret_cast<const std::uint8_t*>(a_entry), a_copied);
                        jmp(ptr[rip]);
                        dq(a_entry + a_copied);
                    }
                };

                Prologue pro{ entry, copied };
                void* trampoline = AllocateCode("custom skin player prologue", pro);
                if (!trampoline) {
                    return;
                }

                // Entry stub. The inventory (rcx) and the visitor (rdx) are still the ones the
                // game passed, so nothing here depends on a register a runtime happens to keep
                // the actor or the weight model in. Order matters: the vanilla pass runs first
                // and leaves the real armour in the biped, then the display set is written over
                // it, and only then does the routine that called this function finish the
                // parts. 1.5.57 took the model from r15 and 1.5.60 wrote the biped from
                // outside the pass; neither ever produced geometry.
                struct Code : Xbyak::CodeGenerator {
                    Code(std::uintptr_t a_trampoline, std::uintptr_t a_customFromWornPass) {
                        Xbyak::Label f_CustomFromWornPass;
                        Xbyak::Label f_trampoline;

                        push(rcx);
                        push(rdx);
                        sub(rsp, 0x28);// shadow space for the callee, keeps rsp 16-byte aligned
                        call(ptr[rip + f_trampoline]);
                        add(rsp, 0x28);

                        mov(rcx, ptr[rsp + 8]);
                        mov(rdx, ptr[rsp]);
                        sub(rsp, 0x28);
                        call(ptr[rip + f_CustomFromWornPass]);
                        add(rsp, 0x28);

                        pop(rdx);
                        pop(rcx);
                        ret();

                        L(f_CustomFromWornPass);
                        dq(a_customFromWornPass);

                        L(f_trampoline);
                        dq(a_trampoline);
                    }
                };

                Code gen{ reinterpret_cast<std::uintptr_t>(trampoline), std::uintptr_t(CustomFromWornPass) };
                g_customSkinPlayerInstalled = Install("custom skin player", entry, gen);
                // Tells the deferred queue whether the pass carries this hook at all; the
                // queue never writes a biped itself, it only asks for a rebuild so that this
                // pass runs again.
                SetSiteHookInstalled(g_customSkinPlayerInstalled);
                if (g_customSkinPlayerInstalled) {
                    LOG(info, "CustomSkinPlayer: the worn visitor is hooked at {} (declared at {}), so the display set is attached inside the pass that fills the biped.", ModuleOwner(entry), ModuleOwner(declared));
                } else {
                    LOG(critical, "CustomSkinPlayer: the worn visitor of this game build could not be hooked, so the display set cannot be attached inside the pass that fills the biped; the illusion stays off for this session and the real armour shows. The reason is in the lines above.");
                }
            }
        }// namespace CustomSkinPlayer

        namespace ShimWornFlags {
            using Hooking::ShimWornFlags::OverrideWornFlags;

            REL::RelocationID ShimWornFlags_Hook_ID(24220, 24724);
            REL::RelocationID InventoryChanges_GetWornMask(15806, 16044);

            std::uintptr_t ShimWornFlags_Hook = 0;

            void Apply() {
                if (!RequireIds("ShimWornFlags", { ShimWornFlags_Hook_ID, InventoryChanges_GetWornMask })) {
                    return;
                }

                // The inventory is the one the routine keeps in rax and locks right before
                // the call; only the register the lock copy names differs between runtimes.
                const SiteShape shape{
                    "worn mask call",
                    {
                        { -8, "48 8B C8 4C 89 ?? 24 70" },
                    }
                };
                ShimWornFlags_Hook = FindVerifiedCall("ShimWornFlags", ShimWornFlags_Hook_ID, InventoryChanges_GetWornMask, shape);
                if (!ShimWornFlags_Hook) {
                    // Fail-closed: an unverified call site is never patched any more, so say
                    // what that costs instead of leaving a warn in the middle of the log.
                    LOG(warn, "ShimWornFlags: the worn mask shim stays off for this session because its call site could not be verified on this game build. The game keeps answering with its own worn mask while an illusion is displayed; the illusion itself is drawn from the skinning pass and still works.");
                    return;
                }

                LOG(debug, "Patching shim worn flags");
                LogResolved("InventoryChanges_GetWornMask", InventoryChanges_GetWornMask);

                struct Code : Xbyak::CodeGenerator {
                    Code(std::uintptr_t a_resume, std::uintptr_t a_overrideWornFlags) {
                        Xbyak::Label f_OverrideWornFlags;

                        // The hooked instruction is a member call, so rcx is the
                        // InventoryChanges being asked for its worn mask. That is
                        // everything the C++ side needs: it finds the owner through
                        // the inventory and falls back to the vanilla mask itself.
                        // Reading the actor out of a callee-saved register would tie
                        // this hook to one register allocation of the host function.
                        push(rcx);
                        sub(rsp, 0x8);// the entry stack is 16-byte aligned, the push left it 8 off
                        sub(rsp, 0x20);
                        call(ptr[rip + f_OverrideWornFlags]);
                        add(rsp, 0x20);
                        add(rsp, 0x8);
                        pop(rcx);
                        jmp(ptr[rip]);
                        dq(a_resume);

                        L(f_OverrideWornFlags);
                        dq(a_overrideWornFlags);
                    }
                };

                Code gen{ ShimWornFlags_Hook + 0x5, std::uintptr_t(OverrideWornFlags) };
                Install("shim worn flags", ShimWornFlags_Hook, gen);
            }
        }// namespace ShimWornFlags


        namespace FixEquipConflictCheck {
            using Hooking::FixEquipConflictCheck::Inner;
            using Hooking::FixEquipConflictCheck::ShouldOverride;

            REL::RelocationID FixEquipConflictCheck_Hook_ID(36979, 38004);
            REL::RelocationID BGSBipedObjectForm_TestBodyPartByIndex(14026, 14119);

            std::uintptr_t FixEquipConflictCheck_Hook = 0;

            void Apply() {
                if (!RequireIds("FixEquipConflictCheck", { FixEquipConflictCheck_Hook_ID, BGSBipedObjectForm_TestBodyPartByIndex })) {
                    return;
                }

                // The per-slot conflict test is called with the slot index in edx and the
                // body form in rcx, and its verdict is used as "this item conflicts". Both
                // halves of that exist only in this loop: the two other calls to the same
                // function in the scan window pass different registers.
                const SiteShape shape{
                    "equip conflict loop",
                    {
                        { -8, "4C 8B F0 8B D3 48 8B CD" },
                        { 5, "84 C0 0F 84" },
                    }
                };
                FixEquipConflictCheck_Hook = FindVerifiedCall("FixEquipConflictCheck", FixEquipConflictCheck_Hook_ID, BGSBipedObjectForm_TestBodyPartByIndex, shape);
                if (!FixEquipConflictCheck_Hook) {
                    LOG(warn, "FixEquipConflictCheck: the equip conflict fix stays off for this session because its call site could not be verified on this game build. The game keeps testing the pieces the illusion displays instead of the real gear, so a body part the outfit leaves out can be equipped twice.");
                    return;
                }

                LOG(debug, "Patching fix for equip conflict check");
                LogResolved("BGSBipedObjectForm_TestBodyPartByIndex", BGSBipedObjectForm_TestBodyPartByIndex);

                struct Code : Xbyak::CodeGenerator {
                    Code(std::uintptr_t a_resume, std::uintptr_t a_testBodyPartByIndex) {
                        Xbyak::Label j_Out;
                        Xbyak::Label j_Exit;
                        Xbyak::Label f_Inner;
                        Xbyak::Label f_TestBodyPartByIndex;
                        Xbyak::Label f_ShouldOverride;

                        call(ptr[rip + f_TestBodyPartByIndex]);
                        test(al, al);
                        jz(j_Exit);

                        // rsp+0x10: item
                        // rdi: Actor
                        // rbx: Body Slot
                        push(rcx);
                        // Set RCX to the RDX argument of the patched function
                        // RSP + Argument offset rel to original entry + Offset from push above
                        // + Offset from pushes in original entry
                        mov(rcx, ptr[rsp + 0x10 + 0x08 + 0xC8]);
                        sub(rsp, 0x8);// Ensure 16-byte alignment of stack pointer
                        sub(rsp, 0x20);
                        call(ptr[rip + f_ShouldOverride]);
                        add(rsp, 0x20);
                        add(rsp, 0x8);
                        pop(rcx);
                        test(al, al);
                        mov(rax, 1);
                        jz(j_Out);
                        push(rcx);
                        push(rdx);
                        mov(rcx, rbx);
                        mov(rdx, rdi);
                        sub(rsp, 0x20);
                        call(ptr[rip + f_Inner]);
                        add(rsp, 0x20);
                        pop(rdx);
                        pop(rcx);

                        L(j_Exit);
                        xor_(al, al);

                        L(j_Out);
                        jmp(ptr[rip]);
                        dq(a_resume);

                        L(f_TestBodyPartByIndex);
                        dq(a_testBodyPartByIndex);

                        L(f_ShouldOverride);
                        dq(uintptr_t(ShouldOverride));

                        L(f_Inner);
                        dq(uintptr_t(Inner));
                    }
                };

                Code gen{ FixEquipConflictCheck_Hook + 0x5, BGSBipedObjectForm_TestBodyPartByIndex.address() };
                Install("fix equip conflict check", FixEquipConflictCheck_Hook, gen);
            }
        }// namespace FixEquipConflictCheck

        namespace FixSkillLeveling {
            using Hooking::FixSkillLeveling::Inner;

            // 1.5.x: the visitor lives in the function body, one call away.
            // 1.6.x: that function was inlined, so we hook the mutation routine
            // itself and rebuild the visitor from the registers it keeps it in.
            REL::RelocationID SkillMutationFunction_Hook_ID(37589, 38627);
            REL::RelocationID BipedAnim_VisitGetWornArmorTypeVisitor(37688, 0);// SE only
            REL::RelocationID BipedAnim_GetActorRaceBodyArmorPtrPtr(0, 15696);// AE only

            std::uintptr_t SkillMutationFunction_Hook = 0;

            void Apply() {
                const bool isAE = REL::Module::IsAE();
                const REL::RelocationID& visitor = isAE ? BipedAnim_GetActorRaceBodyArmorPtrPtr : BipedAnim_VisitGetWornArmorTypeVisitor;

                if (!RequireIds("FixSkillLeveling", { SkillMutationFunction_Hook_ID }) ||
                    !RequireIds("FixSkillLeveling", { visitor })) {
                    return;
                }

                // SE calls a named visitor; AE inlined it into the loop and keeps the visit
                // state in registers, so the two look nothing alike. Each runtime gets the
                // fingerprints of the call it was written against.
                const SiteShape shape = isAE
                    ? SiteShape{
                          "skill mutation loop (AE)",
                          {
                              { -6, "4C 8B E8 48 8B 0E" },
                              { 5, "48 8B D8 4C 8B 36 49 83 C6 10 45 8D 67 2A" },
                          } }
                    : SiteShape{
                          "skill mutation call (SE)",
                          {
                              { -10, "48 8D 54 24 20 48 89 44 24 28" },
                              { 5, "8B 7C 24 34 8B 74 24 30 03 FE" },
                          } };
                SkillMutationFunction_Hook = FindVerifiedCall("FixSkillLeveling", SkillMutationFunction_Hook_ID, visitor, shape);
                if (!SkillMutationFunction_Hook) {
                    LOG(warn, "FixSkillLeveling: the skill level fix stays off for this session because its call site could not be verified on this game build. The pieces the illusion displays keep counting towards light and heavy armour skill leveling.");
                    return;
                }

                LOG(debug, "Patching fix for skill level");
                LogResolved(isAE ? "BipedAnim_GetActorRaceBodyArmorPtrPtr" : "BipedAnim_VisitGetWornArmorTypeVisitor", visitor);

                struct Code : Xbyak::CodeGenerator {
                    Code(std::uintptr_t a_resume, std::uintptr_t a_skip,
                        std::uintptr_t a_visitor, bool a_isAE) {
                        Xbyak::Label f_Inner;
                        Xbyak::Label f_Visitor;
                        Xbyak::Label j_ResumeNormally;
                        Xbyak::Label j_SkipLoop;

                        if (a_isAE) {
                            // In the original code, the Visitor lives exclusively
                            // in the registers. The mapping is
                            //   RE::TESObjectARMO** shield = r13
                            //   RE::TESObjectARMO** torso = rbx
                            //   std::uint32_t light = r15d (32-bit)
                            //   std::uint32_t heavy = ebp (32-bit)
                            // All these registers are non-volatile
                            push(rcx);// 8
                            // We now push the register data onto the stack, laid out as the struct would be.
                            sub(rsp, 0x4);      // Fake a push of the ebp
                            mov(ptr[rsp], ebp); // 4
                            sub(rsp, 0x4);      // Fake a push of the r15d
                            mov(ptr[rsp], r15d);// 4
                            push(rbx);          // 8
                            push(r13);          // 8
                            // We don't need to fixup rsp because the pushes above should leave it 16-byte aligned
                            // rcx is already the right value, so just set rdx to point to the data we pushed
                            mov(rdx, rsp);// rsp points to the start of the pushed data
                            sub(rsp, 0x20);
                            call(ptr[rip + f_Inner]);
                            add(rsp, 0x20);
                            pop(r13);
                            pop(rbx);
                            mov(r15d, ptr[rsp]);// Fake a pop of r15d
                            add(rsp, 0x4);
                            mov(ebp, ptr[rsp]);// Fake a pop of ebp
                            add(rsp, 0x4);
                            pop(rcx);
                            test(al, al);
                            jnz(j_SkipLoop);
                            call(ptr[rip + f_Visitor]);
                        } else {
                            push(rcx);
                            push(rdx);
                            sub(rsp, 0x20);
                            call(ptr[rip + f_Inner]);
                            add(rsp, 0x20);
                            pop(rdx);
                            pop(rcx);
                            test(al, al);
                            jnz(j_ResumeNormally);
                            call(ptr[rip + f_Visitor]);
                        }

                        L(j_ResumeNormally);
                        jmp(ptr[rip]);
                        dq(a_resume);

                        if (a_isAE) {
                            L(j_SkipLoop);
                            mov(r12, 0x0);
                            jmp(ptr[rip]);
                            dq(a_skip);
                        }

                        L(f_Visitor);
                        dq(a_visitor);

                        L(f_Inner);
                        dq(uintptr_t(Inner));
                    }
                };

                // The SE branch resumes right after the patched call; the AE branch either
                // returns to the caller or jumps past the vanilla loop. Where the loop ends
                // is a property of the loop, not a constant: it is the instruction behind the
                // branch that closes it, so it is derived from the code instead of recorded
                // (on 1.6.1170 that instruction sat 123 bytes past the call, which is the value the
                // old code had written down; the number itself is not trusted, only the derivation).
                std::uintptr_t skip = SkillMutationFunction_Hook + 0x5;
                if (isAE && !DeriveLoopSkip("FixSkillLeveling", SkillMutationFunction_Hook_ID.address(), SkillMutationFunction_Hook, &skip)) {
                    return;
                }
                Code gen{ SkillMutationFunction_Hook + 0x5, skip, visitor.address(), isAE };
                Install("skill level logic", SkillMutationFunction_Hook, gen);
            }
        }// namespace FixSkillLeveling

        namespace RTTIPrinter {
            using Hooking::RTTIPrinter::Print_RTTI;

            REL::RelocationID InventoryChanges_ExecuteVisitorOnWorn(0, 16096);// AE only

            std::uintptr_t InventoryChanges_ExecuteVisitorOnWorn_Hook = 0;

            void Apply() {
                if (!REL::Module::IsAE() || !RequireIds("RTTIPrinter", { InventoryChanges_ExecuteVisitorOnWorn })) {
                    return;
                }

                InventoryChanges_ExecuteVisitorOnWorn_Hook = ResolveSite("RTTIPrinter", InventoryChanges_ExecuteVisitorOnWorn, 0x2A);
                if (!InventoryChanges_ExecuteVisitorOnWorn_Hook) {
                    return;
                }

                LOG(debug, "Patching RTTI print");

                struct Code : Xbyak::CodeGenerator {
                    Code(std::uintptr_t a_resume) {
                        Xbyak::Label f_PrintRTTI;

                        push(rcx);
                        push(rdx);
                        push(rax);
                        mov(rcx, rdx);
                        sub(rsp, 0x8);// Ensure 16-byte alignment of stack pointer
                        sub(rsp, 0x20);
                        call(ptr[rip + f_PrintRTTI]);
                        add(rsp, 0x20);
                        add(rsp, 0x8);
                        pop(rax);
                        pop(rdx);
                        pop(rcx);

                        jmp(ptr[rip]);
                        dq(a_resume);

                        L(f_PrintRTTI);
                        dq(uintptr_t(Print_RTTI));
                    }
                };

                // The site is a 5-byte call; resuming at +6 would land inside the next
                // instruction.
                Code gen{ InventoryChanges_ExecuteVisitorOnWorn_Hook + 0x5 };
                void* code = g_localTrampoline->allocate(gen);
                if (!code) {
                    LOG(critical, "RTTIPrinter: the trampoline is full; this hook stays disabled.");
                    return;
                }
                if (!WriteBranchTo("RTTIPrinter", InventoryChanges_ExecuteVisitorOnWorn_Hook, reinterpret_cast<std::uintptr_t>(code))) {
                    return;
                }
            }
        }// namespace RTTIPrinter
    }// namespace Detail

    // A hook that cannot be installed leaves the illusion off for the whole session, and the
    // player only notices it after the save has loaded and the outfit does not show up. A box
    // at startup says so right away instead of letting the session look healthy; the details
    // stay in the log. Resolved at run time so the plugin gains no import dependency.
    void ShowIllusionUnavailableBox(bool a_atLoad) {
        using MessageBoxWFn = int(__stdcall*)(void*, const wchar_t*, const wchar_t*, unsigned);
        const auto user32 = ::LoadLibraryW(L"user32.dll");
        if (!user32) {
            return;
        }
        const auto box = reinterpret_cast<MessageBoxWFn>(::GetProcAddress(user32, "MessageBoxW"));
        if (!box) {
            return;
        }
        // MB_ICONWARNING | MB_SETFOREGROUND | MB_TOPMOST
        const wchar_t* text = a_atLoad
            ? L"幻化本次会话不可用：幻化需要的钩子没有装上，真实装备会照常显示。\n"
              L"The outfit illusion is off for this session: the hook that hides the real armour and attaches the display set is not in place, so the real equipped armour stays visible.\n\n"
              L"具体原因见 SKSE\\Plugins\\OutfitSystemNG.log。"
            : L"幻化本次会话已自动关闭：游戏把真实装备藏起来了，却一件幻化外观都没能挂到人物身上，继续下去人物会变成裸的。\n"
              L"The outfit illusion has been switched off for this session: the real armour was being hidden but not one piece of the outfit was ever attached, so the actor would have been left nude. The real armour is back.\n\n"
              L"具体原因见 SKSE\\Plugins\\OutfitSystemNG.log。";
        box(nullptr, text, L"OutfitSystemNG", 0x00000030u | 0x00010000u | 0x00040000u);
    }

    void ApplyPlayerSkinningHooks() {
        LOG(debug, "Installing skinning hooks for runtime {}.", REL::Module::get().version().string());
        LogModuleIdentity("Skinning hooks");
        Detail::DontVanillaSkinPlayer::Apply();
        Detail::CustomSkinPlayer::Apply();
        Detail::ShimWornFlags::Apply();
        Detail::FixEquipConflictCheck::Apply();
        Detail::FixSkillLeveling::Apply();
#if _DEBUG
        Detail::RTTIPrinter::Apply();
#endif

        // The two halves sit on different functions and fail for different reasons, so each
        // is reported on its own and the illusion degrades instead of vanishing (1.5.91):
        //   both halves - the armour pass hides the real piece, the worn pass attaches the
        //                 display set in its place;
        //   attach only - the display set is still attached, over the real armour, because a
        //                 player who can see the outfit is better off than one who cannot;
        //   hide only   - never played: hiding the real armour with nothing to put in its
        //                 place is a nude actor, which is exactly what 1.5.82 did.
        const bool hideHalf = Detail::g_dontVanillaSkinPlayerInstalled;
        const bool attachHalf = Detail::g_customSkinPlayerInstalled;
        if (hideHalf && attachHalf) {
            SetIllusionMode(IllusionMode::full);
            LOG(info, "Illusion display is active: the player skinning hooks are installed.");
        } else if (attachHalf) {
            SetIllusionMode(IllusionMode::attachOnly);
            LOG(warn, "Illusion display is limited this session: the display set is attached inside the skinning pass, but the armour pass hook is missing (vanilla pass {}), so the real equipped armour is not hidden and the illusion is drawn over it. Nothing else is disabled. The reason is in the lines above.",
                hideHalf ? "hooked" : "missing");
        } else {
            SetIllusionMode(IllusionMode::off);
            LOG(critical, "Illusion display is off for this session: the display pass is missing (vanilla pass {}, display pass {}), and hiding the real armour without a display set to put in its place would leave the actor nude, so nothing is hidden. The real equipped armour stays visible. The reason is in the lines above.",
                hideHalf ? "hooked" : "missing",
                attachHalf ? "hooked" : "missing");
            ShowIllusionUnavailableBox(true);
        }
    }
}// namespace Hooking
