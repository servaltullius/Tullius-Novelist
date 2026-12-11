#include "../src/DamageHook.h"

#include <iostream>
#include <limits>
#include <stdexcept>
#include <thread>

#if TN_MENU_TRACE
#include <format>
#include <fstream>
#include <Windows.h>
#endif

using namespace recorder;
using namespace std::chrono_literals;

namespace
{
	void Require(bool a_ok, const char* a_message)
	{
		if (!a_ok) {
			throw std::runtime_error(a_message);
		}
	}

	struct Actor
	{
		bool playerSide;
	};

	struct Observer
	{
		enum class Failure { none, filter, observe, check, record };

		struct Timing
		{
			bool& running;
			~Timing() { running = false; }
		};

		DamageSides Filter(const Actor*, const Actor*)
		{
			++filters;
#if TN_MENU_TRACE
			filterQpc = TraceQpc();
#endif
			if (failure == Failure::filter) {
				throw std::runtime_error("filter fault");
			}
			return sides;
		}

		Timing Time()
		{
			timing = true;
			return Timing{ timing };
		}

		Observation Observe()
		{
			++observations;
			if (failure == Failure::observe) {
				throw std::runtime_error("observe fault");
			}
			return { .active = active };
		}

		const Actor* CheckAttacker(const Actor* a_actor)
		{
			++checks;
			if (failure == Failure::check) {
				throw std::runtime_error("check fault");
			}
			return a_actor == invalid ? nullptr : a_actor;
		}

		bool IsPlayerSide(const Actor* a_actor)
		{
			Require(a_actor != nullptr, "observer received a null damage target");
			return a_actor->playerSide;
		}

		void Record(const Observation&, const Actor&, const Actor* a_attacker, const Actor* a_unverifiedAttacker,
			float, bool a_targetSide)
		{
#if TN_MENU_TRACE
			recordQpc = TraceQpc();
#endif
			recordTimed = timing;
			if (failure == Failure::record) {
				throw std::runtime_error("record fault");
			}
			attacker = a_attacker;
			unverifiedAttacker = a_unverifiedAttacker;
			targetSide = a_targetSide;
			++records;
		}

		void Error() noexcept { ++errors; }

		DamageSides sides{ true, false };
		bool active{ true };
		const Actor* invalid{};
		Failure failure{};
		bool timing{};
		bool recordTimed{};
		bool targetSide{};
		const Actor* attacker{};
		const Actor* unverifiedAttacker{};
		unsigned filters{};
		unsigned observations{};
		unsigned checks{};
		unsigned records{};
		unsigned errors{};
#if TN_MENU_TRACE
		std::int64_t filterQpc{};
		std::int64_t recordQpc{};
#endif
	};

