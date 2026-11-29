#include "NGFeatures.h"
#include "OutfitSystem.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <functional>
#include <mutex>
#include <fstream>
#include <random>
#include <sstream>

#include "GameState.h"
#include "I18n.h"
#include "NGHotkeys.h"
#include "MenuUI.h"
#include "MorphRefresh.h"
#include "bindings.h"
#include "hooking/Patches.hpp"
#include "core/OutfitService.h"
#include "core/Settings.h"
#include "RE/REAugments.h"
#include "Utility.h"

#include <RE/Skyrim.h>
#include <SKSE/SKSE.h>
#include <Windows.h>
#include <psapi.h>

namespace SOS::Features
{
	namespace
	{
		std::mt19937& Rng()
		{
			static thread_local std::mt19937 s_rng{ std::random_device{}() };
			return s_rng;
		}

		std::string CanonicalNA(const std::string& a_name)
		{
			std::string result(a_name);
			std::transform(result.begin(), result.end(), result.begin(), [](unsigned char c) {
				return static_cast<char>(std::tolower(c));
			});
			return result;
		}
	}

	namespace
	{
		// 1.5.94: one engine rebuild at a time per thread. The skinning pass that runs
		// while the engine rebuilds the biped asks for another rebuild from inside the
		// first one; doing that is what left the game frozen when the random key was
		// pressed in a burst, because the biped was torn down again while it was still
		// being filled. The inner request is dropped, the outer call finishes the job.
		thread_local bool g_inRefresh{ false };

		// 1.5.95: every rebuild gets a sequence number and a start line, so a crash log
		// can be lined up against the rebuilds that ran just before it. A rebuild that
		// kills the game never reaches its finish line, which is the useful half of the
		// pair: the last start without a finish names the call that never came back.
		std::atomic<unsigned> g_rebuildSeq{ 0 };
		std::atomic<std::int64_t> g_rebuildStartMs{ 0 };
		std::atomic<std::int64_t> g_rebuildEndMs{ 0 };

		std::int64_t NowMs()
		{
			using namespace std::chrono;
			return duration_cast<milliseconds>(steady_clock::now().time_since_epoch()).count();
		}

		// 1.5.105: the only number the crash investigation was missing. Every other
		// hypothesis about the burst crash (frame position, thread, clone ownership,
		// reader lifetime, press rate) has been measured and ruled out; what is left is
		// that a rebuild which replaces real geometry allocates something the engine
		// never gives back, and the report that the process was 13-14 GB after a long
		// burst is consistent with that. A rebuild that replaces nothing costs 1-3 ms
		// (pure engine rebuild 1888x, empty outfits 2035x, same piece 2700x, none of
		// them ever crashed); a rebuild that swaps a model costs 96-450 ms and crashes
		// after 61-809 of them. Cost per rebuild and crash distance point at the same
		// variable, so this line prints the process footprint around every rebuild:
		// a leak shows up as a positive "+this rebuild" that never comes back down.
		struct MemoryFootprint
		{
			bool valid{ false };
			unsigned long long privateBytes{ 0 };
			unsigned long long workingSet{ 0 };
			unsigned long long peakPrivate{ 0 };
		};

		MemoryFootprint ReadMemoryFootprint()
		{
			MemoryFootprint out;
			PROCESS_MEMORY_COUNTERS_EX counters{};
			counters.cb = sizeof(counters);
			// K32GetProcessMemoryInfo lives in kernel32, so no psapi.lib is needed.
			if (K32GetProcessMemoryInfo(GetCurrentProcess(),
					reinterpret_cast<PROCESS_MEMORY_COUNTERS*>(&counters), sizeof(counters))) {
				out.valid = true;
				out.privateBytes = counters.PrivateUsage;
				out.workingSet = counters.WorkingSetSize;
				out.peakPrivate = counters.PeakPagefileUsage;
			}
			return out;
		}

		unsigned long long g_firstPrivateBytes{ 0 };
		unsigned long long g_lastPrivateBytes{ 0 };

		// 1.5.96: the menu windows are drawn on the render thread, while an engine rebuild
		// tears down the biped the renderer is walking. Rebuilding from there is what the
		// crash logs show: the render thread later culls a scene node the rebuild already
		// released (SkyrimSE+150A3B7 / +1509046: [obj+0x128] -> [0x70] on a freed node). A rebuild is
		// therefore only ever executed on the game thread; requests from anywhere else are
		// handed to the main-thread task queue, the same place the hotkey path and the
		// morph bake already use.
		bool IsGameThread()
		{
			const auto* main = RE::Main::GetSingleton();
			const auto  expected = main ? main->threadID : 0;
			if (expected == 0) {
				// The main loop has not published its thread id yet. Nothing can be rendered
				// at that point either, so running inline is what this code did before.
				return true;
			}
			return expected == GetCurrentThreadId();
		}

