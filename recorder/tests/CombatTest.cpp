#include "CombatRules.h"
#include "FormCheck.h"

#include <array>
#include <format>
#include <iostream>
#include <limits>
#include <stdexcept>
#include <vector>

namespace
{
	using namespace recorder;
	using namespace recorder::combat;
	using namespace std::chrono_literals;

	void Require(bool a_condition, const char* a_message)
	{
		if (!a_condition) {
			throw std::runtime_error(a_message);
		}
	}

	void ParryAndBow()
	{
		State state;
		const Clock::time_point start{};
		int player = 0;
		int follower = 0;
		unsigned events = 0;
		for (const auto delay : { 0ms, 25ms, 50ms, 100ms }) {
			events += state.ObserveParry(1, &player, start + delay) ? 1u : 0u;
		}
		Require(events == 1, "U2 parry: four signals including a 50 ms gap must produce one event");
		Require(state.ObserveParry(1, &follower, start + 100ms), "U2 parry: another target must have its own window");
		Require(state.ObserveParry(1, &player, start + 151ms), "U2 parry: a 51 ms gap must start a new window");
		const auto perfect = ParseParryEditorId("ParryPerfectPlayer2");
		Require(perfect && perfect->grade == "perfect" && perfect->who == "player" && !perfect->shield,
			"U2 parry: perfect player weapon signal mislabeled");
		const auto normal = ParseParryEditorId("ParryNormalNPCShieldSound");
		Require(normal && normal->grade == "normal" && normal->who == "npc" && normal->shield,
			"U2 parry: normal NPC shield signal mislabeled");
		const auto variant = ParseParryEditorId("ParryNormalNPCShieldVariant");
		Require(variant && variant->shield, "U2 parry: a new suffix must preserve recognized signal details");
		for (const std::string_view missing : { "", "Parry", "ParryPerfectDragon", "ParryUnknownNPC", "OtherExplosion" }) {
			Require(!ParseParryEditorId(missing), "U2 parry: missing or unknown editor ID must supply no details");
		}

		Require(!state.TakeFullDraw(1, start), "U2 bow: no draw must produce false");
		state.ObserveBowAction(1, ActionType::bowDraw, start + 1ms);
		state.ObserveBowAction(1, ActionType::bowRelease, start + 2ms);
		Require(state.TakeFullDraw(1, start + 2100us) && !state.TakeFullDraw(1, start + 2200us),
			"U2 bow: draw-release-shot must supply true to one shot");

		state.ObserveBowAction(1, ActionType::bowDraw, start + 3ms);
		Require(state.TakeFullDraw(1, start + 3500us), "U2 bow: draw-shot-release must report full draw before release arrives");
		state.ObserveBowAction(1, ActionType::bowRelease, start + 4ms);
		Require(!state.TakeFullDraw(1, start + 4500us), "U2 bow: a late release must not carry full draw to a partial shot");

		state.ObserveBowAction(1, ActionType::beginDraw, start + 5ms);
		state.ObserveBowAction(1, ActionType::bowRelease, start + 6ms);
		Require(!state.TakeFullDraw(1, start + 6500us), "U2 bow: partial draw-release-shot must report false");

		state.ObserveBowAction(1, ActionType::bowDraw, start + 7ms);
		Require(state.TakeFullDraw(1, start + 7500us), "U2 bow: first full shot in mixed sequence was lost");
		state.ObserveBowAction(1, ActionType::bowRelease, start + 8ms);
		state.ObserveBowAction(1, ActionType::bowDraw, start + 8ms);
		Require(state.TakeFullDraw(1, start + 8500us), "U2 bow: fresh draw must take precedence over an older release in the same tick");
		state.ObserveBowAction(1, ActionType::bowRelease, start + 9ms);
		Require(!state.TakeFullDraw(1, start + 9500us), "U2 bow: shot must clear draw and release before the next partial shot");
		state.ObserveBowAction(1, ActionType::bowDraw, start + 10ms);
		state.ObserveBowAction(1, ActionType::bowRelease, start + 10ms);
		Require(state.TakeFullDraw(1, start + 10500us), "U2 bow: release in the same tick must capture the full draw");

		state.ObserveBowAction(1, ActionType::bowDraw, start + 11ms);
		state.ObserveBowAction(1, ActionType::bowRelease, start + 12ms);
		state.ObserveBowAction(1, ActionType::bowDraw, start + 13ms);
		Require(state.ObserveParry(2, &player, start + 152ms), "U2 parry: previous epoch suppressed the new run");
		Require(!state.TakeFullDraw(2, start + 152ms), "U2 bow: previous epoch leaked a released draw");
		state.ObserveBowAction(1, ActionType::bowDraw, start + 153ms);
		state.ObserveBowAction(2, ActionType::bowRelease, start + 154ms);
		Require(!state.TakeFullDraw(2, start + 155ms), "U2 bow: stale or previous epoch draw leaked into a current release");
		Require(!state.ObserveParry(1, &player, start + 200ms),
			"U2 state: late callbacks from an older epoch must be rejected");
		state.ObserveBowAction(2, ActionType::bowDraw, start + 201ms);
		state.ObserveBowAction(2, ActionType::bowRelease, start + 202ms);
		state.ObserveBowAction(1, ActionType::bowRelease, start + 203ms);
		Require(!state.TakeFullDraw(1, start + 204ms) && state.TakeFullDraw(2, start + 205ms),
			"U2 bow: a stale release or shot changed the current draw");
		std::cout << "U2 bow fullDraw: draw-release-shot true, draw-shot-release true, partial false, "
			"mixed shots and same-tick order OK, stale epochs rejected\n";
	}