	void DamageDispatch()
	{
		Actor playerSide{ true };
		Actor npc{ false };
		auto* invalid = reinterpret_cast<Actor*>(std::uintptr_t{ 8 });
		const auto run = [](Observer& a_observer, Actor* a_target, Actor* a_attacker, bool a_throwOriginal = false) {
			struct OriginalFault {};
			unsigned originals = 0;
			bool originalThrew = false;
			try {
				DispatchDamage(a_observer, [&](Actor* a_originalTarget, Actor* a_originalAttacker, float a_reported) {
					++originals;
					Require(a_originalTarget == a_target && a_originalAttacker == a_attacker && a_reported == -0.25f,
						"damage dispatch changed original arguments");
					Require(!a_observer.timing, "damage timing included the original");
					if (a_throwOriginal) {
						throw OriginalFault{};
					}
				}, a_target, a_attacker, -0.25f);
			} catch (OriginalFault&) {
				originalThrew = true;
			}
			Require(originals == 1 && originalThrew == a_throwOriginal, "damage dispatch did not chain exactly once");
		};

		Observer unrelated{ .sides = {} };
		run(unrelated, &npc, invalid);
		Require(unrelated.observations == 0 && unrelated.checks == 0 && unrelated.records == 0,
			"unrelated damage reached observation");
		Observer noTarget{ .sides = { false, true } };
		run(noTarget, nullptr, &playerSide);
		Require(noTarget.filters == 0 && noTarget.observations == 0 && noTarget.checks == 0 && noTarget.records == 0 &&
			noTarget.errors == 0, "null target entered the damage observer");
		std::cout << "damage null target: observer untouched, original called once with unchanged arguments\n";
		Observer inactive{ .active = false };
		run(inactive, &playerSide, invalid);
		Require(inactive.observations == 1 && inactive.checks == 0 && inactive.records == 0,
			"inactive damage reached pointer checks");
		Observer liveTarget{ .sides = { false, true }, .invalid = &npc };
		run(liveTarget, &npc, &playerSide);
		Require(liveTarget.checks == 1 && liveTarget.records == 1 && liveTarget.attacker == &playerSide,
			"live virtual-call target was passed to the pointer validator");
		Observer badAttacker{ .invalid = invalid };
		run(badAttacker, &playerSide, invalid);
		Require(badAttacker.checks == 1 && badAttacker.records == 1 && badAttacker.targetSide && !badAttacker.attacker &&
			badAttacker.unverifiedAttacker == invalid, "valid allied target lost damage with an unverified attacker");
		Observer invalidAttackingSide{ .sides = { false, true }, .invalid = invalid };
		run(invalidAttackingSide, &npc, invalid);
		Require(invalidAttackingSide.records == 0, "unverified attacker was counted as the player side");
		Observer formerTeammate;
		run(formerTeammate, &npc, nullptr);
		Require(formerTeammate.records == 0, "damage accepted a former teammate from the snapshot");
		Observer formerAttacker{ .sides = { false, true } };
		run(formerAttacker, &npc, &npc);
		Require(formerAttacker.records == 0, "damage accepted an attacker that left the player side");
		for (const auto fault : { Observer::Failure::filter, Observer::Failure::observe,
			Observer::Failure::check, Observer::Failure::record }) {
			Observer faulting{ .failure = fault };
			run(faulting, &playerSide, nullptr);
			Require(faulting.errors == 1 && faulting.records == 0, "damage dispatch missed an observer exception");
		}
		Observer normal{ .sides = { false, true } };
		run(normal, &npc, &playerSide, true);
		Require(normal.recordTimed, "damage timing was off during Record");
		Require(normal.records == 1 && normal.errors == 0 && !normal.targetSide && normal.attacker == &playerSide &&
			!normal.unverifiedAttacker, "verified player attacker or original exception was mishandled");
		Observer alliedTarget{ .sides = { false, true } };
		run(alliedTarget, &playerSide, &playerSide);
		Require(alliedTarget.targetSide, "player-side target was missed in a call selected by its attacker");
		std::cout << "U1 E/H dispatch: target trusted, attacker validated, live sides rechecked, "
			"Filter through Record faults caught, Record timed, original called once with unchanged arguments\n";
	}

#if TN_MENU_TRACE
	void DamageTrace()
	{
		LARGE_INTEGER frequency{};
		Require(QueryPerformanceFrequency(&frequency) != FALSE, "damage trace QPC frequency missing");
		const auto capture = std::make_unique<TraceCapture>(frequency.QuadPart);
		SetTraceCalls(capture.get());
		struct ClearTrace
		{
			~ClearTrace() { SetTraceCalls(nullptr); }
		} const clearTrace;
		Actor ally{ true };
		const auto call = [&](Observer& a_observer, std::string_view a_metric) {
			const auto index = capture->rows.Reserved();
			DispatchDamage(a_observer, [&](Actor*, Actor*, float) {
				const auto* row = capture->rows.Ready(index);
				Require(capture->rows.Reserved() == index + 1 && row &&
					row->metric == a_metric && row->depth == 0, "damage hook did not emit exactly one depth-zero row");
				const auto offsetNs = [&](std::int64_t a_qpc) {
					return (a_qpc - row->qpc) * 1'000'000'000 / capture->qpcHz;
				};
				Require(a_observer.filterQpc >= row->qpc && offsetNs(a_observer.filterQpc) <= row->durNs,
					"damage trace excluded the filter");
				if (a_observer.records) {
					Require(a_observer.recordQpc >= row->qpc && offsetNs(a_observer.recordQpc) <= row->durNs,
						"damage trace excluded Record");
				}
				Require(offsetNs(TraceQpc()) >= row->durNs, "damage trace extended into the original");
			}, &ally, static_cast<Actor*>(nullptr), -5.0f);
		};
		Observer fast{ .sides = {} };
		call(fast, "damage.skip");
		Observer inactive{ .active = false };
		call(inactive, "damage");
		Observer filterFault{ .failure = Observer::Failure::filter };
		call(filterFault, "damage.skip");
		const auto outer = capture->rows.Reserved();
		{
			TraceCall poll(Metric::poll);
			Observer relevant;
			call(relevant, "damage");
		}
		const auto* poll = capture->rows.Ready(outer);
		const auto* damage = capture->rows.Ready(outer + 1);
		Require(poll && damage && poll->excludedNs == damage->durNs,
			"enclosing trace did not subtract the independent damage interval");
		std::cout << "U1 B trace capture: one depth-zero row per call, Filter and Record included, original excluded, "
			"nested damage counted once\n";
	}

