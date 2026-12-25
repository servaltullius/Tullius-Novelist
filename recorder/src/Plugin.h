#pragma once

#include "Timing.h"
#include "PollState.h"
#include "RE/Skyrim.h"
#include "SKSE/SKSE.h"

using namespace std::literals;

namespace recorder::plugin
{
	Recorder* ActiveRecorder() noexcept;
	void CallbackError() noexcept;
	// Finds the items that carry the effects Effect may call a restore. Call once, after the game data
	// loads and before RegisterEvents. Returns a line for the startup log.
	std::string LoadEffectCarriers();
	void RegisterEvents();
	MenuSnapshot ObserveMenus();
	void Poll(Recorder& a_recorder, RE::PlayerCharacter& a_player, const Observation& a_observed);
	void PollStatBaseline(Recorder& a_recorder, const Observation& a_observed);
}