		void RunOnGameThread(std::function<void()> a_work)
		{
			if (IsGameThread()) {
				a_work();
				return;
			}
			auto* tasks = SKSE::GetTaskInterface();
			if (!tasks) {
				SKSE::log::warn("Custom: no task interface; a game-thread step requested on thread {} was dropped.", GetCurrentThreadId());
				return;
			}
			tasks->AddTask(std::move(a_work));
		}

		// 1.5.97: how deep this thread currently is inside the menu framework's
		// render callback. The framework calls our window bodies from its render
		// hook, so a thread check cannot tell "inside the frame" from "at a frame
		// boundary" - both are the game thread. This counter can.
		thread_local int g_frameCallbackDepth{ 0 };

		// Defined further down; a rebuild asked for from inside a render callback
		// records a wish instead of running (RecordPendingRefresh), and the pump
		// performs it on the game thread once the frame is over.
		void RecordPendingRefresh(std::uint32_t a_id);
		void PumpPendingRefresh();
	}

	ScopedFrameCallback::ScopedFrameCallback()
	{
		++g_frameCallbackDepth;
	}

	ScopedFrameCallback::~ScopedFrameCallback()
	{
		--g_frameCallbackDepth;
	}

	bool InFrameCallback()
	{
		return g_frameCallbackDepth > 0;
	}

