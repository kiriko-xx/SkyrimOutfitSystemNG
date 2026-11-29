#pragma once

#include "core/GoldenItems.h"

#include <atomic>
#include <cstdint>
#include <memory>
#include <mutex>
#include <string>
#include <unordered_set>
#include <utility>
#include <vector>

namespace RE
{
	class TESObjectARMO;
}

namespace SOS
{
	class Settings
	{
	public:
		static Settings& Get();

		void Load();

		// Writes the current values back to the ini (menu edits, .ini overrides).
		void Save();

		// Returns true if the given armor must always win over an outfit item
		// (used for "golden" items such as the Dragon Aspect armor).
		bool IsGoldenItem(const RE::TESObjectARMO* a_armor) const;

		// Called after a game load so that resolved form ids are refreshed.
		void InvalidateResolvedForms();

		// Resolve the configured "golden" forms once, on the main thread, before
		// the skinning hooks can call IsGoldenItem() from the render thread. A
		// lazy first call from the render thread would race with the menu thread.
		void WarmUp() const
		{
			if (!_goldenResolved.load(std::memory_order_acquire)) {
				std::lock_guard lock(_goldenMutex);
				if (!_goldenResolved.load(std::memory_order_relaxed)) {
					ResolveGoldenItems();
				}
			}
			// The golden item set itself lives in its own store (SOS::Golden) so the
			// menu can add and remove pieces; resolving it here keeps the render
			// thread away from the first, slow lookup.
			Golden::WarmUp();
		}

		bool enabled{ true };

		// [Debug] - lets the user disable parts of the plugin to isolate a crash.
		bool installHooks{ true };

		// [Debug] - smallest gap in milliseconds between two engine rebuilds.
		// Every outfit change asks the engine to throw the actor's whole biped
		// away and build it again; a burst of changes does that several times a
		// second, and that churn is the only thing this plugin does to the scene
		// graph the crash logs die in. Presses closer together than this gap are
		// merged and the last one wins, so nothing the player asked for is lost.
		// 0 keeps every press (the behaviour before 1.5.95). This is the knob to
		// isolate a crash that only happens while the outfit is switched again
		// and again.
		int rebuildGapMs{ 90 };

		// [Debug] - 1.5.99. The quick picker asks for a rebuild from inside the
		// framework's render callback, a path RebuildGapMs never covered, so every
		// press of the random key became one full biped rebuild at the next frame
		// boundary - 376 of them before the 1.5.98 test died. This gap is that
		// path's own cadence: the first press applies at once, and while the player
		// keeps pressing the biped is rebuilt once per gap, so the preview still
		// moves but a burst costs a hundred rebuilds instead of a thousand.
		// 0 restores one rebuild per press.
		int menuRebuildGapMs{ 400 };

		// [Debug] - 1.5.104. 1.5.99-1.5.103 measured the ceiling of the engine's
		// rebuild path: 1888 rebuilds that only rebuilt the real gear did no harm
		// (1 ms each), 2035 rebuilt with an empty illusion did no harm (3 ms), but
		// 118-809 rebuilds that really swapped the geometry always ended in the
		// engine's release queue or allocator - and a single-piece illusion died at
		// rebuild 568, i.e. the damage counts rebuilds, not pieces. A cadence can
		// never stay under that ceiling while the key is held, so this window
		// debounces instead: every press pushes the rebuild back, and the biped is
		// rebuilt once the keys go quiet. A thousand presses in a row therefore
		// cost one rebuild, not a thousand. 0 restores the 1.5.99 cadence above.
		int menuSettleMs{ 350 };

		// [Debug] - 1.5.99 diagnostic. When set, the plugin hides nothing and
		// attaches nothing, and only asks the engine to rebuild the biped with
		// the real gear. That separates "repeated real rebuilds" from "the clones
		// this plugin attaches" as the source of the crash. Off in normal use.
		bool pureEngineRebuild{ false };

