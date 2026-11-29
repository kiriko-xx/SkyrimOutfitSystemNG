$ErrorActionPreference = "Stop"
# 1.5.93: the crash guard (whole-machine memory -> normal save) and the ESP
# generator's slot policy. Both are settings the player can change in the menu,
# so the guard checks the wiring end to end: settings -> INI -> menu -> user.
$root = Split-Path -Parent $PSScriptRoot
$script:fails = 0
function Ok($m) { Write-Host "ok   $m" }
function Bad($m) { Write-Host "FAIL $m"; $script:fails++ }

function Read-Text($rel) {
  $p = Join-Path $root $rel
  if (-not (Test-Path -LiteralPath $p)) { throw "missing file: $rel" }
  return (Get-Content -LiteralPath $p -Raw)
}

function Assert-Contains($rel, $needle, $what) {
  $text = Read-Text $rel
  if ($text.Contains($needle)) { Ok "$what" } else { Bad "$rel does not contain: $needle  ($what)" }
}

function Assert-Absent($rel, $needle, $what) {
  $text = Read-Text $rel
  if ($text.Contains($needle)) { Bad "$rel still contains: $needle  ($what)" } else { Ok $what }
}

$settingsH   = "src\core\Settings.h"
$settingsCpp = "src\core\Settings.cpp"
$espCpp      = "src\core\EspOutfits.cpp"
$guardH      = "src\cpp\include\MemoryGuard.h"
$guardCpp    = "src\cpp\MemoryGuard.cpp"
$mainCpp     = "src\cpp\main.cpp"
$menuCpp     = "src\cpp\MenuUI.cpp"
$editorCpp   = "src\cpp\MenuOutfitEditor.cpp"

# ---- 1. the two new settings exist with the documented defaults -------------
Assert-Contains $settingsH 'std::string espOutfitPolicy{ "XXXO" };' "ESP generator policy is a setting, default XXXO"
Assert-Contains $settingsH 'int autoSaveMemoryPercent{ 80 };' "crash guard threshold defaults to 80 %"
Assert-Contains $settingsH '[Safety]' "the guard threshold lives in its own INI section"

# ---- 2. they round-trip through the INI -------------------------------------
Assert-Contains $settingsCpp 'ini.GetValue("Customization", "EspOutfitPolicy"' "the ESP policy is read from the INI"
Assert-Contains $settingsCpp 'espOutfitPolicy = NormalizePolicyCode(espOutfitPolicy);' "an unknown policy code is normalised"
Assert-Contains $settingsCpp 'ini.SetValue("Customization", "EspOutfitPolicy"' "the ESP policy is written back"
Assert-Contains $settingsCpp 'ini.GetLongValue("Safety", "AutoSaveMemoryPercent"' "the guard threshold is read from the INI"
Assert-Contains $settingsCpp 'std::clamp(autoSaveMemoryPercent, 0, 100);' "the guard threshold is clamped to 0-100"
Assert-Contains $settingsCpp 'ini.SetLongValue("Safety", "AutoSaveMemoryPercent"' "the guard threshold is written back"

# ---- 3. the ESP generator obeys the setting, not a literal ------------------
Assert-Absent   $espCpp 'kPolicy' "the ESP generator no longer hard-codes a policy"
Assert-Contains $espCpp 'const std::string policy = SOS::Settings::Get().espOutfitPolicy;' "the generator reads the policy from the settings"
Assert-Contains $espCpp 'policy.c_str()' "the generator hands that policy to the preset builder"

# ---- 4. the guard itself ----------------------------------------------------
Assert-Contains $guardH 'int SampleLoadPercent() noexcept;' "the menu can sample the machine's memory use"
Assert-Contains $guardCpp 'GlobalMemoryStatusEx' "the guard reads the whole machine, not the game"
Assert-Contains $guardCpp 'status.dwMemoryLoad' "the guard uses the machine-wide load percentage"
Assert-Contains $guardCpp "kMinGapBetweenSavesMs = 60'000" "two saves are at least a minute apart"
Assert-Contains $guardCpp 'if (threshold <= 0) {' "0 turns the guard off"
Assert-Contains $guardCpp 'g_latched.exchange(true' "one crossing writes one save"
Assert-Contains $guardCpp '"SOS-MemGuard-%04u%02u%02u' "the save has a recognisable name"
Assert-Contains $guardCpp 'RE::BGSSaveLoadManager::GetSingleton()' "the guard asks the save manager for a save slot"
Assert-Contains $guardCpp 'manager->Save(name.c_str());' "the guard writes a normal save"
Assert-Contains $guardCpp 'RE::DebugMessageBox(' "the player is told to restart"
Assert-Contains $guardCpp 'tasks->AddTask(' "the save runs on a game task, never on the timer thread"
Assert-Contains $guardCpp 'GameState::IsLoading()' "a load in progress is not saved from"

# ---- 5. main.cpp drives the guard ------------------------------------------
Assert-Contains $mainCpp 'SOS::MemoryGuard::Tick();' "the wakeup timer ticks the guard"
Assert-Contains $mainCpp 'SOS::MemoryGuard::Reset();' "a new game re-arms the guard"
$main = Read-Text $mainCpp
$tickMorph = $main.IndexOf('SOS::MorphRefresh::Tick();')
$tickGuard = $main.IndexOf('SOS::MemoryGuard::Tick();')
if ($tickMorph -ge 0 -and $tickGuard -gt $tickMorph) { Ok "the guard ticks inside the same wakeup callback, after the morph refresh" }
else { Bad "the guard is not ticked from WakeRefreshQueues" }

# ---- 6. the menu exposes both settings -------------------------------------
Assert-Contains $menuCpp 'IG::SeparatorText(I18n::T("Crash guard", "闪退兜底"));' "the settings page has a crash guard section"
Assert-Contains $menuCpp 'settings.autoSaveMemoryPercent = std::clamp(percent, 0, 100);' "the slider writes the threshold back"
Assert-Contains $menuCpp 'MemoryGuard::SampleLoadPercent()' "the section shows the current machine load"
Assert-Contains $menuCpp 'IG::BeginCombo(I18n::T("Slot policy of generated outfits"' "the settings page offers the ESP policy"
Assert-Contains $menuCpp 'settings.espOutfitPolicy = code;' "picking a policy stores it"
Assert-Contains $menuCpp 'Editor::PolicyLabelText(settings.espOutfitPolicy)' "the ESP page names the policy the generator will use"
Assert-Contains $editorCpp 'const char* PolicyLabelText(const std::string& a_code)' "the policy label is shared with the editor"
Assert-Contains $editorCpp 'return PolicyLabelFor(a_code);' "the label comes from the one policy table"

if ($script:fails -gt 0) { Write-Host "MEMGUARD_FAILED ($($script:fails))"; exit 1 }
Write-Host "MEMGUARD_OK"
