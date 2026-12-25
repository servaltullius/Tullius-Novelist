#pragma once

#include "Adapters.h"
#include "DamageState.h"

#include <algorithm>
#include <deque>
#include <set>
#include <tuple>
#include <unordered_map>
#include <utility>
#include <vector>

namespace recorder::anim
{
	struct BowTimes;
}

namespace recorder::combat
{
	struct Participants
	{
		const void* first;
		const void* second;
		const void* player;
		DamageSides candidates;
	};

	Participants MatchParticipants(const DamageState& a_state, const void* a_player,
		const void* a_first, const void* a_second = nullptr) noexcept;

	template <class Form, class IsTeammate>
	bool IsPlayerSide(const void* a_original, const void* a_player, Form* a_checked, const IsTeammate& a_isTeammate)
	{
		return a_checked && (a_original == a_player || a_isTeammate(a_checked));
	}

	// Check the candidates before touching the other participant. A failed check is also
	// the result used for serialization, so the caller can record its original address.
	template <class Check, class IsTeammate>
	auto CheckParticipants(const Participants& a_people, Check a_check, IsTeammate a_isTeammate)
		-> std::optional<std::pair<decltype(a_check(nullptr)), decltype(a_check(nullptr))>>
	{
		if (!a_people.candidates.Relevant()) {
			return {};
		}
		auto first = a_people.candidates.target ? a_check(a_people.first) : nullptr;
		auto second = a_people.candidates.attacker ?
			(a_people.second == a_people.first ? first : a_check(a_people.second)) : nullptr;
		const bool firstSide = IsPlayerSide(a_people.first, a_people.player, first, a_isTeammate);
		const bool secondSide = IsPlayerSide(a_people.second, a_people.player, second, a_isTeammate);
		if (!firstSide && !secondSide) {
			return {};
		}
		if (!a_people.candidates.target && a_people.first) {
			first = a_check(a_people.first);
		}
		if (!a_people.candidates.attacker && a_people.second) {
			second = a_check(a_people.second);
		}
		return { { first, second } };
	}

	struct HitSource
	{
		const Adapter* parry{};
		const Adapter* modHit{};
	};

	HitSource ClassifyHitSource(const AdapterTable* a_adapters, const void* a_file, bool a_explosion) noexcept;

	struct ParryDetails
	{
		std::string_view grade;
		std::string_view who;
		bool shield{};
	};

	std::optional<ParryDetails> ParseParryEditorId(std::string_view a_id) noexcept;

	// Values mirror SKSE::ActionEvent::Type. Assert that binding in the sink.
	enum class ActionType : std::uint32_t
	{
		weaponSwing, spellCast, spellFire, voiceCast, voiceFire, bowDraw, bowRelease, beginDraw
	};

	constexpr bool RecordsAction(ActionType a_type) noexcept { return a_type <= ActionType::beginDraw; }

	enum class EffectArchetype : std::int32_t
	{
		valueModifier = 0,
		dualValueModifier = 5,
		invisibility = 11,
		peakValueModifier = 34,
		werewolf = 36,
		etherealize = 41,
		vampireLord = 46
	};

	struct EffectTraits
	{
		bool detrimental;
		EffectArchetype archetype;
		bool primaryResource;
		bool hiddenInUI{};
		bool hasName{};
		bool constantEffect{};
		bool hostile{};
		bool raisesValue{ true };
	};

	// Tells whether some item applies an effect with a positive magnitude. The apply event carries no
	// magnitude, and the game sends it before it creates the active effect that would.
	// a_raisesNow(item, effect) reads the item's current magnitudes for the effect.
	template <class Item>
	class EffectCarriers
	{
	public:
		template <class RaisesNow>
		void Add(const void* a_effect, const Item& a_item, const RaisesNow& a_raisesNow)
		{
			auto& carriers = _carriers[a_effect];
			if (carriers.raises) {
				return;
			}
			if (a_raisesNow(a_item, a_effect)) {
				carriers = { .raises = true };
			} else {
				carriers.items.push_back(&a_item);
			}
		}

