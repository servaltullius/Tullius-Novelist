#if TN_MENU_TRACE
#include "MenuTrace.h"
#include "Text.h"

#include <cstring>
#include <intrin.h>
#include <process.h>
#include <Windows.h>

namespace recorder::plugin
{
	namespace
	{
		using namespace std::chrono;
		constexpr std::array phaseNames{ "lookup", "observe", "state", "place", "emit", "baseline" };
		static_assert(phaseNames.size() == static_cast<std::size_t>(MenuPhase::count));

		struct CounterSample
		{
			std::int64_t qpc;
			std::uint64_t tsc;
		};

		CounterSample ReadCounters() noexcept
		{
			const auto qpc = TraceQpc();
			_mm_lfence();
			const auto tsc = __rdtsc();
			_mm_lfence();
			return { qpc, tsc };
		}

		class TraceFile
		{
		public:
			~TraceFile()
			{
				if (_handle != INVALID_HANDLE_VALUE) {
					CloseHandle(_handle);
				}
			}

			bool Open(const std::filesystem::path& a_path) noexcept
			{
				_handle = CreateFileW(a_path.c_str(), GENERIC_WRITE, FILE_SHARE_READ, nullptr,
					CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr);
				return _handle != INVALID_HANDLE_VALUE;
			}

			bool Append(std::string_view a_bytes) noexcept
			{
				if (_repair && !Repair()) {
					return false;
				}
				DWORD written{};
				const auto length = static_cast<DWORD>(a_bytes.size());
				if (!WriteFile(_handle, a_bytes.data(), length, &written, nullptr) || written != length) {
					_repair = true;
					Repair();
					return false;
				}
				_end.QuadPart += written;
				return true;
			}

		private:
			bool Repair() noexcept
			{
				// Recover the uncommitted tail after a short/failed write before retrying.
				_repair = !SetFilePointerEx(_handle, _end, nullptr, FILE_BEGIN) || !SetEndOfFile(_handle);
				return !_repair;
			}

			HANDLE _handle{ INVALID_HANDLE_VALUE };
			LARGE_INTEGER _end{};
			bool _repair{};
		};

		struct FrameHook
		{
			std::string_view status{ "installFailed" };
			std::string previousAddress;
			std::string previousModule;
		};

		struct Trace
		{
			explicit Trace(std::int64_t a_qpcHz) : capture(a_qpcHz) {}

			const system_clock::time_point utc{ system_clock::now() };
			const CounterSample counters{ ReadCounters() };
			const DWORD pid{ GetCurrentProcessId() };
			std::filesystem::path log;
			TraceLog writeLog{};
			TraceFile file;
			std::string runtime;
			bool recorderEnabled{};
			FrameHook frameHook;
			std::atomic_bool initialized{};
			TraceCapture capture;
		};

		TraceCapture* g_frameCapture{};

		void FrameMarker()
		{
			TraceFrame(*g_frameCapture);
		}

