$ErrorActionPreference = 'Stop'
# Static guard for what 1.5.93 does about the crashes reported while pressing the random key in
# the quick picker in a burst (dozens to hundreds of presses, then a crash on leaving the menu).
#
# Four crash logs were read. They die in three unrelated subsystems (light culling, the
# allocator, combat pathing) and no frame of any of them is inside this plugin, but all of them
# walk a node that has already been freed. The only two things this plugin does at the speed of
# the key are: asking the engine to rebuild the whole biped on every press, and releasing the
# clones of slots that leave the display set. 1.5.93 therefore
#   1) rate limits the rebuild - the last press wins, the queue is pumped once a frame and from
#      the picker itself, so a burst is coalesced instead of rebuilding dozens of times a second;
#   2) refuses to release a clone another slot still points at (shared ModelDB entries), because
#      that is a use after free for whatever the renderer kept for that node.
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

function Get-Block([string]$text, [string]$startMarker, [string]$endMarker) {
    $start = $text.IndexOf($startMarker)
    if ($start -lt 0) { throw "start marker not found: $startMarker" }
    $end = $text.IndexOf($endMarker, $start)
    if ($end -lt 0) { throw "end marker not found after start: $endMarker" }
    return $text.Substring($start, $end - $start)
}

# 1) the engine rebuild is rate limited, and the last press is never lost
$header = Read-RepoFile 'src/cpp/include/NGFeatures.h'
Assert-Contains $header 'void RequestRefresh(RE::Actor* a_actor);' 'the rate limited refresh is declared'
Assert-Contains $header 'void FlushDeferredRefresh();' 'the deferred flush is declared'

$features = Read-RepoFile 'src/cpp/NGFeatures.cpp'
Assert-Contains $features '#include <chrono>' 'the gap is expressed in time'
# 1.5.95: the gap is a setting ([Debug] RebuildGapMs) instead of a constant, so a crash that
# only happens while the outfit is switched in a burst can be isolated in the ini: raising it
# merges a burst into one rebuild every N ms, 0 rebuilds on every press again.
Assert-Contains $features 'std::chrono::milliseconds RefreshGap()' 'the rebuild gap is read through one helper'
Assert-Contains $features 'Settings::Get().rebuildGapMs' 'the rebuild gap comes from the ini'
$settings = Read-RepoFile 'src/core/Settings.h'
Assert-Contains $settings 'int rebuildGapMs{ 90 };' 'the default rebuild gap is 90 ms'
$settingsCpp = Read-RepoFile 'src/core/Settings.cpp'
Assert-Contains $settingsCpp 'ini.GetLongValue("Debug", "RebuildGapMs", rebuildGapMs)' 'the gap is read from [Debug] RebuildGapMs'
Assert-Contains $settingsCpp 'ini.SetLongValue("Debug", "RebuildGapMs", rebuildGapMs)' 'the gap is written back to the ini'
Assert-Contains $features 'g_refreshPendingActor = a_actor->GetFormID();' 'a press inside the gap remembers which actor to rebuild'
Assert-Contains $features 'g_refreshDue = g_refreshLast + gap;' 'the deferred rebuild is due when the gap has passed'
Assert-Contains $features 'RE::TESForm::LookupByID<RE::Actor>(pending)' 'the deferred rebuild resolves the actor again instead of holding a pointer'
Assert-Contains $features 'were coalesced into one engine rebuild' 'a coalesced burst is visible in the log'

$assign = Get-Block $features 'bool AssignOutfit(RE::Actor* a_actor, const char* a_name)' 'std::string RandomOutfit('
Assert-Contains $assign 'RequestRefresh(a_actor);' 'assigning an outfit goes through the rate limited refresh'
Assert-Absent $assign 'RefreshActor(a_actor);' 'assigning an outfit does not rebuild the biped on every press'

# 2) the queue is pumped once a frame and also while the picker window is open
$morph = Read-RepoFile 'src/cpp/MorphRefresh.cpp'
Assert-Contains $morph 'SOS::Features::FlushDeferredRefresh();' 'the frame poll pumps the deferred rebuild'
if ($morph.IndexOf('DrainPending();') -gt $morph.IndexOf('SOS::Features::FlushDeferredRefresh();')) {
    Write-Output 'FAIL the flush belongs to the same main thread task as the rest of the poll'
    $failures++
}

$menu = Read-RepoFile 'src/cpp/MenuUI.cpp'
$pickerBody = Get-Block $menu 'void RenderQuickPickerBody()' 'void RenderQuickPicker()'
Assert-Contains $pickerBody 'SOS::Features::FlushDeferredRefresh();' 'the open picker pumps the deferred rebuild itself'

# 3) a clone that another slot still uses is never released
$patches = Read-RepoFile 'src/cpp/hooking/Patches.cpp'
Assert-Contains $patches 'bool CloneSharedWithOtherSlot(const RE::BipedAnim* a_anim, std::uint32_t a_bit)' 'there is one helper that answers whether a clone is shared'
Assert-Contains $patches 'if (a_anim->objects[other].partClone.get() == clone) return true;' 'the other third person slots are checked'
Assert-Contains $patches 'if (a_anim->bufferedObjects[other].partClone.get() == clone) return true;' 'the buffered (first person) slots are checked too'
Assert-Contains $patches 'if (CloneSharedWithOtherSlot(anim, bit)) {' 'the stale slot loop asks before it releases anything'
Assert-Contains $patches 'still share their clone with another slot' 'a skipped release is visible in the log'

$guardAt = $patches.IndexOf('if (CloneSharedWithOtherSlot(anim, bit)) {')
$releaseAt = $patches.IndexOf('RE::BipedAnimAugments::ClearBipedPart(anim, &anim->objects[bit], true, 0);')
if ($guardAt -lt 0 -or $releaseAt -lt 0 -or $guardAt -gt $releaseAt) {
    Write-Output 'FAIL the shared clone check has to run before the clone is released'
    $failures++
}

