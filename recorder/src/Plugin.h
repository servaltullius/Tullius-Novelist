#pragma once

#include "Recorder.h"
#include "PollState.h"
#include "RE/Skyrim.h"
#include "SKSE/SKSE.h"

using namespace std::literals;

namespace recorder::plugin
{
	Recorder* ActiveRecorder() noexcept;
	void CallbackError() noexcept;
	void RegisterEvents();
	MenuSnapshot ObserveMenus();
	void Poll(Recorder& a_recorder, RE::PlayerCharacter& a_player, const Observation& a_observed);

	class Timing
	{
	public:
		Timing(Recorder& a_recorder, Metric a_metric) :
			_recorder(a_recorder), _metric(a_metric)
		{}

		~Timing() { _recorder.Measure(_metric, Clock::now() - _started); }

	private:
		Recorder& _recorder;
		Metric _metric;
		Clock::time_point _started{ Clock::now() };
	};
}
