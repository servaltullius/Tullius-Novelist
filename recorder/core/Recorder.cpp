#include "Recorder.h"
#include "Text.h"

#include <algorithm>
#include <bit>
#include <cmath>
#include <format>
#include <Windows.h>

namespace recorder
{
	using namespace std::chrono_literals;

	std::string_view MetricName(Metric a_metric) noexcept
	{
		constexpr std::array names{
			"questStartStop", "questStatus", "questStage", "objective", "location", "discovered", "cleared", "cell",
			"death", "bleedout", "level", "soul", "book", "skill", "spell.learned", "combat", "item",
			"craft", "sleep", "wait", "menu", "poll", "save", "writeRecord", "fastTravel",
			"quest.journal", "quest.instance", "equip", "external",
			"damage", "hit", "crit", "disarm", "kill", "bowShot", "action", "spell.cast", "shout",
			"effect", "soul.trap", "anim", "race.switch", "poison.apply", "activate", "lock", "lock.picked",
			"pickpocket", "chest", "furniture", "stat", "stat.baseline"
		};
		static_assert(names.size() == static_cast<std::size_t>(Metric::count));
		return names[static_cast<std::size_t>(a_metric)];
	}

#if TN_MENU_TRACE
	constinit thread_local MenuTraceSignals* g_menuTraceSignals{};

	namespace
	{
		std::unique_lock<std::mutex> LockForMenuTrace(std::mutex& a_mutex)
		{
			std::unique_lock lock(a_mutex, std::defer_lock);
			if (auto* trace = g_menuTraceSignals) {
				if (lock.try_lock()) {
					return lock;
				}
				trace->contendedPhases |= 1u << static_cast<unsigned>(trace->phase);
			}
			lock.lock();
			return lock;
		}

		class RecordEventTrace
		{
		public:
			RecordEventTrace() noexcept
			{
				if (_trace) {
					_started = Clock::now();
				}
			}

			void Lock(std::mutex& a_mutex)
			{
				const auto beforeLock = _trace ? Clock::now() : Clock::time_point{};
				_lock = LockForMenuTrace(a_mutex);
				if (_trace) {
					_locked = Clock::now();
					_trace->recordPreNs += MenuTraceNs(beforeLock - _started);
					_trace->recordLockNs += MenuTraceNs(_locked - beforeLock);
					_notifyBefore = _trace->notifyNs;
				}
			}

			~RecordEventTrace()
			{
				if (_trace && _lock.owns_lock()) {
					const auto beforeUnlock = Clock::now();
					_lock.unlock();
					const auto afterUnlock = Clock::now();
					_trace->recordLockedNs += MenuTraceNs(beforeUnlock - _locked) -
						(_trace->notifyNs - _notifyBefore);
					_trace->recordPostNs += MenuTraceNs(afterUnlock - beforeUnlock);
				}
			}

		private:
			MenuTraceSignals* _trace{ g_menuTraceSignals };
			std::unique_lock<std::mutex> _lock;
			Clock::time_point _started;
			Clock::time_point _locked;
			std::int64_t _notifyBefore{};
		};
	}
#endif

	Recorder::Recorder(Options a_options, std::unique_ptr<RunFile> a_file) :
		_options(std::move(a_options)), _store(_options.root, std::move(a_file), _status),
		_writer(&Recorder::Writer, this)
	{}

	Recorder::~Recorder()
	{
		{
			std::lock_guard lock(_mutex);
			FlushGapLocked();
			_closing = true;
		}
		_ready.notify_one();
		_writer.join();
		delete _adapters.load(std::memory_order_relaxed);
	}

	void Recorder::PublishAdapters(std::unique_ptr<const AdapterTable> a_adapters) noexcept
	{
		const AdapterTable* expected = nullptr;
		if (_adapters.compare_exchange_strong(expected, a_adapters.get(),
			std::memory_order_release, std::memory_order_relaxed)) {
			a_adapters.release();  // The recorder keeps the table alive until after its writer joins.
		}
	}

	void Recorder::PreLoad()
	{
		std::lock_guard lock(_mutex);
		_loading = true;
		++_epoch;
		_candidate = {};
	}

	void Recorder::Revert()
	{
		std::lock_guard lock(_mutex);
		EndLocked(Reason::revert);
	}

	void Recorder::Load(Candidate a_candidate)
	{
		std::lock_guard lock(_mutex);
		_candidate = a_candidate;
	}