# 4) 1.5.96/1.5.97: an engine rebuild never runs off the game thread, and never from inside the
# menu framework's render callback. 1.5.96 only checked the thread, and the 1.5.96 test crashed
# anyway: the framework draws our windows from its render hook, still on the game thread, so the
# thread gate never fired (0 occurrences of its log line in the test log). 1.5.97 marks every
# window body instead, and a rebuild asked for from inside a mark only records a wish that the
# game-thread pump performs after the frame.
$refresh = Get-Block $features 'void RefreshActor(RE::Actor* a_actor)' 'if (g_inRefresh) {'
Assert-Contains $features 'bool IsGameThread()' 'the rebuild can tell which thread it is on'
Assert-Contains $refresh 'if (!IsGameThread()) {' 'the rebuild refuses to run off the game thread'
Assert-Contains $refresh 'RunOnGameThread([id]() {' 'such a rebuild is handed to the main thread'
Assert-Contains $refresh 'if (InFrameCallback()) {' 'the rebuild refuses to run inside a menu render callback'
Assert-Contains $refresh 'RecordPendingRefresh(id);' 'a rebuild asked for inside a callback becomes a wish'
Assert-Contains $features 'thread_local int g_frameCallbackDepth{ 0 };' 'the callback marker is per thread'
Assert-Contains $features 'bool InFrameCallback()' 'there is one query for the marker'
Assert-Contains $features 'void RecordPendingRefresh(std::uint32_t a_id)' 'the wish is recorded in one place'
Assert-Contains $features 'void PumpPendingRefresh()' 'a deferred wish has a main thread pump'
$flush = Get-Block $features 'void FlushDeferredRefresh()' 'std::vector<std::string> OutfitNames'
Assert-Contains $flush 'if (InFrameCallback()) {' 'the flush refuses to rebuild inside a callback too'
Assert-Contains $flush 'PumpPendingRefresh();' 'the flush only arms the task when it cannot run in place'
Assert-Contains $features 'g_pumpQueued.exchange(true' 'at most one pump task is in flight'
$markers = ([regex]::Matches($menu, 'const Features::ScopedFrameCallback frameCallback;')).Count
if ($markers -lt 6) {
    Write-Output "FAIL every menu window body is marked as a render callback (found $markers of 6)"
    $failures++
}

# 4b) 1.5.98: three test rounds (1.5.96 thread gate, 1.5.97 frame boundary, 1.5.97 with SMP off)
# all still die, and the SMP-off round dies in the allocator - an illegal free inside the engine's
# own geometry teardown. So the question is no longer who rebuilt the biped but who owns the clones
# that teardown walks over, and 1.5.98 answers it by reading the biped back instead of guessing:
#  - every clone reachable from more than one place (another slot, or the buffered mirror), which
#    is why 1.5.93 refuses to release such a clone;
#  - how many clones are still the very pointers the previous rebuild left behind. A clone that
#    survives a rebuild was never released, so the teardown that finally touches it is freeing a
#    node it does not own - the shape of the SMP-off crash.
$patchesHpp = Read-RepoFile 'src/cpp/include/hooking/Patches.hpp'
Assert-Contains $patchesHpp 'void AuditBipeds(RE::Actor* a_actor, unsigned a_seq);' 'the audit is declared where the hooks live'
$audit = Get-Block $patches 'void AuditBipeds(RE::Actor* a_actor, unsigned a_seq) {' 'void ForgetActor(RE::FormID a_actor) {'
Assert-Contains $patches 'BipedSnapshot g_lastBipedSnapshot[2];' 'the audit keeps the previous rebuild to compare against'
Assert-Contains $audit 'still the previous pointer' 'the audit reports clones the rebuild did not replace'
Assert-Contains $audit 'is reachable from {} place(s): {}.' 'the audit names every clone reachable from several slots'
Assert-Contains $audit 'previous = now;' 'the audit remembers this rebuild for the next one'
Assert-Contains $features 'Hooking::CustomSkinPlayer::AuditBipeds(a_actor, static_cast<unsigned>(seq));' 'the rebuild runs the audit'
$auditCallAt = $features.IndexOf('Hooking::CustomSkinPlayer::AuditBipeds(a_actor, static_cast<unsigned>(seq));')
$auditAppliesAt = $features.IndexOf('::OutfitSystem::refreshArmorFor(a_actor);')
if ($auditCallAt -lt 0 -or $auditAppliesAt -lt 0 -or $auditCallAt -lt $auditAppliesAt) {
    Write-Output 'FAIL the audit has to read the biped after the engine rebuilt it, not before'
    $failures++
}

# 4c) 1.5.99: the audit cleared the clones (kept is 0 in every round, no clone is reachable from
# two places), and turning ProceduralArmorDamage off - i.e. not writing the real item back over the
# clone - still crashed at the same site. So two knobs, both read from the ini:
#  - [Debug] MenuRebuildGapMs: the quick picker asks for its rebuild from inside the render callback,
#    which is the path that never went through RebuildGapMs - its 376 rebuilds are what the 1.5.98
#    test died of. The path now keeps a cadence of its own: the first press applies at once, and while
#    the player keeps pressing the biped is rebuilt once per gap, so the preview keeps moving instead
#    of freezing until the presses stop (which is what the feature is for). 0 = one rebuild per press.
#  - [Debug] PureEngineRebuild: hide nothing, attach nothing, keep rebuilding with the real gear.
#    That is the control which separates "repeated real rebuilds" from "the clones we attach".
$settingsH = Read-RepoFile 'src/core/Settings.h'
Assert-Contains $settingsH 'int menuRebuildGapMs{ 400 };' 'the quick picker cadence is a setting with a real default'
Assert-Contains $settingsH 'bool pureEngineRebuild{ false };' 'the diagnostic rebuild mode is off by default'
$settingsCpp = Read-RepoFile 'src/core/Settings.cpp'
Assert-Contains $settingsCpp 'ini.GetLongValue("Debug", "MenuRebuildGapMs", menuRebuildGapMs)' 'the picker cadence is read from the ini'
Assert-Contains $settingsCpp 'ini.GetBoolValue("Debug", "PureEngineRebuild", pureEngineRebuild)' 'the diagnostic mode is read from the ini'
Assert-Contains $settingsCpp 'ini.SetLongValue("Debug", "MenuRebuildGapMs", menuRebuildGapMs)' 'the picker cadence is written back to the ini'
# The definition and the forward declaration share their first line, so the assertions below read
# the file as a whole; every one of these strings only exists inside RecordPendingRefresh.
Assert-Contains $features 'Settings::Get().menuRebuildGapMs' 'the wish recorded by the quick picker honours its cadence'
Assert-Contains $features 'const auto cadence = g_menuLastEnd + gap;' 'a press inside the cadence waits for the next slot instead of rebuilding'
Assert-Contains $features 'g_refreshDue = now;' 'the first press is not delayed'
Assert-Contains $features 'waits {} ms for the menu cadence' 'a press held back by the cadence is visible in the log'
Assert-Absent $features 'applyIdleDelayMs' 'the idle debounce that froze the preview during a burst is gone'
Assert-Contains $features 'g_menuLastEnd = g_refreshLast;' 'the cadence follows the rebuild that actually ran'
if (($patches -split 'SOS::Settings::Get\(\).pureEngineRebuild').Count - 1 -lt 2) {
    Write-Output 'FAIL the diagnostic mode has to gate both the hiding and the attach'
    $failures++
}

