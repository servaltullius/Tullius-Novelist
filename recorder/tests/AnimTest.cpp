#include "AnimState.h"
#include "CombatRules.h"

#include <future>
#include <iostream>
#include <latch>
#include <numeric>
#include <stdexcept>
#include <thread>

namespace
{
	using namespace recorder;
	using namespace recorder::anim;
	using namespace std::chrono_literals;

	void Require(bool a_condition, const char* a_message)
	{
		if (!a_condition) {
			throw std::runtime_error(a_message);
		}
	}

	AdapterTable TagAdapters()
	{
		AdapterNames names;
		names[static_cast<std::size_t>(AdapterRole::animTags)] = { "WeaponSwing", "MSL_*" };
		const auto noPlugin = [](std::string_view) -> const void* { return nullptr; };
		return AdapterTable(names, noPlugin, noPlugin);
	}

	void FilterAndQueue()
	{
		const auto adapters = TagAdapters();
		const auto& rows = adapters.Rows(AdapterRole::animTags);
		Queue queue;
		const Clock::time_point now{ 1s };
		queue.Begin(1);
		Require(queue.Resume(1, [] { return true; }), "U3 queue: first epoch did not open");
		queue.Capture(&adapters, 1, now, player, "WeaponSwingExtra");
		queue.Capture(&adapters, 1, now, player, "xMSL_RecovWinOpen");
		queue.Capture(nullptr, 1, now, player, "WeaponSwing");
		std::string source = "weaponswing";
		queue.Capture(&adapters, 1, now, player, source);
		source.assign("overwritten");
		queue.Capture(&adapters, 1, now + 1ms, 23, "msl_RecovWinOpen");
		std::vector<std::string> tags;
		queue.Drain(1, Queue::capacity, [&](const Sample& a_row) {
			Require(a_row.at == now + 1ms * tags.size() && a_row.id == (tags.empty() ? player : 23),
				"U3 queue: actor or capture time was lost");
			tags.emplace_back(a_row.Tag());
		});
		Require(tags == std::vector<std::string>{ "weaponswing", "msl_RecovWinOpen" },
			"U3 filter: exact and prefix rules must select and copy only matching tags");
		Require(rows[0].Hits() == 1 && rows[1].Hits() == 1, "U3 filter: only matching rows count hits");

		const auto count = static_cast<ActorId>(Queue::capacity);
		for (ActorId id = 1; id <= count + 3; ++id) {
			queue.Capture(&adapters, 1, now, id, "WeaponSwing");
		}
		ActorId next = 1;
		const auto overflow = queue.Drain(1, Queue::capacity, [&](const Sample& a_row) {
			Require(a_row.id == next++, "U3 queue: FIFO ordering lost on wraparound");
		});
		const auto empty = queue.Drain(1, Queue::capacity, [](const Sample&) {});
		Require(overflow.queue == 3 && empty.queue == 0, "U3 queue: overflow count must clear on read");
		Require(next == count + 1 && rows[0].Hits() == 1 + count + 3,
			"U3 queue: overflow must keep the oldest rows and still count matched tags");

		for (ActorId id = 1; id <= count + 1; ++id) {
			queue.Capture(&adapters, 1, now, id, "WeaponSwing");
		}
		queue.Begin(2);
		Require(queue.Resume(2, [] { return true; }), "U3 queue: second epoch did not open");
		queue.Capture(&adapters, 1, now, 1, "WeaponSwing");  // late producer from the old epoch
		for (ActorId id = 2; id <= count; ++id) {
			queue.Capture(&adapters, 2, now, id, "WeaponSwing");
		}
		queue.Capture(&adapters, 1, now, 1, "WeaponSwing");
		next = 2;
		const auto newEpoch = queue.Drain(2, Queue::capacity, [&](const Sample& a_row) {
			Require(a_row.id == next++, "U3 queue: a stale row survived the transition");
		});
		Require(newEpoch.queue == 0, "U3 queue: old overflow leaked into the new epoch");
		Require(next == count + 1, "U3 queue: the new epoch could not reuse the ring");
		std::cout << "U3 queue OK: tag filters and hits, copy lifetime, FIFO wraparound, overflow and epoch reset\n";
	}