	void AdaptersAndEffects()
	{
		int parryFile = 0;
		int taggedFile = 0;
		int ignoreFile = 0;
		int otherFile = 0;
		AdapterNames names;
		names[static_cast<std::size_t>(AdapterRole::parryPlugin)] = { "ParryAll.esp", "MissingParry.esp" };
		names[static_cast<std::size_t>(AdapterRole::hitTagPlugins)] = { "ParryAll.esp", "Tag.esp", "MissingTag.esp" };
		names[static_cast<std::size_t>(AdapterRole::effectIgnorePlugins)] = { "HeightSizeFix.esl", "MissingEffect.esp" };
		const AdapterTable adapters(names,
			[&](std::string_view a_name) -> const void* {
				if (a_name == "ParryAll.esp") {
					return &parryFile;
				}
				return a_name == "Tag.esp" ? &taggedFile : nullptr;
			},
			[&](std::string_view a_name) -> const void* { return a_name == "HeightSizeFix.esl" ? &ignoreFile : nullptr; });
		const auto parry = ClassifyHitSource(&adapters, &parryFile, true);
		Require(parry.parry && parry.parry->Name() == "ParryAll.esp" && !parry.modHit,
			"U2 parry source: loaded adapter explosion must take precedence over the tag on the same file");
		const auto nonExplosion = ClassifyHitSource(&adapters, &parryFile, false);
		Require(!nonExplosion.parry && nonExplosion.modHit && nonExplosion.modHit->Name() == "ParryAll.esp",
			"U2 parry source: a non-explosion from the parry plugin must stay a hit");
		const auto tagged = ClassifyHitSource(&adapters, &taggedFile, true);
		Require(!tagged.parry && tagged.modHit && tagged.modHit->Name() == "Tag.esp",
			"U2 adapters: mod hit must retain its loaded plugin name");
		for (const void* file : { static_cast<const void*>(&otherFile), static_cast<const void*>(nullptr) }) {
			const auto roles = ClassifyHitSource(&adapters, file, true);
			Require(!roles.parry && !roles.modHit, "U2 adapters: unrelated and unloaded sources must stay ordinary hits");
		}
		Require(!ClassifyHitSource(nullptr, &parryFile, true).parry, "U2 adapters: absent table must stay ordinary");
		std::cout << "U2 parry source: adapter explosion parry, adapter non-explosion hit, unrelated explosion hit\n";

		using Archetype = EffectArchetype;
		unsigned traitReads = 0;
		const auto detrimental = [&] {
			++traitReads;
			return EffectTraits{ true, Archetype::valueModifier, true };
		};
		const auto ignored = ClassifyEffectSource(&adapters, &ignoreFile, detrimental);
		Require(ignored.ignored && ignored.ignored->Name() == "HeightSizeFix.esl" && ignored.classification.empty() && traitReads == 0,
			"U2 effects: loaded ignore plugin must suppress effect before reading traits");
		const auto unloaded = ClassifyEffectSource(&adapters, nullptr, detrimental);
		Require(!unloaded.ignored && unloaded.classification == "detrimental" && traitReads == 1,
			"U2 effects: unloaded adapter suppressed a detrimental effect");
		const auto unknown = static_cast<Archetype>(-1);
		Require(ClassifyEffect({ true, unknown, false, true }) == "detrimental",
			"U2 effects: a hidden and unnamed detrimental effect must still pass");
		for (const auto modifier : { Archetype::valueModifier, Archetype::peakValueModifier, Archetype::dualValueModifier }) {
			Require(ClassifyEffect({ false, modifier, true, true }) == "restore", "U2 effects: resource modifier was rejected");
			Require(ClassifyEffect({ false, modifier, false }).empty(), "U2 effects: unnamed actor value modifier was recorded");
			Require(ClassifyEffect({ false, modifier, false, false, true }) == "buff",
				"U2 effects: named and visible non-resource modifier must be a buff");
		}
		Require(ClassifyEffect({ false, Archetype::invisibility, false, true }) == "invisibility" &&
			ClassifyEffect({ false, Archetype::werewolf, false, true }) == "werewolf" &&
			ClassifyEffect({ false, Archetype::vampireLord, false, true }) == "vampireLord" &&
			ClassifyEffect({ false, Archetype::etherealize, false, true }) == "etherealize", "U2 effects: missing allowed archetype");
		const auto blessing = ClassifyEffectSource(&adapters, &otherFile, [unknown] {
			return EffectTraits{ .detrimental = false, .archetype = unknown, .primaryResource = false, .hasName = true };
		});
		Require(blessing.classification == "buff", "U2 effects: named and visible beneficial blessing must be a buff");
		Require(ClassifyEffect({ false, unknown, true }).empty(), "U2 effects: unnamed beneficial effect must be ignored");
		Require(ClassifyEffect({ false, unknown, false, true, true }).empty(),
			"U2 effects: named but hidden beneficial effect must be ignored");
		std::cout << "U2 effect buff: named visible blessing and non-resource modifier accepted, hidden or unnamed "
			"fallback rejected, established classifications preserved\n";
	}