	void DamageStageTrace(const std::filesystem::path& a_root)
	{
		struct StageObserver : Observer
		{
			Recorder& recorder;

			Observation Observe() { return active ? recorder.Observe() : Observation{}; }

			void Record(const Observation& a_observed, const Actor&, const Actor*, const Actor*, float, bool)
			{
				auto* damage = ActiveDamageTrace();
				Require(damage && g_menuTraceSignals == &damage->sub, "damage substage scope missing");
				MenuSubTimer body(&MenuTraceSignals::emitBodyNs);
				++damage->sub.entityCount;
				++damage->sub.entityCacheMisses;
				std::string json = R"({"target":{"key":"player","name":"Player"},"attacker":null,)"
					R"("reported":-5,"hpAfter":95,"hpMax":100})";
				body.Finish();
				damage->recordAttempted = true;
				DamageStageTimer record(damage, &DamageTraceSample::recordNs);
				Require(recorder.RecordEvent(a_observed.epoch, { Kind::damage, Class::detail, 0, std::move(json) }) == 1,
					"synthetic damage event was not queued");
			}
		};

		Recorder recorder({ .root = a_root / "damage-stage-recorder", .runtime = "test" });
		recorder.NewGame();
		LARGE_INTEGER frequency{};
		Require(QueryPerformanceFrequency(&frequency) != FALSE, "damage stage QPC frequency missing");
		const auto capture = std::make_unique<TraceCapture>(frequency.QuadPart);
		SetTraceCalls(capture.get());
		struct ClearTrace
		{
			~ClearTrace() { SetTraceCalls(nullptr); }
		} const clearTrace;

		Actor ally{ true };
		std::array<std::uint64_t, 2> indices{};
		{
			TraceCall menu(Metric::menu);
			StageObserver observer{ {}, recorder };
			for (auto& index : indices) {
				index = capture->rows.Reserved();
				DispatchDamage(observer, [&](Actor*, Actor*, float) {
					Require(!ActiveDamageTrace() && g_menuTraceSignals == &menu.Menu()->signals,
						"damage did not restore the enclosing menu before chaining");
				}, &ally, static_cast<Actor*>(nullptr), -5.0f);
				observer.active = false;
			}
			Require(observer.errors == 0 && menu.Menu()->signals.entityCount == 0 &&
				menu.Menu()->signals.recordLockedNs == 0, "damage counters leaked to menu or observer failed");
		}
		Require(!g_menuTraceSignals, "stage counters leaked beyond menu");

		std::ofstream output(a_root / "damage-stages.jsonl", std::ios::binary);
		output << std::format(R"({{"type":"header","schema":1,"mode":"recorder","runtime":"test",)"
			R"("qpcHz":{},"tscHz":null,"frameHook":{{"status":"installed"}}}})" "\n", frequency.QuadPart);
		for (const auto index : indices) {
			const auto* row = capture->rows.Ready(index);
			Require(row && row->metric == "damage", "synthetic damage trace row missing");
			const auto& damage = std::get<DamageTraceSample>(row->detail);
			const bool attempted = index == indices.front();
			Require(damage.recordAttempted == attempted && damage.sub.entityCount == (attempted ? 1u : 0u),
				"damage stage data does not match the path");
			Require(damage.sub.entityCacheMisses == (attempted ? 1u : 0u) && damage.sub.entityCacheHits == 0,
				"damage stage cache counters do not match the path");
			Require(attempted ? damage.recordNs > 0 :
				damage.checkNs == 0 && damage.recordNs == 0 && damage.sub.emitBodyNs == 0,
				"damage stage timing spilled into an unvisited path");
			Require(damage.sub.notifyNs == 0, "a damage trace below the queue threshold should have no notification cost");
			auto json = std::format(R"({{"type":"call","metric":"damage","qpc":{},"durNs":{},"excludedNs":{},)"
				R"("cycles":null,"depth":{})", row->qpc, row->durNs, row->excludedNs, row->depth);
			AppendDamageTrace(json, damage);
			output << json << "}\n";
		}
		output.close();
		Require(static_cast<bool>(output), "synthetic damage trace write failed");
		std::cout << "U1 damage stages: wrote two damage rows (RecordEvent attempted and inactive), menu scope restored\n";
	}
#endif

