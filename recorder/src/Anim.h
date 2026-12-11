#pragma once

#include "AnimState.h"
#include "Plugin.h"

namespace recorder::plugin::animation
{
	void QueueEnemy(std::uint64_t a_epoch, RE::FormID a_id);
	void RequestPlayerRefresh(std::uint64_t a_epoch);
	// Hold through the recorder's lifecycle change so a poll cannot reopen the old epoch.
	[[nodiscard]] std::unique_lock<std::mutex> PauseCapture();
	anim::BowTimes BowSignals(std::uint64_t a_epoch) noexcept;
	void Poll(Recorder& a_recorder, RE::PlayerCharacter* a_player, const Observation& a_observed);
	void Drain(Recorder& a_recorder, std::uint64_t a_epoch);
	void NoteEnemyLimit() noexcept;
}