# 4d) 1.5.100/1.5.101: 1.5.99 ruled the rebuilds themselves out (1888 substitutions-free rebuilds
# at 1 ms average with the game alive; the rounds that replace geometry die after 300-686 of them).
# 1.5.100 then held every clone a rebuild left behind, forever: the crash stopped, but the game
# leaked one model set per rebuild (13 GB, then 14 GB) and a single rebuild stretched from 124 ms
# to 99 s until the machine froze. So the freed nodes are the biped's clones, and a hold has to be
# bounded. 1.5.101 keeps only the set the rebuild is about to displace, for [Debug] HoldDisplacedMs,
# and releases it afterwards - 1024 clones at most.
Assert-Contains $settingsH 'int holdDisplacedMs{ 0 };' 'the displaced-hold window is off by default'
Assert-Contains $settingsCpp 'ini.GetLongValue("Debug", "HoldDisplacedMs", holdDisplacedMs)' 'the window is read from the ini'
Assert-Contains $settingsCpp 'ini.SetLongValue("Debug", "HoldDisplacedMs", holdDisplacedMs)' 'the window is written back to the ini'
Assert-Contains $patchesHpp 'void HoldDisplacedClones(RE::Actor* a_actor, unsigned a_seq);' 'the hold probe is declared where the hooks live'
$hold = Get-Block $patches 'void HoldDisplacedClones(RE::Actor* a_actor, unsigned a_seq) {' 'void ForgetActor(RE::FormID a_actor) {'
Assert-Contains $hold 'const int window = std::clamp(SOS::Settings::Get().holdDisplacedMs, 0, 60000);' 'the hold probe only acts inside the configured window'
Assert-Contains $hold 'now - g_displacedBatches.front().takenMs >= window' 'a batch is released once its window has passed'
Assert-Contains $hold '&anim->objects[bit].partClone,' 'the display set clones are held'
Assert-Contains $hold '&anim->bufferedObjects[bit].partClone,' 'the buffered (first person) clones are held too'
Assert-Contains $hold 'batch.clones.push_back(*slot);' 'the copy is what keeps the node alive'
Assert-Contains $hold 'kept {} displaced clone reference(s) for {} ms' 'the hold probe is visible in the log'
Assert-Contains $patches 'kMaxDisplacedClones = 1024' 'the hold is capped so it cannot become the 1.5.100 leak again'
Assert-Contains $hold 'released {} displaced clone reference(s) ({} ms window)' 'a release is visible in the log'
Assert-Absent $patches 'g_heldClones' 'the unbounded hold that froze 1.5.100 is gone'
$holdCallAt = $features.IndexOf('Hooking::CustomSkinPlayer::HoldDisplacedClones(a_actor, static_cast<unsigned>(seq));')
$applyAt = $features.IndexOf('::OutfitSystem::refreshArmorFor(a_actor);')
if ($holdCallAt -lt 0) {
    Write-Output 'FAIL the rebuild never takes the displaced set'
    $failures++
} elseif ($applyAt -lt 0 -or $holdCallAt -gt $applyAt) {
    Write-Output 'FAIL the displaced set has to be taken before the rebuild that loses it'
    $failures++
}

# 4e) 1.5.102: the displaced set is the biped as it stood *before* the rebuild, but the crash is
# inside the rebuild: the attach writes over the model the slot holds at that moment, and that
# node belongs to the merged skeleton SMP is walking in the same pass. So the piece about to be
# attached has its current slots held too, in the same bounded batch.
Assert-Contains $patchesHpp 'void HoldReplacedClones(RE::Actor* a_actor, const RE::TESObjectARMO* a_armor);' 'the replaced-clone hold is declared where the hooks live'
$replaced = Get-Block $patches 'void HoldReplacedClones(RE::Actor* a_actor, const RE::TESObjectARMO* a_armor) {' 'void ForgetActor(RE::FormID a_actor) {'
Assert-Contains $replaced 'if (g_displacedBatches.empty()) return;' 'the replacement hold only acts while a rebuild is holding'
Assert-Contains $replaced 'const auto mask = a_armor->GetSlotMask().underlying();' 'only the slots the piece occupies are taken'
Assert-Contains $replaced 'g_displacedBatches.back().clones.push_back(*slot);' 'the replaced clone joins the batch that is already alive'
Assert-Contains $replaced '&anim->objects[bit].partClone,' 'the display set clone of the slot is taken'
Assert-Contains $replaced '&anim->bufferedObjects[bit].partClone,' 'the buffered (first person) clone of the slot is taken too'
Assert-Contains $replaced 'TrimDisplacedToCap();' 'the replacement hold obeys the same cap'
Assert-Contains $replaced 'kept {} clone(s) the pass was about to replace for {:08X}.' 'a replacement hold is visible in the log'
Assert-Contains $patches 'g_displacedHeld.erase(clone.get());' 'a released batch forgets its clones, so a later rebuild can hold them again'
$replacedCallAt = $patches.IndexOf('HoldReplacedClones(actor, armor);')
$attachAt = $patches.IndexOf('RE::TESObjectARMOAugments::ApplyArmorAddon(armor, race, actorWeightModel, isFemale);')
if ($replacedCallAt -lt 0) {
    Write-Output 'FAIL the attach never holds the clone it replaces'
    $failures++
} elseif ($attachAt -lt 0 -or $replacedCallAt -gt $attachAt) {
    Write-Output 'FAIL the clone has to be held before the attach replaces it'
    $failures++
}