	void ConcurrentQueue()
	{
		const auto adapters = TagAdapters();
		Queue queue;
		queue.Begin(1);
		Require(queue.Resume(1, [] { return true; }), "U3 queue: concurrent epoch did not open");
		constexpr auto perProducer = 4096u;
		constexpr auto producerCount = 4u;
		std::atomic_uint32_t complete{};
		std::array<std::jthread, producerCount> producers;
		for (std::uint32_t producer = 0; producer < producerCount; ++producer) {
			producers[producer] = std::jthread([&, producer] {
				for (std::uint32_t i = 0; i < perProducer; ++i) {
					queue.Capture(&adapters, 1, Clock::now(), producer * perProducer + i + 1, "WeaponSwing");
				}
				complete.fetch_add(1, std::memory_order_acq_rel);
			});
		}
		std::array<ActorId, producerCount> previous{};
		std::uint32_t written = 0;
		std::uint32_t dropped = 0;
		const auto visit = [&](const Sample& a_row) {
			Require(a_row.id > 0 && a_row.id <= perProducer * producerCount && a_row.Tag() == "WeaponSwing",
				"U3 queue: concurrent producers published an incomplete row");
			const auto producer = (a_row.id - 1) / perProducer;
			Require(a_row.id > previous[producer], "U3 queue: concurrent producer lost its FIFO order");
			previous[producer] = a_row.id;
			++written;
		};
		while (complete.load(std::memory_order_acquire) != producerCount) {
			dropped += queue.Drain(1, Queue::capacity, visit).queue;
			std::this_thread::yield();
		}
		dropped += queue.Drain(1, Queue::capacity, visit).queue;
		Require(written > 0 && written + dropped == producerCount * perProducer,
			"U3 queue: concurrent accepted and dropped counts must account for every match");
		std::cout << "U3 queue concurrent OK: four producers, 16384 matches accounted for\n";
	}

	void ConcurrentConsumers()
	{
		const auto adapters = TagAdapters();
		Queue queue;
		queue.Begin(1);
		Require(queue.Resume(1, [] { return true; }), "U3 consumers: first epoch did not open");
		for (std::size_t i = 0; i < Queue::capacity + 2; ++i) {
			queue.Capture(&adapters, 1, Clock::now(), player, "WeaponSwing");
		}

		std::latch visiting(1), finishDrain(1), beginStarted(1);
		std::promise<void> beginFinished;
		auto began = beginFinished.get_future();
		Queue::DrainLosses oldLosses;
		std::jthread worker([&] {
			oldLosses = queue.Drain(1, 1, [&](const Sample&) {
				visiting.count_down();
				finishDrain.wait();
			});
		});
		visiting.wait();
		std::jthread poll([&] {
			beginStarted.count_down();
			queue.Begin(2);
			beginFinished.set_value();
		});
		beginStarted.wait();
		const bool beginBlocked = began.wait_for(100ms) == std::future_status::timeout;
		finishDrain.count_down();
		worker.join();
		poll.join();
		Require(beginBlocked, "U3 consumers: Begin entered while Drain held a ring slot");
		Require(oldLosses.queue == 2 && oldLosses.budget == Queue::capacity - 1,
			"U3 consumers: Begin interrupted the drain's loss accounting");
		Require(queue.Epoch() == 0 && queue.Resume(2, [] { return true; }),
			"U3 consumers: Begin did not close the old capture epoch before resume");

		for (std::size_t i = 0; i < Queue::capacity + 3; ++i) {
			queue.Capture(&adapters, 2, Clock::now(), 23, "WeaponSwing");
		}
		{
			const auto paused = queue.Pause();
		}
		std::size_t visited = 0;
		const auto visit = [&](const Sample&) { ++visited; };
		const auto paused = queue.Drain(2, Queue::capacity, visit);
		Require(visited == 0 && paused.queue == 0 && paused.budget == 0,
			"U3 consumers: paused drain advanced the ring or took its losses");
		Require(queue.Resume(2, [] { return true; }), "U3 consumers: second epoch did not resume");
		const auto stale = queue.Drain(1, Queue::capacity, visit);
		Require(visited == 0 && stale.queue == 0 && stale.budget == 0,
			"U3 consumers: stale worker consumed the new epoch's samples or losses");
		const auto resumed = queue.Drain(2, Queue::capacity, visit);
		Require(visited == Queue::capacity && resumed.queue == 3 && resumed.budget == 0,
			"U3 consumers: new epoch did not drain intact after pause and stale call");
		std::cout << "U3 consumers OK: Begin serialized with drain and loss counts; paused and stale drains skipped\n";
	}

