#pragma once

#if TN_MENU_TRACE
#include "Recorder.h"

namespace recorder::plugin
{
	using MenuTraceLog = void (*)(const std::filesystem::path&, std::string_view);
	void StartMenuTrace(const std::filesystem::path& a_log, MenuTraceLog a_writeLog) noexcept;

	struct MenuTraceSample
	{
		MenuTraceSignals signals;
		Clock::time_point started;
		std::optional<Clock::duration> wall;
		std::int64_t outerNs{};
		std::uint64_t cycles{};
		std::array<std::int64_t, static_cast<std::size_t>(MenuPhase::count)> phases{};
		std::string_view name;
		const char* address{};
		std::uint32_t tid{};
		std::uint32_t cpu0{};
		std::uint32_t cpu1{};
		bool opening{};
		bool active{};
		bool emitted{};
		bool cyclesValid{};
		std::atomic_bool ready{};
	};

	class MenuTraceCall
	{
	public:
		MenuTraceCall() noexcept;
		~MenuTraceCall();

		MenuTraceSample* Sample() const noexcept { return _sample; }
		std::optional<Clock::duration>* Wall() const noexcept { return _sample ? &_sample->wall : nullptr; }

	private:
		MenuTraceSample* _sample{};
		MenuTraceSignals* _previous{};
		std::uint64_t _cyclesStart{};
		bool _cyclesValid{};
	};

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
