#include "core/EspOutfits.h"

#include "core/EspOutfitMatch.h"
#include "core/EspOutfitNames.h"
#include "core/OutfitService.h"
#include "core/PluginScan.h"
#include "core/Settings.h"
#include "core/SlotRules.h"

#include <RE/Skyrim.h>
#include <SKSE/SKSE.h>

#include <algorithm>
#include <chrono>
#include <map>
#include <set>
#include <tuple>

namespace SOS::EspOutfits
{
	std::vector<PluginSummary> PluginsWithArmor()
	{
		std::vector<PluginSummary> out;
		for (const auto& entry : PluginScan::PluginsWithArmor()) {
			// The list shows every plugin that carries slot armour; a plugin whose
			// pieces all fail the clothing test is still worth showing, because that
			// is how the user finds out what the plugin holds. 1.5.39 dropped every
			// plugin with outfitArmors == 0, which emptied the list completely once
			// the clothing test was too strict.
			if (entry.armors == 0) {
				continue;
			}
			PluginSummary summary;
			summary.name = entry.name;
			summary.order = entry.order;
			summary.armors = entry.armors;
			summary.outfitArmors = entry.outfitArmors;
			out.push_back(std::move(summary));
		}
		return out;
	}

	std::string BaseNameFor(const std::string& a_plugin)
	{
		std::string base = a_plugin;
		const auto  dot = base.find_last_of('.');
		if (dot != std::string::npos && dot > 0) {
			base.erase(dot);
		}
		return base;
	}

	// Every preview draws its own fill-ins, so reopening a plugin offers the other
	// option of a slot instead of the same one forever (no two previews of the same
	// plugin share a seed). Applying a preview uses the pieces it shows, so what the
	// menu lists is exactly what gets created.
	static std::uint64_t NextPreviewSeed()
	{
		static std::uint64_t counter = 0;
		const auto           now = std::chrono::steady_clock::now().time_since_epoch().count();
		return static_cast<std::uint64_t>(now) ^ (++counter * 0x9E3779B97F4A7C15ull);
	}

	std::string SlotNumbers(std::uint32_t a_mask)
	{
		return Names::SlotNumbers(a_mask);
	}