	void EnemyTracking()
	{
		using Admission = Enemies::Admission;
		Enemies enemies;
		constexpr EnemyStatus ready{ .alive = true, .inCombat = true, .loaded = true };
		constexpr EnemyStatus noCombat{ .alive = true, .loaded = true };
		constexpr EnemyStatus unloaded{ .alive = true, .inCombat = true };
		constexpr EnemyStatus teammate{ .alive = true, .inCombat = true, .playerSide = true, .loaded = true };
		Require(enemies.Track(1, noCombat).admission == Admission::ignored && enemies.Tracked().empty(),
			"U3 enemies: a candidate whose combat ended must not be tracked");
		Require(enemies.Track(1, unloaded).admission == Admission::unloaded &&
			enemies.Track(1, teammate).admission == Admission::ignored && enemies.Tracked().empty(),
			"U3 enemies: a candidate must be a loaded enemy");
		for (ActorId id = 1; id <= 32; ++id) {
			Require(enemies.Track(id, ready).admission == Admission::added, "U3 enemies: capacity reached before 32 tracked");
		}
		Require(enemies.Track(33, ready).admission == Admission::full && enemies.Track(1, ready).admission == Admission::ignored &&
			enemies.Tracked().size() == 32, "U3 enemies: 33rd candidate must be refused and duplicates ignored");

		int attaches = 0;
		int detaches = 0;
		bool attachSucceeds = true;
		const auto setSink = [&](bool a_attach) {
			if (a_attach) {
				++attaches;
				return attachSucceeds;
			}
			++detaches;
			return true;
		};
		const auto refresh = [&](EnemyStatus a_status, GraphId a_graph, std::size_t a_index = 0) {
			return enemies.Refresh(a_index, a_status, [&](Attachment& a_attachment, bool a_loaded) {
				a_attachment.Refresh(a_loaded ? a_graph : 0, false, setSink);
			});
		};
		const auto& enemy = enemies.Tracked().front();
		Require(refresh(ready, 101) && enemy.attachment.graph == 101 && attaches == 1,
			"U3 enemies: first graph did not attach");
		Require(refresh(ready, 101) && attaches == 1, "U3 enemies: unchanged graph was attached again");
		Require(refresh(unloaded, 101) && enemy.attachment.graph == 0 && detaches == 1 && enemies.Contains(1),
			"U3 enemies: loss of 3D must detach and keep tracking");
		Require(refresh(ready, 101) && enemy.attachment.graph == 101 && attaches == 2,
			"U3 enemies: 3D reload must attach without another combat notification");
		Require(refresh(ready, 102) && enemy.attachment.graph == 102 && attaches == 3,
			"U3 enemies: changed graph must reattach while 3D remains loaded");
		attachSucceeds = false;
		Require(refresh(ready, 103) && enemy.attachment.graph == 0 && attaches == 4 && enemies.Contains(1),
			"U3 enemies: failed attachment must be retried while tracking");
		attachSucceeds = true;
		Require(refresh(ready, 103) && enemy.attachment.graph == 103 && attaches == 5,
			"U3 enemies: retry did not attach the graph");
		Require(!refresh(teammate, 103) && detaches == 2 && !enemies.Contains(1) && enemies.Contains(32),
			"U3 enemies: becoming a teammate must detach and free a slot");
		Require(!refresh(noCombat, 0, enemies.Tracked().size() - 1) && !enemies.Contains(32) && !refresh({}, 0),
			"U3 enemies: combat end or missing actor must remove tracking");
		Require(enemies.Track(33, ready).admission == Admission::added, "U3 enemies: removal did not free capacity");
		enemies.Reset();
		Require(enemies.Tracked().empty(), "U3 enemies: a new run must clear tracked enemies");

		Attachment playerGraph;
		playerGraph.Refresh(201, false, setSink);
		playerGraph.Refresh(202, false, setSink);
		playerGraph.Refresh(202, true, setSink);
		Require(playerGraph.graph == 202 && attaches == 8, "U3 player: new graph and forced refresh must reattach");
		std::cout << "U3 enemies OK: combat eligibility, 32 cap, detach, reload, graph change, retry, new run; player refresh\n";
	}

