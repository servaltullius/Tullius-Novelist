#pragma once

#include "Adapters.h"
#include "Store.h"

#include <condition_variable>
#include <deque>
#include <list>
#include <mutex>
#include <optional>
#include <ranges>
#include <thread>
#include <variant>

namespace recorder
{
	struct Event
	{
		Kind kind;
		Class priority;
		double gameDays;
		std::string body;
		std::uint64_t ref{};
	};

	enum class BaselinePhase { initial, finalized };

	struct Observation
	{
		std::uint64_t epoch;
		bool active;
		Id run;
		bool baseline;
		bool existingSaveWithoutRecord;
		BaselinePhase baselinePhase{};
	};

	enum class Metric
	{
		questStartStop, questStatus, questStage, objective, location, discovered, cleared, cell, death,
		bleedout, level, soul, book, skill, spell, combat, item, craft, sleep, wait, menu,
		poll, save, writeRecord, fastTravel, questJournal, questInstance, equip, external,
		damage, hit, crit, disarm, kill, bowShot, action, spellCast, shout, effect, soulTrap, anim,
		raceSwitch, poisonApply, activate, lock, lockPicked, pickpocket, chest, furniture, stat,
		statBaseline, animPoll, animDrain, count
	};
	std::string_view MetricName(Metric a_metric) noexcept;

#if TN_MENU_TRACE
	enum class MenuPhase : unsigned { lookup, observe, state, place, emit, baseline, count };

	struct MenuTraceSignals
	{
		enum class WriterNotification { none, locked, unlocked };

		MenuPhase phase{ MenuPhase::count };
		unsigned contendedPhases{};
		bool woke{};
		WriterNotification writerNotification{};
		std::int64_t entityNs{};
		std::uint64_t entityCount{};
		std::uint64_t entityCacheHits{};
		std::uint64_t entityCacheMisses{};
		std::int64_t keyFileNs{};
		std::int64_t keyFormatNs{};
		std::int64_t nameNs{};
		std::uint64_t copyCount{};
		std::int64_t copyNs{};
		std::int64_t emitBodyNs{};
		std::int64_t gameDaysNs{};
		std::int64_t recordPreNs{};
		std::int64_t recordLockNs{};
		std::int64_t recordLockedNs{};
		std::int64_t notifyNs{};
		std::int64_t recordPostNs{};
	};

	extern thread_local MenuTraceSignals* g_menuTraceSignals;

	inline std::int64_t MenuTraceNs(Clock::duration a_elapsed) noexcept
	{
		return std::chrono::duration_cast<std::chrono::nanoseconds>(a_elapsed).count();
	}

	class MenuSubTimer
	{
	public:
		using Counter = std::int64_t MenuTraceSignals::*;

		explicit MenuSubTimer(Counter a_total, Counter a_subtractFrom = nullptr) noexcept :
			_total(a_total), _subtractFrom(a_subtractFrom)
		{
			if (_trace) {
				_started = Clock::now();
			}
		}

		~MenuSubTimer() { Finish(); }

		void Finish() noexcept
		{
			if (_trace) {
				const auto elapsed = MenuTraceNs(Clock::now() - _started);
				_trace->*_total += elapsed;
				if (_subtractFrom) {
					_trace->*_subtractFrom -= elapsed;
				}
				_trace = nullptr;
			}
		}

	private:
		MenuTraceSignals* _trace{ g_menuTraceSignals };
		Counter _total;
		Counter _subtractFrom;
		Clock::time_point _started;
	};
#endif

	enum class ExternalRejection { oversize, badJson, badVersion, badSchema, count };
	enum class StatBaselineStatus { pending, recorded, unsupportedRuntime, failed };

	struct Diagnostics
	{
		std::atomic_uint64_t journalMismatch{};
		std::atomic_uint64_t journalDropped{};
		std::atomic_uint64_t journalEmpty{};
		std::atomic_uint64_t questTextMissing{};
		std::atomic_uint64_t barterMerchantMissing{};
		std::array<std::atomic_uint64_t, static_cast<std::size_t>(ExternalRejection::count)> externalRejected{};
		std::atomic<StatBaselineStatus> statBaseline{ StatBaselineStatus::pending };
	};

	struct Options
	{
		std::filesystem::path root;
		std::size_t queueBytes{ 4u * 1024 * 1024 };
		std::string plugin{ TN_RECORDER_VERSION };
		std::string runtime;
		Clock::time_point started{ Clock::now() };
		std::size_t detailPerSec{ 200 };
		HookSettings hooks{};
		std::chrono::milliseconds writerWait{ 50 };
	};

	class Recorder
	{
	public:
		explicit Recorder(Options a_options, std::unique_ptr<RunFile> a_file = MakeRunFile());
		~Recorder();