	void DamageWindows()
	{
		DamageState state;
		const Observation observed{ .active = true };
		const Clock::time_point start{ 1s };
		const auto tick = [&](std::uint32_t a_target, std::optional<std::uint32_t> a_attacker,
			float a_damage, float a_health, float a_max, auto a_offset) {
			const DamageSample sample{ .target = a_target, .reported = a_damage, .hpAfter = a_health, .hpMax = a_max,
				.player = false, .targetSide = true, .attacker = a_attacker };
			return *state.Evaluate(observed, sample, 0.001, start + a_offset);
		};
		const auto first = tick(1, 10, -0.125f, 90, 100, 0ms);
		Require(first.dot && !first.ignored && !first.bigHit, "attacker's DoT went through damage promotion");
		Require(tick(1, 10, -0.375f, 87, 100, 1s).dot && tick(1, 10, -0.25f, 89, 110, 4s).dot,
			"DoT was not diverted from the damage row");
		Require(tick(2, 10, -0.25f, 60, 75, 1s).dot, "second target did not start its own window");
		Require(tick(1, 20, -0.25f, 88, 100, 2s).dot, "second attacker did not start its own window");
		Require(state.TakeDue(observed, start + 4999ms).empty(), "DoT emitted before five seconds");
		Require(tick(1, 10, -0.25f, 70, 110, 5s).dot, "boundary tick did not start a new DoT window");
		const auto due = state.TakeDue(observed, start + 5s);
		Require(due.size() == 1 && due[0].target == 1 && due[0].attacker == 10u && due[0].ticks == 3 && due[0].total == -0.75 &&
			due[0].minHpAfter == 87 && due[0].hpMax == 110, "wrong summary for the expired DoT window");
		Require(state.TakeDue(observed, start + 5s).empty(), "expired DoT window repeated");
		const auto second = state.TakeDue(observed, start + 6s);
		Require(second.size() == 1 && second[0].target == 2 && second[0].ticks == 1, "second target shared first expiry");
		const auto third = state.TakeDue(observed, start + 7s);
		Require(third.size() == 1 && third[0].target == 1 && third[0].attacker == 20u && third[0].ticks == 1,
			"second attacker shared first expiry");
		const auto next = state.TakeDue(observed, start + 10s);
		Require(next.size() == 1 && next[0].target == 1 && next[0].ticks == 1 && next[0].total == -0.25 &&
			next[0].minHpAfter == 70, "new window included ticks from the expired window");
		Require(!tick(1, std::nullopt, -0.5f, 69, 110, 10s).dot && !tick(1, 10, 0.0f, 69, 110, 10s).dot,
			"DoT bounds were not strict");
		constexpr float flame = -0.28f;
		for (unsigned i = 0; i < 182; ++i) {
			const auto hit = tick(3, 10, flame, 100 + flame * static_cast<float>(i), 100, 11s + i * 16ms);
			Require(hit.dot && !hit.bigHit && !hit.ignored, "attacker's flame tick escaped the DoT window");
		}
		const auto flames = state.TakeDue(observed, start + 16s);
		Require(flames.size() == 1 && flames[0].target == 3 && flames[0].attacker == 10u && flames[0].ticks == 182 &&
			flames[0].total == 182 * static_cast<double>(flame), "flame ticks did not produce one signed summary");
		std::cout << "U1 A damage.dot: 182 ticks of -0.28 -> 1 summary, strict bounds, target/attacker windows, "
			"five-second rollover, signed sum and minimum health\n";
	}