	void EnemyRotation()
	{
		using Admission = Enemies::Admission;
		Enemies enemies;
		constexpr EnemyStatus ready{ .alive = true, .inCombat = true, .loaded = true };
		for (ActorId id = 1; id <= 32; ++id) {
			Require(enemies.Track(id, ready).admission == Admission::added, "U3 rotation: could not track 32 enemies");
			enemies.Tracked().back().attachment.graph = 100 + id;
		}
		ActorId first = 1;
		bool changed = false;
		unsigned detaches = 0;
		const auto poll = [&] {
			ActorId next = first;
			enemies.CheckTracked([&](std::size_t a_index) {
				auto& enemy = enemies.Tracked()[a_index];
				const auto id = enemy.id;
				Require(id == next++, "U3 rotation: skipped or repeated a tracked enemy");
				const auto status = changed && id == 1 ? EnemyStatus{} : ready;
				const GraphId graph = changed && id == 2 ? 202 : 100 + id;
				enemies.Refresh(a_index, status, [&](Attachment& a_attachment, bool a_loaded) {
					a_attachment.Refresh(a_loaded ? graph : 0, false, [&](bool a_attach) {
						if (!a_attach) {
							++detaches;
						}
						return true;
					});
				});
			}, [](const Enemy&) { return true; });
			Require(next == first + 4, "U3 rotation: a full poll must check exactly four tracked enemies");
			first = next == 33 ? 1 : next;
		};
		for (int i = 0; i < 8; ++i) {
			poll();
		}
		Require(first == 1, "U3 rotation: eight polls did not cover all 32 once");

		poll();
		changed = true;
		for (int i = 0; i < 7; ++i) {
			poll();
			Require(enemies.Contains(1) && enemies.Tracked()[1].attachment.graph == 102 && detaches == 0,
				"U3 rotation: detach or graph change ran before the next turn");
		}
		poll();
		Require(!enemies.Contains(1) && enemies.Tracked().front().id == 2 &&
			enemies.Tracked().front().attachment.graph == 202 && enemies.Tracked().front().mapped && detaches == 1,
			"U3 rotation: next turn did not remove and reattach without skipping the following enemy");
		const auto [admission, added] = enemies.Track(33, ready);
		Require(admission == Admission::added && added->id == 33,
			"U3 rotation: a new candidate must be admitted in the poll that frees its slot");
		added->attachment.Refresh(233, false, [](bool a_attach) { return a_attach; });
		enemies.TryMapping(*added, [] { return true; });
		Require(added->attachment.graph == 233 && added->mapped, "U3 rotation: first attach and mapping must be immediate");
		enemies.Reset();
		Require(enemies.Track(50, ready).admission == Admission::added, "U3 rotation: could not track in a new run");
		unsigned checked = 0;
		enemies.CheckTracked([&](std::size_t a_index) {
			Require(a_index == 0 && enemies.Tracked()[a_index].id == 50, "U3 rotation: reset retained the cursor");
			++checked;
		}, [](const Enemy&) { return true; });
		Require(checked == 1, "U3 rotation: a poll with fewer than four enemies must check each once");
		std::cout << "U3 rotation OK: four per poll, all 32 in eight polls, detach/reattach on turn, immediate admission\n";
	}

