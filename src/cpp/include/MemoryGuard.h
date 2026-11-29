#pragma once

#include <cstdint>

// 1.5.93 crash guard. The engine keeps the geometry of every distinct illusion
// piece it builds for the session and never gives it back (about 5 MB per build,
// 12 MB per new piece), so a long session that keeps switching outfits walks the
// process into the tens of gigabytes and dies where the next allocation lands.
// Nothing inside the plugin can release that cache, so the guard is a stop-loss:
// when the whole machine's physical memory is filled past the configured
// percentage, it writes a normal save and tells the player to restart.
namespace SOS::MemoryGuard
{
	// Called from the 11 ms wakeup timer on its own thread. Cheap; it samples the
	// machine at most every two seconds and posts a game-thread task to save.
	void Tick() noexcept;

	// A new game load starts a fresh session: forget the latched state.
	void Reset() noexcept;

	// Physical memory in use by the whole computer, 0-100; -1 when the status
	// cannot be read. The settings page shows this number.
	int SampleLoadPercent() noexcept;
}