	void RefreshActor(RE::Actor* a_actor)
	{
		if (!a_actor) {
			return;
		}
		if (!IsGameThread()) {
			// 1.5.96: see IsGameThread. The request is not lost, and nothing is
			// rebuilt while the renderer still walks the nodes of the current frame.
			const auto id = a_actor->GetFormID();
			SKSE::log::debug("Custom: engine rebuild for {:08X} was asked for on thread {}; handed to the game thread.", id, GetCurrentThreadId());
			RunOnGameThread([id]() {
				if (auto* actor = RE::TESForm::LookupByID<RE::Actor>(id)) {
					RefreshActor(actor);
				}
			});
			return;
		}
		if (InFrameCallback()) {
			// 1.5.97: the menu framework draws our windows from inside its render
			// hook, which is the middle of the frame - on the game thread, which is
			// why 1.5.96's thread gate never fired. Rebuilding the biped there hands
			// geometry to the engine's pending-release queue while the same frame is
			// still rendering and releasing, which is the double release the crash
			// logs show (SkyrimSE+150A3B7 draining that queue, +1509046 culling a
			// node it freed). The last press wins and the pump rebuilds once, after
			// the frame, so a burst of presses still costs one rebuild.
			const auto id = a_actor->GetFormID();
			SKSE::log::debug("Custom: engine rebuild for {:08X} was asked for inside a menu render callback; deferred to the frame boundary.", id);
			RecordPendingRefresh(id);
			PumpPendingRefresh();
			return;
		}
		if (g_inRefresh) {
			// See g_inRefresh: a rebuild asked for from inside a rebuild is dropped. Nothing
			// the player asked for is lost - the rebuild that is already running ends with
			// the same outfit assigned, and the next press schedules its own.
			SKSE::log::debug("Custom: a rebuild asked for from inside one was skipped for {:08X}.", a_actor->GetFormID());
			return;
		}
		struct Guard
		{
			Guard() { g_inRefresh = true; }
			~Guard()
			{
				MorphRefresh::ClearStep();
				g_inRefresh = false;
			}
		} guard;
		// 1.5.94: the engine call below is where a freeze would happen, and a frozen
		// game cannot log. The name is left behind for the timer thread to report.
		MorphRefresh::NoteStep("engine rebuild (SetEquipFlag + UpdateEquipment)");
		// 1.5.95: bracketed by a start line and a finish line carrying the same number.
		// The gap to the previous one is printed too - a burst shows up as a run of
		// short gaps, and the rebuild that never prints its finish is the one that
		// took the main thread down.
		const auto seq = g_rebuildSeq.fetch_add(1, std::memory_order_relaxed) + 1;
		const auto startedMs = NowMs();
		const auto previousEndMs = g_rebuildEndMs.load(std::memory_order_relaxed);
		g_rebuildStartMs.store(startedMs, std::memory_order_relaxed);
		SKSE::log::debug("Custom: engine rebuild #{} starting for {:08X} ({} ms after the previous one finished).",
			seq, a_actor->GetFormID(), previousEndMs ? startedMs - previousEndMs : 0);
		// 1.5.109: the clones the biped still holds here are the previous generation, and
		// whatever the readers die on is one of them. Unlink them from their parent node
		// first, so the rebuild that follows cannot leave them reachable (see the log line
		// for how many are still hung, and with what reference count).
		Hooking::CustomSkinPlayer::DetachBipedClonesBeforeRebuild(a_actor, static_cast<unsigned>(seq));
		// 1.5.101: with [Debug] HoldDisplacedMs set, hold the clones the biped is
		// about to lose for that many ms, so a reader still pointing at them does
		// not read freed memory (see HoldDisplacedClones). Has to run BEFORE the
		// rebuild, which is the only moment the displaced set is still readable.
		Hooking::CustomSkinPlayer::HoldDisplacedClones(a_actor, static_cast<unsigned>(seq));
		// Keep one refresh path for the whole plugin: refreshArmorFor also runs
		// the per-mod follow ups (Procedural Armor Damage diagnostics and the
		// Faster HDT-SMP reset), which the menu and the quick picker used to
		// miss when they only poked the AI process directly.
		::OutfitSystem::refreshArmorFor(a_actor);
		// 1.5.98: read the biped back while it is still hot, so the log says what the
		// rebuild left behind (see AuditBipeds in Patches.hpp). Read-only.
		Hooking::CustomSkinPlayer::AuditBipeds(a_actor, static_cast<unsigned>(seq));
		// 1.5.108: the clones only exist now, so this is the first moment a hold can
		// take them. Kept for [Debug] HoldRebuildRounds rebuilds (see HoldRebuildClones).
		Hooking::CustomSkinPlayer::HoldRebuildClones(a_actor, static_cast<unsigned>(seq));
		const auto endedMs = NowMs();
		g_rebuildEndMs.store(endedMs, std::memory_order_relaxed);
		SKSE::log::debug("Custom: engine rebuild #{} finished for {:08X} after {} ms.", seq, a_actor->GetFormID(), endedMs - startedMs);
		// 1.5.105: footprint right after the rebuild returned, so the cost of one
		// rebuild and the memory it kept are printed side by side. "+ this rebuild" is
		// the interesting column: a number that stays positive while the game runs is
		// the leak, a number that returns to ~0 is allocation churn the engine frees.
		const auto memory = ReadMemoryFootprint();
		if (memory.valid) {
			constexpr double kMb = 1024.0 * 1024.0;
			const auto first = g_firstPrivateBytes != 0 ? g_firstPrivateBytes : (g_firstPrivateBytes = memory.privateBytes);
			const auto previous = g_lastPrivateBytes != 0 ? g_lastPrivateBytes : memory.privateBytes;
			g_lastPrivateBytes = memory.privateBytes;
			const auto thisRebuild = static_cast<double>(static_cast<long long>(memory.privateBytes) - static_cast<long long>(previous)) / kMb;
			const auto sinceFirst = static_cast<double>(static_cast<long long>(memory.privateBytes) - static_cast<long long>(first)) / kMb;
			// 1.5.115: the crash budget turned out to be memory, and the memory is spent per
			// distinct piece the pass has to build, not per rebuild: one piece rebuilt 1826
			// times stayed flat, while the 1973 distinct pieces of a 531 outfit set cost about
			// ten gigabytes. So the piece count and the cost per piece belong on this line.
			const auto distinctPieces = Hooking::CustomSkinPlayer::DistinctNativePieces();
			const auto perPiece = (distinctPieces > 0 && sinceFirst > 0.0) ? sinceFirst / static_cast<double>(distinctPieces) : 0.0;
			SKSE::log::debug(
				"Memory: rebuild #{} {:08X} private {:.1f} MB ({:+.1f} MB this rebuild, {:+.1f} MB since #1), working set {:.1f} MB, peak private {:.1f} MB, {} distinct illusion piece(s) built ({:.1f} MB each), budget {:.1f} MB, {} piece(s) left to the real gear.",
				seq, a_actor->GetFormID(), static_cast<double>(memory.privateBytes) / kMb, thisRebuild, sinceFirst,
				static_cast<double>(memory.workingSet) / kMb, static_cast<double>(memory.peakPrivate) / kMb,
				distinctPieces, perPiece, Hooking::CustomSkinPlayer::BudgetLimitMb(),
				Hooking::CustomSkinPlayer::BudgetGatedPieces());
			// The game starts failing to hand memory back somewhere around three quarters of
			// the machine, and every failure below that shows up as an unrelated null read in
			// the renderer or in a deferred release. Say it once per gigabyte so a log that
			// ends in a crash still shows how far the session had walked into the budget.
			constexpr double kWatchMb = 24000.0;
			const auto privateMb = static_cast<double>(memory.privateBytes) / kMb;
			if (privateMb >= kWatchMb) {
				static int lastBand = 0;
				const auto band = static_cast<int>(privateMb / 1000.0);
				if (band > lastBand) {
					lastBand = band;
					SKSE::log::warn(
						"Memory: private {:.1f} MB with {} distinct illusion piece(s) built. Nothing is leaking per rebuild - this is the engine's model cache growing with every different piece shown. Past about this point the failures a crash log reports are the game running out of memory, not a bug in the rebuild.",
						privateMb, distinctPieces);
				}
			}
		}
	}