	void EnemyRotationWithReplacements()
	{
		Enemies enemies;
		constexpr EnemyStatus ready{ .alive = true, .inCombat = true, .loaded = true };
		std::array<unsigned, Enemies::capacity + 10> lastCheck{};
		for (ActorId id = 1; id <= Enemies::capacity; ++id) {
			Require(enemies.Track(id, ready).enemy != nullptr, "U3 rotation replacement: initial admission failed");
		}

		for (unsigned poll = 1; poll <= 17; ++poll) {
			const bool replace = poll >= 2 && poll <= 9;
			unsigned checks = 0;
			enemies.CheckTracked([&](std::size_t a_index) {
				const auto id = enemies.Tracked()[a_index].id;
				const bool departed = checks == 0 && replace;
				++checks;
				Require(lastCheck[id] != poll && poll - lastCheck[id] <= 8,
					"U3 rotation replacement: repeated a turn or delayed it past eight polls");
				lastCheck[id] = poll;
				enemies.Refresh(a_index, departed ? EnemyStatus{} : ready, [](Attachment&, bool) {});
			}, [](const Enemy&) { return true; });
			Require(checks == 4, "U3 rotation replacement: wrong number of checks");
			if (replace) {
				const auto id = static_cast<ActorId>(Enemies::capacity + poll - 1);
				Require(enemies.Track(id, ready).enemy != nullptr, "U3 rotation replacement: freed slot was not reused");
				lastCheck[id] = poll;  // Admission inspects the actor.
			}
			for (const auto& enemy : enemies.Tracked()) {
				Require(poll - lastCheck[enemy.id] < 8, "U3 rotation replacement: an enemy missed its eighth poll");
			}
		}
		std::cout << "U3 rotation replacement OK: every enemy checked within eight polls during repeated replacements\n";
	}

	void DeferredEnemies()
	{
		Enemies enemies;
		constexpr EnemyStatus ready{ .alive = true, .inCombat = true, .loaded = true };
		std::array<EnemyStatus, 42> statuses;
		statuses.fill(ready);
		for (ActorId id = 1; id <= Enemies::capacity; ++id) {
			Require(enemies.Track(id, ready).enemy != nullptr, "U3 deferred: initial admission failed");
		}
		std::vector<ActorId> attempts;
		const auto poll = [&](std::span<const ActorId> a_pending) {
			attempts.clear();
			enemies.PollCandidates(a_pending, [&](ActorId a_id) {
				attempts.push_back(a_id);
				return enemies.Track(a_id, statuses[a_id]).admission;
			});
		};

		constexpr std::array<ActorId, 8> newcomers{ 33, 34, 35, 36, 37, 38, 39, 40 };
		poll(newcomers);
		Require(attempts.empty(), "U3 deferred: expected zero new candidate lookups at capacity");
		poll({});
		Require(attempts.empty(), "U3 deferred: expected zero deferred retries at capacity");

		statuses[33].alive = false;
		statuses[34].inCombat = false;
		statuses[35].playerSide = true;
		statuses[36] = {};
		statuses[37].loaded = false;
		enemies.Refresh(0, {}, [](Attachment&, bool) {});
		enemies.Refresh(0, {}, [](Attachment&, bool) {});
		constexpr std::array<ActorId, 3> later{ 33, 41, 3 };
		poll(later);
		Require(enemies.Contains(38) && enemies.Contains(39) && enemies.Tracked().size() == Enemies::capacity &&
			attempts == std::vector<ActorId>{ 33, 34, 35, 36, 37, 38, 39 },
			"U3 deferred: candidates must be checked in arrival order until the slots are filled");

		statuses.fill(ready);
		enemies.Refresh(0, {}, [](Attachment&, bool) {});
		poll({});
		Require(enemies.Contains(37) && attempts == std::vector<ActorId>{ 37 },
			"U3 deferred: invalid candidates survived or the unloaded candidate was dropped");
		enemies.Refresh(0, {}, [](Attachment&, bool) {});
		enemies.Refresh(0, {}, [](Attachment&, bool) {});
		poll({});
		Require(enemies.Contains(40) && enemies.Contains(41) && attempts == std::vector<ActorId>{ 40, 41 },
			"U3 deferred: waiting candidates lost their order when tracking became full again");

		constexpr std::array<ActorId, 1> finalCandidate{ 33 };
		poll(finalCandidate);
		enemies.ClearDeferred();  // A change of epoch also clears deferred candidates on a failed load.
		enemies.Refresh(0, {}, [](Attachment&, bool) {});
		poll({});
		Require(attempts.empty(), "U3 deferred: a candidate survived the epoch change");
		std::cout << "U3 deferred OK: zero candidate lookups at capacity, FIFO admission into freed slots, invalid candidates removed, unloaded candidate retained, epoch cleared\n";
	}