	void DamageEvaluation()
	{
		DamageState state;
		const Observation observed{ .active = true };
		const auto sample = [&](float a_damage, float a_health, bool a_noAttacker, double a_pct = 0.25, float a_max = 100) {
			const DamageSample hit{ .target = 1, .reported = a_damage, .hpAfter = a_health, .hpMax = a_max,
				.player = true, .targetSide = true, .attacker = a_noAttacker ? std::nullopt : std::optional(2u) };
			return *state.Evaluate(observed, hit, a_pct);
		};
		const auto ignored = sample(-100, 100, true);
		Require(ignored.ignored && !ignored.bigHit && ignored.crisisBands == std::array{ 0u, 0u, 0u },
			"attackerless full-health notice was promoted");
		Require(sample(-50, 100, true).ignored && !sample(-50, 99.995f, true).ignored,
			"ignored notice did not check the preceding health");
		Require(sample(-0.25f, 100, true).dot && !sample(-50, 99.995f, true).ignored,
			"DoT did not update the preceding health sample");
		Require(!sample(-24.99f, 75, false).bigHit && sample(-25, 75, false).bigHit,
			"default big-hit boundary decoded incorrectly");
		Require(!sample(-39, 60, false, 0.4).bigHit && sample(-40, 60, false, 0.4).bigHit &&
			!sample(-40, 60, false, 0.4, 0).bigHit, "configured big-hit boundary decoded incorrectly");
		Require(!sample(-100, 100, false).ignored, "notice with an attacker was ignored");

		constexpr std::array none{ 0u, 0u, 0u };
		constexpr std::array band50{ 50u, 0u, 0u };
		constexpr std::array band25{ 0u, 25u, 0u };
		constexpr std::array band10{ 0u, 0u, 10u };
		const auto at = [&](float a_health) { return sample(-1, a_health, false).crisisBands; };
		const auto recover = [&](float a_health) { state.Recover(observed, state.CrisisRevision(), a_health, 100); };
		const auto earlierRecovery = state.CrisisRevision();
		Require(at(50) == none && at(49) == band50 && at(49) == none &&
			at(25) == none && at(24) == band25 && at(10) == none && at(9) == band10 && at(9) == none,
			"crisis entry was not strict and latched");
		state.Recover(observed, earlierRecovery, 100, 100);
		Require(at(9) == none, "stale recovery sample rearmed a new crisis");
		recover(14);
		Require(at(9) == none, "10% crisis recovered early");
		recover(15);
		Require(at(9) == band10, "10% crisis was not rearmed independently");
		recover(29);
		Require(at(24) == none, "25% crisis recovered early");
		recover(30);
		Require(at(24) == band25, "25% crisis was not rearmed independently");
		recover(54);
		Require(at(49) == none, "50% crisis recovered early");
		recover(55);
		const auto dotCrisis = sample(-0.25f, 9, false);
		Require(dotCrisis.dot && dotCrisis.crisisBands == std::array{ 50u, 25u, 10u },
			"DoT damage did not report every newly crossed player band");
		Require(state.Evaluate(observed, { .target = 2, .reported = -1, .hpAfter = 1, .hpMax = 100,
			.player = false, .targetSide = true, .attacker = 3 }, 0.25)->crisisBands == none,
			"teammate damage reported a player crisis");
		std::cout << "U1 damage evaluation: ignored notices, configured big-hit boundary, strict crisis bands and recovery\n";
	}

	void DamageInvalidNumbers()
	{
		DamageState state;
		const Observation observed{ .active = true };
		const auto check = [&](float a_damage, float a_health, float a_max, std::optional<std::uint32_t> a_attacker = {}) {
			const auto decision = state.Evaluate(observed, { .target = 1, .reported = a_damage, .hpAfter = a_health,
				.hpMax = a_max, .player = false, .targetSide = true, .attacker = a_attacker }, 0.25);
			Require(decision && !decision->dot && !decision->ignored && !decision->bigHit,
				"invalid damage numbers must keep a regular damage row with no promotion or ignored flag");
		};
		constexpr auto inf = std::numeric_limits<float>::infinity();
		for (const float invalid : { std::numeric_limits<float>::quiet_NaN(), inf, -inf }) {
			check(invalid, 100, 100);
			check(invalid, 50, 100, 2);
			check(-0.25f, invalid, 100);
			check(-100, invalid, 100);
			check(-0.25f, 100, invalid);
			check(-100, 100, invalid);
		}
		for (const float max : { 0.0f, -100.0f }) {
			check(-0.25f, 0, max, 2);
			check(-100, 0, max);
		}
		Require(state.TakeDue(observed, Clock::now() + 10s).empty(), "invalid damage sample started a DoT window");
		std::cout << "U1 D invalid numbers: NaN, +inf, -inf in every field and nonpositive hpMax stay ordinary damage\n";
	}

	void DamageUnverifiedAttacker()
	{
		DamageState state;
		const Observation observed{ .active = true };
		const Clock::time_point start{ 1s };
		DamageSample hit{ .target = 1, .reported = -50, .hpAfter = 100, .hpMax = 100,
			.player = true, .targetSide = true, .unverifiedAttacker = 8 };
		const auto decision = state.Evaluate(observed, hit, 0.25);
		Require(decision && !decision->ignored && decision->bigHit, "unverified attacker was treated as absent");
		hit.reported = -0.25f;
		Require(state.Evaluate(observed, hit, 0.25, start)->dot, "unverified attacker lost a DoT tick");
		hit.unverifiedAttacker = 16;
		state.Evaluate(observed, hit, 0.25, start + 1s);
		hit.unverifiedAttacker = 0;
		state.Evaluate(observed, hit, 0.25, start + 2s);
		for (const auto offset : { 5s, 6s, 7s }) {
			const auto due = state.TakeDue(observed, start + offset);
			Require(due.size() == 1 && due[0].ticks == 1 && !due[0].attacker,
				"distinct unverified and absent attackers shared a DoT window");
		}
		std::cout << "U1 E damage evaluation: unverified attacker can promote a big hit, distinct unknown/absent DoT windows\n";
	}