	void EffectRestoration()
	{
		using Archetype = EffectArchetype;
		constexpr std::array modifiers{ Archetype::valueModifier, Archetype::peakValueModifier, Archetype::dualValueModifier };

		// Records from the TAKEALOOK load order (2026-12-25), with the lowest and highest magnitude among the
		// spells, potions, enchantments, scrolls and ingredients that carry each effect.
		struct Sample
		{
			const char* key;
			Archetype archetype;
			bool hostile;
			bool hiddenInUI;
			std::vector<float> magnitudes;
			std::string_view expected;
		};
		const std::array samples{
			Sample{ "BerserkerFrenzy.esp:98B", Archetype::valueModifier, false, true, { 0.0f }, "" },
			Sample{ "EldenSkyrim.esp:90E", Archetype::valueModifier, false, false, { 0.0f }, "" },
			Sample{ "Left Hand Equipment Overhaul.esp:806", Archetype::peakValueModifier, false, true, { 0.0f }, "" },
			Sample{ "OSLAroused.esp:836", Archetype::valueModifier, false, false, { 0.0f }, "" },
			Sample{ "ProjectBroHesThere.esp:800", Archetype::peakValueModifier, true, false, { 1.0f }, "" },
			Sample{ "NPCs Take Cover.esp:D64", Archetype::peakValueModifier, true, false, { 1.0f }, "" },
			Sample{ "Ultimate NPC Dodging.esp:808", Archetype::valueModifier, false, true, { -25.0f }, "" },
			Sample{ "Skyrim.esm:3EB15", Archetype::peakValueModifier, false, false, { 0.96f, 500.0f }, "restore" },
			Sample{ "Stormcrown.esp:929", Archetype::valueModifier, false, true, { 10.0f }, "restore" },
			Sample{ "Skyrim.esm:A1A3F", Archetype::peakValueModifier, false, true, { 10.0f, 2600.0f }, "restore" },
			Sample{ "Skyrim.esm:1CEA4", Archetype::valueModifier, false, false, { 10.0f }, "restore" },
			Sample{ "Skyrim.esm:1CEA5", Archetype::valueModifier, false, false, { 20.0f, 10000.0f }, "restore" },
			Sample{ "Skyrim.esm:91F77", Archetype::peakValueModifier, false, true, { 0.0f, 300.0f }, "restore" }
		};
		// Every magnitude stands for one item that carries the effect.
		const auto raisesNow = [](const float& a_magnitude, const void*) { return a_magnitude > 0.0f; };
		EffectCarriers<float> carriers;
		for (const auto& sample : samples) {
			for (const float& magnitude : sample.magnitudes) {
				carriers.Add(&sample, magnitude, raisesNow);
			}
		}
		Require(carriers.Size() == samples.size() && carriers.NotRaising() == 5, "U2 restore: the load summary counted wrong");
		for (const auto& sample : samples) {
			const EffectTraits traits{ .detrimental = false, .archetype = sample.archetype, .primaryResource = true,
				.hiddenInUI = sample.hiddenInUI, .hasName = true, .hostile = sample.hostile,
				.raisesValue = carriers.Raises(&sample, raisesNow) };
			if (ClassifyEffect(traits) != sample.expected) {
				throw std::runtime_error(std::format("U2 restore: {} was classified as '{}'", sample.key, ClassifyEffect(traits)));
			}
		}

		// One positive magnitude among the carriers is enough, in any order. Nothing else is.
		const std::array<std::pair<std::vector<float>, bool>, 7> cases{ { { {}, true }, { { 0.0f }, false }, { { -25.0f, 0.0f }, false },
			{ { std::numeric_limits<float>::quiet_NaN() }, false }, { { 0.0f, 0.01f }, true }, { { 0.01f, 0.0f }, true }, { { -1.0f, 2.0f, 0.0f }, true } } };
		for (const auto& [values, raises] : cases) {
			EffectCarriers<float> table;
			for (const float& value : values) {
				table.Add(&values, value, raisesNow);
			}
			Require(table.Raises(&values, raisesNow) == raises, "U2 restore: carriers decided the wrong direction");
			Require(table.Raises(&table, raisesNow), "U2 restore: an effect no item carries must stay undecided and count as raising");
		}

		// dse-soulgem-oven.esp:B9F4 is zero in the plugin. Its script sets the magnitude, then adds the spell.
		std::array<float, 2> scripted{};
		EffectCarriers<float> late;
		for (const float& magnitude : scripted) {
			late.Add(&scripted, magnitude, raisesNow);
		}
		for (const float magnitude : { 0.0f, 12.5f, -3.0f, 0.01f, 0.0f }) {
			scripted.back() = magnitude;
			Require(late.Raises(&scripted, raisesNow) == (magnitude > 0.0f), "U2 restore: a magnitude set after the load was not followed");
		}

		// Whatever else is set, a health, magicka or stamina modifier is a restore or nothing. It never becomes a buff.
		for (unsigned bits = 0; bits < 64; ++bits) {
			const auto bit = [bits](unsigned a_index) { return (bits >> a_index & 1) != 0; };
			for (const auto modifier : modifiers) {
				const EffectTraits traits{ .detrimental = bit(0), .archetype = modifier, .primaryResource = true, .hiddenInUI = bit(1),
					.hasName = bit(2), .constantEffect = bit(3), .hostile = bit(4), .raisesValue = bit(5) };
				const std::string_view expected = traits.detrimental ? "detrimental" :
					!traits.hostile && traits.raisesValue ? "restore" : "";
				Require(ClassifyEffect(traits) == expected, "U2 restore: a trait outside direction and hostility changed the result");
			}
		}
		std::cout << "U2 effect restore: zero, negative and hostile resource changes rejected, potion, spell, shout, werewolf and scripted magnitudes kept\n";
	}