	namespace
	{
		// Every press of the random key in the quick picker asks the engine to rebuild
		// the whole biped. Two rebuilds closer together than this leave the model of
		// the first one being torn down while the renderer is still walking it - which
		// is exactly where the crashes reported while pressing the key in a burst land
		// (culling pass on a freed node). One press at a time never reaches the gap, so
		// normal use is unchanged.
		//
		// 1.5.95: the gap is [Debug] RebuildGapMs now, so a crash that only happens
		// while the outfit is switched again and again can be isolated without a new
		// build - raise it and the burst collapses into one rebuild every N ms,
		// set it to 0 and every press rebuilds as before.
		std::chrono::milliseconds RefreshGap()
		{
			return std::chrono::milliseconds(std::clamp(Settings::Get().rebuildGapMs, 0, 5000));
		}

		std::mutex g_refreshMutex;
		RE::FormID g_refreshPendingActor{ 0 };
		std::uint32_t g_refreshCoalesced{ 0 };
		bool g_refreshSeen{ false };
		std::chrono::steady_clock::time_point g_refreshDue{};
		std::chrono::steady_clock::time_point g_refreshLast{};
		// 1.5.99: when a rebuild performed from a recorded wish last ran. The quick
		// picker keeps its own cadence off this stamp (see RecordPendingRefresh).
		std::chrono::steady_clock::time_point g_menuLastEnd{};

		std::atomic<bool> g_pumpQueued{ false };

		bool RefreshPending()
		{
			std::lock_guard lock(g_refreshMutex);
			return g_refreshPendingActor != 0;
		}

		// 1.5.97: the wish recorded when a rebuild is asked for on the game thread
		// but inside a menu render callback. It replaces an older wish (the last
		// press wins) and is due at once - what it waits for is the frame boundary,
		// not a gap, so the pump below performs it at the next task.
		//
		// 1.5.99: the quick picker goes through this path, not through RequestRefresh,
		// so [Debug] RebuildGapMs never throttled a burst of its presses - every one
		// of them became a rebuild at the next frame boundary, 376 of them before the
		// 1.5.98 test took the game down. This path has a cadence of its own now
		// ([Debug] MenuRebuildGapMs): the first press still applies at once, because a
		// single press must not feel delayed, and while the player keeps pressing the
		// biped is rebuilt once per gap. The preview keeps moving that way - waiting
		// for the presses to stop would freeze the picture for as long as they last,
		// which is the whole point of pressing the key. 0 restores one rebuild per press.
		void RecordPendingRefresh(std::uint32_t a_id)
		{
			std::lock_guard lock(g_refreshMutex);
			const auto now = std::chrono::steady_clock::now();
			const auto gap = std::chrono::milliseconds(std::clamp(Settings::Get().menuRebuildGapMs, 0, 5000));
			g_refreshPendingActor = a_id;
			g_refreshDue = now;
			const auto settle = std::chrono::milliseconds(std::clamp(Settings::Get().menuSettleMs, 0, 5000));
			if (settle.count() > 0) {
				// 1.5.104: debounce instead of a cadence. The ceiling of this rebuild path is
				// a few hundred real geometry swaps per actor (a single-piece illusion died at
				// rebuild 568, so it is not the piece count), and a cadence cannot stay under a
				// ceiling while the key keeps being pressed. Each press pushes the due point
				// back, so a burst of any length ends with exactly one rebuild once the presses
				// stop.
				g_refreshDue = now + settle;
				SKSE::log::debug("Custom: the rebuild for {:08X} waits {} ms for the presses to stop.", a_id, settle.count());
			} else if (gap.count() > 0) {
				const auto cadence = g_menuLastEnd + gap;
				if (now < cadence) {
					g_refreshDue = cadence;
					SKSE::log::debug("Custom: the rebuild for {:08X} waits {} ms for the menu cadence.", a_id,
						std::chrono::duration_cast<std::chrono::milliseconds>(cadence - now).count());
				}
			}
			++g_refreshCoalesced;
		}