# 4f) 1.5.103: the crash that survived 1.5.102 is in the teardown of the very clones the attach
# creates. So the attach's own output is held for the window as well, which keeps the next
# rebuild from destroying a node a reader may still be walking.
Assert-Contains $patchesHpp 'void HoldAttachedClones(RE::Actor* a_actor, const RE::TESObjectARMO* a_armor);' 'the attached-clone hold is declared where the hooks live'
$attached = Get-Block $patches 'void HoldAttachedClones(RE::Actor* a_actor, const RE::TESObjectARMO* a_armor) {' 'void ForgetActor(RE::FormID a_actor) {'
Assert-Contains $attached 'if (g_displacedBatches.empty()) return;' 'the attached hold only acts while a rebuild is holding'
Assert-Contains $attached 'const auto mask = a_armor->GetSlotMask().underlying();' 'only the slots the piece occupies are taken'
Assert-Contains $attached 'if (!g_displacedHeld.insert(slot->get()).second) continue;' 'a clone is held once, not once per rebuild'
Assert-Contains $attached 'g_displacedBatches.back().clones.push_back(*slot);' 'the attached clone joins the batch that is already alive'
Assert-Contains $attached 'TrimDisplacedToCap();' 'the attached hold obeys the same cap'
Assert-Contains $attached 'kept {} clone(s) the pass just attached for {:08X}.' 'an attached hold is visible in the log'
$attachedCallAt = $patches.IndexOf('HoldAttachedClones(actor, armor);')
$slotLogAt = $patches.IndexOf('LogSlotState(actor, actorWeightModel, armor, bit);')
if ($attachedCallAt -lt 0) {
    Write-Output 'FAIL the attach never holds the clone it just created'
    $failures++
} elseif ($slotLogAt -lt 0 -or $attachedCallAt -lt $slotLogAt) {
    Write-Output 'FAIL the attached clone can only be held after the attach ran'
    $failures++
}

# 4g) 1.5.104: 1.5.99-1.5.103 measured the ceiling of this rebuild path - 118-809 real geometry
# swaps always ended in the engine's release queue or allocator, and a single-piece illusion died at
# rebuild 568, so the damage counts rebuilds and not pieces. A cadence cannot stay under a ceiling
# while the key is held, so the quick picker debounces: every press pushes the rebuild back and a
# burst of any length ends with one rebuild once the presses stop.
$settingsH = Read-RepoFile 'src/core/Settings.h'
$settingsCpp = Read-RepoFile 'src/core/Settings.cpp'
Assert-Contains $settingsH 'int menuSettleMs{ 350 };' 'the settle window is a setting'
Assert-Contains $settingsCpp '"Debug", "MenuSettleMs"' 'the settle window is read from the ini'
Assert-Contains $settingsCpp 'ini.SetLongValue("Debug", "MenuSettleMs", menuSettleMs);' 'the settle window is written back to the ini'
Assert-Contains $features 'const auto settle = std::chrono::milliseconds(std::clamp(Settings::Get().menuSettleMs, 0, 5000));' 'the menu path reads the settle window'
Assert-Contains $features 'g_refreshDue = now + settle;' 'every press pushes the rebuild back'
Assert-Contains $features 'waits {} ms for the presses to stop.' 'the debounce is visible in the log'
Assert-Contains $features '} else if (gap.count() > 0) {' 'the old cadence stays available behind MenuSettleMs=0'
$settleAt = $features.IndexOf('g_refreshDue = now + settle;')
$cadenceAt = $features.IndexOf('const auto cadence = g_menuLastEnd + gap;')
if ($settleAt -lt 0) {
    Write-Output 'FAIL the menu path never debounces'
    $failures++
} elseif ($cadenceAt -lt 0 -or $settleAt -gt $cadenceAt) {
    Write-Output 'FAIL the settle window has to be decided before the cadence branch'
    $failures++
}

# 4h) 1.5.105: every other variable has been measured, so the footprint around each rebuild is
# printed. A rebuild that replaces no geometry costs 1-3 ms and never crashed (1888 / 2035 / 2700
# of them); one that swaps a model costs 96-450 ms and crashed after 61-809. If a leak is what
# accumulates, "+ this rebuild" stays positive and "since #1" climbs with the rebuild number.
Assert-Contains $features 'struct MemoryFootprint' 'the per-rebuild footprint is measured, not guessed'
Assert-Contains $features 'K32GetProcessMemoryInfo' 'the footprint comes from the process counters'
Assert-Contains $features 'private {:.1f} MB ({:+.1f} MB this rebuild, {:+.1f} MB since #1)' 'the rebuild cost and the memory it kept are printed together'
Assert-Contains $features 'PROCESS_MEMORY_COUNTERS_EX counters{};' 'private commit is read, not only the working set'
$memoryAt = $features.IndexOf('const auto memory = ReadMemoryFootprint();')
$finishedAt = $features.IndexOf('after {} ms.", seq, a_actor->GetFormID(), endedMs - startedMs);')
if ($memoryAt -lt 0) {
    Write-Output 'FAIL the rebuild never reports its footprint'
    $failures++
} elseif ($finishedAt -lt 0 -or $memoryAt -lt $finishedAt) {
    Write-Output 'FAIL the footprint has to be read after the rebuild returned'
    $failures++
}

# 4i) 1.5.106: 1.5.105 showed the process memory wanders (21.0-25.6 GB, 194 of 824 rebuilds gave
# memory back), so a leak is not what breaks the engine. The harmless runs (1888 pure rebuilds,
# 2035 empty outfits) never call ApplyArmorAddon from inside the worn pass; the crashing ones do,
# and they tear out the part the engine had just built for that slot. This probe records, per piece,
# whether the slot was already occupied when the illusion took it over.
$patches = Read-RepoFile 'src/cpp/hooking/Patches.cpp'
Assert-Contains $patches 'void ProbePreoccupancy(RE::Actor* a_actor, RE::ActorWeightModel* a_model, const RE::TESObjectARMO* a_armor, const std::array<const RE::TESForm*, 32>& a_wornBySlot)' 'the slot is inspected before the illusion takes it over'
Assert-Contains $patches 'g_probeBuiltSlots += built;' 'the probe counts what the engine already built'
Assert-Contains $patches 'replaces {} slot(s) the engine had already built' 'the probe reports whether the engine owned the slot'
Assert-Contains $patches 'piece(s) replaced so far; {} slot(s) were already built by the engine' 'the probe totals the run'
$probeAt = $patches.IndexOf('ProbePreoccupancy(actor, actorWeightModel, armor, wornBySlot);')
$applyAt = $patches.IndexOf('RE::TESObjectARMOAugments::ApplyArmorAddon(armor, race, actorWeightModel, isFemale);')
if ($probeAt -lt 0) {
    Write-Output 'FAIL the illusion is attached without looking at the slot first'
    $failures++
} elseif ($applyAt -lt 0 -or $probeAt -gt $applyAt) {
    Write-Output 'FAIL the slot has to be read before ApplyArmorAddon replaces it'
    $failures++
}