	void EffectBuffEligibility()
	{
		struct Actor { bool teammate; };
		Actor player{ false }, follower{ true }, enemy{ false };
		const auto isTeammate = [](const Actor* a_actor) { return a_actor->teammate; };
		const auto classify = [&](const EffectTraits& a_effect, const Actor* a_target) {
			const Participants people{ a_target, &player, &player, { false, true } };
			const auto decision = ClassifyEffectSource(nullptr, nullptr, [&] { return a_effect; });
			return ClassifyEffectTarget(decision, people, a_target, isTeammate);
		};
		EffectTraits effect{ .detrimental = false, .archetype = EffectArchetype::valueModifier,
			.primaryResource = false, .hasName = true };
		Require(classify(effect, &player) == "buff" && classify(effect, &follower) == "buff",
			"U2 buff target: player and current follower must accept a cast buff");
		Require(classify(effect, &enemy).empty(),
			"U2 buff target: player casting on an enemy must not record a buff");
		follower.teammate = false;
		Require(classify(effect, &follower).empty(), "U2 buff target: a former follower must not count as player side");
		follower.teammate = true;
		effect.hostile = true;
		Require(classify(effect, &player) == "detrimental" && classify(effect, &follower) == "detrimental",
			"U2 buff hostility: paralysis on the player's side must not be a buff");
		Require(classify(effect, &enemy).empty(), "U2 buff hostility: a hostile effect on an enemy must stay unrecorded");
		effect.hostile = false;
		effect.constantEffect = true;
		Require(classify(effect, &player).empty(), "U2 buff casting type: constant effects must not record a buff");
		effect.detrimental = true;
		Require(classify(effect, &enemy) == "detrimental", "U2 buff filters changed detrimental classification");
		effect.detrimental = false;
		effect.primaryResource = true;
		Require(classify(effect, &enemy) == "restore", "U2 buff filters changed resource classification");
		effect.archetype = EffectArchetype::invisibility;
		Require(classify(effect, &enemy) == "invisibility", "U2 buff filters changed a named archetype");
		std::cout << "U2 buff eligibility: player and current follower accepted, enemy and former follower rejected, "
			"ConstantEffect excluded, other classifications preserved\n";
	}

