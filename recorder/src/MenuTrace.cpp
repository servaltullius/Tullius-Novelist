#if TN_MENU_TRACE
#include "MenuTrace.h"
#include "Text.h"

#include <fstream>
#include <intrin.h>
#include <process.h>
#include <Windows.h>

namespace recorder::plugin
{
	namespace
	{
		using namespace std::chrono;
		constexpr std::size_t capacity = 16384;
		constexpr std::array phaseNames{ "lookup", "observe", "state", "place", "emit", "baseline" };
		static_assert(phaseNames.size() == static_cast<std::size_t>(MenuPhase::count));

		struct CounterSample
		{
			std::int64_t qpc;
			std::uint64_t tsc;
		};

		CounterSample ReadCounters() noexcept
		{
			LARGE_INTEGER qpc{};
			QueryPerformanceCounter(&qpc);
			_mm_lfence();
			const auto tsc = __rdtsc();
			_mm_lfence();
			return { qpc.QuadPart, tsc };
		}

		struct Trace
		{
			const Clock::time_point started{ Clock::now() };
			const system_clock::time_point utc{ system_clock::now() };
			const CounterSample counters{ ReadCounters() };
			const DWORD pid{ GetCurrentProcessId() };
			std::filesystem::path path;
			std::filesystem::path temp;
			std::filesystem::path log;
			MenuTraceLog writeLog{};
			std::atomic_size_t reserved{};
			std::array<MenuTraceSample, capacity> samples;
			// Resolve a raw string address once, when the writer first sees the completed sample.
			std::array<std::string, capacity> rows;
		};

		constinit std::atomic<Trace*> g_trace{};

		std::string Row(const Trace& a_trace, const MenuTraceSample& a_sample, std::size_t a_seq)
		{
			std::string name;
			if (!a_sample.name.empty()) {
				name = Quote(a_sample.name);
			} else {
				std::string text;
				if (probe::text::CopyCString(a_sample.address, 1024, text) == probe::text::Read::ok &&
					probe::text::IsCleanText(text) && !text.empty()) {
					name = Quote(text);
				} else {
					name = std::format(R"(null,"address":"0x{:X}")", reinterpret_cast<std::uintptr_t>(a_sample.address));
				}
			}
			const auto elapsedMs = duration<double, std::milli>(a_sample.started - a_trace.started).count();
			const auto wallNs = MenuTraceNs(a_sample.wall.value_or(Clock::duration{}));
			auto row = std::format(
				R"({{"seq":{},"t":{:.6f},"tid":{},"cpu0":{},"cpu1":{},"menu":{},"opening":{},"tracked":{},"active":{},"emitted":{},"timed":{},"wallNs":{},"outerNs":{},"cycles":{})",
				a_seq, elapsedMs, a_sample.tid, a_sample.cpu0, a_sample.cpu1, name, a_sample.opening,
				!a_sample.name.empty(), a_sample.active, a_sample.emitted, a_sample.wall.has_value(), wallNs,
				a_sample.outerNs, a_sample.cyclesValid ? std::to_string(a_sample.cycles) : "null");
			std::string lockStages;
			for (std::size_t i = 0; i < phaseNames.size(); ++i) {
				row += std::format(R"(,"{}Ns":{})", phaseNames[i], a_sample.phases[i]);
				if ((a_sample.signals.contendedPhases & (1u << i)) != 0) {
					if (!lockStages.empty()) {
						lockStages += ',';
					}
					lockStages += Quote(phaseNames[i]);
				}
			}
			const auto& sub = a_sample.signals;
			row += std::format(
				R"(,"woke":{},"contended":{},"lockStages":[{}],"sub":{{)"
				R"("entityNs":{},"entityCount":{},"keyFileNs":{},"keyFormatNs":{},"nameNs":{},)"
				R"("copyCount":{},"copyNs":{},"emitBodyNs":{},"gameDaysNs":{},)"
				R"("recordPreNs":{},"recordLockNs":{},"recordLockedNs":{},"notifyNs":{},"recordPostNs":{}}}}})",
				sub.woke, sub.contendedPhases != 0, lockStages,
				sub.entityNs, sub.entityCount, sub.keyFileNs, sub.keyFormatNs, sub.nameNs,
				sub.copyCount, sub.copyNs, sub.emitBodyNs, sub.gameDaysNs,
				sub.recordPreNs, sub.recordLockNs, sub.recordLockedNs, sub.notifyNs, sub.recordPostNs);
			return row;
		}

