#pragma once

#include "Recorder.h"

#if TN_MENU_TRACE
#include "Trace.h"
#endif

namespace recorder
{
	class Timing
	{
	public:
#if TN_MENU_TRACE
		Timing(Recorder& a_recorder, Metric a_metric) :
			_recorder(a_recorder), _metric(a_metric), _trace(a_metric)
		{}

		Timing(Recorder& a_recorder, Metric a_metric, std::optional<Clock::duration>* a_menuWall) :
			_recorder(a_recorder), _metric(a_metric), _menuWall(a_menuWall)
		{}

		~Timing()
		{
			const auto elapsed = Clock::now() - _started;
			_recorder.Measure(_metric, elapsed);
			if (_menuWall) {
				*_menuWall = elapsed;
			}
		}
#else
		Timing(Recorder& a_recorder, Metric a_metric) :
			_recorder(a_recorder), _metric(a_metric)
		{}

		~Timing() { _recorder.Measure(_metric, Clock::now() - _started); }
#endif

	private:
		Recorder& _recorder;
		Metric _metric;
#if TN_MENU_TRACE
		TraceCall _trace;
#endif
		Clock::time_point _started{ Clock::now() };
#if TN_MENU_TRACE
		std::optional<Clock::duration>* _menuWall{};
#endif
	};
}