	void EffectRepeats()
	{
		State state;
		const Clock::time_point start{};
		int target = 0;
		int caster = 0;
		Require(state.ObserveEffect(1, &target, &caster, 1, start), "U2 effect repeat: first application was suppressed");
		Require(!state.ObserveEffect(1, &target, &caster, 1, start + 1999ms),
			"U2 effect repeat: same target, caster and effect must be suppressed within 2 seconds");
		Require(state.ObserveEffect(1, &caster, &caster, 1, start + 1999ms) &&
			state.ObserveEffect(1, &target, &target, 1, start + 1999ms) &&
			state.ObserveEffect(1, &target, &caster, 2, start + 1999ms),
			"U2 effect repeat: one different target, caster or effect must get its own window");
		Require(state.ObserveEffect(1, &target, &caster, 1, start + 2s),
			"U2 effect repeat: a suppressed application must leave the original 2-second expiry in place");
		Require(state.ObserveEffect(2, &target, &caster, 1, start + 2s) &&
			!state.ObserveEffect(1, &target, &caster, 3, start + 2s) &&
			!state.ObserveEffect(2, &target, &caster, 1, start + 2s),
			"U2 effect repeat: a new epoch must clear windows and reject stale applications");

		State bounded;
		for (std::uint32_t effect = 1; effect <= State::effectCapacity; ++effect) {
			Require(bounded.ObserveEffect(1, &target, nullptr, effect, start), "U2 effect repeat: capacity reached early");
		}
		constexpr auto overflow = static_cast<std::uint32_t>(State::effectCapacity + 1);
		Require(bounded.ObserveEffect(1, &target, nullptr, overflow, start + 1s) &&
			bounded.ObserveEffect(1, &target, nullptr, overflow, start + 1s),
			"U2 effect repeat: at capacity, an untracked combination must pass without opening a window");
		Require(!bounded.ObserveEffect(1, &target, nullptr, 1, start + 1s),
			"U2 effect repeat: at capacity, a tracked combination must still be suppressed");
		Require(bounded.ObserveEffect(1, &target, nullptr, overflow, start + 2s) &&
			!bounded.ObserveEffect(1, &target, nullptr, overflow, start + 2s),
			"U2 effect repeat: an accepted combination must open a window once capacity is available");
		std::cout << "U2 effect repeat: 1999 ms suppressed, 2000 ms accepted, at 4096 untracked passes without a window, "
			"tracked suppressed, expiry and epoch reset OK\n";
	}

