#include "Trace.h"

#include <Windows.h>

namespace recorder
{
	namespace
	{
		constinit std::atomic<TraceCapture*> g_traceCalls{};

		std::int64_t ToNanoseconds(std::int64_t a_ticks, std::int64_t a_frequency) noexcept
		{
			return a_ticks / a_frequency * 1'000'000'000 + a_ticks % a_frequency * 1'000'000'000 / a_frequency;
		}
	}

	std::int64_t TraceQpc() noexcept
	{
		LARGE_INTEGER qpc{};
		QueryPerformanceCounter(&qpc);
		return qpc.QuadPart;
	}

	void SetTraceCalls(TraceCapture* a_capture) noexcept
	{
		g_traceCalls.store(a_capture, std::memory_order_release);
	}

	void TraceFrame(TraceCapture& a_capture) noexcept
	{
		const auto frame = a_capture.frame.fetch_add(1, std::memory_order_relaxed) + 1;
		const auto qpc = TraceQpc();
		// Count frame drops separately so the writer can snapshot call drops independently.
		if (auto* slot = a_capture.rows.Reserve(false)) {
			slot->row.metric = {};
			slot->row.frame = frame;
			slot->row.qpc = qpc;
			slot->row.tid = GetCurrentThreadId();
			slot->Complete();
		} else {
			a_capture.droppedFrames.fetch_add(1, std::memory_order_relaxed);
		}
	}

	std::string_view TraceMetricName(Metric a_metric) noexcept
	{
		constexpr std::array names{
			"questStartStop", "questStatus", "questStage", "objective", "location", "discovered", "cleared", "cell",
			"death", "bleedout", "level", "soul", "book", "skill", "spell.learned", "combat", "item",
			"craft", "sleep", "wait", "menu", "poll", "save", "writeRecord", "fastTravel",
			"quest.journal", "quest.instance", "equip", "external"
		};
		static_assert(names.size() == static_cast<std::size_t>(Metric::count));
		return names[static_cast<std::size_t>(a_metric)];
	}

	TraceCall::TraceCall(Metric a_metric) noexcept : TraceCall(TraceMetricName(a_metric)) {}

	TraceCall::TraceCall(std::string_view a_metric) noexcept :
		_capture(g_traceCalls.load(std::memory_order_acquire)),
		_slot(_capture ? _capture->rows.Reserve() : nullptr),
		_menuCall(a_metric == "menu")
	{
		if (_slot) {
			auto& row = _slot->row;
			row.metric = a_metric;
			row.tid = GetCurrentThreadId();
			row.cpu0 = GetCurrentProcessorNumber();
			row.depth = _nesting.Depth();
			if (_menuCall) {
				_menu = &row.menu;
				*_menu = {};
			}
		}
		if (_menuCall) {
			_previousMenu = std::exchange(g_menuTraceSignals, _menu ? &_menu->signals : nullptr);
		}
		if (_slot) {
			// The cycle window encloses the QPC window, so durNs leaves out the trace's own reads.
			_cyclesValid = QueryThreadCycleTime(GetCurrentThread(), &_cyclesStart) != FALSE;
			_slot->row.qpc = TraceQpc();
		}
	}

	TraceCall::~TraceCall()
	{
		const auto ended = _slot ? TraceQpc() : 0;
		if (_menuCall) {
			g_menuTraceSignals = _previousMenu;
		}
		if (!_slot) {
			return;
		}
		auto& row = _slot->row;
		ULONG64 cyclesEnd{};
		const bool cyclesValid = QueryThreadCycleTime(GetCurrentThread(), &cyclesEnd) != FALSE;
		const auto elapsed = ended - row.qpc;
		row.cpu1 = GetCurrentProcessorNumber();
		row.durNs = ToNanoseconds(elapsed, _capture->qpcHz);
		row.excludedNs = ToNanoseconds(_nesting.ExcludedQpc(), _capture->qpcHz);
		row.cycles.reset();
		if (_cyclesValid && cyclesValid && cyclesEnd >= _cyclesStart) {
			row.cycles = cyclesEnd - _cyclesStart;
		}
		_slot->Complete();
	}
}