		// [Debug] - 1.5.110 bisect. Every build from 1.5.95 to 1.5.109 still crashes:
		// holding the clones (1.5.100/1.5.108), unlinking them (1.5.109) and turning
		// SMP off changed the crash site but never the crash, so the damaged object is
		// neither a clone nor the tree edge above it. What every surviving run has in
		// common is a pass that both hides real armour and attaches a clone, while
		// pureEngineRebuild (neither half) ran 1888 times without a scratch. These two
		// switches split that pass so one run can say which half does the damage.
		// SkipAttach keeps the hiding and attaches nothing, which leaves the actor
		// nude: measure only. SkipHide keeps the real armour and draws the clones over
		// it. Both are off in normal use.
		bool debugSkipAttach{ false };
		bool debugSkipHide{ false };

		// [Debug] - 1.5.114, default from 1.5.115. 1.5.110's bisect left one question
		// open: the run that hid real armour and attached nothing (3549 passes, 8 ms
		// each, flat memory) never built a single piece of geometry, so it says nothing
		// about whether the engine's own pass is safe. With this on, the armour pass
		// hook no longer hides a worn piece: it hands the engine the outfit piece that
		// covers the same slots, so the geometry is built by the engine inside its own
		// pass and nothing is attached afterwards. Slots with no piece behind them are
		// still hidden.
		// 1.5.115 makes it the default because the measurement is in: with it on the
		// plugin attaches nothing at all ("attaching 0 outfit-only piece(s) ... built by
		// the pass itself", 490 of 490 passes) and the memory went 20,332 -> 30,527 MB
		// over 231 rebuilds, i.e. the same ~5 MB per piece the attaching route spends.
		// Nothing about the cost is ours; but with the substitution on the piece is
		// built by the engine, in the engine's own order, with the engine's own
		// bookkeeping, so it is the shape to keep. Set it to 0 to go back to 1.5.113.
		bool nativeSubstitute{ true };

		// [Debug] - 1.5.101 probe. 1.5.100 held every clone a rebuild left behind,
		// forever: the crash stopped for 165 rebuilds, but the game leaked one model
		// set per rebuild (13 GB, then 14 GB) and a single rebuild stretched from
		// 124 ms to 99 s until the machine froze. So the freed nodes are indeed the
		// biped's clones, and holding them has to end somewhere. This window keeps
		// only the set the rebuild is about to displace, and releases it afterwards
		// (1024 clones at most). Raise it while a burst still crashes, lower it
		// while the rebuild times grow. 0 = no holding at all.
		int holdDisplacedMs{ 0 };

		// [Debug] - 1.5.108/1.5.109. Holding the clones of the last N rebuilds was the
		// last hypothesis left from 1.5.100, and its cost is what closed it: 64 rounds
		// held 449 clones (8 per rebuild) and private memory went from 20.9 GB to
		// 35.6 GB, i.e. about 35 MB per clone, and the burst still died at rebuild 354.
		// Worse, 143 of the 289 releases reported a clone that something else still
		// referenced 64 rebuilds after its own - so the readers outlive any window that
		// can be paid for. The teardown itself is what leaves those pointers behind, so
		// 1.5.109 unlinks the previous generation before the rebuild instead
		// (DetachBeforeRebuild). This knob stays for a bisect only. 0 = hold nothing.
		int holdRebuildRounds{ 0 };

		// [Debug] - 1.5.109. Before each rebuild, a clone the biped still holds is
		// checked for a parent node, unlinked from it, and counted in the log. The
		// question it answers is the one 1.5.108 could not: whether the nodes the
		// readers die on are still reachable from the scene graph. 0 turns it off.
		// 1.5.112 turns it off: 1.5.109's run showed the crash and the growth unchanged
		// (2414 clones unlinked, still dead at rebuild 332), so unlinking is not the
		// fix and it may well be what leaves the display set half old on screen.
		bool detachBeforeRebuild{ false };