	void DamageTeammates()
	{
		DamageState state;
		const Observation observed{ .active = true };
		std::array<Actor, 33> actors{};
		std::array<const void*, 33> addresses{};
		for (std::size_t i = 0; i < actors.size(); ++i) {
			addresses[i] = &actors[i];
		}
		state.PublishTeammates(observed, addresses);
		for (std::size_t i = 0; i < 32; ++i) {
			const auto sides = state.TeammateSides(addresses[i], addresses[i]);
			Require(sides.target && sides.attacker, "teammate snapshot lost a target or attacker inside its capacity");
		}
		Require(!state.TeammateSides(addresses.back(), addresses.back()).Relevant(), "teammate snapshot exceeded 32 actors");
		const std::array retained{ addresses[31], addresses[30] };
		state.PublishTeammates(observed, retained);
		const auto throughHoles = state.TeammateSides(retained[0], retained[1]);
		Require(throughHoles.target && throughHoles.attacker, "teammate reader stopped at an empty slot");
		Require(!state.TeammateSides(addresses[0], nullptr).Relevant(), "teammate snapshot kept a departed actor");

		std::atomic_bool publishing{ true };
		std::atomic_bool missed{};
		std::atomic_bool readOnce{};
		std::jthread reader([&] {
			do {
				const auto sides = state.TeammateSides(retained[0], retained[1]);
				if (!sides.target || !sides.attacker) {
					missed.store(true, std::memory_order_relaxed);
				}
				readOnce.store(true, std::memory_order_release);
			} while (publishing.load(std::memory_order_acquire));
		});
		while (!readOnce.load(std::memory_order_acquire)) {
			std::this_thread::yield();
		}
		for (unsigned i = 0; i < 20'000; ++i) {
			state.PublishTeammates(observed, addresses);
			state.PublishTeammates(observed, retained);
		}
		publishing.store(false, std::memory_order_release);
		reader.join();
		Require(!missed.load(std::memory_order_relaxed), "an actor retained across publication disappeared from a read");
		std::cout << "U1 C/H teammates: target and attacker matches through holes, 32-actor cap, "
			"no retained actor lost during 40000 publications\n";
	}

	void DamageRecoveryRace()
	{
		DamageState state;
		const Observation observed{ .active = true };
		const DamageSample hit{ .target = 1, .reported = -1, .hpAfter = 40, .hpMax = 100,
			.player = true, .targetSide = true, .attacker = 2 };
		constexpr std::array none{ 0u, 0u, 0u };
		constexpr std::array band50{ 50u, 0u, 0u };
		Require(state.Evaluate(observed, hit, 0.25)->crisisBands == band50, "could not seed the recovery race");
		const auto sampledRevision = state.CrisisRevision();
		constexpr float sampledHealth = 60;
		std::optional<DamageDecision> intervening;
		std::jthread damage([&] { intervening = state.Evaluate(observed, hit, 0.25); });
		damage.join();
		Require(intervening && intervening->crisisBands == none, "intervening damage unexpectedly entered a crisis band");
		state.Recover(observed, sampledRevision, sampledHealth, 100);
		Require(state.Evaluate(observed, hit, 0.25)->crisisBands == none,
			"intervening damage without a band entry allowed stale recovery");
		state.Recover(observed, state.CrisisRevision(), sampledHealth, 100);
		Require(state.Evaluate(observed, hit, 0.25)->crisisBands == band50, "fresh recovery did not rearm crisis");
		std::cout << "U1 F recovery: intervening player damage with no new crisis band invalidates a stale poll sample\n";
	}

	void DamagePreviousHealth()
	{
		DamageState state;
		const Observation observed{ .active = true };
		DamageSample hit{ .target = 1, .reported = -1, .hpAfter = 150, .hpMax = 150,
			.player = false, .targetSide = false, .attacker = 3 };
		state.Evaluate(observed, hit, 0.25);
		hit.target = 2;
		hit.targetSide = true;
		state.Evaluate(observed, hit, 0.25);
		hit.attacker.reset();
		hit.hpAfter = hit.hpMax = 100;
		Require(!state.Evaluate(observed, hit, 0.25)->ignored, "allied target lost its previous health sample");
		hit.target = 1;
		Require(state.Evaluate(observed, hit, 0.25)->ignored, "an enemy health sample was kept");
		std::cout << "U1 G previous health: retained for allied targets, absent for former enemies\n";
	}

