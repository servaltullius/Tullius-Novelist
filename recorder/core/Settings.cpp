#include "Settings.h"
#include "Format.h"
#include "Text.h"

#include <algorithm>
#include <charconv>
#include <format>
#include <limits>
#include <ranges>

namespace recorder
{
	namespace
	{
		const AdapterNames kDefaultAdapters{{
			{ "ParryAll.esp" },
			{ "ProjectBroHesThere.esp", "ParagonPerks.esp", "CalamityAffixes.esp", "DynamicBlockHit.esp" },
			{ "HeightSizeFix.esp" },
			{ "hideQuestItems.esp", "buy and sell torches.esp" },
			{ "TKDR_DodgeStart", "TKDR_IframeEnd", "TKDR_DodgeEnd", "TkDodgeStop",
				"MSL_SmallStaggerInitiateOpen", "MSL_MediumStaggerInitiateOpen", "MSL_LargeStaggerInitiateOpen",
				"MSL_LargestStaggerInitiateOpen", "MSL_SmallStaggerTriggerOpen", "MSL_MediumStaggerTriggerOpen",
				"MSL_LargeStaggerTriggerOpen", "MSL_LargestStaggerTriggerOpen", "MSL_RecovWinOpen", "MSL_RecovWinClose",
				"staggerStop", "blockStartOut", "blockStop", "SBF_BlockStart", "SBF_BlockStop", "Maxsu_BlockHitWinOpen",
				"MCO_AttackInitiate", "SBF_NormalAttackStart", "SBF_PowerAttackStart", "SBF_BowAttackStart",
				"SBF_BashStart", "SBF_BashStop", "weaponSwing", "preHitFrame", "HitFrame", "bowDrawStart", "BowDrawn",
				"BowRelease", "arrowRelease", "SkyParkour_Start", "SkyParkour_Stop" }
		}};

		std::string_view Trim(std::string_view a_text)
		{
			constexpr std::string_view whitespace = " \t\r\n";
			const auto first = a_text.find_first_not_of(whitespace);
			return first == std::string_view::npos ? std::string_view{} :
				a_text.substr(first, a_text.find_last_not_of(whitespace) - first + 1);
		}

		void ReadGeneral(Settings& a_settings, std::string_view a_key, std::string_view a_value)
		{
			if (a_key == "Enabled") {
				a_settings.enabled = a_value != "0";
			} else if (a_key == "StorePath") {
				if (a_value.size() >= 2 && a_value.front() == '"' && a_value.back() == '"') {
					a_value = a_value.substr(1, a_value.size() - 2);
				}
				if (probe::text::IsUtf8(a_value)) {
					a_settings.store = std::filesystem::path(std::u8string(a_value.begin(), a_value.end()));
				} else {
					a_settings.invalidStorePath = true;
				}
			} else if (a_key == "QueueKB") {
				std::int64_t kb = 0;
				const auto parsed = std::from_chars(a_value.data(), a_value.data() + a_value.size(), kb);
				if (parsed.ec == std::errc{} && parsed.ptr == a_value.data() + a_value.size()) {
					const auto clamped = std::clamp<std::int64_t>(kb, 256,
						static_cast<std::int64_t>(std::numeric_limits<std::size_t>::max() / 1024));
					a_settings.queueBytes = static_cast<std::size_t>(clamped) * 1024;
				}
			} else if (a_key == "DetailPerSec") {
				std::size_t limit = 0;
				const auto parsed = std::from_chars(a_value.data(), a_value.data() + a_value.size(), limit);
				if (parsed.ec == std::errc{} && parsed.ptr == a_value.data() + a_value.size()) {
					a_settings.detailPerSec = limit ? std::max<std::size_t>(20, limit) : 0;
				}
			}
		}

		void Warn(Settings& a_settings, std::string_view a_key, std::string_view a_value, std::string_view a_reason)
		{
			a_settings.warnings.push_back(std::format("Ignoring {} {} ({})", a_key, QuoteSettingForLog(a_value), a_reason));
		}

		void ReadHooks(Settings& a_settings, std::string_view a_key, std::string_view a_value)
		{
			constexpr HookSettings defaults;
			if (a_key == "DamageHook") {
				a_settings.hooks.damageHook = defaults.damageHook;
				if (a_value == "0" || a_value == "1") {
					a_settings.hooks.damageHook = a_value == "1";
				} else if (!a_value.empty()) {
					Warn(a_settings, a_key, a_value, "expected 0 or 1");
				}
			} else if (a_key == "BigHitPct") {
				a_settings.hooks.bigHitPct = defaults.bigHitPct;
				if (a_value.empty()) {
					return;
				}
				const auto number = a_value.starts_with('+') ? a_value.substr(1) : a_value;
				double pct = 0;
				const auto parsed = std::from_chars(number.data(), number.data() + number.size(), pct);
				if (parsed.ec == std::errc{} && parsed.ptr == number.data() + number.size() && pct > 0 && pct <= 1) {
					a_settings.hooks.bigHitPct = pct;
				} else {
					Warn(a_settings, a_key, a_value, "expected a number in (0, 1]");
				}
			}
		}

		bool ValidAnimPattern(std::string_view a_pattern) noexcept
		{
			const auto star = a_pattern.find('*');
			return !a_pattern.empty() &&
				(star == std::string_view::npos || (star != 0 && star == a_pattern.size() - 1));
		}

