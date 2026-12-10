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
		MenuTraceSample menu;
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

	using TraceExcluded = trace::Excluded<TraceQpc>;

	class TraceCall
	{
	public:
		TraceCall() noexcept = default;
		explicit TraceCall(Metric a_metric) noexcept;
		explicit TraceCall(std::string_view a_metric) noexcept; // Metric names must have static lifetime.
		~TraceCall();

		TraceCall(const TraceCall&) = delete;
		TraceCall& operator=(const TraceCall&) = delete;

		MenuTraceSample* Menu() const noexcept { return _menu; }

	private:
		TraceCapture* _capture{};
		trace::Nesting _nesting{ _capture != nullptr };
		TraceBuffer::Slot* _slot{};
		MenuTraceSample* _menu{};
		MenuTraceSignals* _previousMenu{};
		std::uint64_t _cyclesStart{};
		bool _cyclesValid{};
		bool _menuCall{};
	};
}
#endif