	void Recorder::PostLoad(bool a_ok)
	{
		if (!a_ok) {
			std::lock_guard lock(_mutex);
			_loading = false;
			++_epoch;
			_candidate = {};
			return;
		}
		const auto run = NewId();
		const auto character = NewId();
		const auto now = std::chrono::system_clock::now();
		std::lock_guard lock(_mutex);
		EndLocked(Reason::load);
		BeginLocked(Start::load, _candidate, run, character, now);
		_loading = false;
		_candidate = {};
	}

	void Recorder::NewGame()
	{
		const auto run = NewId();
		const auto character = NewId();
		const auto now = std::chrono::system_clock::now();
		std::lock_guard lock(_mutex);
		EndLocked(Reason::newGame);
		BeginLocked(Start::newGame, {}, run, character, now);
		_loading = false;
		_candidate = {};
	}

	bool Recorder::World(std::uint64_t a_epoch, bool a_mainMenu, bool a_loadingMenu)
	{
		if (a_mainMenu || a_loadingMenu) {
			return false;
		}
		const auto run = NewId();
		const auto character = NewId();
		const auto now = std::chrono::system_clock::now();
		std::lock_guard lock(_mutex);
		if (!_run && !_loading && a_epoch == _epoch) {
			BeginLocked(Start::coc, {}, run, character, now);
			return true;
		}
		return false;
	}

	bool Recorder::CharacterMenuClosed(std::uint64_t a_epoch)
	{
#if TN_MENU_TRACE
		const auto lock = LockForMenuTrace(_mutex);
#else
		std::lock_guard lock(_mutex);
#endif
		if (!_run || _loading || a_epoch != _epoch || _run->by != Start::newGame ||
			_run->baselinePhase == BaselinePhase::finalized) {
			return false;
		}
		_run->baseline = false;
		_run->baselinePhase = BaselinePhase::finalized;
		return true;
	}

	Observation Recorder::Observe() const
	{
#if TN_MENU_TRACE
		const auto lock = LockForMenuTrace(_mutex);
#else
		std::lock_guard lock(_mutex);
#endif
		if (!_run) {
			return { _epoch, false, {}, false, false };
		}
		return { _epoch, !_loading, _run->head.point.run, _run->baseline,
			_run->by == Start::load && _run->cosave != Cosave::ok, _run->baselinePhase };
	}

	void Recorder::BeginLocked(Start a_start, const Candidate& a_candidate, Id a_run, Id a_character, WallTime a_at)
	{
		Run run{ { a_character, { a_run, 0 }, {} }, a_start, a_candidate.state, a_at };
		if (a_candidate.state == Cosave::ok) {
			run.head.character = a_candidate.head.character;
			auto& lineage = run.head.ancestors;
			lineage.front() = a_candidate.head.point;
			std::size_t count = 1;
			for (const auto& point : a_candidate.head.ancestors) {
				if (count == lineage.size()) {
					break;
				}
				if (point.run && std::none_of(lineage.begin(), lineage.begin() + count,
					[&point](const Point& a_ancestor) { return a_ancestor.run == point.run; })) {
					lineage[count++] = point;
				}
			}
		}
		EnqueueLocked(run);
		_run = run;
		_detailAccepted.clear();
		++_epoch;
		_saveName.reset();
	}

	void Recorder::EndLocked(Reason a_reason)
	{
		if (_run) {
			FlushGapLocked();
			EnqueueLocked(End{ a_reason, _run->head.point.cutoff });
			_run.reset();
			_saveName.reset();
			++_epoch;
		}
	}

	void Recorder::EnqueueLocked(Entry a_entry, std::size_t a_extraBytes)
	{
		const auto bytes = kItemBytes + a_extraBytes;
#if TN_MENU_TRACE
		const bool wasEmpty = g_menuTraceSignals && _queue.empty();
#endif
		_queue.push_back({ std::move(a_entry), bytes });
		_queuedBytes += bytes;
		_queuePeak.store(std::max(_queuedBytes, _queuePeak.load(std::memory_order_relaxed)), std::memory_order_relaxed);
#if TN_MENU_TRACE
		if (wasEmpty) {
			g_menuTraceSignals->woke = true;
		}
		MenuSubTimer notify(&MenuTraceSignals::notifyNs);
#endif
		_ready.notify_one();
	}

	void Recorder::FlushGapLocked()
	{
		if (_gap.first) {
			EnqueueLocked(std::make_unique<const Gap>(_gap), sizeof(Gap));
			_gap = {};
		}
	}