	Preview PreviewFromPlugin(const std::string& a_plugin)
	{
		Preview preview;
		preview.plugin = a_plugin;
		for (const auto* armor : PluginScan::ArmorsOf(a_plugin)) {
			const bool wearable = PluginScan::IsOutfitArmor(armor);
			if (!armor) {
				++preview.notClothing;
				continue;
			}
			const char* full = armor->GetFullName();
			const char* editor = armor->GetFormEditorID();
			const auto mask = armor->GetSlotMask().underlying();
			const bool ordinary = wearable;  // keep the original mask, including FX on a mixed-slot piece
			SKSE::log::debug("ESP outfits: input [{}] id={:08X} mask={:08X} editor='{}' name='{}' slots={} {}",
				a_plugin, armor->GetFormID(), armor->GetSlotMask().underlying(), editor ? editor : "", full ? full : "",
				Names::SlotNumbers(mask), ordinary ? "wearable" : "not clothing");
			if (!ordinary) {
				++preview.notClothing;
				continue;
			}
			preview.pieces.push_back({ full ? full : "", editor ? editor : "", armor->GetFormID(), mask });
		}
		std::sort(preview.pieces.begin(), preview.pieces.end(), [](const auto& lhs, const auto& rhs) {
			return std::tie(lhs.editorId, lhs.formId) < std::tie(rhs.editorId, rhs.formId);
		});
		std::vector<Match::Piece> input;
		input.reserve(preview.pieces.size());
		for (const auto& piece : preview.pieces) {
			// FULL comes from the game, including the active localization. Do not
			// compare an EditorID with translated FULL names or guess a code page.
			auto key = Names::ComparisonKey(piece.name);
			if (preview.pieces.size() == 1 && piece.name.empty()) {
				key = Names::ComparisonKey(piece.editorId);  // no cross-record matching needed
			}
			input.push_back({ std::move(key), piece.mask });
		}
		Match::Rand rng{ NextPreviewSeed() };
		const auto groups = Match::Plan(input, {}, true, &rng);
		const auto base = BaseNameFor(a_plugin);
		const auto maxName = static_cast<std::size_t>(outfit_service_get_singleton_ptr()->inner().max_outfit_name_len());
		std::vector<bool> included(preview.pieces.size(), false);
		std::vector<const char*> reasons(preview.pieces.size(), "no-supported-family");
		std::vector<std::string> families(preview.pieces.size());
		std::set<Match::Key> usedNames;
		// Only styles that really produce a preset name a preset; the pending groups
		// must not push the numbering into "one of several styles".
		std::size_t styleCount = 0;
		for (const auto& group : groups) {
			if (!group.issue && !group.variants.empty()) {
				++styleCount;
			}
		}
		for (const auto& group : groups) {
			const auto label = Names::OriginalPrefix(preview.pieces[group.members.front()].name, group.prefix);
			for (const auto index : group.members) {
				if (families[index].empty()) {
					families[index] = label;
				}
			}
			if (group.issue) {
				for (const auto i : group.members) {
					reasons[i] = group.issue;
				}
				SKSE::log::warn("ESP outfits: pending [{}] family='{}' pieces={} reason={}", a_plugin, label, group.members.size(), group.issue);
				continue;
			}
			for (const auto& [index, why] : group.pending) {
				reasons[index] = why;
				const auto& piece = preview.pieces[index];
				SKSE::log::debug("ESP outfits: pending piece [{}] family='{}' id={:08X} mask={:08X} name='{}' reason={}",
					a_plugin, label, piece.formId, piece.mask, piece.name, why);
			}
			// Take the presets that still fit instead of dropping the whole style: a full
			// list must not cost this style every preset it has.
			const auto room = Match::kMaxOutfits - preview.outfits.size();
			if (group.variants.size() > room) {
				preview.truncated = true;
				for (std::size_t i = room; i < group.variants.size(); ++i) {
					for (const auto index : group.variants[i]) {
						reasons[index] = "preset-limit";
					}
				}
				SKSE::log::debug("ESP outfits: pending [{}] family='{}' reason=preset-limit variants={}", a_plugin, label, group.variants.size() - room);
			}
			const auto wanted = group.variants.size() < room ? group.variants.size() : room;
			for (std::size_t i = 0; i < wanted; ++i) {
				auto name = Names::PresetName(base, label, styleCount, group.variants.size(), i);
				if (usedNames.contains(Names::ComparisonKey(name))) {
					for (const auto index : group.variants[i]) {
						reasons[index] = "duplicate-preset-name";
					}
					SKSE::log::debug("ESP outfits: pending [{}] family='{}' reason=duplicate-preset-name", a_plugin, label);
					continue;
				}
				if (name.empty() || name.size() > maxName || Names::ComparisonKey(name).empty()) {
					for (const auto index : group.variants[i]) {
						reasons[index] = "unsupported-preset-name";
					}
					SKSE::log::debug("ESP outfits: pending [{}] family='{}' reason=unsupported-preset-name", a_plugin, label);
					continue;
				}
				usedNames.insert(Names::ComparisonKey(name));
				const auto& variant = group.variants[i];
				for (const auto index : variant) {
					included[index] = true;
					const auto& piece = preview.pieces[index];
					SKSE::log::debug("ESP outfits: candidate [{}] preset='{}' id={:08X} slots={} name='{}'",
						a_plugin, name, piece.formId, Names::SlotNumbers(piece.mask), piece.name);
				}
				preview.outfits.push_back({ std::move(name), variant });
			}
		}
		preview.reasons.assign(reasons.begin(), reasons.end());
		preview.families.assign(families.begin(), families.end());
		for (std::size_t i = 0; i < included.size(); ++i) {
			if (!included[i]) {
				preview.unresolved.push_back(i);
				const auto& piece = preview.pieces[i];
				SKSE::log::debug("ESP outfits: unplaced [{}] id={:08X} mask={:08X} name='{}' reason={}",
					a_plugin, piece.formId, piece.mask, piece.name, reasons[i]);
			}
		}
		{
			auto guard = outfit_service_get_singleton_ptr();
			for (auto& preset : preview.outfits) {
				preset.existing = guard->inner().has_outfit(preset.name.c_str());
			}
		}
		// One line per preview: the per-piece detail above is debug only, so the
		// default log stays readable. The histogram is what tells apart "nothing to
		// group" from "the slots could not be filled".
		std::map<std::string_view, std::size_t> reasonCounts;
		for (const auto index : preview.unresolved) {
			++reasonCounts[std::string_view(reasons[index])];
		}
		std::string histogram;
		for (const auto& [reason, count] : reasonCounts) {
			if (!histogram.empty()) {
				histogram += ", ";
			}
			histogram += reason;
			histogram += ' ';
			histogram += std::to_string(count);
		}
		SKSE::log::info("ESP outfits: preview [{}] candidates={} pending={} filtered={} capped={} reason={}",
			a_plugin, preview.outfits.size(), preview.unresolved.size(), preview.notClothing, preview.truncated,
			histogram.empty() ? "-" : histogram);
		return preview;
	}

	Result ApplyPreview(const Preview& a_preview, bool a_favorite)
	{
		Result result;
		auto guard = outfit_service_get_mut_singleton_ptr();
		auto& service = guard->inner();
		// 1.5.93: the policy is a setting instead of the literal "XXXO" this
		// function used to write. Settings::Load keeps it a canonical built-in
		// code, so the store sees exactly what the settings page shows.
		const std::string policy = SOS::Settings::Get().espOutfitPolicy;
		for (const auto& outfit : a_preview.outfits) {
			if (service.has_outfit(outfit.name.c_str())) {
				++result.skipped;
				SKSE::log::debug("ESP outfits: skipped existing preset [{}] '{}'", a_preview.plugin, outfit.name);
				continue;
			}
			std::vector<const RE::TESObjectARMO*> chosen;
			std::uint32_t occupied = 0;
			for (const auto index : outfit.pieces) {
				const auto& item = a_preview.pieces.at(index);
				const auto* armor = RE::TESForm::LookupByID<RE::TESObjectARMO>(item.formId);
				// The body slots are what may not repeat; the FX bit some pieces carry
				// is not a slot, exactly like the matcher that produced this preset.
				const auto body = SOS::BodySlotsOf(item.mask);
				if (!PluginScan::IsOutfitArmor(armor) || armor->GetSlotMask().underlying() != item.mask ||
					(occupied & body) != 0) {
					break;
				}
				occupied |= body;
				chosen.push_back(armor);
			}
			if (chosen.empty() || chosen.size() != outfit.pieces.size() ||
				!service.create_outfit_preset(outfit.name, chosen, policy.c_str(), {}, a_favorite)) {
				++result.skipped;
				SKSE::log::warn("ESP outfits: skipped invalid preset [{}] '{}'", a_preview.plugin, outfit.name);
				continue;
			}
			result.names.push_back(outfit.name);
		}
		SKSE::log::info("ESP outfits: confirmed [{}] created={} skipped={} policy={}", a_preview.plugin, result.names.size(), result.skipped, policy);
		return result;
	}
}