	void DamageLifecycle(const std::filesystem::path& a_root)
	{
		Recorder recorder({ .root = a_root, .runtime = "test" });
		DamageState state;
		constexpr DamageSample dot{ .target = 1, .reported = -0.25f, .hpAfter = 9, .hpMax = 100,
			.player = true, .targetSide = true };
		constexpr DamageSample high{ .target = 2, .reported = -1, .hpAfter = 150, .hpMax = 100,
			.player = false, .targetSide = true, .attacker = 3 };
		constexpr DamageSample max{ .target = 2, .reported = -100, .hpAfter = 100, .hpMax = 100,
			.player = false, .targetSide = true };
		const std::array<const void*, 1> teammates{ &max };
		const Clock::time_point start{ 1s };

		const auto seed = [&] {
			const auto observed = recorder.Observe();
			state.PublishTeammates(observed, teammates);
			state.Recover(observed, state.CrisisRevision(), 100, 100);
			Require(state.Evaluate(observed, dot, 0.25, start)->crisisBands == std::array{ 50u, 25u, 10u },
				"could not seed damage crisis");
			state.Evaluate(observed, dot, 0.25, start + 5s);
			state.Evaluate(observed, high, 0.25);
			Require(state.TeammateSides(&max, nullptr).target, "could not seed teammate snapshot");
			return observed;
		};
		const auto clean = [&](const Observation& a_stale) {
			const auto current = recorder.Observe();
			Require(current.active, "lifecycle transition did not produce an active run");
			state.PublishTeammates(a_stale, teammates);
			Require(!state.TeammateSides(&max, nullptr).Relevant(), "lifecycle kept or republished an old teammate");
			Require(!state.Evaluate(a_stale, dot, 0.25, start) && state.TakeDue(current, start + 10s).empty(),
				"lifecycle retained or restored old DoT");
			Require(state.Evaluate(current, max, 0.25)->ignored, "lifecycle retained previous health");
			Require(state.Evaluate(current, dot, 0.25, start)->crisisBands == std::array{ 50u, 25u, 10u },
				"lifecycle retained crisis bands");
			Require(state.TakeDue(a_stale, start + 5s).empty(), "stale TakeDue consumed a current-epoch window");
			Require(state.TakeDue(current, start + 5s).size() == 1, "current TakeDue lost the window after a stale poll");
			state.Recover(a_stale, state.CrisisRevision(), 100, 100);
			Require(state.Evaluate(current, dot, 0.25, start + 5s)->crisisBands == std::array{ 0u, 0u, 0u },
				"stale Recover rearmed a current-epoch crisis");
		};
		state.Transition(recorder, [&] { recorder.NewGame(); });
		const auto failed = seed();
		state.Transition(recorder, [&] { recorder.PreLoad(); });
		const auto loading = recorder.Observe();
		Require(!loading.active && !state.TeammateSides(&max, nullptr).Relevant() &&
			!state.Evaluate(failed, dot, 0.25, start), "PreLoad did not immediately clear and block damage state");
		state.Transition(recorder, [&] { recorder.PostLoad(false); });
		Require(recorder.Observe().run == failed.run, "failed load did not resume the previous run in the fixture");
		clean(failed);

		const auto loaded = seed();
		state.Transition(recorder, [&] { recorder.PreLoad(); });
		state.Transition(recorder, [&] { recorder.PostLoad(true); });
		clean(loaded);
		const auto newGame = seed();
		state.Transition(recorder, [&] { recorder.NewGame(); });
		clean(newGame);
		const auto reverted = seed();
		state.Transition(recorder, [&] { recorder.Revert(); });
		const auto waiting = recorder.Observe();
		Require(!waiting.active && !state.TeammateSides(&max, nullptr).Relevant() &&
			!state.Evaluate(reverted, dot, 0.25, start), "Revert did not immediately clear and block damage state");
		Require(!state.StartWorld(recorder, waiting, true, false) && !state.StartWorld(recorder, waiting, false, true) &&
			state.StartWorld(recorder, waiting, false, false), "coc damage lifecycle did not follow world detection");
		clean(reverted);
		std::cout << "U1 H damage lifecycle: PreLoad, load success and failure, Revert, new game, coc, "
			"stale Publish/Evaluate/TakeDue/Recover rejected\n";
	}

