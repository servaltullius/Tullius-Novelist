#include "DamageState.h"

#include <algorithm>
#include <cmath>

namespace recorder
{
	namespace
	{
		constexpr std::array crisisThresholds{
			0.50f, 0.25f, 0.10f
		};
		constexpr std::array recoveryThresholds{
			0.55f, 0.30f, 0.15f
		};
		constexpr std::array crisisBands{ 50u, 25u, 10u };
		// Recorded breath and hazard ticks were at most 68 ms apart. The fastest repeated weapon hits were 98 ms apart.
		constexpr std::chrono::milliseconds streamGap{ 75 };
		constexpr std::chrono::milliseconds streamStart{ 100 };
		constexpr float streamSizeRatio = 2.0f;

		bool HasHealthRatio(float a_health, float a_max)
		{
			return std::isfinite(a_health) && std::isfinite(a_max) && a_max > 0;
		}
	}

	DamageSides DamageState::TeammateSides(const void* a_target, const void* a_attacker) const noexcept
	{
		DamageSides sides;
		for (const auto& entry : _teammates) {
			const auto* teammate = entry.load(std::memory_order_relaxed);
			if (teammate) {
				sides.target |= a_target == teammate;
				sides.attacker |= a_attacker == teammate;
			}
		}
		return sides;
	}

	void DamageState::PublishTeammates(const Observation& a_observed, std::span<const void* const> a_teammates)
	{
		std::lock_guard lock(_mutex);
		if (!Use(a_observed)) {
			return;
		}
		std::array<const void*, teammateCapacity> pending{};
		std::ranges::copy(a_teammates.first(std::min(a_teammates.size(), pending.size())), pending.begin());
		// A lock-free reader can span a publish. Keep every retained actor in its original slot.
		for (auto& entry : _teammates) {
			if (const auto* teammate = entry.load(std::memory_order_relaxed)) {
				const auto retained = std::ranges::find(pending, teammate);
				if (retained != pending.end()) {
					*retained = nullptr;
				} else {
					entry.store(nullptr, std::memory_order_relaxed);
				}
			}
		}
		auto next = pending.begin();
		for (auto& entry : _teammates) {
			if (!entry.load(std::memory_order_relaxed)) {
				next = std::find_if(next, pending.end(), [](const void* a_actor) { return a_actor != nullptr; });
				if (next == pending.end()) {
					break;
				}
				entry.store(*next++, std::memory_order_relaxed);
			}
		}
	}

	bool DamageState::Use(const Observation& a_observed) const noexcept
	{
		return a_observed.active && a_observed.epoch == _epoch;
	}

	void DamageState::Clear() noexcept
	{
		for (auto& teammate : _teammates) {
			teammate.store(nullptr, std::memory_order_relaxed);
		}
		_previousHp.clear();
		_streams.clear();
		_dots.clear();
		_completed.clear();
		_crisis.fill(false);
	}

	bool DamageState::StartWorld(Recorder& a_recorder, const Observation& a_observed, bool a_mainMenu, bool a_loadingMenu)
	{
		std::lock_guard lock(_mutex);
		if (!a_recorder.World(a_observed.epoch, a_mainMenu, a_loadingMenu)) {
			return false;
		}
		Clear();
		_epoch = a_recorder.Observe().epoch;
		return true;
	}

	DamageState::DotKey DamageState::KeyOf(const DamageSample& a_sample)
	{
		return { a_sample.target, a_sample.attacker, a_sample.unverifiedAttacker };
	}

	bool DamageState::ContinuesStream(const DamageSample& a_sample, bool a_big, Clock::time_point a_now)
	{
		std::erase_if(_streams, [&](const DamageStream& a_stream) { return a_now - a_stream.last > streamGap; });
		const auto key = KeyOf(a_sample);
		DamageStream* closest = nullptr;
		float closestRatio = streamSizeRatio;
		bool established = false;
		for (auto& stream : _streams) {
			// Both values are negative.
			const float ratio = std::max(a_sample.reported / stream.reported, stream.reported / a_sample.reported);
			if (stream.key != key || stream.big != a_big || ratio > streamSizeRatio) {
				continue;
			}
			// Two streams of similar size can take each other's ticks, so a tick keeps every matching stream alive.
			stream.last = a_now;
			established |= a_now - stream.first >= streamStart;
			if (!closest || ratio < closestRatio) {
				closest = &stream;
				closestRatio = ratio;
			}
		}
		if (closest) {
			closest->reported = a_sample.reported;
		} else {
			_streams.push_back({ key, a_now, a_now, a_sample.reported, a_big });
		}
		return established;
	}

