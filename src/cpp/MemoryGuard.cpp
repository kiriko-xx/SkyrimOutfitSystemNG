#include "MemoryGuard.h"

#include "GameState.h"
#include "core/Settings.h"

#include <Windows.h>

#include <atomic>
#include <cstdio>
#include <string>

#include <RE/Skyrim.h>
#include <SKSE/SKSE.h>

namespace SOS::MemoryGuard
{
	namespace
	{
		// The wakeup timer runs every 11 ms; the machine's memory does not need a
		// finer view than this, and GlobalMemoryStatusEx is a syscall.
		constexpr std::uint64_t kCheckIntervalMs = 2000;
		// One save per crossing is enough, but the guard must not turn into a
		// save-per-check while the machine sits above the threshold either.
		constexpr std::uint64_t kMinGapBetweenSavesMs = 60'000;
		// The guard re-arms only after the machine drops this far below the
		// threshold, so a load sitting exactly on it does not flap.
		constexpr int kRearmMargin = 5;

		std::atomic<bool>          g_latched{ false };
		std::atomic<std::uint64_t> g_lastCheckMs{ 0 };
		std::atomic<std::uint64_t> g_lastSaveMs{ 0 };

		std::uint64_t NowMs() noexcept
		{
			return static_cast<std::uint64_t>(::GetTickCount64());
		}

		int ReadLoadPercent() noexcept
		{
			MEMORYSTATUSEX status{};
			status.dwLength = sizeof(status);
			if (!::GlobalMemoryStatusEx(&status)) {
				return -1;
			}
			// dwMemoryLoad is the physical memory in use by the whole machine,
			// this game and every other program included - which is exactly the
			// number the setting names.
			return static_cast<int>(status.dwMemoryLoad);
		}

		std::string SaveName()
		{
			SYSTEMTIME now{};
			::GetLocalTime(&now);
			char buffer[64]{};
			std::snprintf(buffer, sizeof(buffer), "SOS-MemGuard-%04u%02u%02u-%02u%02u%02u",
				static_cast<unsigned>(now.wYear), static_cast<unsigned>(now.wMonth), static_cast<unsigned>(now.wDay),
				static_cast<unsigned>(now.wHour), static_cast<unsigned>(now.wMinute), static_cast<unsigned>(now.wSecond));
			return std::string(buffer);
		}

		// Runs on a game-thread task: writing a save walks the whole world, so it
		// must never happen on the timer thread or inside an armour pass.
		void WriteGuardSave(int a_load, int a_threshold)
		{
			if (GameState::IsLoading()) {
				// A load in progress is not a state to save from; the timer re-arms
				// the guard on its next check.
				g_latched.store(false, std::memory_order_release);
				SKSE::log::debug("MemGuard: the machine was {} % full, but a load is in progress; the guard waits for the next check.", a_load);
				return;
			}
			const auto name = SaveName();
			SKSE::log::warn("MemGuard: the whole machine is {} % full (the guard is set to {} %), so the session is saved as \"{}\" before the illusion's model cache runs the process out of memory. Switch outfits as little as possible and restart the game.",
				a_load, a_threshold, name);
			if (auto* manager = RE::BGSSaveLoadManager::GetSingleton()) {
				manager->Save(name.c_str());
				g_lastSaveMs.store(NowMs(), std::memory_order_release);
			} else {
				SKSE::log::warn("MemGuard: the save manager was not available, so nothing was written; save by hand and restart.");
			}
			RE::DebugMessageBox(
				"SkyrimOutfitSystemNG: the physical memory of this computer is nearly full.\n"
				"A normal save (not a quicksave or an autosave) has been written to the save list.\n"
				"Please save your progress and restart the game soon: the illusion's model cache keeps growing with every new outfit piece, and the game can crash once memory runs out.\n\n"
				"SkyrimOutfitSystemNG：本机物理内存即将占满。已写入一份正式存档（不是快速存档或自动存档）。\n"
				"请保存进度并尽快重启游戏：幻化的模型缓存会随新部件持续增长，内存耗尽时游戏会闪退。");
		}
	}// namespace

	void Tick() noexcept
	{
		try {
			const int threshold = Settings::Get().autoSaveMemoryPercent;
			if (threshold <= 0) {
				// 0 means the player turned the guard off.
				g_latched.store(false, std::memory_order_relaxed);
				return;
			}
			const auto now = NowMs();
			const auto last = g_lastCheckMs.load(std::memory_order_relaxed);
			if (last != 0 && now - last < kCheckIntervalMs) {
				return;
			}
			g_lastCheckMs.store(now, std::memory_order_relaxed);
			const int load = ReadLoadPercent();
			if (load < 0) {
				return;
			}
			if (load < threshold) {
				if (g_latched.load(std::memory_order_relaxed) && load <= threshold - kRearmMargin) {
					g_latched.store(false, std::memory_order_relaxed);
					SKSE::log::debug("MemGuard: the machine dropped back to {} %, the guard is armed again.", load);
				}
				return;
			}
			if (g_latched.load(std::memory_order_relaxed)) {
				return;
			}
			const auto lastSave = g_lastSaveMs.load(std::memory_order_relaxed);
			if (lastSave != 0 && now - lastSave < kMinGapBetweenSavesMs) {
				return;
			}
			if (g_latched.exchange(true, std::memory_order_acq_rel)) {
				return;
			}
			auto* tasks = SKSE::GetTaskInterface();
			if (!tasks) {
				g_latched.store(false, std::memory_order_relaxed);
				SKSE::log::warn("MemGuard: no task interface, so the automatic save was dropped.");
				return;
			}
			tasks->AddTask([load, threshold]() { WriteGuardSave(load, threshold); });
		} catch (...) {
			// The timer callback must never unwind; a failed task allocation simply
			// means the next check tries again.
			g_latched.store(false, std::memory_order_relaxed);
		}
	}

	void Reset() noexcept
	{
		g_latched.store(false, std::memory_order_relaxed);
		g_lastCheckMs.store(0, std::memory_order_relaxed);
	}

	int SampleLoadPercent() noexcept
	{
		return ReadLoadPercent();
	}
}