		// 1.5.96: a wish recorded by RequestRefresh is performed here, on the game thread,
		// once the gap has passed. The task re-arms itself while a wish is still waiting,
		// which is what the old call from the window body used to do - except that one
		// rebuilt the biped on the render thread. At most one task is in flight, so a burst
		// of presses adds no work.
		void PumpPendingRefresh()
		{
			if (g_pumpQueued.exchange(true, std::memory_order_acq_rel)) {
				return;
			}
			auto* tasks = SKSE::GetTaskInterface();
			if (!tasks) {
				g_pumpQueued.store(false, std::memory_order_release);
				return;
			}
			tasks->AddTask([]() {
				g_pumpQueued.store(false, std::memory_order_release);
				if (!IsGameThread() || InFrameCallback()) {
					// 1.5.97: the wish stays; the per-frame poll flushes it from a
					// task that is not inside the menu's render callback.
					return;
				}
				if (GameState::IsLoading()) {
					// A loading screen re-applies the outfit on its own; the wish is not
					// worth a rebuild in the middle of it.
					return;
				}
				FlushDeferredRefresh();
				if (RefreshPending()) {
					PumpPendingRefresh();
				}
			});
		}
	}

	void RequestRefresh(RE::Actor* a_actor)
	{
		if (!a_actor) {
			return;
		}
		const auto now = std::chrono::steady_clock::now();
		bool deferred = false;
		{
			std::lock_guard lock(g_refreshMutex);
			const auto gap = RefreshGap();
			if (!g_refreshSeen || now - g_refreshLast >= gap) {
				g_refreshSeen = true;
				g_refreshLast = now;
				g_refreshPendingActor = 0;
				g_refreshCoalesced = 0;
			} else {
				// Too soon: remember the wish, the pump below performs it once the gap
				// has passed. The last press wins, so nothing the player asked for is lost.
				g_refreshPendingActor = a_actor->GetFormID();
				g_refreshDue = g_refreshLast + gap;
				++g_refreshCoalesced;
				deferred = true;
			}
		}
		if (deferred) {
			PumpPendingRefresh();
			return;
		}
		RefreshActor(a_actor);
	}

	void FlushDeferredRefresh()
	{
		if (!IsGameThread()) {
			// 1.5.96: a call from another thread can only arm the task that performs
			// the rebuild on the game thread.
			PumpPendingRefresh();
			return;
		}
		if (InFrameCallback()) {
			// 1.5.97: called from a window body, i.e. inside the framework's render
			// hook. The rebuild belongs after the frame, so only the task is armed.
			PumpPendingRefresh();
			return;
		}
		if (g_inRefresh) {
			// The pending wish stays for the next frame; rebuilding a biped from inside a
			// rebuild is exactly what froze the game.
			return;
		}
		RE::FormID pending = 0;
		std::uint32_t coalesced = 0;
		{
			std::lock_guard lock(g_refreshMutex);
			if (g_refreshPendingActor == 0 || std::chrono::steady_clock::now() < g_refreshDue) {
				return;
			}
			pending = g_refreshPendingActor;
			coalesced = g_refreshCoalesced;
			g_refreshPendingActor = 0;
			g_refreshCoalesced = 0;
			g_refreshLast = std::chrono::steady_clock::now();
			g_menuLastEnd = g_refreshLast;
		}
		auto* actor = RE::TESForm::LookupByID<RE::Actor>(pending);
		if (!actor) {
			return;
		}
		SKSE::log::debug("Custom: {} rapid outfit change(s) for {:08X} were coalesced into one engine rebuild.", coalesced, pending);
		RefreshActor(actor);
	}

	std::vector<std::string> OutfitNames(bool a_favoritesOnly)
	{
		auto service = outfit_service_get_singleton_ptr();
		std::vector<std::string> result;
		for (const auto& name : service->inner().get_outfit_names(a_favoritesOnly)) {
			result.emplace_back(name);
		}
		return result;
	}

	std::vector<const RE::TESObjectARMO*> WornArmors(RE::Actor* a_actor)
	{
		std::vector<const RE::TESObjectARMO*> result;
		if (!a_actor) {
			return result;
		}
		auto* changes = a_actor->GetInventoryChanges();
		if (!changes) {
			return result;
		}

		class Visitor : public RE::IItemChangeVisitorAugment
		{
		public:
			VisitorReturn Visit(RE::InventoryEntryData* a_data) override
			{
				const auto* form = a_data ? a_data->object : nullptr;
				if (form && form->formType == RE::FormType::Armor) {
					if (auto* armor = skyrim_cast<RE::TESObjectARMO*>(const_cast<RE::TESBoundObject*>(form))) {
						armors.push_back(armor);
					}
				}
				return VisitorReturn::kContinue;
			}

			std::vector<const RE::TESObjectARMO*> armors;

			Visitor()
			{
				armors.reserve(32);
			}
		};

		Visitor visitor;
		RE::InventoryChangesAugments::ExecuteAugmentVisitorOnWorn(changes, &visitor);
		return visitor.armors;
	}

