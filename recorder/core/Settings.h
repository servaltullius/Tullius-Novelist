#pragma once

#include <array>
#include <cstddef>
#include <filesystem>
#include <string>
#include <string_view>
#include <vector>

namespace recorder
{
	enum class AdapterRole { parryPlugin, hitTagPlugins, effectIgnorePlugins, itemNoisePlugins, animTags, count };
	using AdapterNames = std::array<std::vector<std::string>, static_cast<std::size_t>(AdapterRole::count)>;
	std::string_view Name(AdapterRole a_role) noexcept;

	struct HookSettings
	{
		bool damageHook{ true };
		double bigHitPct{ 0.25 };
	};

	struct Settings
	{
		bool enabled{ true };
		bool invalidStorePath{};
		std::filesystem::path store;
		std::size_t queueBytes{ 4096 * 1024 };
		std::size_t detailPerSec{ 200 };
		HookSettings hooks;
		AdapterNames adapters;
		std::vector<std::string> warnings;
	};

	Settings ParseSettings(std::string_view a_ini);
	std::string QuoteSettingForLog(std::string_view a_value);
	bool MatchesAnimTag(std::string_view a_pattern, std::string_view a_tag) noexcept;
}
