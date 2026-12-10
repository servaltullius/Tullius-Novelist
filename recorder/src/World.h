#pragma once

#include "Plugin.h"

#include <span>

namespace recorder::plugin
{
	void NoteEquipChange(const Observation& a_observed, RE::FormID a_actor);
	void PollScene(Recorder& a_recorder, RE::PlayerCharacter& a_player, const Observation& a_observed,
		std::span<const RE::FormID> a_teammates);
}