	void DeferredEnemyLimit()
	{
		Enemies enemies;
		constexpr EnemyStatus ready{ .alive = true, .inCombat = true, .loaded = true };
		constexpr EnemyStatus unloaded{ .alive = true, .inCombat = true };
		for (ActorId id = 1; id <= Enemies::capacity; ++id) {
			Require(enemies.Track(id, ready).enemy != nullptr, "U3 deferred limit: initial admission failed");
		}
		std::array<ActorId, Enemies::deferredCapacity + 2> newcomers;
		std::iota(newcomers.begin(), newcomers.end(), static_cast<ActorId>(Enemies::capacity + 1));
		const std::array duplicate{ newcomers[2] };
		const auto admit = [&](ActorId a_id) { return enemies.Track(a_id, unloaded).admission; };
		enemies.PollCandidates(newcomers, admit);
		enemies.PollCandidates(duplicate, admit);

		enemies.Refresh(0, {}, [](Attachment&, bool) {});
		auto next = duplicate.front();
		enemies.PollCandidates({}, [&](ActorId a_id) {
			Require(a_id == next++, "U3 deferred limit: retry order changed or did not evict the oldest candidate");
			return admit(a_id);
		});
		Require(next == newcomers.back() + 1, "U3 deferred limit: incorrect retry count");
		std::cout << "U3 deferred limit OK: oldest candidates evicted at 32, duplicates do not requeue\n";
	}

	void DeferredDuplicatesAfterEviction()
	{
		Enemies enemies;
		constexpr EnemyStatus ready{ .alive = true, .inCombat = true, .loaded = true };
		constexpr EnemyStatus unloaded{ .alive = true, .inCombat = true };
		for (ActorId id = 1; id <= Enemies::capacity; ++id) {
			Require(enemies.Track(id, ready).enemy != nullptr, "U3 deferred duplicates: initial admission failed");
		}
		constexpr auto firstDeferred = static_cast<ActorId>(Enemies::capacity + 1);
		constexpr auto newcomer = static_cast<ActorId>(firstDeferred + Enemies::deferredCapacity);
		std::array<ActorId, Enemies::deferredCapacity + 1> notifications;
		notifications.front() = newcomer;
		const auto existing = std::span(notifications).subspan(1);
		std::iota(existing.begin(), existing.end(), firstDeferred);

		std::vector<ActorId> attempts;
		const auto admit = [&](ActorId a_id) {
			attempts.push_back(a_id);
			return enemies.Track(a_id, unloaded).admission;
		};
		enemies.PollCandidates(existing, admit);
		enemies.PollCandidates(notifications, admit);
		Require(attempts.empty(), "U3 deferred duplicates: expected zero candidate lookups at capacity");

		enemies.Refresh(0, {}, [](Attachment&, bool) {});
		enemies.PollCandidates({}, admit);
		Require(attempts.size() == Enemies::deferredCapacity && attempts.back() == newcomer &&
			std::ranges::equal(std::span(attempts).first(attempts.size() - 1), existing.subspan(1)),
			"U3 deferred duplicates: expected only the oldest candidate to be evicted and the newcomer to stay last");
		std::cout << "U3 deferred duplicates OK: oldest evicted once, other candidates kept in order and newcomer retained\n";
	}