		// [Debug] - 1.5.111. 1.5.110's bisect closed the last axis by numbers: 3549
		// rebuilds that only hid real armour cost 8 ms each and left private memory
		// flat, while 440 rebuilds that attached a clone each time cost 205 ms and
		// grew it by 34 MB a round, and the 440th died. So the damage follows the
		// geometry this plugin asks the engine to build again on every switch, not
		// the rebuild. This cache keeps the clone a piece already got and links it
		// back into the biped on the next switch, so the engine has nothing new to
		// build and nothing old to orphan.
		// 0 restores the 1.5.110 behaviour: a fresh piece on every switch.
		// 1.5.112 turns it off. The run that tried it hit the cache 24 times out of
		// 1180 lookups (2 %): a 500-outfit list holds far more distinct armour pieces
		// than 128 entries, and every entry is the geometry that is leaking anyway. The
		// 24 relinked pieces also drew wrong (a clone written back into a slot has not
		// been through the engine's finish step, so SMP keeps the old bones).
		bool cloneCache{ false };

		// [Debug] - how many armour pieces the cache above may hold. One entry is one
		// node set, the same order of size as the 34 MB a rebuild leaked for seven
		// pieces, so the cap is what keeps a 500-outfit list from becoming 1.5.100's
		// 13 GB again. The least recently used entry is dropped first.
		int cloneCacheSize{ 128 };

		// [Memory] - 1.5.116. The engine keeps the geometry of every distinct
		// illusion piece it has built for the session and never gives it back:
		// 4.8 MB per build, about 12 MB per new piece (the third and the first
		// person model are both built), and the same piece is free the second time.
		// A player who cycles through a big list therefore walks the process into
		// the 30 GB range, where every crash this plugin has chased land - the
		// game is out of memory, not out of patience. Nothing in CommonLibSSE-NG
		// can release that cache (BSModelDB only offers Demand), so the only safe
		// answer is to stop building: this is the session budget in MB above the
		// private bytes the session started with.
		int budgetMb{ 4096 };

		// [Memory] - the budget is also capped to this percentage of physical RAM,
		// whichever of the two is lower. A small machine runs out sooner than the
		// MB above claims; a big one is still held by the MB value.
		int ramPercent{ 85 };

		// [Memory] - when the budget is spent, write a normal save (the same kind
		// the save menu writes, not a quicksave or autosave) and show a message box
		// before the illusion falls back to the real gear. See AnnounceMemoryBudget
		// in Patches.cpp.
		bool budgetSave{ true };

		// [Compatibility] - targeted integrations with mods that ask the game what
		// the player is wearing. The generic Papyrus "perception" hooks were
		// removed: no installed mod called them.
		bool compatAdvancedNudityDetection{ true };
		bool compatProceduralArmorDamage{ true };

		// [Compatibility] - reset the Faster HDT-SMP physics of the actor whose
		// outfit changed. Only that actor is touched.
		bool autoResetSmp{ false };

		// [Compatibility] - during a SexLab / OStim scene wear "<current outfit>_sex"
		// when an outfit with that name exists.
		bool sceneOutfitSwitching{ false };

		// [Compatibility] - milliseconds between the two passes of the .tri
		// refresh cycle (illusion off, then on). Zero keeps both passes in the
		// same frame, which hides the intermediate real-armour state.
		int reillusionGapMs{ 0 };

		// [Compatibility] - when a body morph provider answered (RaceMenu's
		// BodyMorph interface or OBody), ask it for one ApplyBodyMorphs pass
		// instead of taking the illusion off for an engine pass over the real
		// gear. The provider pass costs one body rebuild instead of two full worn
		// rebuilds and never shows the real armour; the cycle stays as the
		// verified fallback for the cases the provider cannot reach.
		bool morphProviderFirst{ true };

