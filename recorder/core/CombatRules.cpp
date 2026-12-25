#include "CombatRules.h"
#include "AnimState.h"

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
				// Mods run visuals and scripts through health changes of zero, or through a nominal one on an
				// attack spell. Those are neither recovery nor a buff.
				return a_effect.raisesValue && !a_effect.hostile ? "restore" : "";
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
			_lastStart.reset();
			_graphDraw.reset();
			_actionDraw.reset();
			_release.reset();
			_spentThrough.reset();
			_bowOrder = 0;
			_awaitingRelease = false;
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

	void State::ObserveBowAction(std::uint64_t a_epoch, ActionType a_type, Clock::time_point a_at) noexcept
	{
		if (!UseEpoch(a_epoch)) {
			return;
		}
		// Only serialized callbacks can break a tie. Graph tags always use
		// their unmodified capture time, including comparisons against actions.
		const std::optional<BowStamp> stamp{ BowStamp{ a_at, ++_bowOrder } };
		if (a_type == ActionType::bowDraw) {
			_actionDraw = std::max(_actionDraw, stamp);
		} else if (a_type == ActionType::bowRelease) {
			if (stamp <= _spentThrough) {
				_awaitingRelease = false;
				return;
			}
			if (_release) {
				_spentThrough = std::max(_spentThrough, std::min(_release, stamp));
				_awaitingRelease = false;
			}
			_release = std::max(_release, stamp);
		}
	}

	void State::ObserveBowTags(std::uint64_t a_epoch, const anim::BowTimes& a_tags) noexcept
	{
		if (!UseEpoch(a_epoch)) {
			return;
		}
		_lastStart = std::max(_lastStart, a_tags.start);
		_graphDraw = std::max(_graphDraw, a_tags.drawn);
	}

	bool State::TakeFullDraw(std::uint64_t a_epoch, Clock::time_point a_at) noexcept
	{
		if (!UseEpoch(a_epoch)) {
			return false;
		}
		const BowStamp shot{ a_at, ++_bowOrder };
		if (_spentThrough && shot <= *_spentThrough) {
			return false;
		}
		auto release = _release && *_release < shot ? std::exchange(_release, std::nullopt) : std::nullopt;
		if (_awaitingRelease && release) {
			// A release after the previous shot belongs to that shot if a new
			// pull followed it. A lone late graph completion is not a new pull.
			const bool startedAfterRelease = _lastStart && *_lastStart > release->at;
			const bool actionAfterRelease = _actionDraw > release && *_actionDraw < shot;
			const bool startedBeforeRelease = _lastStart && *_lastStart > _spentThrough->at && *_lastStart <= release->at;
			if (startedAfterRelease || (actionAfterRelease && !startedBeforeRelease)) {
				_spentThrough = std::exchange(release, std::nullopt);
			}
		}
		const auto close = release.value_or(shot);
		const bool fullAction = _actionDraw > _spentThrough && *_actionDraw < close &&
			(!_lastStart || _actionDraw->at > *_lastStart);
		const bool fullGraph = _graphDraw > _lastStart && *_graphDraw < close.at &&
			(!_spentThrough || *_graphDraw > _spentThrough->at);
		_spentThrough = close;
		_awaitingRelease = !release;
		return fullAction || fullGraph;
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