	void BowSignals()
	{
		using combat::ActionType;
		combat::State state;
		BowTags tags;
		const Clock::time_point epochStart{ 1s };
		const auto signal = [&](std::string_view a_tag, Clock::duration a_delay) {
			tags.Observe(a_tag, epochStart + a_delay);
		};
		const auto read = [&] { state.ObserveBowTags(1, tags.Since(epochStart)); };
		const auto action = [&](ActionType a_type, Clock::duration a_delay) {
			read();
			state.ObserveBowAction(1, a_type, epochStart + a_delay);
		};
		const auto shot = [&](Clock::duration a_delay) {
			read();
			return state.TakeFullDraw(1, epochStart + a_delay);
		};

		signal("BowDrawn", -1ms);
		signal("BowDrawnExtra", 1ms);
		Require(!shot(1500us), "U3 bow: old epoch and nonexact bow tags must be ignored");
		signal("bowDrawStart", 2ms);
		signal("BowDrawn", 3ms);
		Require(shot(3500us) && !shot(3600us), "U3 bow: graph can mark full draw, once per shot");

		signal("bowDrawStart", 4ms);
		action(ActionType::bowDraw, 5ms);
		signal("BOWDRAWSTART", 6ms);  // canceled at full draw, no release
		signal("bowdrawn", 5ms);      // a late producer still carries the earlier capture time
		action(ActionType::bowRelease, 7ms);
		Require(!shot(7500us), "U3 bow: a later start must invalidate a canceled draw from both sources");

		signal("bowDrawStart", 8ms);
		action(ActionType::bowDraw, 9ms);
		action(ActionType::bowRelease, 10ms);
		Require(shot(10500us), "U3 bow: SKSE draw and release still report true with graph starts");
		signal("bowDrawStart", 11ms);
		action(ActionType::bowRelease, 13ms);
		signal("BowDrawn", 12ms);
		Require(shot(13500us), "U3 bow: a graph signal captured before release may be read after it");
		signal("bowDrawStart", 14ms);
		signal("BowDrawn", 15ms);
		action(ActionType::bowRelease, 16ms);
		signal("bowDrawStart", 17ms);
		Require(!shot(18ms), "U3 bow: a new partial draw must supersede an older released full draw");

		state.ObserveBowTags(2, tags.Since(epochStart + 20ms));
		Require(!state.TakeFullDraw(2, epochStart + 21ms), "U3 bow: a new epoch must start without a draw");
		std::cout << "U3 bow OK: graph and action draw signals, cancellation, late publication and epoch isolation\n";
	}

	void BowShotBoundaries()
	{
		using combat::ActionType;
		const auto at = [](std::chrono::milliseconds a_ms) { return Clock::time_point(a_ms); };
		{
			combat::State state;
			state.ObserveBowTags(1, { .start = at(10ms) });
			state.ObserveBowAction(1, ActionType::bowRelease, at(20ms));
			state.ObserveBowTags(1, { .drawn = at(21ms) });
			Require(!state.TakeFullDraw(1, at(22ms)), "U3 bow: BowDrawn captured after release counted as full draw");
		}
		{
			combat::State state;
			state.ObserveBowTags(1, { .start = at(10ms) });
			state.ObserveBowAction(1, ActionType::bowDraw, at(20ms));
			state.ObserveBowAction(1, ActionType::bowRelease, at(25ms));
			Require(state.TakeFullDraw(1, at(26ms)), "U3 bow: full draw was lost before the first shot");
			state.ObserveBowTags(1, { .drawn = at(20ms) });
			state.ObserveBowAction(1, ActionType::bowRelease, at(30ms));
			Require(!state.TakeFullDraw(1, at(31ms)), "U3 bow: late BowDrawn from first shot leaked into the second shot");
		}
		{
			combat::State state;
			state.ObserveBowTags(1, { .start = at(10ms) });
			state.ObserveBowTags(1, { .start = at(30ms) });
			state.ObserveBowAction(1, ActionType::bowDraw, at(20ms));
			state.ObserveBowAction(1, ActionType::bowRelease, at(40ms));
			Require(!state.TakeFullDraw(1, at(41ms)), "U3 bow: delayed old kBowDraw leaked past the new start");
		}
		{
			combat::State state;
			state.ObserveBowTags(1, { .start = at(10ms) });
			state.ObserveBowAction(1, ActionType::bowDraw, at(19ms));
			state.ObserveBowAction(1, ActionType::bowRelease, at(20ms));
			state.ObserveBowTags(1, { .drawn = at(21ms) });
			Require(state.TakeFullDraw(1, at(22ms)), "U3 bow: late graph tag hid valid action draw evidence");
		}
		{
			combat::State state;
			state.ObserveBowTags(1, { .start = at(10ms), .drawn = at(23ms) });
			Require(!state.TakeFullDraw(1, at(22ms)), "U3 bow: BowDrawn captured after shot counted without release");
		}
		std::cout << "U3 bow window OK: release and shot cutoff, previous shot, delayed old action, independent sources\n";
	}
}

void TestAnim()
{
	FilterAndQueue();
	ConcurrentQueue();
	ConcurrentConsumers();
	EnemyTracking();
	EnemyRotation();
	EnemyRotationWithReplacements();
	DeferredEnemies();
	DeferredEnemyLimit();
	DeferredDuplicatesAfterEviction();
	BowSignals();
	BowShotBoundaries();
}