		void PreLoad();
		void Revert();
		void Load(Candidate a_candidate);
		void PostLoad(bool a_ok);
		void NewGame();
		bool World(std::uint64_t a_epoch, bool a_mainMenu, bool a_loadingMenu);
		bool CharacterMenuClosed(std::uint64_t a_epoch);
		Observation Observe() const;
		std::optional<std::uint64_t> RecordEvent(std::uint64_t a_epoch, Event a_event,
			BaselinePhase a_baselinePhase = BaselinePhase::initial);
		void RecordGap(std::uint64_t a_epoch, Kind a_kind, GapReason a_reason, std::uint32_t a_count = 1);
		void SetStatBaselineStatus(Id a_run, StatBaselineStatus a_status);
		Diagnostics& Counts() noexcept { return _diagnostics; }
		const HookSettings& Hooks() const noexcept { return _options.hooks; }
		std::size_t DetailPerSec() const noexcept { return _options.detailPerSec; }
		void PublishAdapters(std::unique_ptr<const AdapterTable> a_adapters) noexcept;
		const AdapterTable* Adapters() const noexcept { return _adapters.load(std::memory_order_acquire); }

		template <std::ranges::input_range Quests>
		void RecordCompletedQuests(std::uint64_t a_epoch, double a_gameDays, Quests&& a_quests)
		{
			constexpr std::string_view prefix = R"({"completedQuests":[)";
			std::string body(prefix);
			std::size_t count = 0;
			const auto emit = [&] {
				body += "]}";
				RecordEvent(a_epoch, { Kind::questCompleted, Class::critical, a_gameDays, std::move(body) });
				body = prefix;
				count = 0;
			};
			for (auto&& quest : a_quests) {
				if (count) {
					body += ',';
				}
				body += quest;
				if (++count == 100) {
					emit();
				}
			}
			if (count) {
				emit();
			}
		}

		void SaveName(std::string_view a_name);

		template <class WriteRecord>
		void Save(WriteRecord&& a_write, Clock::time_point a_started = Clock::now())
		{
			if (auto pending = CaptureSave()) {
				const auto data = Encode(pending->head);
				const auto beforeWrite = Clock::now();
				const auto ok = a_write(data);
				const auto elapsed = Clock::now() - beforeWrite;
				Measure(Metric::writeRecord, elapsed);
				if (ok) {
					const auto writeUs = std::chrono::duration<double, std::micro>(elapsed).count();
					CompleteSave(std::move(*pending), a_started, writeUs);
					return;
				}
			}
			Measure(Metric::save, Clock::now() - a_started);
		}

		void Measure(Metric a_metric, Clock::duration a_duration) noexcept;
		bool TakeNotice() { return _status.notify.exchange(false); }
		std::uint32_t LastError() const { return _status.lastError.load(); }

	private:
		friend struct RecorderTestAccess;
		class QueueLock;
		using WallTime = std::chrono::system_clock::time_point;

		struct Run
		{
			Head head;
			Start by;
			Cosave cosave;
			WallTime at;
			bool baseline{};
			BaselinePhase baselinePhase{};
		};

		struct Gap
		{
			std::uint64_t first{};
			std::uint64_t last{};
			std::array<std::uint64_t, static_cast<std::size_t>(Kind::count)> counts{};
			GapReason reason{};
		};

		struct PendingSave
		{
			Head head;
			std::shared_ptr<const std::string> name;
			WallTime at;
			double saveUs{};
			double writeUs{};
		};

		struct End
		{
			Reason reason;
			std::uint64_t last;
		};

		struct QueuedEvent
		{
			Event event;
			std::uint64_t seq;
			double ms;
		};

		struct Histogram
		{
			static constexpr std::size_t linear = 1024;
			static constexpr std::size_t size = linear + 64;
			std::array<std::atomic_uint64_t, size> buckets{};
			std::atomic_uint64_t maxNanoseconds{};
		};

		// Keep the per-kind counters out of ordinary queue nodes.
		using Entry = std::variant<Run, QueuedEvent, std::unique_ptr<const Gap>, PendingSave, End>;
		struct Item
		{
			Entry entry;
			std::size_t bytes;
		};
		static constexpr std::size_t kItemBytes = sizeof(Item) + 2 * sizeof(void*);
		static constexpr std::size_t kGapBytes = kItemBytes + sizeof(Gap);

		void BeginLocked(Start a_start, const Candidate& a_candidate, Id a_run, Id a_character, WallTime a_at);
		void EndLocked(Reason a_reason);
		void EnqueueLocked(Entry a_entry, std::size_t a_extraBytes = 0);
		void FlushGapLocked();
		void RecordGapLocked(Kind a_kind, GapReason a_reason, std::uint32_t a_count = 1);
		std::optional<PendingSave> CaptureSave();
		void CompleteSave(PendingSave a_save, Clock::time_point a_started, double a_writeUs);
		void Write(const Entry& a_entry);
		void Writer();
		void WriteHealth();

		const Options _options;
		mutable std::mutex _mutex;
		std::condition_variable _ready;
		std::optional<Run> _run;
		bool _loading{};
		std::uint64_t _epoch{};
		Candidate _candidate;
		std::shared_ptr<const std::string> _saveName;
		std::list<Item> _queue;
		Gap _gap;
		std::deque<Clock::time_point> _detailAccepted;
		std::size_t _queuedBytes{};
		std::atomic_size_t _queuePeak{};
		bool _closing{};
		StoreStatus _status;
		Store _store;
		std::array<Histogram, static_cast<std::size_t>(Metric::count)> _perf;
		Diagnostics _diagnostics;
		std::atomic<const AdapterTable*> _adapters{};
		std::thread _writer;
	};
}
