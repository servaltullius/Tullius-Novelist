#include "Trace.h"

#include <format>
#include <iterator>
#include <Windows.h>

namespace recorder
{
	namespace
	{
		constinit std::atomic<TraceCapture*> g_traceCalls{};
		constinit thread_local DamageTraceSample* g_damageTrace{};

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

	DamageTraceSample* ActiveDamageTrace() noexcept
	{
		return g_damageTrace && g_menuTraceSignals == &g_damageTrace->sub ? g_damageTrace : nullptr;
	}

	void AppendTraceSub(std::string& a_row, const MenuTraceSignals& a_sub)
	{
		std::format_to(std::back_inserter(a_row),
			R"(,"sub":{{"entityNs":{},"entityCount":{},"keyFileNs":{},"keyFormatNs":{},"nameNs":{},)"
			R"("copyCount":{},"copyNs":{},"emitBodyNs":{},"gameDaysNs":{},)"
			R"("recordPreNs":{},"recordLockNs":{},"recordLockedNs":{},"notifyNs":{},"recordPostNs":{},)"
			R"("entityCacheHits":{},"entityCacheMisses":{}}})",
			a_sub.entityNs, a_sub.entityCount, a_sub.keyFileNs, a_sub.keyFormatNs, a_sub.nameNs,
			a_sub.copyCount, a_sub.copyNs, a_sub.emitBodyNs, a_sub.gameDaysNs,
			a_sub.recordPreNs, a_sub.recordLockNs, a_sub.recordLockedNs, a_sub.notifyNs, a_sub.recordPostNs,
			a_sub.entityCacheHits, a_sub.entityCacheMisses);
	}

	void AppendDamageTrace(std::string& a_row, const DamageTraceSample& a_damage)
	{
		std::format_to(std::back_inserter(a_row),
			R"(,"filterNs":{},"observeNs":{},"checkNs":{},"healthNs":{},"evaluateNs":{},)"
			R"("bodyNs":{},"recordNs":{},"recordAttempted":{})",
			a_damage.filterNs, a_damage.observeNs, a_damage.checkNs, a_damage.healthNs, a_damage.evaluateNs,
			a_damage.sub.emitBodyNs, a_damage.recordNs, a_damage.recordAttempted);
		AppendTraceSub(a_row, a_damage.sub);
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
		return MetricName(a_metric);
	}

	TraceCall::TraceCall(Metric a_metric) noexcept : TraceCall(TraceMetricName(a_metric)) {}

	TraceCall::TraceCall(std::string_view a_metric, bool a_root) noexcept :
		_capture(g_traceCalls.load(std::memory_order_acquire)),
		_slot(_capture ? _capture->rows.Reserve() : nullptr),
		_nesting(_capture != nullptr, a_root && _slot != nullptr),
		_damageCall(a_metric == "damage.skip"),
		_subCall(_damageCall || a_metric == "menu")
	{
		MenuTraceSignals* sub = nullptr;
		DamageTraceSample* damage = nullptr;
		if (_slot) {
			auto& row = _slot->row;
			row.metric = a_metric;
			row.tid = GetCurrentThreadId();
			row.cpu0 = GetCurrentProcessorNumber();
			row.depth = _nesting.Depth();
			if (_damageCall) {
				damage = &row.detail.emplace<DamageTraceSample>();
				sub = &damage->sub;
			} else if (_subCall) {
				_menu = &row.detail.emplace<MenuTraceSample>();
				sub = &_menu->signals;
			} else {
				row.detail.emplace<std::monostate>();
			}
		}
		if (_subCall) {
			_previousSub = std::exchange(g_menuTraceSignals, sub);
		}
		if (_damageCall) {
			_previousDamage = std::exchange(g_damageTrace, damage);
		}
		if (_slot) {
			// The cycle window encloses the QPC window, so durNs leaves out the trace's own reads.
			_cyclesValid = QueryThreadCycleTime(GetCurrentThread(), &_cyclesStart) != FALSE;
			_slot->row.qpc = TraceQpc();
		}
	}

	void TraceCall::MarkDamageRelevant() noexcept
	{
		if (_slot) {
			_slot->row.metric = TraceMetricName(Metric::damage);
		}
	}

	TraceCall::~TraceCall()
	{
		const auto ended = _slot ? TraceQpc() : 0;
		if (_damageCall) {
			g_damageTrace = _previousDamage;
		}
		if (_subCall) {
			g_menuTraceSignals = _previousSub;
		}
		if (!_slot) {
			return;
		}
		auto& row = _slot->row;
		ULONG64 cyclesEnd{};
		const bool cyclesValid = QueryThreadCycleTime(GetCurrentThread(), &cyclesEnd) != FALSE;
		const auto elapsed = ended - row.qpc;
		_nesting.ExcludeRootFromParent(elapsed);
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