# 4j) 1.5.107: 1.5.106 showed the slots taken over are the skin pieces the engine built and that
# the pass has already returned, so the replacement happens after the fact. What is still open is
# the fate of the displaced clone: 1.5.100 held every one of them and stopped the crash, so this
# probe reads the reference count before and after the replacement and asks whether a node tree
# still reaches it. Detach-then-release and refresh-the-consumers are different fixes.
Assert-Contains $patches 'void ProbeSlotOwnershipBefore(RE::Actor* a_actor, RE::ActorWeightModel* a_model, const RE::TESObjectARMO* a_armor)' 'the displaced clone is identified before the illusion replaces it'
Assert-Contains $patches 'void ProbeSlotOwnershipAfter(RE::Actor* a_actor, RE::ActorWeightModel* a_model, const RE::TESObjectARMO* a_armor)' 'the displaced clone is read back after the replacement'
Assert-Contains $patches 'snapshot.ref[bit] = clone->GetRefCount();' 'the probe reads the reference count the engine gave the clone'
Assert-Contains $patches 'displaced clone 0x{:X}: ref {} -> {}' 'the probe reports whether the count fell to zero'
Assert-Contains $patches 'if (after == 0) ++g_ownerReleased;' 'the probe counts the clones that were released'
Assert-Contains $patches 'if (found[bit]) ++g_ownerStillInTree;' 'the probe counts the clones a node tree still reaches'
Assert-Contains $patches 'outlived the tree.' 'the probe totals the run'
$ownerBeforeAt = $patches.IndexOf('ProbeSlotOwnershipBefore(actor, actorWeightModel, armor);')
$ownerAfterAt = $patches.IndexOf('ProbeSlotOwnershipAfter(actor, actorWeightModel, armor);')
if ($ownerBeforeAt -lt 0) {
    Write-Output 'FAIL the illusion replaces a clone without recording it first'
    $failures++
} elseif ($applyAt -lt 0 -or $ownerBeforeAt -gt $applyAt) {
    Write-Output 'FAIL the displaced clone has to be recorded before ApplyArmorAddon runs'
    $failures++
} elseif ($ownerAfterAt -lt 0 -or $ownerAfterAt -lt $applyAt) {
    Write-Output 'FAIL the reference count has to be read back after ApplyArmorAddon returned'
    $failures++
}

# 4k) 1.5.108: 1.5.107 measured where the clones actually live - at the moment ApplyArmorAddon
# is called the slot holds no geometry at all (6777 of 6777 slot lines read "clone 0"), and the
# clones appear afterwards, 3 to 4 per biped at the end of each rebuild. So 1.5.101-1.5.103 held
# nothing real, and 1.5.100 - the one probe that took them after the rebuild - is the only one
# that ever stopped the crash. This holds that set for a bounded number of rebuilds.
$patchesHeader = Read-RepoFile 'src/cpp/include/hooking/Patches.hpp'
Assert-Contains $patchesHeader 'void HoldRebuildClones(RE::Actor* a_actor, unsigned a_seq);' 'the bounded hold is declared'
Assert-Contains $settings 'int holdRebuildRounds{ 0 };' 'the bounded hold is off by default (1.5.109 closed that axis)'
Assert-Contains $settingsCpp 'ini.GetLongValue("Debug", "HoldRebuildRounds", holdRebuildRounds)' 'the budget is read from [Debug] HoldRebuildRounds'
Assert-Contains $settingsCpp 'ini.SetLongValue("Debug", "HoldRebuildRounds", holdRebuildRounds)' 'the budget is written back to the ini'
Assert-Contains $patches 'void HoldRebuildClones(RE::Actor* a_actor, unsigned a_seq)' 'the bounded hold is defined'
Assert-Contains $patches 'round.clones.push_back(*slot);' 'the hold takes a reference to the clones the rebuild left behind'
Assert-Contains $patches 'if (clone && clone->GetRefCount() > 1) ++stillReferenced;' 'the release reports what the hold actually freed'
Assert-Contains $patches 'kept {} clone(s) for {} rebuild(s)' 'the hold reports how much it keeps'
Assert-Contains $patches 'released the {} clone(s) of rebuild #{}' 'the release reports which round it let go'
Assert-Contains $patches 'kMaxHeldRoundClones = 4096' 'the hold cannot grow into the 1.5.100 leak'
Assert-Absent $patches 'g_heldClones' 'the closed ended probe stays removed'
$holdCallAt = $features.IndexOf('HoldRebuildClones(a_actor, static_cast<unsigned>(seq));')
$auditCallAt = $features.IndexOf('AuditBipeds(a_actor, static_cast<unsigned>(seq));')
if ($holdCallAt -lt 0) {
    Write-Output 'FAIL nothing holds the clones after the rebuild'
    $failures++
} elseif ($auditCallAt -lt 0 -or $holdCallAt -lt $auditCallAt) {
    Write-Output 'FAIL the hold has to run after the rebuild, where the clones exist'
    $failures++
}

# 4l) 1.5.109: holding the clones cannot be paid for (35 MB each, 8 per rebuild) and the
# readers outlive every window, so the previous generation is unlinked from its parent node
# before the rebuild instead, with the reference count printed. The counts in that line are
# the measurement of who still points at the old geometry.
Assert-Contains $patchesHeader 'void DetachBipedClonesBeforeRebuild(RE::Actor* a_actor, unsigned a_seq);' 'the detach is declared'
Assert-Contains $settings 'bool detachBeforeRebuild{ false };' '1.5.112 leaves the detach off, unlinking did not touch the crash'
Assert-Contains $settingsCpp 'ini.GetBoolValue("Debug", "DetachBeforeRebuild", detachBeforeRebuild)' 'the detach is read from the ini'
Assert-Contains $settingsCpp 'ini.SetBoolValue("Debug", "DetachBeforeRebuild", detachBeforeRebuild)' 'the detach is written back to the ini'
$detach = Get-Block $patches 'void DetachBipedClonesBeforeRebuild(RE::Actor* a_actor, unsigned a_seq) {' 'void ForgetActor(RE::FormID a_actor) {'
Assert-Contains $detach 'if (!SOS::Settings::Get().detachBeforeRebuild) return;' 'the detach obeys its switch'
Assert-Contains $detach 'if (!a_actor->Is3DLoaded() || !a_actor->GetActorRuntimeData().currentProcess) return;' 'nothing is unlinked when no rebuild follows'
Assert-Contains $detach 'auto* parent = clone->parent;' 'the parent node is what gets asked'
Assert-Contains $detach 'parent->DetachChild(clone);' 'the clone is unlinked from its parent'
Assert-Contains $detach 'still hangs under a node (ref {})' 'the reference count is printed before the unlink'
Assert-Contains $detach 'had {} clone(s), {} still hung under a node, {} unlinked' 'every rebuild reports what it found'
$detachCallAt = $features.IndexOf('DetachBipedClonesBeforeRebuild(a_actor, static_cast<unsigned>(seq));')
$rebuildAt = $features.IndexOf('::OutfitSystem::refreshArmorFor(a_actor);')
if ($detachCallAt -lt 0) {
    Write-Output 'FAIL the rebuild never unlinks the previous generation'
    $failures++
} elseif ($rebuildAt -lt 0 -or $detachCallAt -gt $rebuildAt) {
    Write-Output 'FAIL the unlink has to happen before the rebuild that frees the nodes'
    $failures++
}