		// Scripts give some effects their magnitude only before they apply them, so the items that did not
		// raise the value when they were added are read again. An effect that no item carries is undecided
		// and counts as raising.
		template <class RaisesNow>
		bool Raises(const void* a_effect, const RaisesNow& a_raisesNow) const
		{
			const auto found = _carriers.find(a_effect);
			return found == _carriers.end() || found->second.raises ||
				std::ranges::any_of(found->second.items, [&](const Item* a_item) { return a_raisesNow(*a_item, a_effect); });
		}

		std::size_t Size() const noexcept { return _carriers.size(); }
		std::size_t NotRaising() const noexcept
		{
			return static_cast<std::size_t>(std::ranges::count_if(_carriers, [](const auto& a_entry) { return !a_entry.second.raises; }));
		}

	private:
		struct Carriers
		{
			bool raises{};
			std::vector<const Item*> items{};
		};

		std::unordered_map<const void*, Carriers> _carriers;
	};

	std::string_view ClassifyEffect(const EffectTraits& a_effect) noexcept;

	struct EffectDecision
	{
		const Adapter* ignored{};
		std::string_view classification{};
		bool hostile{};
	};

	template <class Form, class IsTeammate>
	std::string_view ClassifyEffectTarget(const EffectDecision& a_decision, const Participants& a_people,
		Form* a_target, const IsTeammate& a_isTeammate)
	{
		if (a_decision.classification != "buff") {
			return a_decision.classification;
		}
		if (!IsPlayerSide(a_people.first, a_people.player, a_target, a_isTeammate)) {
			return {};
		}
		// Paralysis, fear and stagger are Hostile without being Detrimental.
		return a_decision.hostile ? "detrimental" : "buff";
	}

	template <class ReadTraits>
	EffectDecision ClassifyEffectSource(const AdapterTable* a_adapters, const void* a_file, ReadTraits a_readTraits)
	{
		if (a_adapters) {
			if (const auto* ignored = a_adapters->FindLoadedPlugin(AdapterRole::effectIgnorePlugins, a_file)) {
				return { .ignored = ignored };
			}
		}
		const EffectTraits traits = a_readTraits();
		return { .classification = ClassifyEffect(traits), .hostile = traits.hostile };
	}

	// The sinks serialize access. Bow graph tags carry their capture time.
	class State
	{
	public:
		static constexpr std::size_t effectCapacity = 4096;

		bool ObserveParry(std::uint64_t a_epoch, const void* a_target, Clock::time_point a_now);
		void ObserveBowAction(std::uint64_t a_epoch, ActionType a_type, Clock::time_point a_now) noexcept;
		void ObserveBowTags(std::uint64_t a_epoch, const anim::BowTimes& a_tags) noexcept;
		bool TakeFullDraw(std::uint64_t a_epoch, Clock::time_point a_at) noexcept;
		bool ObserveEffect(std::uint64_t a_epoch, const void* a_target, const void* a_caster,
			std::uint32_t a_effect, Clock::time_point a_now);

	private:
		using EffectKey = std::tuple<std::uintptr_t, std::uintptr_t, std::uint32_t>;

		struct BowStamp
		{
			Clock::time_point at;
			std::uint64_t order;
			auto operator<=>(const BowStamp&) const = default;
		};

		bool UseEpoch(std::uint64_t a_epoch) noexcept;

		std::uint64_t _epoch{};
		std::optional<Clock::time_point> _lastStart;
		std::optional<Clock::time_point> _graphDraw;
		std::optional<BowStamp> _actionDraw;
		std::optional<BowStamp> _release;
		std::optional<BowStamp> _spentThrough;
		std::uint64_t _bowOrder{};
		bool _awaitingRelease{};
		std::vector<std::pair<const void*, Clock::time_point>> _parries;
		std::set<EffectKey> _effectKeys;
		std::deque<std::pair<EffectKey, Clock::time_point>> _effectWindows;
	};
}
