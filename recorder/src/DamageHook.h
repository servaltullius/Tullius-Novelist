#pragma once

#include "DamageState.h"

namespace RE
{
	class PlayerCharacter;
}

namespace recorder::plugin::damage
{
	inline bool BeginInstall(std::atomic_bool& a_installed, const HookSettings& a_hooks,
		const std::filesystem::path& a_log, void (*a_writeLog)(const std::filesystem::path&, std::string_view))
	{
		if (a_installed.exchange(true)) {
			return false;
		}
		if (!a_hooks.damageHook) {
			a_writeLog(a_log, "damage hook disabled");
			return false;
		}
		return true;
	}

	DamageState& State() noexcept;
	void InstallOnce(const HookSettings& a_hooks, const std::filesystem::path& a_log,
		void (*a_writeLog)(const std::filesystem::path&, std::string_view));
	// Call on the main thread before a save or a load, while the current run still accepts events.
	void Flush(Recorder& a_recorder) noexcept;
	void Poll(Recorder& a_recorder, RE::PlayerCharacter& a_player, const Observation& a_observed,
		std::span<const std::uint32_t> a_teammates);
}