# 4m) 1.5.110: every lifetime probe has been closed - holding the clones, holding a window of
# them, unlinking them, even running without SMP - and the crash always comes back at 300 to
# 1100 passes. What no crashing run lacks is a pass that hides real armour and attaches a clone;
# pureEngineRebuild (neither half) never crashed in 1888 passes. So the pass is split in half:
# SkipHide keeps the real armour and draws the clones over it, SkipAttach hides and attaches
# nothing (nude on purpose). Whichever half still crashes is the half to rewrite.
Assert-Contains $settings 'bool debugSkipAttach{ false };' 'the attach half can be skipped for the bisect'
Assert-Contains $settings 'bool debugSkipHide{ false };' 'the hiding half can be skipped for the bisect'
Assert-Contains $settingsCpp 'ini.GetBoolValue("Debug", "SkipAttach", debugSkipAttach)' 'the attach switch is read from the ini'
Assert-Contains $settingsCpp 'ini.GetBoolValue("Debug", "SkipHide", debugSkipHide)' 'the hiding switch is read from the ini'
Assert-Contains $settingsCpp 'ini.SetBoolValue("Debug", "SkipAttach", debugSkipAttach)' 'the attach switch is written back'
Assert-Contains $settingsCpp 'ini.SetBoolValue("Debug", "SkipHide", debugSkipHide)' 'the hiding switch is written back'
Assert-Contains $patches 'SkipAttach is on: the real armour is hidden and no piece is attached' 'the attach skip says so in the log'
Assert-Contains $patches 'SkipHide is on: real armour is not hidden and the display set is drawn over it' 'the hiding skip says so in the log'
Assert-Contains $patches 'if (SOS::Settings::Get().debugSkipAttach) break;' 'the attach loop really does nothing when skipped'
Assert-Contains $patches 'if (SOS::Settings::Get().debugSkipAttach || SOS::Settings::Get().debugSkipHide) return;' 'the health fallback does not end the bisect run early'
$skipHideAt = $patches.IndexOf('if (SOS::Settings::Get().debugSkipHide) {')
$hideAt = $patches.IndexOf('return ShouldOverride(a_armor, actor) ? nullptr : a_armor;')
if ($skipHideAt -lt 0 -or $hideAt -lt 0 -or $skipHideAt -gt $hideAt) {
    Write-Output 'FAIL the hiding skip has to run before the piece is hidden'
    $failures++
}
$skipAttachAt = $patches.IndexOf('if (SOS::Settings::Get().debugSkipAttach) break;')
$applyAt = $patches.IndexOf('RE::TESObjectARMOAugments::ApplyArmorAddon(armor, race, actorWeightModel, isFemale);')
if ($skipAttachAt -lt 0 -or $applyAt -lt 0 -or $skipAttachAt -gt $applyAt) {
    Write-Output 'FAIL the attach skip has to run before a piece is applied'
    $failures++
}
# 4n) 1.5.111: the bisect settled it. 3549 rebuilds that only hid real armour cost 8 ms each
# and left private memory flat; 440 rebuilds that attached a clone each time cost 205 ms and
# 34 MB a round and died at the 440th. So the damage follows the geometry the engine builds
# again for every switch - and the geometry of the previous round is never given back. The
# cache keeps a piece's clone and links it back into the biped instead of building a new one.
Assert-Contains $settings 'bool cloneCache{ false };' '1.5.112 leaves the clone cache off (2 % hit rate, 18 MB a piece)'
Assert-Contains $settings 'int cloneCacheSize{ 128 };' 'the clone cache is capped'
Assert-Contains $settingsCpp 'ini.GetBoolValue("Debug", "CloneCache", cloneCache)' 'the cache switch is read from the ini'
Assert-Contains $settingsCpp 'ini.GetLongValue("Debug", "CloneCacheSize", cloneCacheSize)' 'the cache cap is read from the ini'
Assert-Contains $settingsCpp 'ini.SetBoolValue("Debug", "CloneCache", cloneCache)' 'the cache switch is written back'
Assert-Contains $settingsCpp 'ini.SetLongValue("Debug", "CloneCacheSize", cloneCacheSize)' 'the cache cap is written back'
Assert-Contains $patches 'void CacheAppliedClones(RE::Actor* a_actor, unsigned a_seq)' 'the audit fills the cache'
Assert-Contains $patches 'bool TryRelinkCachedClone(RE::Actor* a_actor, RE::ActorWeightModel* a_model, const RE::TESObjectARMO* a_armor, bool a_firstPerson, std::uint32_t& a_relinked)' 'a piece can be linked back from the cache'
Assert-Contains $patches 'record.clone = slot.partClone;' 'the cache keeps the clone the rebuild produced'
Assert-Contains $patches 'slot.partClone = found->second.clone;' 'relinking writes the cached clone back into the slot'
Assert-Contains $patches 'if (!clone->parent) parent->AttachChild(clone);' 'a clone a teardown unlinked is hung back under its node'
Assert-Contains $patches 'if (!anim || !root || !clone || !parent || !StillUnderRoot(parent, root)) {' 'a cache entry whose tree is gone is dropped'
Assert-Contains $patches 'relinked {} cached slot(s) for {:08X} instead of building the piece again.' 'a reused piece is visible in the log'
Assert-Contains $patches 'the cache holds {} clone(s).' 'the cache size is visible in the log'
Assert-Contains $patches 'CacheAppliedClones(a_actor, a_seq);' 'the end-of-rebuild audit fills the cache'
$relinkAt = $patches.IndexOf('if (TryRelinkCachedClone(actor, actorWeightModel, armor, isFirstPersonBiped, relinked)) {')
$applyAt2 = $patches.IndexOf('RE::TESObjectARMOAugments::ApplyArmorAddon(armor, race, actorWeightModel, isFemale);')
if ($relinkAt -lt 0 -or $applyAt2 -lt 0 -or $relinkAt -gt $applyAt2) {
    Write-Output 'FAIL a cached piece has to be linked back before the engine is asked to build one'
    $failures++
}
$cacheAt = $patches.IndexOf('CacheAppliedClones(a_actor, a_seq);')
$auditAt = $patches.IndexOf('Audit: rebuild #{} {:08X} {} biped: {} clone(s) in the display set')
if ($cacheAt -lt 0 -or $auditAt -lt 0 -or $cacheAt -gt $auditAt) {
    Write-Output 'FAIL the cache has to be filled before the audit reads the same slots'
    $failures++
}

