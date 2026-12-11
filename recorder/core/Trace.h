#pragma once

#if TN_MENU_TRACE
#include "Recorder.h"
#include "TraceBuffer.h"

namespace recorder
{
	struct MenuTraceSample
	{
		MenuTraceSignals signals;
		std::optional<Clock::duration> wall;
		std::array<std::int64_t, static_cast<std::size_t>(MenuPhase::count)> phases{};
		std::string_view name;
		const char* address{};
		bool opening{};
		bool active{};
		bool emitted{};
	};

	struct DamageTraceSample
	{
		MenuTraceSignals sub;
		std::int64_t filterNs{};
		std::int64_t observeNs{};
		std::int64_t checkNs{};
		std::int64_t healthNs{};
		std::int64_t evaluateNs{};
		std::int64_t recordNs{};
		bool recordAttempted{};
	};

	class DamageStageTimer
	{
	public:
		DamageStageTimer(DamageTraceSample* a_sample, std::int64_t DamageTraceSample::* a_stage) noexcept :
			_counter(a_sample ? &(a_sample->*a_stage) : nullptr),
			_started(_counter ? Clock::now() : Clock::time_point{})
		{}

		~DamageStageTimer() { Finish(); }

		void Finish() noexcept
		{
			if (_counter) {
				*_counter += MenuTraceNs(Clock::now() - _started);
				_counter = nullptr;
			}
		}

	private:
		std::int64_t* _counter;
		Clock::time_point _started;
	};

	struct TraceRow
	{
		std::string_view metric;  // Empty for a frame marker.
		std::uint64_t frame{};
		std::int64_t qpc{};
		std::int64_t durNs{};
		std::int64_t excludedNs{};
		std::optional<std::uint64_t> cycles;
		std::uint32_t tid{};
		std::uint32_t cpu0{};
		std::uint32_t cpu1{};
		std::uint32_t depth{};
		std::variant<std::monostate, MenuTraceSample, DamageTraceSample> detail;
	};

	inline constexpr std::size_t kTraceCapacity = 131072;
	using TraceBuffer = trace::Buffer<TraceRow, kTraceCapacity>;

	struct TraceCapture
	{
		explicit TraceCapture(std::int64_t a_qpcHz) noexcept : qpcHz(a_qpcHz) {}

		const std::int64_t qpcHz;
		TraceBuffer rows;
		std::atomic_uint64_t frame{};
		std::atomic_uint64_t droppedFrames{};
	};

	static_assert(sizeof(TraceCapture) <= 64'000'000);

	std::int64_t TraceQpc() noexcept;
	std::string_view TraceMetricName(Metric a_metric) noexcept;
	void SetTraceCalls(TraceCapture* a_capture) noexcept;
	void TraceFrame(TraceCapture& a_capture) noexcept;
	DamageTraceSample* ActiveDamageTrace() noexcept;
	void AppendTraceSub(std::string& a_row, const MenuTraceSignals& a_sub);
	void AppendDamageTrace(std::string& a_row, const DamageTraceSample& a_damage);

	class TraceCall
	{
	public:
		TraceCall() noexcept = default;
		explicit TraceCall(Metric a_metric) noexcept;
		// A root contributes its own interval to frame totals even inside another call.
		explicit TraceCall(std::string_view a_metric, bool a_root = false) noexcept;
		~TraceCall();

		TraceCall(const TraceCall&) = delete;
		TraceCall& operator=(const TraceCall&) = delete;

		MenuTraceSample* Menu() const noexcept { return _menu; }
		void MarkDamageRelevant() noexcept;

	private:
		TraceCapture* _capture{};
		TraceBuffer::Slot* _slot{};
		trace::Nesting _nesting{ _capture != nullptr };
		MenuTraceSample* _menu{};
		MenuTraceSignals* _previousSub{};
		DamageTraceSample* _previousDamage{};
		std::uint64_t _cyclesStart{};
		bool _cyclesValid{};
		bool _damageCall{};
		bool _subCall{};
	};
}
#endif