	std::vector<const RE::TESObjectARMO*> CarriedArmors(RE::Actor* a_actor)
	{
		std::vector<const RE::TESObjectARMO*> result;
		if (!a_actor) {
			return result;
		}
		auto* changes = a_actor->GetInventoryChanges();
		if (!changes) {
			return result;
		}

		class Visitor : public RE::IItemChangeVisitorAugment
		{
		public:
			VisitorReturn Visit(RE::InventoryEntryData* a_data) override
			{
				const auto* form = a_data ? a_data->object : nullptr;
				if (form && form->formType == RE::FormType::Armor) {
					if (auto* armor = skyrim_cast<RE::TESObjectARMO*>(const_cast<RE::TESBoundObject*>(form))) {
						armors.push_back(armor);
					}
				}
				return VisitorReturn::kContinue;
			}

			std::vector<const RE::TESObjectARMO*> armors;

			Visitor()
			{
				armors.reserve(32);
			}
		};

		Visitor visitor;
		RE::InventoryChangesAugments::ExecuteAugmentVisitor(changes, &visitor);
		return visitor.armors;
	}

	std::vector<RE::Actor*> ActorsNearPlayer()
	{
		std::vector<RE::Actor*> result;
		auto*                   player = RE::PlayerCharacter::GetSingleton();
		if (!player) {
			return result;
		}
		auto* cell = player->GetParentCell();
		if (!cell) {
			return result;
		}
		for (const auto& ref : cell->GetRuntimeData().references) {
			auto* actor = skyrim_cast<RE::Actor*>(ref.get());
			if (!actor || actor->IsDead()) {
				continue;
			}
			if (!is_form_id_permitted(actor->GetFormID())) {
				continue;
			}
			result.push_back(actor);
		}
		return result;
	}

	// The old MCM toggled the quickslot spell through the SkyOutSysQuickslotManager
	// quest script. Doing it natively keeps the switch working even when the
	// Papyrus manager is not running.
	void ApplyQuickslotSpell()
	{
		auto* player = RE::PlayerCharacter::GetSingleton();
		if (!player) {
			return;
		}
		auto* spell = RE::TESForm::LookupByEditorID<RE::SpellItem>("SkyrimOutfitSystemQuickslotSpell");
		if (!spell) {
			// The record may have been renamed by a translation patch; fall back
			// to the fixed local form id of the shipped esp.
			if (auto* dataHandler = RE::TESDataHandler::GetSingleton()) {
				spell = dataHandler->LookupForm<RE::SpellItem>(0x000182F, "SkyrimOutfitSystem.esp");
			}
		}
		if (!spell) {
			SKSE::log::warn("Quickslots: the SkyrimOutfitSystemQuickslotSpell form was not found; the switch has no effect.");
			return;
		}
		const bool enabled = Settings::Get().quickslotsEnabled;
		const bool known = player->HasSpell(spell);
		if (enabled && !known) {
			player->AddSpell(spell);
			SKSE::log::debug("Quickslots: the Change Outfit power was added to the player.");
		} else if (!enabled && known) {
			player->RemoveSpell(spell);
			SKSE::log::debug("Quickslots: the Change Outfit power was removed from the player.");
		}
	}

	bool CreateOutfitFromWorn(RE::Actor* a_actor, const char* a_name)
	{
		if (!a_actor || !a_name || !*a_name) {
			return false;
		}

		const auto worn = WornArmors(a_actor);
		if (worn.empty()) {
			SKSE::log::warn("CreateOutfitFromWorn: '{}' is wearing no armour.", a_actor->GetDisplayFullName());
			return false;
		}

		auto service = outfit_service_get_mut_singleton_ptr();
		if (!service->inner().modify_outfit(a_name, worn, {}, true)) {
			return false;
		}
		SKSE::log::debug("CreateOutfitFromWorn: '{}' stored as '{}' ({} pieces).", a_actor->GetDisplayFullName(), a_name, worn.size());
		return true;
	}

	std::string PickRandomOutfit(RE::Actor* a_actor, bool a_favoritesOnly)
	{
		if (!a_actor) {
			return {};
		}

		const auto& settings = Settings::Get();

		// Only hold the store lock while copying the candidate list. AssignOutfit
		// below takes the write lock and then refreshes the actor, which can call
		// back into the skinning hooks on the render thread.
		std::string              currentName;
		std::vector<std::string> candidates;
		{
			auto       service = outfit_service_get_singleton_ptr();
			const auto& inner = service->inner();

			const auto* current = inner.current_outfit_ptr(a_actor->GetFormID());
			if (current) {
				currentName = current->name_c();
			}

			// Fills the candidate list. When "favourites only" leaves nothing
			// (for example the single favourite is the outfit that is worn right
			// now) the caller falls back to the complete list, matching the
			// behaviour of the state based random outfits.
			const auto collect = [&](bool a_onlyFavourites, bool a_excludeCurrent) {
				const auto names = inner.get_outfit_names(a_onlyFavourites);
				for (const auto& name : names) {
					std::string candidate(name);
					if (a_excludeCurrent && !currentName.empty() &&
						_stricmp(candidate.c_str(), currentName.c_str()) == 0) {
						continue;
					}
					candidates.push_back(std::move(candidate));
				}
			};

			collect(a_favoritesOnly, settings.randomExcludeCurrent);
			if (candidates.empty() && a_favoritesOnly) {
				collect(false, settings.randomExcludeCurrent);
			}
			if (candidates.empty() && settings.randomExcludeCurrent) {
				// Only one outfit exists and it is the current one: rolling it
				// again is better than silently doing nothing.
				collect(false, false);
			}
		}

		if (candidates.empty()) {
			return {};
		}

		std::uniform_int_distribution<std::size_t> pick(0, candidates.size() - 1);
		const auto& chosen = candidates[pick(Rng())];

		if (!AssignOutfit(a_actor, chosen.c_str())) {
			return {};
		}
		return chosen;
	}