		std::string ModuleName(std::uintptr_t a_address)
		{
			HMODULE module{};
			if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
					reinterpret_cast<LPCWSTR>(a_address), &module)) {
				return {};
			}
			wchar_t path[32768];
			const auto length = GetModuleFileNameW(module, path, static_cast<DWORD>(std::size(path)));
			if (!length || length == std::size(path)) {
				return {};
			}
			const auto name = std::filesystem::path(std::wstring_view(path, length)).filename().u8string();
			return { name.begin(), name.end() };
		}

		std::optional<std::uintptr_t> ReadCallTarget(std::uintptr_t a_site) noexcept
		{
			const auto* instruction = reinterpret_cast<const std::uint8_t*>(a_site);
			if (*instruction != 0xE8) {
				return std::nullopt;
			}
			std::int32_t displacement{};
			std::memcpy(&displacement, instruction + 1, sizeof(displacement));
			return a_site + 5 + static_cast<std::uintptr_t>(displacement);
		}

		void InstallFrameHook(Trace& a_trace)
		{
			auto& hook = a_trace.frameHook;
			const auto runtime = REL::Module::get().version();
			const bool se = runtime == REL::Version{ 1, 5, 97, 0 };
			if (!se && runtime != REL::Version{ 1, 6, 1170, 0 }) {
				hook.status = "unsupportedRuntime";
				return;
			}

			const auto update = RELOCATION_ID(35565, 36564);
			const auto site = update.address() + (se ? 0x748 : 0xC2B);
			const auto previous = ReadCallTarget(site);
			if (!previous) {
				hook.status = "unexpectedOpcode";
				return;
			}

			const auto emptyFunction = RELOCATION_ID(76765, 78641);
			hook.previousAddress = std::format("0x{:X}", *previous);
			hook.previousModule = ModuleName(*previous);
			if (*previous != emptyFunction.address()) {
				hook.status = "occupied";
				return;
			}

			SKSE::AllocTrampoline(14);
			g_frameCapture = &a_trace.capture;
			SKSE::GetTrampoline().write_call<5>(site, FrameMarker);
			const auto target = ReadCallTarget(site);
			hook.status = target && target != previous ? "installed" : "writeUnverified";
		}

		std::string Header(const Trace& a_trace)
		{
			const auto& hook = a_trace.frameHook;
			const auto now = ReadCounters();
			const auto qpcDelta = now.qpc - a_trace.counters.qpc;
			const auto hz = qpcDelta > 0 && now.tsc > a_trace.counters.tsc ?
				std::format("{:.3f}", static_cast<double>(now.tsc - a_trace.counters.tsc) *
					static_cast<double>(a_trace.capture.qpcHz) / static_cast<double>(qpcDelta)) : "null";
			std::string metrics;
			if (a_trace.recorderEnabled) {
				for (std::size_t i = 0; i < static_cast<std::size_t>(Metric::count); ++i) {
					metrics += Quote(TraceMetricName(static_cast<Metric>(i)));
					metrics += ',';
				}
				metrics += R"("load","revert")";
			}
			return std::format(
				R"({{"type":"header","schema":1,"pid":{},"startedUtc":"{:%FT%T}Z","startedQpc":{},)"
				R"("qpcHz":{},"tscHz":{},"runtime":"{}","mode":"{}","capacity":{},"metrics":[{}],)"
				R"("frameHook":{{"status":"{}","previousAddress":{},"previousModule":{}}}}})" "\n",
				a_trace.pid, floor<microseconds>(a_trace.utc), a_trace.counters.qpc, a_trace.capture.qpcHz, hz,
				a_trace.runtime, a_trace.recorderEnabled ? "recorder" : "framesOnly", kTraceCapacity, metrics,
				hook.status, hook.previousAddress.empty() ? "null" : Quote(hook.previousAddress),
				hook.previousModule.empty() ? "null" : Quote(hook.previousModule));
		}

		void AppendMenu(std::string& a_row, const Trace& a_trace, const TraceRow& a_sample)
		{
			const auto& menu = a_sample.menu;
			std::string name;
			if (!menu.name.empty()) {
				name = Quote(menu.name);
			} else {
				std::string text;
				if (probe::text::CopyCString(menu.address, 1024, text) == probe::text::Read::ok &&
					probe::text::IsCleanText(text) && !text.empty()) {
					name = Quote(text);
				} else {
					name = std::format(R"(null,"address":"0x{:X}")", reinterpret_cast<std::uintptr_t>(menu.address));
				}
			}
			const auto elapsedMs = static_cast<double>(a_sample.qpc - a_trace.counters.qpc) * 1000.0 /
				static_cast<double>(a_trace.capture.qpcHz);
			const auto wallNs = MenuTraceNs(menu.wall.value_or(Clock::duration{}));
			a_row += std::format(
				R"(,"t":{:.6f},"menu":{},"opening":{},"tracked":{},"active":{},"emitted":{},"timed":{},"wallNs":{},"outerNs":{})",
				elapsedMs, name, menu.opening, !menu.name.empty(), menu.active, menu.emitted,
				menu.wall.has_value(), wallNs, a_sample.durNs);
			std::string lockStages;
			for (std::size_t i = 0; i < phaseNames.size(); ++i) {
				a_row += std::format(R"(,"{}Ns":{})", phaseNames[i], menu.phases[i]);
				if ((menu.signals.contendedPhases & (1u << i)) != 0) {
					if (!lockStages.empty()) {
						lockStages += ',';
					}
					lockStages += Quote(phaseNames[i]);
				}
			}
			const auto& sub = menu.signals;
			a_row += std::format(
				R"(,"woke":{},"contended":{},"lockStages":[{}],"sub":{{)"
				R"("entityNs":{},"entityCount":{},"keyFileNs":{},"keyFormatNs":{},"nameNs":{},)"
				R"("copyCount":{},"copyNs":{},"emitBodyNs":{},"gameDaysNs":{},)"
				R"("recordPreNs":{},"recordLockNs":{},"recordLockedNs":{},"notifyNs":{},"recordPostNs":{}}})",
				sub.woke, sub.contendedPhases != 0, lockStages,
				sub.entityNs, sub.entityCount, sub.keyFileNs, sub.keyFormatNs, sub.nameNs,
				sub.copyCount, sub.copyNs, sub.emitBodyNs, sub.gameDaysNs,
				sub.recordPreNs, sub.recordLockNs, sub.recordLockedNs, sub.notifyNs, sub.recordPostNs);
		}

		std::string Row(const Trace& a_trace, const TraceRow& a_sample, std::uint64_t a_seq)
		{
			if (a_sample.metric.empty()) {
				return std::format(R"({{"type":"frame","seq":{},"qpc":{},"tid":{},"frame":{}}})" "\n",
					a_seq, a_sample.qpc, a_sample.tid, a_sample.frame);
			}
			auto row = std::format(
				R"({{"type":"call","seq":{},"metric":{},"tid":{},"qpc":{},"durNs":{},"excludedNs":{},)"
				R"("depth":{},"cycles":{},"cpu0":{},"cpu1":{})",
				a_seq, Quote(a_sample.metric), a_sample.tid, a_sample.qpc, a_sample.durNs, a_sample.excludedNs,
				a_sample.depth, a_sample.cycles ? std::to_string(*a_sample.cycles) : "null", a_sample.cpu0, a_sample.cpu1);
			if (a_sample.metric == "menu") {
				AppendMenu(row, a_trace, a_sample);
			}
			row += "}\n";
			return row;
		}

		bool WriteRows(Trace& a_trace, std::uint64_t& a_written)
		{
			auto& rows = a_trace.capture.rows;
			const auto reserved = rows.Reserved();
			std::string batch;
			while (a_written < reserved) {
				const auto end = rows.VisitReadyPrefix(a_written, reserved, [&](const TraceRow& a_row, std::uint64_t a_position) {
					if (batch.size() >= 64 * 1024) {
						return false;
					}
					batch += Row(a_trace, a_row, a_position + 1);
					return true;
				});
				if (end == a_written) {
					break;
				}
				if (!a_trace.file.Append(batch)) {
					return false;
				}
				rows.ReleaseThrough(end);
				a_written = end;
				batch.clear();
			}

			const auto dropSampleStartQpc = TraceQpc();
			const auto droppedCalls = rows.Dropped();
			const auto droppedFrames = a_trace.capture.droppedFrames.load(std::memory_order_relaxed);
			return a_trace.file.Append(std::format(
				R"({{"type":"status","qpc":{},"dropSampleStartQpc":{},"written":{},"pending":{},)"
				R"("dropped":{},"droppedFrames":{}}})" "\n",
				TraceQpc(), dropSampleStartQpc, a_written, rows.Reserved() - a_written,
				droppedCalls + droppedFrames, droppedFrames));
		}

		unsigned __stdcall WriteTrace(void* a_context) noexcept
		{
			auto& trace = *static_cast<Trace*>(a_context);
			std::uint64_t written{};
			bool headerWritten = false;
			bool reported = false;
			for (;;) {
				std::this_thread::sleep_for(1s);
				if (!trace.initialized.load(std::memory_order_acquire)) {
					continue;
				}
				try {
					if (!headerWritten) {
						headerWritten = trace.file.Append(Header(trace));
					}
					if (headerWritten && WriteRows(trace, written)) {
						continue;
					}
				} catch (...) {
					// Resume from the last committed prefix after the next interval.
				}
				if (!reported) {
					reported = true;
					try {
						trace.writeLog(trace.log, "trace write failed");
					} catch (...) {
					}
				}
			}
		}
	}

	void StartTrace(const std::filesystem::path& a_log, TraceLog a_writeLog, bool a_recorderEnabled) noexcept
	{
		if (a_log.empty()) {
			return;
		}
		try {
			LARGE_INTEGER frequency{};
			if (!QueryPerformanceFrequency(&frequency)) {
				a_writeLog(a_log, "trace startup failed: QueryPerformanceFrequency");
				return;
			}
			auto trace = std::make_unique<Trace>(frequency.QuadPart);
			trace->log = a_log;
			trace->writeLog = a_writeLog;
			trace->runtime = REL::Module::get().version().string(".");
			trace->recorderEnabled = a_recorderEnabled;
			const auto path = a_log.parent_path() / std::format("TulliusNovelist-trace-{}-{}.jsonl",
				FileTimestamp(trace->utc), trace->pid);
			const auto utf8 = path.u8string();

			// SKSE has no shutdown callback. The writer and hook use process-lifetime storage.
			HMODULE module{};
			if (GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_PIN,
					reinterpret_cast<LPCWSTR>(&g_frameCapture), &module) && trace->file.Open(path)) {
				const auto worker = _beginthreadex(nullptr, 0, WriteTrace, trace.get(), 0, nullptr);
				if (worker) {
					CloseHandle(reinterpret_cast<HANDLE>(worker));
					auto* state = trace.release();
					try {
						InstallFrameHook(*state);
					} catch (...) {
						// Keep call collection available if hook setup failed.
					}
					if (a_recorderEnabled) {
						SetTraceCalls(&state->capture);
					}
					state->initialized.store(true, std::memory_order_release);
					const auto& hook = state->frameHook;
					a_writeLog(a_log, std::format("trace frame hook {} previous={} module={} runtime={}",
						hook.status, hook.previousAddress.empty() ? "-" : hook.previousAddress,
						hook.previousModule.empty() ? "-" : hook.previousModule, state->runtime));
					a_writeLog(a_log, "trace on " + std::string(utf8.begin(), utf8.end()));
					return;
				}
			}
		} catch (...) {
		}
		try {
			a_writeLog(a_log, "trace startup failed");
		} catch (...) {
		}
	}
}
#endif