# 4o) 1.5.112: the cache answered 2 % of the lookups and never saved a megabyte, and a clone
# written straight into a slot draws wrong (SMP keeps the old bones), so it is off again. What
# is left is the owner question: 18 MB per piece is never given back and the crash reads an
# object that was already released. This probe holds exactly one generation of clones so the
# pointers stay readable, then reports their reference count, whether the actor's root still
# reaches them, and whether a physics skeleton renamed them.
Assert-Contains $settings 'bool detachBeforeRebuild{ false };' '1.5.112 does not unlink clones before the rebuild'
Assert-Contains $patches 'struct HeldGeneration {' 'one generation of clones is held for the read'
Assert-Contains $patches 'HeldGeneration g_heldGeneration[2];' 'both bipeds keep their own held generation'
Assert-Contains $patches 'void CollectBipedClones(RE::BipedAnim* a_anim, std::vector<RE::NiPointer<RE::NiAVObject>>& a_out)' 'the held set is collected from the finished biped'
Assert-Contains $patches 'void ProbeHeldGeneration(RE::Actor* a_actor, unsigned a_seq, bool a_firstPerson)' 'the probe reads the previous generation'
Assert-Contains $patches 'report reference count {}..{}' 'the probe reports the reference count range'
Assert-Contains $patches 'still reachable from the actor' 'the probe reports whether the scene graph still holds them'
Assert-Contains $patches 'held from outside' 'the probe separates an accounted clone from one held elsewhere'
Assert-Contains $patches 'std::size_t CountSlotsHolding(RE::Actor* a_actor, const RE::NiAVObject* a_clone)' 'the probe counts the slots that still point at a clone'
Assert-Contains $patches 'reference(s) come from outside this build.' 'a clone held from outside is named in the log'
Assert-Contains $patches 'const auto known = 1 + static_cast<std::int32_t>(slots) + (parent ? 1 : 0);' 'the probe subtracts its own hold, the slots and the parent'
Assert-Contains $patches 'ProbeHeldGeneration(a_actor, a_seq, firstPerson);' 'the audit reads the previous generation'
Assert-Contains $patches 'CollectBipedClones(anim, held.clones);' 'the audit holds the generation it just measured'
$probeAt = $patches.IndexOf('ProbeHeldGeneration(a_actor, a_seq, firstPerson);')
$previousAt = $patches.IndexOf('auto& previous = g_lastBipedSnapshot[firstPerson ? 1 : 0];')
if ($probeAt -lt 0 -or $previousAt -lt 0 -or $probeAt -gt $previousAt) {
    Write-Output 'FAIL the previous generation has to be read before the snapshot is replaced'
    $failures++
}
$holdAt = $patches.IndexOf('CollectBipedClones(anim, held.clones);')
$prevStoreAt = $patches.IndexOf('previous = now;')
if ($holdAt -lt 0 -or $prevStoreAt -lt 0 -or $holdAt -lt $prevStoreAt) {
    Write-Output 'FAIL the generation has to be held after the snapshot is stored'
    $failures++
}
# 4p) 1.5.114: 1.5.110's "hide only" run was never a fair control - it hid real armour and
# attached nothing, so no geometry was built at all (3549 passes, 8 ms each, flat memory). The
# one open question is therefore whether the engine's own pass is safe when it does build. This
# version stops hiding a worn piece that the outfit covers: it hands the pass the outfit piece
# instead, so the engine builds it inside its own pass and nothing is attached afterwards.
Assert-Contains $settings 'bool nativeSubstitute{ true };' '1.5.115 makes the native substitution the default route'
Assert-Contains $settingsCpp 'ini.GetBoolValue("Debug", "NativeSubstitute", nativeSubstitute)' 'the substitution switch is read from the ini'
Assert-Contains $settingsCpp 'ini.SetBoolValue("Debug", "NativeSubstitute", nativeSubstitute)' 'the substitution switch is written back'
$patches = Read-RepoFile 'src/cpp/hooking/Patches.cpp'
Assert-Contains $patches 'RE::TESObjectARMO* SubstituteForModel(RE::TESObjectARMO* a_armor, RE::Actor* a_actor)' 'a worn piece can be replaced by an outfit piece'
Assert-Contains $patches 'if (item.ptr == a_armor) return a_armor;' 'a piece the outfit shows is built by the engine unchanged'
Assert-Contains $patches 'if (WasBuiltNatively(a_actor->GetFormID(), piece->GetFormID())) continue;' 'a piece is never substituted twice in one pass'
Assert-Contains $patches 'RecordNativeSubstitution(a_actor->GetFormID(), picked->GetFormID());' 'the substituted piece is remembered for the pass'
Assert-Contains $patches 'return ShouldOverride(a_armor, actor) ? nullptr : a_armor;' 'the old path still hides by returning null'
Assert-Contains $patches 'if (SOS::Settings::Get().nativeSubstitute) {' 'the substitution route is taken only when switched on'
Assert-Contains $patches '++substitutedPieces;' 'a piece the pass built is not attached a second time'
Assert-Contains $patches 'built by the pass itself' 'the pass reports how many pieces it built'
$hooks = Read-RepoFile 'src/cpp/hooking/Hooks.cpp'
Assert-Contains $hooks 'test(rax, rax);' 'the decision returns an armour, not a flag'
Assert-Contains $hooks 'mov(rcx, rax);' 'the replacement armour is what the pass builds'
$substAt = $patches.IndexOf('if (SOS::Settings::Get().nativeSubstitute) {')
$hideAt2 = $patches.IndexOf('return ShouldOverride(a_armor, actor) ? nullptr : a_armor;')
if ($substAt -lt 0 -or $hideAt2 -lt 0 -or $substAt -gt $hideAt2) {
    Write-Output 'FAIL the substitution route has to be decided before the piece is hidden'
    $failures++
}
$skinAt = $patches.IndexOf('if (a_armor == actor->GetSkin()) {')
if ($skinAt -lt 0 -or $substAt -lt 0 -or $skinAt -gt $substAt) {
    Write-Output 'FAIL the skin armour is never substituted'
    $failures++
}
# 4q) 1.5.115: two runs settled what the crash budget actually is. 1826 rebuilds that kept
# showing the same piece kept private bytes flat; 1933 rebuilds that walked 20 different
# pieces rose less than a gigabyte and then levelled off. So the cost is per distinct piece
# (~5 MB of engine geometry never returned), not per rebuild. The memory line has to carry
# the piece count, or the next log will again be read as "the rebuild leaks".
$hpp = Read-RepoFile 'src/cpp/include/hooking/Patches.hpp'
Assert-Contains $patches 'std::unordered_set<RE::FormID> g_distinctNativePieces;' 'the pass counts the pieces it has built'
Assert-Contains $patches 'g_distinctNativePieces.insert(a_piece);' 'every substituted piece lands in that set'
Assert-Contains $hpp 'std::size_t DistinctNativePieces();' 'the count is readable from outside'
Assert-Contains $patches 'std::size_t DistinctNativePieces() {' 'the count is defined'
Assert-Contains $features 'distinct illusion piece(s) built ({:.1f} MB each), budget' 'the memory line carries the piece count and the cost per piece'
Assert-Contains $features 'Hooking::CustomSkinPlayer::DistinctNativePieces()' 'the memory line reads the real count'
Assert-Contains $features 'Memory: private {:.1f} MB with {} distinct illusion piece(s) built.' 'the watch line names the real budget'
$countAt = $features.IndexOf('Hooking::CustomSkinPlayer::DistinctNativePieces()')
$memAt = $features.IndexOf('distinct illusion piece(s) built')
if ($countAt -lt 0 -or $memAt -lt 0 -or $countAt -gt $memAt) {
    Write-Output 'FAIL the piece count has to be read before it is logged'
    $failures++
}

