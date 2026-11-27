$ErrorActionPreference = 'Stop'
# Static guard for 1.5.94: the hang probe.
#
# 1.5.93 turned the crash reported while pressing the random key in a burst into a freeze:
# the game stops answering (no crash box, only the task manager kills it) after a few dozen
# presses. The player log proves the game thread stopped consuming its task and UI queues at
# 01:02:16 while the Win32 timer thread kept logging the probe heartbeat, and the last step on
# the main thread was inside an engine call. A frozen game cannot log, so 1.5.94 leaves the name
# of every long step behind in a few atomics and lets the timer thread report the one that never
# ended. It also refuses a rebuild asked for from inside a rebuild, which is the shape a burst
# produces: the skinning pass that runs during UpdateEquipment asks for another rebuild.
$root = (Resolve-Path (Join-Path $PSScriptRoot '..')).Path
$failures = 0

function Read-RepoFile([string]$relative) {
    $path = Join-Path $root $relative
    if (-not (Test-Path $path)) { throw "missing $relative" }
    return (Get-Content -Raw -LiteralPath $path)
}

function Assert-Contains([string]$text, [string]$needle, [string]$label) {
    if ($text.Contains($needle)) { return }
    Write-Output "FAIL $label (missing: $needle)"
    $script:failures++
}

function Assert-Absent([string]$text, [string]$needle, [string]$label) {
    if (-not $text.Contains($needle)) { return }
    Write-Output "FAIL $label (unexpected: $needle)"
    $script:failures++
}

function Assert-Order([string]$text, [string]$first, [string]$second, [string]$label) {
    $a = $text.IndexOf($first)
    $b = $text.IndexOf($second, [Math]::Max($a, 0))
    if ($a -ge 0 -and $b -gt $a) { return }
    Write-Output "FAIL $label (expected \"$first\" before \"$second\")"
    $script:failures++
}

$header = Read-RepoFile 'src/cpp/include/MorphRefresh.h'
Assert-Contains $header 'void NoteStep(const char* a_what);' 'the step marker is declared'
Assert-Contains $header 'void ClearStep();' 'clearing the step is declared'
Assert-Contains $header 'struct StepScope' 'the RAII step scope is declared'
Assert-Contains $header 'explicit StepScope(const char* a_what) { NoteStep(a_what); }' 'the scope marks its step on entry'
Assert-Contains $header '~StepScope() { ClearStep(); }' 'the scope clears its step on every exit path'

$morph = Read-RepoFile 'src/cpp/MorphRefresh.cpp'
Assert-Contains $morph 'std::atomic<const char*> g_stepName{ nullptr };' 'the step name is an atomic the timer thread can read'
Assert-Contains $morph 'std::atomic<std::int64_t> g_stepSinceMs{ 0 };' 'the step start is recorded'
Assert-Contains $morph 'std::atomic<DWORD> g_stepThread{ 0 };' 'the thread that entered the step is recorded'
Assert-Contains $morph 'std::atomic<bool> g_stepReported{ false };' 'one report per stuck step'
Assert-Contains $morph 'inline constexpr std::int64_t kStepStuckMs = 4000;' 'a step is stuck after four seconds'
Assert-Contains $morph 'inline constexpr std::int64_t kStepSlowMs = 250;' 'slow steps worth a debug line'
Assert-Contains $morph 'void ReportStuckStep()' 'the watchdog exists'
Assert-Contains $morph 'if (elapsed < kStepStuckMs || g_stepReported.exchange(true, std::memory_order_relaxed)) {' 'the watchdog reports each stuck step once'
Assert-Contains $morph 'has been inside '{}' for {} ms without coming back' 'the report names the step and how long it has been stuck'
Assert-Contains $morph 'The bake task is {}, the poll is {} and the UI queue still holds a task: {}.' 'the report carries the queue states'
Assert-Contains $morph 'morphPush::g_taskQueued.load(std::memory_order_relaxed) ? "queued" : "clear"' 'the bake task flag is reported'
Assert-Contains $morph 'g_pollPending ? "pending" : "clear"' 'the poll flag is reported'
Assert-Contains $morph 'g_uiQueueProbe.pending.load(std::memory_order_relaxed) ? "yes" : "no"' 'the UI queue flag is reported'
Assert-Contains $morph 'MorphRefresh: '{}' took {} ms on thread {}.' 'slow steps are logged when they end'
Assert-Order $morph 'void Tick()' 'ReportStuckStep();' 'Tick runs the watchdog'
Assert-Order $morph 'void Tick()' 'if (GameState::IsLoading()) {' 'Tick still short-circuits while loading'
Assert-Contains $morph 'if (GameState::IsLoading()) {' 'the loading guard is kept'

# every main-thread step of the poll and of the bake task is named
foreach ($step in @(
    'poll: hair tint diagnostics',
    'poll: hair tint recovery',
    'poll: provider retry',
    'poll: race menu slider',
    'poll: morph providers',
    'poll: pending bake',
    'bake: pending bake',
    'bake: engine rebuild'
    )) {
    Assert-Contains $morph ('StepScope step("' + $step + '");') ("the step " + $step + " is named")
}

$features = Read-RepoFile 'src/cpp/NGFeatures.cpp'
Assert-Contains $features 'thread_local bool g_inRefresh{ false };' 'the rebuild re-entrancy guard exists'
Assert-Contains $features 'MorphRefresh::NoteStep("engine rebuild (SetEquipFlag + UpdateEquipment)");' 'the engine rebuild is a named step'
Assert-Contains $features 'MorphRefresh::ClearStep();' 'the rebuild clears its step even when it throws'
Assert-Contains $features 'a rebuild asked for from inside one was skipped for {:08X}.' 'an inner rebuild is dropped and logged'
Assert-Order $features 'void RefreshActor(RE::Actor* a_actor)' 'if (g_inRefresh) {' 'the guard is the first thing RefreshActor checks'
Assert-Order $features 'if (g_inRefresh) {' 'struct Guard' 'an inner rebuild returns before the engine call'
Assert-Order $features 'MorphRefresh::NoteStep("engine rebuild (SetEquipFlag + UpdateEquipment)");' '::OutfitSystem::refreshArmorFor(a_actor);' 'the engine call happens after the step is named'
Assert-Order $features 'void FlushDeferredRefresh()' 'if (g_inRefresh) {' 'the deferred flush refuses to rebuild from inside a rebuild'
Assert-Order $features 'if (g_inRefresh) {' 'std::lock_guard lock(g_refreshMutex);' 'the flush keeps the pending wish for the next frame'

$version = Read-RepoFile 'src/cpp/include/version.h'
if ($version -notmatch 'VERSION_PATCH (\d+)' -or [int]$Matches[1] -lt 94) {
    Write-Output "FAIL the plugin version is at least 1.5.94"
    $failures++
}

if ($failures -gt 0) {
    Write-Output "HANG_PROBE_FAILED $failures"
    exit 1
}
Write-Output 'HANG_PROBE_OK'