		char AsciiLower(char a_char) noexcept
		{
			return a_char >= 'A' && a_char <= 'Z' ? static_cast<char>(a_char + ('a' - 'A')) : a_char;
		}

		bool EqualIgnoringAsciiCase(std::string_view a_left, std::string_view a_right) noexcept
		{
			return std::ranges::equal(a_left, a_right, {}, AsciiLower, AsciiLower);
		}

		void ReadAdapters(Settings& a_settings, std::string_view a_key, std::string_view a_value)
		{
			const auto size = a_settings.adapters.size();
			for (std::size_t i = 0; i < size; ++i) {
				const auto role = static_cast<AdapterRole>(i);
				if (a_key != Name(role)) {
					continue;
				}
				auto& names = a_settings.adapters[i];
				if (a_value.empty()) {
					names = kDefaultAdapters[i];
				} else if (role == AdapterRole::parryPlugin) {
					if (!probe::text::IsUtf8(a_value)) {
						Warn(a_settings, a_key, a_value, "expected valid UTF-8");
						names = kDefaultAdapters[i];
					} else if (a_value.find_first_of(",*") != std::string_view::npos) {
						Warn(a_settings, a_key, a_value, "expected one plugin name without a comma or wildcard");
						names = kDefaultAdapters[i];
					} else {
						names = { std::string(a_value) };
					}
				} else {
					names.clear();
					const bool isTag = role == AdapterRole::animTags;
					for (const auto part : std::views::split(a_value, ',')) {
						const auto name = Trim(std::string_view(part.begin(), part.end()));
						if (name.empty()) {
							continue;
						}
						if (!probe::text::IsUtf8(name)) {
							Warn(a_settings, a_key, name, "expected valid UTF-8");
						} else if (isTag && !ValidAnimPattern(name)) {
							Warn(a_settings, a_key, name, "expected a tag or a nonempty prefix followed by one wildcard");
						} else if (!isTag && name.find('*') != std::string_view::npos) {
							Warn(a_settings, a_key, name, "wildcards are invalid in plugin names");
						} else if (std::ranges::any_of(names, [&](std::string_view a_earlier) {
							return isTag ? MatchesAnimTag(a_earlier, name) : EqualIgnoringAsciiCase(a_earlier, name);
						})) {
							Warn(a_settings, a_key, name, "already matched by an earlier entry");
						} else {
							names.emplace_back(name);
						}
					}
				}
				return;
			}
		}
	}

	std::string_view Name(AdapterRole a_role) noexcept
	{
		constexpr std::array names{ "ParryPlugin", "HitTagPlugins", "EffectIgnorePlugins", "ItemNoisePlugins", "AnimTags" };
		static_assert(names.size() == static_cast<std::size_t>(AdapterRole::count));
		return names[static_cast<std::size_t>(a_role)];
	}

	std::string QuoteSettingForLog(std::string_view a_value)
	{
		const auto initial = a_value.empty() ? '\0' : AsciiLower(a_value.front());
		const bool drivePrefix = a_value.size() >= 2 && initial >= 'a' && initial <= 'z' && a_value[1] == ':';
		if (drivePrefix || a_value.find_first_of("/\\") != std::string_view::npos) {
			return "\"<path omitted>\"";
		}
		constexpr std::size_t limit = 64;
		if (a_value.size() <= limit) {
			return Quote(a_value);
		}
		std::size_t end = 0;
		while (end < limit) {
			const auto length = std::max<std::size_t>(1, probe::text::Utf8SequenceLength(a_value, end));
			if (end + length > limit) {
				break;
			}
			end += length;
		}
		return std::format("{} [{} bytes]", Quote(a_value.substr(0, end)), a_value.size());
	}

	Settings ParseSettings(std::string_view a_ini)
	{
		Settings settings;
		settings.adapters = kDefaultAdapters;
		std::string_view section;
		for (const auto line : std::views::split(a_ini, '\n')) {
			auto text = std::string_view(line.begin(), line.end());
			if (text.starts_with("\xef\xbb\xbf")) {
				text.remove_prefix(3);
			}
			text = Trim(text);
			if (text.empty() || text.starts_with(';') || text.starts_with('#')) {
				continue;
			}
			if (text.starts_with('[')) {
				section = text;
				continue;
			}
			const auto equals = text.find('=');
			if (equals == std::string_view::npos) {
				continue;
			}
			const auto key = Trim(text.substr(0, equals));
			const auto value = Trim(text.substr(equals + 1));
			if (section == "[General]") {
				ReadGeneral(settings, key, value);
			} else if (section == "[Hooks]") {
				ReadHooks(settings, key, value);
			} else if (section == "[Adapters]") {
				ReadAdapters(settings, key, value);
			}
		}
		return settings;
	}

	bool MatchesAnimTag(std::string_view a_pattern, std::string_view a_tag) noexcept
	{
		if (!ValidAnimPattern(a_pattern)) {
			return false;
		}
		if (a_pattern.ends_with('*')) {
			a_pattern.remove_suffix(1);
			a_tag = a_tag.substr(0, a_pattern.size());
		}
		return EqualIgnoringAsciiCase(a_pattern, a_tag);
	}
}