		// [RandomOutfit]
		// One binding per device: the keyboard chord and the controller chord are
		// separate values, so recording one never replaces the other and both stay
		// usable. [RandomOutfit] Hotkey / HotkeyGamepad, QuickPickerHotkey /
		// QuickPickerHotkeyGamepad.
		std::string randomOutfitHotkey{ "ctrl+shift+O" };
		std::string randomOutfitGamepadHotkey{};
		std::string quickPickerHotkey{ "ctrl+shift+L" };
		std::string quickPickerGamepadHotkey{};

		// [RandomOutfit] - a single key without modifiers that opens the quick
		// picker the moment it is pressed. The "Change Outfit" lesser power that
		// the shipped esp grants only reaches the window after its cast animation,
		// which is what feels like a cooldown on the quickslot key; this key skips
		// that wait and is limited to one open every 0.5 s. It answers only while
		// the "Change Outfit" power is the selected one: the default names the key
		// the game binds to Shout, so answering it otherwise would take that key
		// away from every other power. The power keeps working (its own open call
		// does nothing while the window is already open), and the key is ignored
		// while QuickSlotRandom is on so the random roll never happens twice.
		// Empty disables the shortcut.
		std::string quickPickerKey{ "Z" };
		bool randomFavoritesOnly{ true };
		bool randomExcludeCurrent{ true };

		// [RandomOutfit] - true: the "Change Outfit" power rolls a random outfit
		// instead of opening the quick picker window.
		bool quickslotRandom{ false };

		// [General] - adds the "Change Outfit" lesser power to the player, the
		// switch that the options page of the old MCM exposed.
		bool quickslotsEnabled{ true };
		bool extraLogging{ false };

		// [UI] - "auto" follows the language chosen on the SKSE Menu Framework
		// settings page (the [Fonts] switches in SKSEMenuFramework.ini), "en"
		// forces English, "zh" forces Chinese (falls back to English when no CJK
		// font is loaded).
		std::string language{ "auto" };

		// [UI] - list layout, shared by the outfits browser and the quick picker
		// so the choice survives restarts instead of resetting to the default.
		int outfitPageSize{ 50 };
		int quickPickerPageSize{ 20 };
		int outfitListWidth{ 470 };

		// [UI] - geometry of the quick picker window in pixels. -1 means "the
		// user never moved it", in which case the window opens centred at its
		// default size. Written back whenever the window is moved or resized so
		// the position survives a restart (ImGui itself has no ini file inside
		// the game process).
		int quickPickerX{ -1 };
		int quickPickerY{ -1 };
		int quickPickerWidth{ 640 };
		int quickPickerHeight{ 800 };

		bool setDefaultSlotPolicies{ true };
		std::string defaultBasePolicy{ "XXOO" };

		// [Customization] - outfits generated from a plugin are marked as
		// favourites so they are easy to find in the list afterwards.
		bool espOutfitAutoFavorite{ true };

		// plugin name -> local form id. This is the legacy list of the ini: it is
		// moved into the golden item store once (see goldenIniMigrated) and is empty
		// afterwards. Kept so an existing ini keeps working.
		std::vector<std::pair<std::string, RE::FormID>> goldenItems;
		bool goldenIniMigrated{ false };

	private:
		void ResolveGoldenItems() const;

		mutable std::atomic<bool> _goldenResolved{ false };
		mutable std::mutex _goldenMutex;
		// Read from the render thread (skinning hooks) and rebuilt from the main
		// thread, so the set is published as an immutable snapshot instead of
		// being mutated in place. std::atomic<std::shared_ptr<T>> is C++20 and
		// keeps the fast path lock free.
		mutable std::shared_ptr<const std::unordered_set<RE::FormID>> _resolvedGolden;
		// Same reasoning for the configured list itself: the menu can reload the
		// ini while the render thread resolves the items.
		mutable std::shared_ptr<const std::vector<std::pair<std::string, RE::FormID>>> _goldenSnapshot;
	};
}// namespace SOS