	bool ApplyCurrentStateOutfit(RE::Actor* a_actor)
	{
		if (!a_actor) {
			return false;
		}
		{
			auto service = outfit_service_get_mut_singleton_ptr();
			OutfitSystem::setOutfitUsingState(service->inner(), a_actor);
		}
		RefreshActor(a_actor);
		return true;
	}

	bool AssignOutfit(RE::Actor* a_actor, const char* a_name)
	{
		if (!a_actor) {
			return false;
		}

		std::string previous;
		{
			auto service = outfit_service_get_mut_singleton_ptr();
			auto& inner = service->inner();
			if (const auto* current = inner.current_outfit_ptr(a_actor->GetFormID())) {
				previous = current->name_c().c_str();
			}
			if (a_name && *a_name) {
				if (!inner.has_outfit(a_name)) {
					return false;
				}
				inner.set_outfit_c(a_name, a_actor->GetFormID());
			} else {
				inner.set_outfit_c("", a_actor->GetFormID());
			}
		}

		// Re-wearing the outfit that is already assigned changes nothing in the
		// equip path, so the engine keeps the clones it built earlier and a
		// stale .tri deformation survives. Run the off/on cycle instead of a
		// plain refresh; both passes happen back to back, so the swap is as
		// quick as picking another outfit and never shows the real gear.
		if (!previous.empty() && a_name && previous == a_name &&
			MorphRefresh::RunIllusionCycle(a_actor, "the outfit was re-applied")) {
			return true;
		}

		// RefreshActor drives the AI equip path, which can call straight back
		// into the skinning hooks on the render thread. Never do that with the
		// outfit store lock held.
		// Rate limited on purpose: a burst of presses in the quick picker used to ask
		// the engine for a full rebuild dozens of times a second, and each rebuild
		// destroys the model the previous one still hands to the renderer. The last
		// press wins; the main thread poll performs it once the gap has passed.
		RequestRefresh(a_actor);
		return true;
	}

	std::string RandomOutfit(RE::BSScript::IVirtualMachine* a_registry, std::uint32_t a_stackId, RE::StaticFunctionTag*, RE::Actor* a_actor, bool a_favoritesOnly)
	{
		LogExit exitPrint("RandomOutfit"sv);
		if (SOS::Hotkeys::PowerActionJustHandled()) {
			// The key handler already rolled one when the power's key was pressed;
			// the script that runs after the cast animation must not roll again.
			SKSE::log::debug("RandomOutfit: skipped, the key press already rolled an outfit.");
			return {};
		}
		if (!a_actor) {
			if (a_registry) {
				a_registry->TraceStack("Cannot pick an outfit for a None RE::Actor.", a_stackId, RE::BSScript::IVirtualMachine::Severity::kError);
			}
			return {};
		}
		return PickRandomOutfit(a_actor, a_favoritesOnly);
	}

	std::int32_t GetOutfitCount(RE::BSScript::IVirtualMachine*, std::uint32_t, RE::StaticFunctionTag*)
	{
		auto service = outfit_service_get_singleton_ptr();
		return static_cast<std::int32_t>(service->inner().outfit_count());
	}

	std::string GetOutfitNameByIndex(RE::BSScript::IVirtualMachine*, std::uint32_t, RE::StaticFunctionTag*, std::int32_t a_index, bool a_favoritesOnly)
	{
		const auto names = OutfitNames(a_favoritesOnly);
		if (a_index < 0 || static_cast<std::size_t>(a_index) >= names.size()) {
			return {};
		}
		return names[static_cast<std::size_t>(a_index)];
	}

	std::vector<std::string> SearchOutfits(RE::BSScript::IVirtualMachine*, std::uint32_t, RE::StaticFunctionTag*, std::string a_query, bool a_favoritesOnly)
	{
		const auto needle = CanonicalNA(a_query);
		std::vector<std::string> result;
		for (const auto& name : OutfitNames(a_favoritesOnly)) {
			if (needle.empty() || CanonicalNA(name).find(needle) != std::string::npos) {
				result.push_back(name);
			}
		}
		return result;
	}

