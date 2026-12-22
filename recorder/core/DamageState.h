#pragma once

#include "Recorder.h"
#if TN_MENU_TRACE
#include "Trace.h"
#endif

#include <map>
#include <tuple>
#include <unordered_map>
#include <vector>

namespace recorder
{
	struct DamageSides
	{
		bool target{};
		bool attacker{};

		bool Relevant() const noexcept { return target || attacker; }
	};

	// Observer work may fail, but the chained function receives the original arguments once.
	template <class Observer, class Original, class Actor>
	void DispatchDamage(Observer& a_observer, Original a_original, Actor* a_target, Actor* a_attacker, float a_reported)
	{
		if (!a_target) {
			a_original(a_target, a_attacker, a_reported);
			return;
		}
		{
#if TN_MENU_TRACE
			TraceCall trace("damage.skip", true);
			auto* damage = ActiveDamageTrace();
#endif
			try {
#if TN_MENU_TRACE
				DamageStageTimer filter(damage, &DamageTraceSample::filterNs);
#endif
				const auto sides = a_observer.Filter(a_target, a_attacker);
#if TN_MENU_TRACE
				filter.Finish();
#endif
				if (sides.Relevant()) {
#if TN_MENU_TRACE
					trace.MarkDamageRelevant();
#endif
					const auto timing = a_observer.Time();
#if TN_MENU_TRACE
					DamageStageTimer observe(damage, &DamageTraceSample::observeNs);
#endif
					const auto observed = a_observer.Observe();
#if TN_MENU_TRACE
					observe.Finish();
#endif
					if (observed.active) {
#if TN_MENU_TRACE
						DamageStageTimer check(damage, &DamageTraceSample::checkNs);
#endif
						const auto* attacker = a_observer.CheckAttacker(a_attacker);
#if TN_MENU_TRACE
						check.Finish();
#endif
						// The target is the live receiver of the engine's virtual call.
						const bool targetSide = a_observer.IsPlayerSide(a_target);
						const bool attackerSide = sides.attacker && attacker && a_observer.IsPlayerSide(attacker);
						if (targetSide || attackerSide) {
							a_observer.Record(observed, *a_target, attacker, attacker ? nullptr : a_attacker,
								a_reported, targetSide);
						}
					}
				}
			} catch (...) {
				a_observer.Error();
			}
		}
		a_original(a_target, a_attacker, a_reported);
	}

	struct DamageSample
	{
		std::uint32_t target;
		float reported;
		float hpAfter;
		float hpMax;
		bool player;
		bool targetSide;
		std::optional<std::uint32_t> attacker{};
		std::uintptr_t unverifiedAttacker{}; // Identity within a DoT window only. Never dereferenced.
	};

	struct DamageDecision
	{
		bool dot{};
		bool ignored{};
		bool bigHit{};
		std::array<unsigned, 3> crisisBands{};
	};

	struct DotSummary
	{
		std::uint32_t target;
		std::optional<std::uint32_t> attacker;
		std::uint64_t ticks{};
		double total{};
		float minHpAfter;
		float hpMax;
		bool partial{}; // Closed before its five seconds passed.

		bool NeedsHealthEffects() const noexcept { return !attacker.has_value(); }
	};

	enum class HealthEffectSelection { skip, include, truncate };

	HealthEffectSelection SelectHealthEffect(bool a_healthRelated, bool a_inactive, float a_magnitude,
		std::size_t a_selected) noexcept;

	class DamageState
	{
	public:
		static constexpr std::size_t teammateCapacity = 32;

		DamageSides TeammateSides(const void* a_target, const void* a_attacker) const noexcept;
		void PublishTeammates(const Observation& a_observed, std::span<const void* const> a_teammates);

		template <class FlushDamage>
		void Poll(const Recorder& a_recorder, const Observation& a_observed,
			std::span<const void* const> a_teammates, FlushDamage a_flushDamage)
		{
			PublishTeammates(a_observed, a_teammates);
			if (a_recorder.Hooks().damageHook) {
				a_flushDamage();
			}
		}

		std::optional<DamageDecision> Evaluate(const Observation& a_observed, const DamageSample& a_sample,
			double a_bigHitPct, std::optional<Clock::time_point> a_now = {});
		// a_all also closes windows that are still open, so a save or a load does not lose their ticks.
		std::vector<DotSummary> TakeDue(const Observation& a_observed, Clock::time_point a_now, bool a_all = false);
		std::uint64_t CrisisRevision() const noexcept { return _crisisRevision.load(std::memory_order_acquire); }
		void Recover(const Observation& a_observed, std::uint64_t a_revision, float a_health, float a_max);

		template <class Change>
		void Transition(Recorder& a_recorder, Change a_change)
		{
			// A poll or hook can observe the old epoch before locking here. Use() rejects it after the change.
			std::lock_guard lock(_mutex);
			Clear();
			a_change();
			_epoch = a_recorder.Observe().epoch;
		}

		bool StartWorld(Recorder& a_recorder, const Observation& a_observed, bool a_mainMenu, bool a_loadingMenu);

	private:
		bool Use(const Observation& a_observed) const noexcept;
		void Clear() noexcept;

		struct DotWindow
		{
			Clock::time_point expires;
			DotSummary summary;
		};

		using DotKey = std::tuple<std::uint32_t, std::optional<std::uint32_t>, std::uintptr_t>;

		// One run of closely spaced ticks of similar size. A blow during a breath attack starts its own.
		struct DamageStream
		{
			DotKey key;
			Clock::time_point first;
			Clock::time_point last;
			float reported;
			bool big; // Ticks that reach BigHitPct never join a stream of smaller ones.
		};

		static DotKey KeyOf(const DamageSample& a_sample);
		bool ContinuesStream(const DamageSample& a_sample, bool a_big, Clock::time_point a_now);
		void NoteDot(const DamageSample& a_sample, Clock::time_point a_now);

		static_assert(std::atomic<const void*>::is_always_lock_free);
		std::array<std::atomic<const void*>, teammateCapacity> _teammates{};
		std::mutex _mutex;
		std::uint64_t _epoch{};
		std::unordered_map<std::uint32_t, float> _previousHp;
		std::vector<DamageStream> _streams;
		std::map<DotKey, DotWindow> _dots;
		std::vector<DotSummary> _completed;
		std::array<bool, 3> _crisis{};
		std::atomic_uint64_t _crisisRevision{};
	};
}
