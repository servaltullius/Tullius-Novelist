#pragma once

#if TN_MENU_TRACE
#include "Trace.h"

namespace recorder::plugin
{
	using TraceLog = void (*)(const std::filesystem::path&, std::string_view);
	void StartTrace(const std::filesystem::path& a_log, TraceLog a_writeLog, bool a_recorderEnabled) noexcept;

	class MenuPhaseTimer
	{
	public:
		MenuPhaseTimer(MenuTraceSample* a_sample, MenuPhase a_phase) noexcept :
			_sample(a_sample), _phase(a_phase)
		{
			if (_sample) {
				_sample->signals.phase = _phase;
				_started = Clock::now();
			}
		}

		~MenuPhaseTimer() { Finish(); }

		void Finish() noexcept
		{
			if (_sample) {
				_sample->phases[static_cast<unsigned>(_phase)] += MenuTraceNs(Clock::now() - _started);
				_sample->signals.phase = MenuPhase::count;
				_sample = nullptr;
			}
		}

	private:
		MenuTraceSample* _sample;
		MenuPhase _phase;
		Clock::time_point _started;
	};
}
#endif
