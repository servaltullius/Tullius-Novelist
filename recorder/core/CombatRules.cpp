#include "CombatRules.h"

#include <algorithm>

namespace recorder::combat
{
	Participants MatchParticipants(const DamageState& a_state, const void* a_player,
		const void* a_first, const void* a_second) noexcept
	{
		const DamageSides player{ a_first && a_first == a_player, a_second && a_second == a_player };
		return { a_first, a_second, a_player, player.Relevant() ? player : a_state.TeammateSides(a_first, a_second) };
	}

	HitSource ClassifyHitSource(const AdapterTable* a_adapters, const void* a_file, bool a_explosion) noexcept
	{
		if (!a_adapters || !a_file) {
			return {};
		}
		if (a_explosion) {
			if (const auto* parry = a_adapters->FindLoadedPlugin(AdapterRole::parryPlugin, a_file)) {
				return { .parry = parry };
			}
		}
		return { .modHit = a_adapters->FindLoadedPlugin(AdapterRole::hitTagPlugins, a_file) };
	}

	std::optional<ParryDetails> ParseParryEditorId(std::string_view a_id) noexcept
	{
		const auto take = [&](std::string_view a_prefix) {
			if (!a_id.starts_with(a_prefix)) {
				return false;
			}
			a_id.remove_prefix(a_prefix.size());
			return true;
		};
		if (!take("Parry")) {
			return {};
		}
		const bool perfect = take("Perfect");
		if (!perfect && !take("Normal")) {
			return {};
		}
		const bool player = take("Player");
		if (!player && !take("NPC")) {
			return {};
		}
		const bool shield = take("Shield");
		return ParryDetails{ perfect ? "perfect" : "normal", player ? "player" : "npc", shield };
	}

	std::string_view ClassifyEffect(const EffectTraits& a_effect) noexcept
	{
		if (a_effect.detrimental) {
			return "detrimental";
		}
		switch (a_effect.archetype) {
		case EffectArchetype::valueModifier:
		case EffectArchetype::peakValueModifier:
		case EffectArchetype::dualValueModifier:
			if (a_effect.primaryResource) {
				return "restore";
			}
			break;
		case EffectArchetype::invisibility:
			return "invisibility";
		case EffectArchetype::werewolf:
			return "werewolf";
		case EffectArchetype::vampireLord:
			return "vampireLord";
		case EffectArchetype::etherealize:
			return "etherealize";
		default:
			break;
		}
		return !a_effect.hiddenInUI && a_effect.hasName && !a_effect.constantEffect ? "buff" : "";
	}

	bool State::UseEpoch(std::uint64_t a_epoch) noexcept
	{
		if (a_epoch < _epoch) {
			return false;
		}
		if (a_epoch != _epoch) {
			_epoch = a_epoch;
			_lastDraw.reset();
			_lastRelease.reset();
			_parries.clear();
			_effectKeys.clear();
			_effectWindows.clear();
		}
		return true;
	}

	bool State::ObserveParry(std::uint64_t a_epoch, const void* a_target, Clock::time_point a_now)
	{
		using namespace std::chrono_literals;
		if (!UseEpoch(a_epoch)) {
			return false;
		}
		std::erase_if(_parries, [&](const auto& a_entry) { return a_now - a_entry.second > 50ms; });
		const auto previous = std::ranges::find(_parries, a_target, &decltype(_parries)::value_type::first);
		if (previous != _parries.end()) {
			previous->second = a_now;
			return false;
		}
		_parries.emplace_back(a_target, a_now);
		return true;
	}

	void State::ObserveBowAction(std::uint64_t a_epoch, ActionType a_type, Clock::time_point a_now) noexcept
	{
		if (!UseEpoch(a_epoch)) {
			return;
		}
		// Preserve callback order even when two actions share a clock tick.
		if (_lastDraw) {
			a_now = std::max(a_now, *_lastDraw + Clock::duration{ 1 });
		}
		if (_lastRelease) {
			a_now = std::max(a_now, _lastRelease->at + Clock::duration{ 1 });
		}
		if (a_type == ActionType::bowDraw) {
			_lastDraw = a_now;
		} else if (a_type == ActionType::bowRelease) {
			const bool fullDraw = _lastDraw && (!_lastRelease || *_lastDraw > _lastRelease->at);
			_lastRelease = BowRelease{ a_now, fullDraw };
		}
	}

	bool State::TakeFullDraw(std::uint64_t a_epoch) noexcept
	{
		if (!UseEpoch(a_epoch)) {
			return false;
		}
		const auto draw = std::exchange(_lastDraw, std::nullopt);
		const auto release = std::exchange(_lastRelease, std::nullopt);
		if (release && (!draw || release->at > *draw)) {
			return release->fullDraw;
		}
		return draw.has_value();
	}

	bool State::ObserveEffect(std::uint64_t a_epoch, const void* a_target, const void* a_caster,
		std::uint32_t a_effect, Clock::time_point a_now)
	{
		using namespace std::chrono_literals;
		if (!UseEpoch(a_epoch)) {
			return false;
		}
		while (!_effectWindows.empty() && a_now >= _effectWindows.front().second) {
			_effectKeys.erase(_effectWindows.front().first);
			_effectWindows.pop_front();
		}
		const EffectKey key{ reinterpret_cast<std::uintptr_t>(a_target), reinterpret_cast<std::uintptr_t>(a_caster), a_effect };
		// Keep suppressing tracked combinations without opening new windows at capacity.
		if (_effectWindows.size() == effectCapacity) {
			return !_effectKeys.contains(key);
		}
		const auto [entry, inserted] = _effectKeys.insert(key);
		if (!inserted) {
			return false;
		}
		try {
			_effectWindows.emplace_back(key, a_now + 2s);
		} catch (...) {
			_effectKeys.erase(entry);
			throw;
		}
		return true;
	}
}