# 4r) 1.5.116: the cost is per distinct piece and never returned, and the cell-change run
# proved it is not freed on its own (private 20.6 -> 28.7 GB, 688 pieces, then the crash).
# So the session gets a byte budget: past it the pass keeps building the worn gear, the
# game writes a normal save and a message box asks for a restart. Quick and auto saves are
# explicitly not what the player asked for.
$settings = Read-RepoFile 'src/core/Settings.h'
$settingsCpp = Read-RepoFile 'src/core/Settings.cpp'
Assert-Contains $settings 'int budgetMb{ 4096 };' 'the budget has a default in megabytes'
Assert-Contains $settings 'int ramPercent{ 85 };' 'the machine cap has a default'
Assert-Contains $settings 'bool budgetSave{ true };' 'the save before the warning is on by default'
Assert-Contains $settingsCpp 'ini.GetLongValue("Memory", "BudgetMb"' 'the budget is read from the ini'
Assert-Contains $settingsCpp 'ini.GetBoolValue("Memory", "BudgetSave"' 'the save switch is read from the ini'
Assert-Contains $settingsCpp 'ini.SetLongValue("Memory", "BudgetMb"' 'the budget is written back to the ini'
Assert-Contains $hpp 'bool MemoryBudgetSpent();' 'the pass can ask whether the budget is gone'
Assert-Contains $hpp 'std::size_t BudgetGatedPieces();' 'the count of gated pieces is readable'
Assert-Contains $hpp 'double BudgetLimitMb();' 'the limit is readable for the log'
Assert-Contains $patches 'bool MemoryBudgetSpent() {' 'the budget check is defined'
Assert-Contains $patches 'K32GetProcessMemoryInfo' 'the budget measures this process, not the machine'
Assert-Contains $patches 'GlobalMemoryStatusEx' 'the machine cap needs the real physical size'
Assert-Contains $patches 'RE::BGSSaveLoadManager::GetSingleton()' 'the save goes through the game save manager'
Assert-Contains $patches 'manager->Save(name.c_str());' 'the save is a normal named save'
Assert-Contains $patches 'tasks->AddTask([name]() {' 'the save and the box run on a task, never inside the pass'
Assert-Contains $patches 'RE::DebugMessageBox(' 'the player is told in game'
Assert-Contains $patches 'SOS-Budget-' 'the save name says what it is'
Assert-Contains $patches 'g_budgetGated.fetch_add(1, std::memory_order_relaxed);' 'a gated piece is counted'
$gatedAt = @(Select-String -InputObject $patches -Pattern 'g_budgetGated.fetch_add' -AllMatches).Matches.Count
if ($gatedAt -lt 2) {
    Write-Output 'FAIL both routes (substitute and attach) have to honour the budget'
    $failures++
}
Assert-Contains $features 'budget {:.1f} MB, {} piece(s) left to the real gear.' 'the memory line carries the budget'
Assert-Contains $features 'Hooking::CustomSkinPlayer::BudgetLimitMb()' 'the memory line reads the real limit'
$substGateAt = $patches.IndexOf('if (MemoryBudgetSpent()) {')
$nativeAt = $patches.IndexOf('if (SOS::Settings::Get().nativeSubstitute) {')
if ($substGateAt -lt 0 -or $nativeAt -lt 0 -or $substGateAt -gt $nativeAt) {
    Write-Output 'FAIL the budget has to be checked before the piece is handed to the pass'
    $failures++
}

# 5) version
$version = Read-RepoFile 'src/cpp/include/version.h'
if ($version -notmatch 'VERSION_PATCH (\d+)' -or [int]$Matches[1] -lt 116) {
    Write-Output 'FAIL the version is below 1.5.116'
    $failures++
}

if ($failures -ne 0) {
    Write-Output "RAPID_REFRESH_FAILED $failures"
    exit 1
}
Write-Output 'RAPID_REFRESH_OK: the engine rebuild is rate limited and a shared clone is never released'