	void Recorder::RecordGapLocked(Kind a_kind, GapReason a_reason)
	{
		if (_gap.first && _gap.reason != a_reason) {
			const auto limit = _options.queueBytes;
			if (kGapBytes <= limit && _queuedBytes <= limit - kGapBytes) {
				FlushGapLocked();
			} else {
				_gap.reason = GapReason::queue;
			}
		}
		const auto seq = ++_run->head.point.cutoff;
		if (!_gap.first) {
			_gap.first = seq;
			_gap.reason = a_reason;
		}
		_gap.last = seq;
		++_gap.counts.at(static_cast<std::size_t>(a_kind));
	}

	void Recorder::RecordGap(std::uint64_t a_epoch, Kind a_kind, GapReason a_reason)
	{
		if (a_kind < Kind::baseline || a_kind >= Kind::count ||
			a_reason < GapReason::queue || a_reason > GapReason::oversize) {
			return;
		}
		std::lock_guard lock(_mutex);
		if (_run && !_loading && a_epoch == _epoch) {
			RecordGapLocked(a_kind, a_reason);
		}
	}

	std::optional<std::uint64_t> Recorder::RecordEvent(std::uint64_t a_epoch, Event a_event,
		BaselinePhase a_baselinePhase)
	{
#if TN_MENU_TRACE
		RecordEventTrace trace;
#endif
		const auto isBaseline = a_event.kind == Kind::baseline;
		const auto textBytes = a_event.body.capacity() + 1;
		const auto priority = a_event.priority;
		const auto max = _options.queueBytes;
		constexpr std::array tenths{ 10u, 7u, 5u, 3u };
		const auto share = tenths.at(static_cast<std::size_t>(priority));
		const auto limit = (max / 10) * share + (max % 10) * share / 10;
#if TN_MENU_TRACE
		trace.Lock(_mutex);
#else
		std::lock_guard lock(_mutex);
#endif
		if (!_run || _loading || a_epoch != _epoch ||
			(isBaseline && (_run->baseline || a_baselinePhase != _run->baselinePhase))) {
			return std::nullopt;
		}

		const auto cost = kItemBytes + textBytes + (_gap.first ? kGapBytes : 0);
		if (cost > limit || _queuedBytes > limit - cost) {
			RecordGapLocked(a_event.kind, GapReason::queue);
			return std::nullopt;
		}

		const auto now = Clock::now();
		const auto limitedDetail = priority == Class::detail && _options.detailPerSec != 0;
		if (limitedDetail) {
			while (!_detailAccepted.empty() && now - _detailAccepted.front() >= 1s) {
				_detailAccepted.pop_front();
			}
			if (_detailAccepted.size() >= std::max<std::size_t>(20, _options.detailPerSec)) {
				RecordGapLocked(a_event.kind, GapReason::budget);
				return std::nullopt;
			}
		}

		auto& last = _run->head.point.cutoff;
		const auto seq = last + 1;
		const auto ms = std::chrono::duration<double, std::milli>(now - _options.started).count();
		FlushGapLocked();
		if (limitedDetail) {
			_detailAccepted.push_back(now);
		}
		try {
			EnqueueLocked(QueuedEvent{ std::move(a_event), seq, ms }, textBytes);
		} catch (...) {
			if (limitedDetail) {
				_detailAccepted.pop_back();
			}
			throw;
		}
		last = seq;
		_run->baseline |= isBaseline;
		return seq;
	}

	void Recorder::SaveName(std::string_view a_name)
	{
		if (a_name.size() >= 4) {
			const auto tail = a_name.substr(a_name.size() - 4);
			if (tail[0] == '.' && (tail[1] == 'e' || tail[1] == 'E') &&
				(tail[2] == 's' || tail[2] == 'S') && (tail[3] == 's' || tail[3] == 'S')) {
				a_name.remove_suffix(4);
			}
		}
		auto name = std::make_shared<const std::string>(probe::text::KeyText(a_name));
		std::lock_guard lock(_mutex);
		_saveName.swap(name);
	}

	std::optional<Recorder::PendingSave> Recorder::CaptureSave()
	{
		const auto now = std::chrono::system_clock::now();
		std::lock_guard lock(_mutex);
		if (!_run) {
			return std::nullopt;
		}
		FlushGapLocked();
		return PendingSave{ _run->head, _saveName, now };
	}

