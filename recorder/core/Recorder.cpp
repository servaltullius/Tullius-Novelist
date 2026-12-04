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
		std::lock_guard lock(_mutex);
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
		std::lock_guard lock(_mutex);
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
		_queue.push_back({ std::move(a_entry), bytes });
		_queuedBytes += bytes;
		_queuePeak.store(std::max(_queuedBytes, _queuePeak.load(std::memory_order_relaxed)), std::memory_order_relaxed);
		_ready.notify_one();
	}

	void Recorder::FlushGapLocked()
	{
		if (_gap.first) {
			EnqueueLocked(_gap);
			_gap = {};
		}
	}

	std::optional<std::uint64_t> Recorder::RecordEvent(std::uint64_t a_epoch, Event a_event,
		BaselinePhase a_baselinePhase)
	{
		const auto isBaseline = a_event.kind == Kind::baseline;
		const auto textBytes = a_event.body.capacity() + 1;
		const auto priority = a_event.priority;
		const auto max = _options.queueBytes;
		const auto limit = priority == Class::low ? max / 2 :
			priority == Class::normal ? (max / 10) * 7 + (max % 10) * 7 / 10 : max;
		std::lock_guard lock(_mutex);
		if (!_run || _loading || a_epoch != _epoch ||
			(isBaseline && (_run->baseline || a_baselinePhase != _run->baselinePhase))) {
			return std::nullopt;
		}

		auto& last = _run->head.point.cutoff;
		const auto seq = last + 1;
		const auto cost = kItemBytes + textBytes + (_gap.first ? kItemBytes : 0);
		if (cost > limit || _queuedBytes > limit - cost) {
			if (!_gap.first) {
				_gap.first = seq;
			}
			_gap.last = seq;
			++_gap.counts.at(static_cast<std::size_t>(a_event.kind));
			last = seq;
			return std::nullopt;
		}

		const auto ms = std::chrono::duration<double, std::milli>(Clock::now() - _options.started).count();
		FlushGapLocked();
		EnqueueLocked(QueuedEvent{ std::move(a_event), seq, ms }, textBytes);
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

	void Recorder::CompleteSave(PendingSave a_save, Clock::time_point a_started)
	{
		std::lock_guard lock(_mutex);
		if (_run && _run->head.point.run == a_save.head.point.run) {
			const auto textBytes = a_save.name ? a_save.name->capacity() + 1 : 0;
			EnqueueLocked(std::move(a_save), textBytes);
		}
		Measure(Metric::save, Clock::now() - a_started);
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
		constexpr std::array names{
			"questStartStop", "questStatus", "questStage", "objective", "location", "discovered", "cleared", "cell",
			"death", "bleedout", "level", "soul", "book", "skill", "spell.learned", "combat", "item",
			"craft", "sleep", "wait", "menu", "poll", "save", "writeRecord"
		};
		static_assert(names.size() == static_cast<std::size_t>(Metric::count));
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
				names[i], total, percentile(50), percentile(95), percentile(99), max);
		}
		report += '}';
		_store.Health(report, _queuePeak.load(std::memory_order_relaxed));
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
					_store.Append(Line(std::format(R"({{"k":"save","cutoff":{},"name":{},"at":"{}")",
						a_value.head.point.cutoff, Quote(a_value.name ? *a_value.name : ""), Timestamp(a_value.at))));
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
				std::string counts = "{";
				for (std::size_t i = 0; i < a_value.counts.size(); ++i) {
					if (const auto n = a_value.counts[i]) {
						if (counts.size() > 1) {
							counts += ',';
						}
						counts += std::format(R"("{}":{})", Name(static_cast<Kind>(i)), n);
					}
				}
				counts += '}';
				_store.Append(Line(std::format(R"({{"k":"gap","first":{},"last":{},"n":{})",
					a_value.first, a_value.last, counts)));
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