	void DamageState::NoteDot(const DamageSample& a_sample, Clock::time_point a_now)
	{
		const DotWindow fresh{ a_now + std::chrono::seconds(5),
			{ a_sample.target, a_sample.attacker, 0, 0.0, a_sample.hpAfter, a_sample.hpMax } };
		auto [it, inserted] = _dots.try_emplace(KeyOf(a_sample), fresh);
		auto& window = it->second;
		if (!inserted && a_now >= window.expires) {
			// Keep the expired window for the poll if the next tick arrives before it.
			_completed.push_back(window.summary);
			window = fresh;
		}
		auto& summary = window.summary;
		++summary.ticks;
		summary.total += static_cast<double>(a_sample.reported);
		summary.minHpAfter = std::min(summary.minHpAfter, a_sample.hpAfter);
		summary.hpMax = a_sample.hpMax;
	}

	std::optional<DamageDecision> DamageState::Evaluate(const Observation& a_observed, const DamageSample& a_sample,
		double a_bigHitPct, std::optional<Clock::time_point> a_now)
	{
		std::lock_guard lock(_mutex);
		if (!Use(a_observed)) {
			return {};
		}
		if (a_sample.player) {
			_crisisRevision.fetch_add(1, std::memory_order_release);
		}
		DamageDecision decision;
		const bool healthValid = HasHealthRatio(a_sample.hpAfter, a_sample.hpMax);
		if (healthValid && std::isfinite(a_sample.reported)) {
			const bool smallTick = a_sample.reported > -0.5f && a_sample.reported < 0.0f;
			if (!smallTick && !a_sample.attacker && !a_sample.unverifiedAttacker &&
				a_sample.hpAfter >= a_sample.hpMax - 0.01f) {
				const auto previous = _previousHp.find(a_sample.target);
				decision.ignored = previous == _previousHp.end() || a_sample.hpAfter >= previous->second;
			}
			const bool big = -static_cast<double>(a_sample.reported) / a_sample.hpMax >= a_bigHitPct;
			if (a_sample.reported < 0.0f && !decision.ignored) {
				const auto now = a_now ? *a_now : Clock::now();
				// Small ticks extend a stream too, so it survives growing past 0.5.
				decision.dot = ContinuesStream(a_sample, big, now) || smallTick;
				if (decision.dot) {
					NoteDot(a_sample, now);
				}
			}
			decision.bigHit = big && !decision.dot && !decision.ignored;
		}
		if (a_sample.targetSide && std::isfinite(a_sample.hpAfter)) {
			_previousHp.insert_or_assign(a_sample.target, a_sample.hpAfter);
		}
		if (a_sample.player && !decision.ignored && healthValid) {
			const float ratio = a_sample.hpAfter / a_sample.hpMax;
			for (std::size_t i = 0; i < _crisis.size(); ++i) {
				if (!_crisis[i] && ratio < crisisThresholds[i]) {
					_crisis[i] = true;
					decision.crisisBands[i] = crisisBands[i];
				}
			}
		}
		return decision;
	}

	HealthEffectSelection SelectHealthEffect(bool a_healthRelated, bool a_inactive, float a_magnitude,
		std::size_t a_selected) noexcept
	{
		if (!a_healthRelated || a_inactive || !std::isfinite(a_magnitude) || a_magnitude == 0.0f) {
			return HealthEffectSelection::skip;
		}
		return a_selected < 8 ? HealthEffectSelection::include : HealthEffectSelection::truncate;
	}

	std::vector<DotSummary> DamageState::TakeDue(const Observation& a_observed, Clock::time_point a_now, bool a_all)
	{
		std::lock_guard lock(_mutex);
		if (!Use(a_observed)) {
			return {};
		}
		auto it = _dots.begin();
		while (it != _dots.end()) {
			const bool expired = a_now >= it->second.expires;
			if (expired || a_all) {
				it->second.summary.partial = !expired;
				_completed.push_back(it->second.summary);
				it = _dots.erase(it);
			} else {
				++it;
			}
		}
		std::vector<DotSummary> due;
		due.swap(_completed);
		return due;
	}

	void DamageState::Recover(const Observation& a_observed, std::uint64_t a_revision, float a_health, float a_max)
	{
		std::lock_guard lock(_mutex);
		// A player damage evaluation since sampling began invalidates the recovery sample.
		if (Use(a_observed) && a_revision == CrisisRevision() && HasHealthRatio(a_health, a_max)) {
			const float ratio = a_health / a_max;
			for (std::size_t i = 0; i < _crisis.size(); ++i) {
				if (ratio >= recoveryThresholds[i]) {
					_crisis[i] = false;
				}
			}
		}
	}
}