	void Recorder::CompleteSave(PendingSave a_save, Clock::time_point a_started, double a_writeUs)
	{
		std::lock_guard lock(_mutex);
		const auto elapsed = Clock::now() - a_started;
		a_save.saveUs = std::chrono::duration<double, std::micro>(elapsed).count();
		a_save.writeUs = a_writeUs;
		Measure(Metric::save, elapsed);
		if (_run && _run->head.point.run == a_save.head.point.run) {
			const auto textBytes = a_save.name ? a_save.name->capacity() + 1 : 0;
			EnqueueLocked(std::move(a_save), textBytes);
		}
	}

	void Recorder::Measure(Metric a_metric, Clock::duration a_duration) noexcept
	{
		const auto ns = static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(a_duration).count());
		auto& stats = _perf[static_cast<std::size_t>(a_metric)];
		const auto us = ns / 1000 + (ns % 1000 != 0);
		const auto bucket = us <= Histogram::linear ? us :
			Histogram::linear + std::bit_width((us - 1) / Histogram::linear);
		auto max = stats.maxNanoseconds.load(std::memory_order_relaxed);
		while (max < ns && !stats.maxNanoseconds.compare_exchange_weak(max, ns, std::memory_order_relaxed)) {
		}
		stats.buckets[bucket].fetch_add(1, std::memory_order_relaxed);
	}

	void Recorder::WriteHealth()
	{
		std::string report = "{";
		for (std::size_t i = 0; i < _perf.size(); ++i) {
			const auto& stats = _perf[i];
			std::array<std::uint64_t, Histogram::size> counts;
			std::uint64_t total = 0;
			for (std::size_t bucket = 0; bucket < counts.size(); ++bucket) {
				counts[bucket] = stats.buckets[bucket].load(std::memory_order_relaxed);
				total += counts[bucket];
			}
			const auto max = static_cast<double>(stats.maxNanoseconds.load(std::memory_order_relaxed)) / 1000.0;
			const auto percentile = [&](std::uint64_t a_percent) {
				const auto rank = (total * a_percent + 99) / 100;
				std::uint64_t seen = 0;
				for (std::size_t bucket = 0; bucket < counts.size(); ++bucket) {
					seen += counts[bucket];
					if (seen >= rank) {
						const auto upper = bucket <= Histogram::linear ? static_cast<double>(bucket) :
							std::ldexp(static_cast<double>(Histogram::linear), static_cast<int>(bucket - Histogram::linear));
						return std::min(upper, max);
					}
				}
				return max;
			};
			if (i) {
				report += ',';
			}
			report += std::format(
				R"("{}":{{"n":{},"p50us":{},"p95us":{},"p99us":{},"maxUs":{}}})",
				MetricName(static_cast<Metric>(i)), total, percentile(50), percentile(95), percentile(99), max);
		}
		report += '}';
		const auto& rejected = _diagnostics.externalRejected;
		constexpr std::array statBaselineNames{ "pending", "recorded", "unsupportedRuntime", "failed" };
		const auto statBaseline = _diagnostics.statBaseline.load(std::memory_order_relaxed);
		auto diagnostics = std::format(
			R"("journalMismatch":{},"journalDropped":{},"journalEmpty":{},"questTextMissing":{},)"
			R"("externalRejected":{{"oversize":{},"badJson":{},"badVersion":{},"badSchema":{}}},"statBaseline":"{}")",
			_diagnostics.journalMismatch.load(), _diagnostics.journalDropped.load(),
			_diagnostics.journalEmpty.load(), _diagnostics.questTextMissing.load(),
			rejected[0].load(), rejected[1].load(), rejected[2].load(), rejected[3].load(),
			statBaselineNames[static_cast<std::size_t>(statBaseline)]);
		if (const auto* adapters = Adapters()) {
			diagnostics += R"(,"adapters":)";
			adapters->AppendJson(diagnostics);
		}
		_store.Health(report, _queuePeak.load(std::memory_order_relaxed), diagnostics);
	}

	void Recorder::Write(const Entry& a_entry)
	{
		std::visit([this](const auto& a_value) {
			using T = std::remove_cvref_t<decltype(a_value)>;
			if constexpr (std::is_same_v<T, Run>) {
				_store.Begin(a_value.head.point.run, a_value.at);
				if (!_store.Open()) {
					WriteHealth();
					return;
				}
				std::string from = "[";
				for (const auto& point : a_value.head.ancestors) {
					if (!point.run) {
						break;
					}
					if (from.size() > 1) {
						from += ',';
					}
					from += std::format(R"(["{}",{}])", Hex(point.run), point.cutoff);
				}
				from += ']';
				_store.Append(Line(std::format(
					R"({{"k":"run","schema":1,"plugin":{},"runtime":{},"run":"{}","character":"{}","by":"{}","cosave":"{}","from":{},"at":"{}")",
					Quote(_options.plugin), Quote(_options.runtime), Hex(a_value.head.point.run),
					Hex(a_value.head.character), Name(a_value.by), Name(a_value.cosave), from, Timestamp(a_value.at))));
			} else if constexpr (std::is_same_v<T, PendingSave>) {
				if (_store.Open()) {
					_store.Append(Line(std::format(R"({{"k":"save","cutoff":{},"name":{},"at":"{}","saveUs":{},"writeUs":{})",
						a_value.head.point.cutoff, Quote(a_value.name ? *a_value.name : ""), Timestamp(a_value.at),
						a_value.saveUs, a_value.writeUs)));
					_store.Flush();
				}
				WriteHealth();
			} else if constexpr (std::is_same_v<T, End>) {
				if (_store.Open()) {
					_store.Append(Line(std::format(R"({{"k":"end","reason":"{}","last":{})",
						Name(a_value.reason), a_value.last)));
					_store.Flush();
					_store.Close();
				}
				WriteHealth();
			} else if constexpr (std::is_same_v<T, QueuedEvent>) {
				if (!_store.Open()) {
					return;
				}
				const auto& event = a_value.event;
				const auto gt = std::isfinite(event.gameDays) ? event.gameDays : 0.0;
				auto text = std::format(R"({{"k":"ev","seq":{},"ms":{},"gt":{},"t":"{}","c":"{}","d":{})",
					a_value.seq, a_value.ms, gt, Name(event.kind), Name(event.priority), event.body);
				if (event.ref) {
					text += std::format(R"(,"ref":{})", event.ref);
				}
				_store.Append(Line(std::move(text)));
			} else if (_store.Open()) {
				const auto& gap = *a_value;
				std::string counts = "{";
				for (std::size_t i = 0; i < gap.counts.size(); ++i) {
					if (const auto n = gap.counts[i]) {
						if (counts.size() > 1) {
							counts += ',';
						}
						counts += std::format(R"("{}":{})", Name(static_cast<Kind>(i)), n);
					}
				}
				counts += '}';
				_store.Append(Line(std::format(R"({{"k":"gap","first":{},"last":{},"n":{},"reason":"{}")",
					gap.first, gap.last, counts, Name(gap.reason))));
			}
		}, a_entry);
	}

	void Recorder::Writer()
	{
		auto flushAt = Clock::now() + 2s;
		auto healthAt = Clock::now() + 1min;
		std::list<Item> batch;
		for (;;) {
			{
				std::unique_lock lock(_mutex);
				_ready.wait_until(lock, std::min(flushAt, healthAt), [this] { return _closing || !_queue.empty(); });
				if (_closing && _queue.empty()) {
					break;
				}
				batch.splice(batch.end(), _queue);
			}
			while (!batch.empty()) {
				const auto& item = batch.front();
				try {
					const auto oldError = _status.state.load();
					Write(item.entry);
					if (oldError != StoreState::stopped && _status.state.load() == StoreState::stopped) {
						WriteHealth();
					}
				} catch (...) {
					_store.Fail(ERROR_WRITE_FAULT);
				}
				const auto bytes = item.bytes;
				batch.pop_front();
				{
					std::lock_guard lock(_mutex);
					_queuedBytes -= bytes;
				}
				if (Clock::now() >= flushAt) {
					try {
						_store.Flush();
					} catch (...) {
						_store.Fail(ERROR_WRITE_FAULT);
					}
					flushAt = Clock::now() + 2s;
				}
			}
			try {
				if (Clock::now() >= flushAt) {
					_store.Flush();
					flushAt = Clock::now() + 2s;
				}
				if (Clock::now() >= healthAt) {
					WriteHealth();
					healthAt = Clock::now() + 1min;
				}
			} catch (...) {
				_store.Fail(ERROR_WRITE_FAULT);
				flushAt = Clock::now() + 2s;
				healthAt = Clock::now() + 1min;
			}
		}
		try {
			_store.Flush();
			_store.Close();
			WriteHealth();
		} catch (...) {
			_store.Fail(ERROR_WRITE_FAULT);
		}
	}
}