	// ---- OutfitSystemData.json (original mod format) -----------------------
	std::string OutfitDataJsonPath()
	{
		return *GetRuntimeDirectory() + "Data\\SKSE\\Plugins\\OutfitSystemData.json";
	}

	bool ExportOutfitsToJson(std::string& a_message)
	{
		const std::string path = OutfitDataJsonPath();
		std::string payload;
		{
			auto service = outfit_service_get_singleton_ptr();
			payload = std::string(service->inner().save_legacy_json_c());
		}

		std::ofstream file(path, std::ios::binary);
		if (!file) {
			a_message = I18n::T("Failed to open config for writing", "无法打开配置文件写入。");
			SKSE::log::error("Export: cannot open {} for writing.", path);
			return false;
		}
		file << payload;
		const bool good = file.good();
		file.close();
		if (!good) {
			a_message = I18n::T("Failed to write config", "写入配置文件失败。");
			SKSE::log::error("Export: writing {} failed.", path);
			return false;
		}
		a_message = std::string(I18n::T("Wrote JSON config to ", "已导出 JSON 配置到 ")) + path;
		SKSE::log::debug("Export: wrote {} bytes to {}.", payload.size(), path);
		return true;
	}

	bool ImportOutfitsFromJson(std::string& a_message)
	{
		const std::string path = OutfitDataJsonPath();
		std::ifstream file(path, std::ios::binary);
		if (!file) {
			a_message = I18n::T("Failed to open config for reading", "无法打开配置文件读取。");
			SKSE::log::error("Import: cannot open {} for reading.", path);
			return false;
		}
		std::stringstream buffer;
		buffer << file.rdbuf();
		if (buffer.bad()) {
			a_message = I18n::T("Failed to read config data", "读取配置文件失败。");
			SKSE::log::error("Import: reading {} failed.", path);
			return false;
		}
		const std::string json = buffer.str();

		bool ok = false;
		{
			auto service = outfit_service_get_mut_singleton_ptr();
			ok = service->inner().replace_with_legacy_json(rust::Str{ json.data(), json.size() }, SKSE::GetSerializationInterface());
		}
		if (!ok) {
			a_message = I18n::T("Failed to parse config data. Invalid syntax.", "无法解析配置数据，语法错误。");
			return false;
		}
		a_message = std::string(I18n::T("Read JSON config from ", "已从以下文件导入 JSON 配置：")) + path;
		SKSE::log::debug("Import: read {} bytes from {}.", json.size(), path);
		return true;
	}

	// ---- quick picker (Papyrus side) ---------------------------------------
	//
	// The "Change Outfit" lesser power calls OpenQuickPicker(). When the menu
	// framework is missing the call reports it instead of silently doing nothing,
	// which is what made the power look dead before.
	bool OpenQuickPicker(RE::BSScript::IVirtualMachine*, std::uint32_t, RE::StaticFunctionTag*)
	{
		if (SOS::Hotkeys::PowerActionJustHandled() && Menu::QuickPickerVisible()) {
			// Opened by the key press itself, before the power finished casting.
			return true;
		}
		if (!Menu::Register()) {
			RE::SendHUDMessage::ShowHUDMessage(I18n::T("Skyrim Outfit System: install SKSE Menu Framework to use the quick outfit picker.", "天际幻化系统：需要安装 SKSE Menu Framework 才能使用快速选择窗口。"), nullptr, false);
			SKSE::log::warn("Quick picker: the SKSE Menu Framework is not available.");
			return false;
		}
		if (!Menu::QuickPickerVisible()) {
			Menu::ShowQuickPicker(true);
		}
		return Menu::QuickPickerVisible();
	}

	void CloseQuickPicker(RE::BSScript::IVirtualMachine*, std::uint32_t, RE::StaticFunctionTag*)
	{
		Menu::ShowQuickPicker(false);
	}

	bool IsQuickPickerVisible(RE::BSScript::IVirtualMachine*, std::uint32_t, RE::StaticFunctionTag*)
	{
		return Menu::QuickPickerVisible();
	}

	bool IsQuickSlotRandom(RE::BSScript::IVirtualMachine*, std::uint32_t, RE::StaticFunctionTag*)
	{
		return Settings::Get().quickslotRandom;
	}

	void SetQuickSlotRandom(RE::BSScript::IVirtualMachine*, std::uint32_t, RE::StaticFunctionTag*, bool a_enabled)
	{
		Settings::Get().quickslotRandom = a_enabled;
		Settings::Get().Save();
		SKSE::log::debug("Quickslot spell: random outfit {}.", a_enabled ? "enabled" : "disabled");
	}
}