	void DotHealthEffects()
	{
		DotSummary window{};
		Require(window.NeedsHealthEffects(), "DoT effects: an unknown source must collect health effects");
		window.attacker = 0x123;
		Require(!window.NeedsHealthEffects(), "DoT effects: a verified source must skip effect traversal");

		using Selection = HealthEffectSelection;
		Require(SelectHealthEffect(false, false, 1.0f, 0) == Selection::skip,
			"DoT effects: a non-health effect must be skipped");
		Require(SelectHealthEffect(true, true, 1.0f, 0) == Selection::skip,
			"DoT effects: an inactive health effect must be skipped");
		Require(SelectHealthEffect(true, false, 0.0f, 0) == Selection::skip &&
			SelectHealthEffect(true, false, -0.0f, 0) == Selection::skip,
			"DoT effects: a zero-magnitude health effect must be skipped");
		for (std::size_t selected = 0; selected < 8; ++selected) {
			Require(SelectHealthEffect(true, false, -1.0f, selected) == Selection::include,
				"DoT effects: the first eight active nonzero health effects must be included");
		}
		Require(SelectHealthEffect(false, false, 1.0f, 8) == Selection::skip &&
			SelectHealthEffect(true, true, 1.0f, 8) == Selection::skip &&
			SelectHealthEffect(true, false, 0.0f, 8) == Selection::skip,
			"DoT effects: ineligible entries must not mark the list truncated");
		Require(SelectHealthEffect(true, false, 1.0f, 8) == Selection::truncate,
			"DoT effects: the ninth eligible effect must mark the list truncated");
		std::cout << "DoT healthEffects: verified source skips traversal, active nonzero health effects only, "
			"first eight included, ninth marks truncation\n";
	}

	void DamageDisabled(const std::filesystem::path& a_root)
	{
		const HookSettings disabled{ .damageHook = false };
		std::atomic_bool installed{};
		static unsigned logLines = 0;
		const auto log = [](const std::filesystem::path&, std::string_view a_message) {
			Require(a_message == "damage hook disabled", "wrong disabled damage hook log");
			++logLines;
		};
		Require(!plugin::damage::BeginInstall(installed, disabled, {}, log) &&
			!plugin::damage::BeginInstall(installed, disabled, {}, log) && logLines == 1,
			"disabled damage hook did not skip install and self-test with one log line");
		std::atomic_bool enabledInstall{};
		Require(plugin::damage::BeginInstall(enabledInstall, HookSettings{}, {}, log) &&
			!plugin::damage::BeginInstall(enabledInstall, HookSettings{}, {}, log) && logLines == 1,
			"enabled damage hook did not start exactly once");

		Recorder recorder({ .root = a_root, .runtime = "test", .hooks = disabled });
		DamageState state;
		int actor{};
		const std::array<const void*, 1> teammates{ &actor };
		bool flushed = false;
		const auto poll = [&](const Observation& a_observed) {
			state.Poll(recorder, a_observed, teammates, [&] { flushed = true; });
		};
		poll(Observation{ .active = true });
		Require(state.TeammateSides(&actor, nullptr).target && !flushed,
			"DamageHook=0 poll must publish teammates and skip DoT flush");
		Require(state.StartWorld(recorder, recorder.Observe(), false, false) && recorder.Observe().active &&
			!state.TeammateSides(&actor, nullptr).Relevant(), "DamageHook=0 StartWorld must clear the previous snapshot");
		const auto started = recorder.Observe();
		poll(started);
		Require(state.TeammateSides(&actor, nullptr).target && !flushed,
			"DamageHook=0 poll must publish teammates in the new world epoch");

		state.Transition(recorder, [&] { recorder.PreLoad(); });
		poll(started);
		Require(!recorder.Observe().active && !state.TeammateSides(&actor, nullptr).Relevant(),
			"DamageHook=0 PreLoad must clear teammates and reject a stale poll");
		state.Transition(recorder, [&] { recorder.PostLoad(true); });
		poll(recorder.Observe());
		Require(state.TeammateSides(nullptr, &actor).attacker && !flushed,
			"DamageHook=0 poll must publish teammates after loading a run");
		std::cout << "U1 G/H DamageHook=0: one disabled log, install/self-test gated, "
			"poll publishes teammates without DoT flush, StartWorld and PreLoad clear snapshot, stale poll rejected\n";
	}
}

void TestDamage(const std::filesystem::path& a_root)
{
	DamageDispatch();
#if TN_MENU_TRACE
	DamageTrace();
	DamageStageTrace(a_root.parent_path());
#endif
	DamageWindows();
	DotHealthEffects();
	DamageEvaluation();
	DamageInvalidNumbers();
	DamageUnverifiedAttacker();
	DamageTeammates();
	DamageRecoveryRace();
	DamagePreviousHealth();
	DamageLifecycle(a_root);
	DamageDisabled(a_root.parent_path() / "damage-disabled");
}