		bool Publish(const Trace& a_trace, std::size_t a_count, std::size_t a_dropped)
		{
			LARGE_INTEGER frequency{};
			QueryPerformanceFrequency(&frequency);
			const auto now = ReadCounters();
			const auto qpcDelta = now.qpc - a_trace.counters.qpc;
			const auto hz = qpcDelta > 0 && now.tsc > a_trace.counters.tsc && frequency.QuadPart > 0 ?
				std::format("{:.3f}", static_cast<double>(now.tsc - a_trace.counters.tsc) *
					static_cast<double>(frequency.QuadPart) / static_cast<double>(qpcDelta)) : "null";
			std::ofstream file(a_trace.temp, std::ios::binary | std::ios::trunc);
			file << std::format(
				R"({{"type":"header","pid":{},"startedUtc":"{:%FT%T}Z","startedSteadyNs":{},"tscHz":{},"capacity":{},"dropped":{}}})",
				a_trace.pid, floor<microseconds>(a_trace.utc),
				duration_cast<nanoseconds>(a_trace.started.time_since_epoch()).count(), hz, capacity, a_dropped) << '\n';
			for (std::size_t i = 0; i < a_count && file; ++i) {
				if (!a_trace.rows[i].empty()) {
					file << a_trace.rows[i] << '\n';
				}
			}
			file.close();
			return file && MoveFileExW(a_trace.temp.c_str(), a_trace.path.c_str(), MOVEFILE_REPLACE_EXISTING);
		}

		unsigned __stdcall WriteMenuTrace(void* a_context) noexcept
		{
			auto& trace = *static_cast<Trace*>(a_context);
			std::size_t cached = 0;
			std::size_t written = 0;
			std::size_t dropped = 0;
			bool reported = false;
			for (;;) {
				std::this_thread::sleep_for(5s);
				const auto reserved = trace.reserved.load(std::memory_order_relaxed);
				const auto count = std::min(reserved, capacity);
				const auto lost = reserved - count;
				try {
					for (std::size_t i = 0; i < count; ++i) {
						if (trace.rows[i].empty() && trace.samples[i].ready.load(std::memory_order_acquire)) {
							trace.rows[i] = Row(trace, trace.samples[i], i + 1);
							++cached;
						}
					}
					if (cached == written && lost == dropped) {
						continue;
					}
					if (Publish(trace, count, lost)) {
						written = cached;
						dropped = lost;
						continue;
					}
				} catch (...) {
					// Retry after the next interval, including a failed rename.
				}
				if (!reported) {
					reported = true;
					try {
						trace.writeLog(trace.log, "menutrace write failed");
					} catch (...) {
					}
				}
			}
		}
	}

	void StartMenuTrace(const std::filesystem::path& a_log, MenuTraceLog a_writeLog) noexcept
	{
		if (a_log.empty()) {
			return;
		}
		try {
			auto trace = std::make_unique<Trace>();
			trace->path = a_log.parent_path() / std::format("TulliusNovelist-menutrace-{}-{}.jsonl",
				FileTimestamp(trace->utc), trace->pid);
			trace->temp = trace->path;
			trace->temp += L".tmp";
			trace->log = a_log;
			trace->writeLog = a_writeLog;
			const auto utf8 = trace->path.u8string();
			const auto message = "menutrace on " + std::string(utf8.begin(), utf8.end());

			// The worker and sink callbacks share the recorder's process lifetime. Pin their code
			// as well as keeping their data alive, and leave process detach free of joins or I/O.
			HMODULE module{};
			if (GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_PIN,
					reinterpret_cast<LPCWSTR>(&g_trace), &module)) {
				const auto worker = _beginthreadex(nullptr, 0, WriteMenuTrace, trace.get(), 0, nullptr);
				if (worker) {
					CloseHandle(reinterpret_cast<HANDLE>(worker));
					g_trace.store(trace.release(), std::memory_order_release);
					try {
						a_writeLog(a_log, message);
					} catch (...) {
					}
					return;
				}
			}
		} catch (...) {
		}
		try {
			a_writeLog(a_log, "menutrace startup failed");
		} catch (...) {
		}
	}

	MenuTraceCall::MenuTraceCall() noexcept
	{
		if (auto* trace = g_trace.load(std::memory_order_acquire)) {
			const auto index = trace->reserved.fetch_add(1, std::memory_order_relaxed);
			if (index < capacity) {
				_sample = &trace->samples[index];
			}
		}
		_previous = std::exchange(g_menuTraceSignals, _sample ? &_sample->signals : nullptr);
		if (_sample) {
			_sample->tid = GetCurrentThreadId();
			_sample->cpu0 = GetCurrentProcessorNumber();
			_sample->started = Clock::now();
			_cyclesValid = QueryThreadCycleTime(GetCurrentThread(), &_cyclesStart) != FALSE;
		}
	}

	MenuTraceCall::~MenuTraceCall()
	{
		if (_sample) {
			ULONG64 cyclesEnd{};
			const bool valid = QueryThreadCycleTime(GetCurrentThread(), &cyclesEnd) != FALSE;
			const auto ended = Clock::now();
			_sample->cpu1 = GetCurrentProcessorNumber();
			_sample->outerNs = duration_cast<nanoseconds>(ended - _sample->started).count();
			_sample->cyclesValid = _cyclesValid && valid && cyclesEnd >= _cyclesStart;
			if (_sample->cyclesValid) {
				_sample->cycles = cyclesEnd - _cyclesStart;
			}
		}
		g_menuTraceSignals = _previous;
		if (_sample) {
			_sample->ready.store(true, std::memory_order_release);
		}
	}
}
#endif