	enum class FormType { actor, weapon };

	struct Form
	{
		std::uint32_t id;
		FormType type;
		bool Is(FormType a_type) const noexcept { return type == a_type; }
		template <class T>
		const T* As() const noexcept { return static_cast<const T*>(this); }
	};

	struct Actor : Form
	{
		static constexpr auto FORMTYPE = FormType::actor;
		bool teammate;
	};

	struct Weapon : Form
	{
		static constexpr auto FORMTYPE = FormType::weapon;
	};

	void CheckedCombatFields()
	{
		alignas(8) const Actor player{ { 1, FormType::actor }, false };
		alignas(8) Actor follower{ { 2, FormType::actor }, true };
		alignas(8) const Actor enemy{ { 3, FormType::actor }, false };
		alignas(8) const Weapon weapon{ { 4, FormType::weapon } };
		alignas(8) const Actor copiedFollower = follower;
		alignas(8) const Actor wrongVtable{ { 5, FormType::actor }, true };
		const auto* smallValue = reinterpret_cast<const void*>(std::uintptr_t{ 0x46 });
		const auto* unreadable = reinterpret_cast<const void*>(std::uintptr_t{ 0x1000 });
		const std::array<const Form*, 4> registry{ &player, &follower, &enemy, &weapon };
		unsigned checks = 0;
		unsigned copies = 0;
		unsigned lookups = 0;
		const auto live = [&](const void* a_raw) {
			++checks;
			return RegisteredForm(a_raw, 0x2000, 0x100,
				[&](const void* a_pointer) -> std::optional<FormHeader> {
					++copies;
					for (const auto* form : registry) {
						if (a_pointer == form) {
							return FormHeader{ 0x2008, form->id };
						}
					}
					if (a_pointer == &copiedFollower) {
						return FormHeader{ 0x2008, follower.id };
					}
					if (a_pointer == &wrongVtable) {
						return FormHeader{ 0x2100, wrongVtable.id };
					}
					return {};
				},
				[&](std::uint32_t a_id) -> const Form* {
					++lookups;
					return a_id > 0 && a_id <= registry.size() ? registry[a_id - 1] : nullptr;
				});
		};
		const auto checkedActor = [&](const void* a_raw) { return CheckedForm<Actor>(a_raw, live); };
		const auto checkedWeapon = [&](const void* a_raw) { return CheckedForm<Weapon>(a_raw, live); };
		const auto isTeammate = [](const Actor* a_actor) { return a_actor->teammate; };
		DamageState state;
		Observation observed{ .active = true };
		const std::array<const void*, 2> snapshot{ &follower, &copiedFollower };
		state.PublishTeammates(observed, snapshot);
		const auto participants = [&](const void* a_first, const void* a_second = nullptr) {
			return CheckParticipants(MatchParticipants(state, &player, a_first, a_second), checkedActor, isTeammate);
		};

		Require(!participants(&enemy, smallValue) && !participants(nullptr, nullptr) && checks == 0,
			"U2 filter: unrelated addresses have to return before checking pointers");
		Require(!participants(&copiedFollower) && checks == 1 && lookups == 1,
			"U2 crit: forged aggressor must fail the registry address check");
		const auto crit = participants(&player);
		Require(crit && crit->first == &player && checkedWeapon(&weapon) == &weapon,
			"U2 crit: live aggressor and weapon were rejected");
		const auto copiesBeforeSmallValue = copies;
		Require(!checkedWeapon(smallValue) && copies == copiesBeforeSmallValue,
			"U2 crit: small raw weapon value must be rejected before copying");
		Require(!checkedWeapon(&enemy), "U2 crit: a live actor in the weapon field must be rejected by type");

		const auto disarm = participants(unreadable, &player);
		Require(disarm && !disarm->first && disarm->second == &player,
			"U2 disarm: unreadable source must be raw while the player target remains valid");
		const auto lookupsBeforeWrongVtable = lookups;
		Require(!checkedActor(&wrongVtable) && lookups == lookupsBeforeWrongVtable,
			"U2 disarm: out-of-range vtable must be rejected before the form map lookup");
		const auto soulTrap = participants(&follower, &weapon);
		Require(soulTrap && soulTrap->first == &follower && !soulTrap->second,
			"U2 soul.trap: live form of the wrong type must stay raw with a valid trapper");
		follower.teammate = false;
		const auto beforeStaleFollower = checks;
		Require(!participants(&follower, &enemy) && checks == beforeStaleFollower + 1,
			"U2 filter: stale teammate must be rejected before checking the other participant");
		follower.teammate = true;
		const auto beforeSameActor = checks;
		const auto sameActor = participants(&follower, &follower);
		Require(sameActor && sameActor->first == sameActor->second && checks == beforeSameActor + 1,
			"U2 filter: both fields naming the same actor must share the verification");
	}

	void ActionTypes()
	{
		constexpr std::array allowed{
			ActionType::weaponSwing, ActionType::spellCast, ActionType::spellFire, ActionType::voiceCast,
			ActionType::voiceFire, ActionType::bowDraw, ActionType::bowRelease, ActionType::beginDraw
		};
		for (const auto type : allowed) {
			Require(RecordsAction(type), "U2 action: expected type was rejected");
		}
		for (const auto type : { 8u, 9u, 10u, 31u, 0xFFFFFFFFu }) {
			Require(!RecordsAction(static_cast<ActionType>(type)), "U2 action: excluded or unknown type was recorded");
		}
	}
}

void TestCombat()
{
	ParryAndBow();
	AdaptersAndEffects();
	EffectRestoration();
	EffectBuffEligibility();
	EffectRepeats();
	CheckedCombatFields();
	ActionTypes();
	std::cout << "U2 combat OK: parry, source adapters, effects, action, bow, epoch, participants, checked forms\n";
}
