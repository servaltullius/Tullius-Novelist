#include "Anim.h"
#include "CombatRules.h"
#include "DamageHook.h"
#include "External.h"
#include "GameData.h"
#include "LifeRules.h"
#include "QuestText.h"
#include "Text.h"
#include "World.h"
#if TN_MENU_TRACE
#include "MenuTrace.h"
#endif

#include <algorithm>
#include <cstring>
#include <set>
#include <unordered_map>
#include <unordered_set>

namespace recorder::plugin
{
	namespace
	{
		using Ctrl = RE::BSEventNotifyControl;
		using namespace std::chrono_literals;

#if TN_MENU_TRACE
		void TraceInactiveMenu(MenuTraceSample& a_trace, const RE::MenuOpenCloseEvent& a_event) noexcept;
#endif

		template <class E, Metric M, auto Handler>
		class Sink final : public RE::BSTEventSink<E>
		{
		public:
			Ctrl ProcessEvent(const E* a_event, RE::BSTEventSource<E>*) noexcept override
			{
#if TN_MENU_TRACE
				if constexpr (std::is_same_v<E, RE::MenuOpenCloseEvent>) {
					TraceCall trace(M);
					auto* sample = trace.Menu();
					if (auto* recorder = ActiveRecorder(); recorder && a_event) {
						Timing time(*recorder, M, sample ? &sample->wall : nullptr);
						try {
							Handler(*recorder, *a_event, sample);
						} catch (...) {
							CallbackError();
						}
					} else if (a_event && sample) {
						TraceInactiveMenu(*sample, *a_event);
					}
				} else
#endif
				{
					if (auto* recorder = ActiveRecorder(); recorder && a_event) {
						Timing time(*recorder, M);
						try {
							// Sinks that observe their own epoch can filter before taking the recorder lock.
							if constexpr (std::is_invocable_v<decltype(Handler), Recorder&, const E&>) {
								Handler(*recorder, *a_event);
							} else if (const auto observed = recorder->Observe(); observed.active) {
								Handler(*recorder, observed, *a_event);
							}
						} catch (...) {
							CallbackError();
						}
					}
				}
				return Ctrl::kContinue;
			}
		};

		template <class E, Metric M, auto Handler, class Source>
		void Add(Source* a_source)
		{
			if (a_source) {
				static Sink<E, M, Handler> sink;
				if constexpr (requires { a_source->template AddEventSink<E>(&sink); }) {
					a_source->template AddEventSink<E>(&sink);
				} else {
					a_source->AddEventSink(&sink);
				}
			} else {
				CallbackError();
			}
		}

#if TN_MENU_TRACE
		double EmitGameDays()
		{
			MenuSubTimer gameDays(&MenuTraceSignals::gameDaysNs);
			return GameDays();
		}

		std::optional<std::uint64_t> Emit(Recorder& a_recorder, const Observation& a_observed,
			Kind a_kind, Class a_class, std::string a_body)
		{
			return a_recorder.RecordEvent(a_observed.epoch, { a_kind, a_class, EmitGameDays(), std::move(a_body) });
		}
#endif

		std::optional<std::uint64_t> Emit(Recorder& a_recorder, const Observation& a_observed,
			Kind a_kind, Class a_class, Object a_body)
		{
#if TN_MENU_TRACE
			return a_recorder.RecordEvent(a_observed.epoch, { a_kind, a_class, EmitGameDays(), a_body.Finish() });
#else
			return a_recorder.RecordEvent(a_observed.epoch, { a_kind, a_class, GameDays(), a_body.Finish() });
#endif
		}

		std::mutex g_teammatesMutex;
		// Game tasks and sinks can still be active during DLL teardown.
		auto& g_teammates = *new std::set<RE::FormID>;
		Id g_teammateRun;
		std::uint64_t g_teammateEpoch{};

		bool NoteTeammate(const Observation& a_observed, const RE::Actor* a_actor)
		{
			if (!a_actor || a_actor == RE::PlayerCharacter::GetSingleton() || !a_actor->IsPlayerTeammate()) {
				return false;
			}
			const auto id = a_actor->GetFormID();
			std::lock_guard lock(g_teammatesMutex);
			if (a_observed.epoch >= g_teammateEpoch) {
				g_teammateEpoch = a_observed.epoch;
				if (g_teammateRun != a_observed.run) {
					g_teammateRun = a_observed.run;
					g_teammates.clear();
				}
				g_teammates.insert(id);
			}
			return true;
		}

		bool PlayerSide(const Observation& a_observed, const RE::Actor* a_actor)
		{
			return (a_actor && a_actor == RE::PlayerCharacter::GetSingleton()) || NoteTeammate(a_observed, a_actor);
		}

		std::vector<RE::FormID> KnownTeammates(Id a_run)
		{
			std::lock_guard lock(g_teammatesMutex);
			if (g_teammateRun != a_run) {
				return {};
			}
			return { g_teammates.begin(), g_teammates.end() };
		}

		std::mutex g_questsMutex;
		auto& g_seenObjectives = *new std::unordered_set<RE::FormID>;
		Id g_questRun;
		std::uint64_t g_questEpoch{};

		bool QuestVisible(const Observation& a_observed, const RE::TESQuest& a_quest, bool a_displayed = false)
		{
			if (!a_displayed && a_quest.GetType() != RE::QUEST_DATA::Type::kNone) {
				return true;
			}
			std::lock_guard lock(g_questsMutex);
			if (a_observed.epoch < g_questEpoch) {
				return false;
			}
			g_questEpoch = a_observed.epoch;
			if (g_questRun != a_observed.run) {
				g_questRun = a_observed.run;
				g_seenObjectives.clear();
			}
			const auto id = a_quest.GetFormID();
			if (a_displayed) {
				g_seenObjectives.insert(id);
			}
			return g_seenObjectives.contains(id);
		}

		Object QuestBody(const RE::TESQuest* a_quest, std::uint32_t a_instance, const void* a_raw = nullptr)
		{
			Object body;
			body.Form("quest", a_quest, a_raw);
			if (a_quest) {
				body.Number("instance", a_instance);
			}
			return body;
		}

		void QuestStartStop(Recorder& a_recorder, const Observation& a_observed, const RE::TESQuestStartStopEvent& e)
		{
			const auto* quest = RE::TESForm::LookupByID<RE::TESQuest>(e.formID);
			if (quest && !QuestVisible(a_observed, *quest)) {
				return;
			}
			auto body = QuestBody(quest, quest ? quest->currentInstanceID : 0);
			if (!quest) {
				body.Number("questId", e.formID);
			}
			body.Text("source", "startStop").Flag("started", e.started).Flag("failed", e.failed);
			Emit(a_recorder, a_observed, Kind::questState, Class::critical, std::move(body));
		}

		void QuestStatus(Recorder& a_recorder, const Observation& a_observed, const RE::QuestStatus::Event& e)
		{
			const auto* quest = Checked<RE::TESQuest>(e.quest);
			if (quest && !QuestVisible(a_observed, *quest)) {
				return;
			}
			auto body = QuestBody(quest, quest ? quest->currentInstanceID : 0, e.quest);
			body.Text("source", "status").Number("status", static_cast<int>(e.status));
			Emit(a_recorder, a_observed, Kind::questState, Class::critical, std::move(body));
		}

		void QuestStage(Recorder& a_recorder, const Observation& a_observed, const RE::TESQuestStageEvent& e)
		{
			const auto* quest = RE::TESForm::LookupByID<RE::TESQuest>(e.formID);
			if (quest && !QuestVisible(a_observed, *quest)) {
				return;
			}
			const auto instance = quest ? quest->currentInstanceID : 0;
			auto body = QuestBody(quest, instance);
			if (!quest) {
				body.Number("questId", e.formID);
			}
			body.Number("stage", e.stage).Number("item", e.itemIndex);
			if (const auto seq = Emit(a_recorder, a_observed, Kind::questStage, Class::critical, std::move(body));
				seq && quest) {
				QueueQuestText(a_recorder, a_observed.epoch, *seq, e.formID, instance, JournalStage{ e.stage, e.itemIndex });
			}
		}

		bool Displayed(RE::QUEST_OBJECTIVE_STATE a_state)
		{
			using State = RE::QUEST_OBJECTIVE_STATE;
			return a_state == State::kDisplayed || a_state == State::kCompletedDisplayed ||
				a_state == State::kFailedDisplayed;
		}

		void Objective(Recorder& a_recorder, const Observation& a_observed, const RE::ObjectiveState::Event& e)
		{
			std::array<std::byte, sizeof(RE::BGSQuestObjective)> bytes;
			const RE::TESQuest* quest = nullptr;
			std::uint32_t instance = 0;
			bool substitutions = false;
			Object body;
			if (probe::text::CopyExact(e.objective, bytes.data(), bytes.size())) {
				const RE::TESQuest* rawQuest = nullptr;
				const char* rawText = nullptr;
				std::uint16_t index = 0;
				std::memcpy(&rawQuest, bytes.data() + offsetof(RE::BGSQuestObjective, ownerQuest), sizeof(rawQuest));
				std::memcpy(&rawText, bytes.data() + offsetof(RE::BGSQuestObjective, displayText), sizeof(rawText));
				std::memcpy(&index, bytes.data() + offsetof(RE::BGSQuestObjective, index), sizeof(index));
				quest = Checked<RE::TESQuest>(rawQuest);
				instance = quest ? quest->currentInstanceID : 0;
				body = QuestBody(quest, instance, rawQuest);
				const auto text = CopyText(rawText, 8192);
				substitutions = text.contains('<');
				body.Number("index", index).Text("text", text);
				if (quest && (Displayed(e.oldState) || Displayed(e.newState))) {
					QuestVisible(a_observed, *quest, true);
				}
			} else {
				body.RawPointer("objective", e.objective);
			}
			body.Number("old", static_cast<int>(e.oldState)).Number("new", static_cast<int>(e.newState));
			if (const auto seq = Emit(a_recorder, a_observed, Kind::questObjective, Class::critical, std::move(body));
				seq && quest && substitutions) {
				QueueQuestText(a_recorder, a_observed.epoch, *seq, quest->GetFormID(), instance);
			}
		}

		struct PlayerPlace
		{
			const RE::TESObjectCELL* cell;
			const RE::TESWorldSpace* worldspace;
		};

		PlayerPlace Place(Object& a_body, RE::PlayerCharacter& a_player)
		{
			const auto* cell = a_player.GetParentCell();
			const auto* worldspace = a_player.GetWorldspace();
			a_body.Form("location", a_player.GetCurrentLocation()).Form("cell", cell).Form("worldspace", worldspace);
			if (cell) {
				a_body.Flag("interior", cell->IsInteriorCell());
			}
			return { cell, worldspace };
		}

		MenuState g_menus;
		auto& g_travel = *new TravelOrigin;

		void FastTravel(Recorder& a_recorder, const Observation& a_observed, const RE::TESFastTravelEndEvent& e)
		{
			Object body;
			body.Number("hours", e.fastTravelEndHours);
			if (const auto from = g_travel.Take(a_observed.epoch)) {
				const auto* location = from->location ? RE::TESForm::LookupByID<RE::BGSLocation>(from->location) : nullptr;
				const auto* cell = from->cell ? RE::TESForm::LookupByID<RE::TESObjectCELL>(from->cell) : nullptr;
				const auto* worldspace = from->worldspace ?
					RE::TESForm::LookupByID<RE::TESWorldSpace>(from->worldspace) : nullptr;
				body.Raw("from", Object{}.Form("location", location).Form("cell", cell).Form("worldspace", worldspace).Finish());
			}
			Emit(a_recorder, a_observed, Kind::fastTravel, Class::critical, std::move(body));
		}

		void Location(Recorder& a_recorder, const Observation& a_observed, const RE::TESActorLocationChangeEvent& e)
		{
			auto* player = RE::PlayerCharacter::GetSingleton();
			const auto* actor = Checked<RE::Actor>(e.actor.get());
			if (actor != player) {
				NoteTeammate(a_observed, actor);
				return;
			}
			if (!player || e.oldLoc == e.newLoc) {
				return;
			}
			if (!g_menus.Observe().loading) {
				g_travel.Move(a_observed.epoch);
			}
			Object body;
			body.Form("old", Checked<RE::BGSLocation>(e.oldLoc), e.oldLoc)
				.Form("new", Checked<RE::BGSLocation>(e.newLoc), e.newLoc)
				.Form("cell", player->GetParentCell()).Form("worldspace", player->GetWorldspace());
			Emit(a_recorder, a_observed, Kind::location, Class::critical, std::move(body));
		}

		void Discovered(Recorder& a_recorder, const Observation& a_observed, const RE::LocationDiscovery::Event& e)
		{
			const char* rawName = nullptr;
			std::string name;
			if (e.mapMarkerData && probe::text::CopyExact(&e.mapMarkerData->locationName.fullName,
				&rawName, sizeof(rawName))) {
				name = CopyText(rawName);
			}
			Object body;
			if (name.empty()) {
				body.Text("mapMarkerDataRaw", RawValue(reinterpret_cast<std::uintptr_t>(e.mapMarkerData)));
			} else {
				body.Text("name", name);
			}
			body.Text("worldspaceId", CopyText(e.worldspaceID));
			Emit(a_recorder, a_observed, Kind::discovered, Class::critical, std::move(body));
		}

		void Cleared(Recorder& a_recorder, const Observation& a_observed, const RE::LocationCleared::Event&)
		{
			Object body;
			if (auto* player = RE::PlayerCharacter::GetSingleton()) {
				Place(body, *player);
			}
			body.Text("source", "currentLocation").Text("confidence", "inferred");
			Emit(a_recorder, a_observed, Kind::cleared, Class::critical, std::move(body));
		}

		auto& g_cells = *new CellHistory;

		CellPosition Position(const RE::TESObjectCELL& a_cell, const RE::TESWorldSpace* a_worldspace)
		{
			const auto interior = a_cell.IsInteriorCell();
			const RE::TESForm* space = interior ? static_cast<const RE::TESForm*>(&a_cell) :
				static_cast<const RE::TESForm*>(a_worldspace);
			return { interior, space ? space->GetFormID() : 0 };
		}

		void Cell(Recorder& a_recorder, const Observation& a_observed, RE::PlayerCharacter& a_player)
		{
			const auto* cell = a_player.GetParentCell();
			if (!cell) {
				return;
			}
			const auto* worldspace = a_player.GetWorldspace();
			const auto position = Position(*cell, worldspace);
			if (!g_cells.Changed(a_observed, position)) {
				return;
			}
			if (!g_menus.Observe().loading) {
				g_travel.Move(a_observed.epoch);
			}
			Object body;
			body.Form("cell", cell).Flag("interior", position.interior).Form("worldspace", worldspace)
				.Form("location", a_player.GetCurrentLocation());
			if (Emit(a_recorder, a_observed, Kind::cell, Class::critical, std::move(body))) {
				g_cells.Recorded(a_observed, position);
			}
		}

		void Death(Recorder& a_recorder, const Observation& a_observed, const RE::TESDeathEvent& e)
		{
			if (!e.dead) {
				return;
			}
			const auto* dying = Checked<RE::Actor>(e.actorDying.get());
			const auto* killerForm = LiveForm(e.actorKiller.get());
			const auto* killer = killerForm ? killerForm->AsReference() : nullptr;
			const auto* killerActor = killer ? killer->As<RE::Actor>() : nullptr;
			const auto* base = dying ? dying->GetActorBase() : nullptr;
			const auto unique = base && base->IsUnique();
			const auto dyingSide = PlayerSide(a_observed, dying);
			const auto killerSide = PlayerSide(a_observed, killerActor);
			const auto playerSide = dyingSide || killerSide;
			Object body;
			body.Form("dying", dying, e.actorDying.get()).Form("killer", killer, e.actorKiller.get())
				.Flag("unique", unique).Flag("playerSide", playerSide);
			Emit(a_recorder, a_observed, Kind::death, unique || playerSide ? Class::critical : Class::normal,
				std::move(body));
		}

		std::mutex g_combatMutex;
		auto& g_combat = *new combat::State;
		// 98% of the hit and effect bodies in the V2 fights fit. The queue charges the capacity, so a
		// larger reserve would drop events sooner than growing the body does.
		constexpr std::size_t kCombatBodyBytes = 240;
		auto& g_parryDetails = *new std::unordered_map<RE::FormID, combat::ParryDetails>;
		auto& g_effectCarriers = *new combat::EffectCarriers<RE::MagicItem>;

		combat::Participants CombatCandidates(const void* a_first, const void* a_second = nullptr)
		{
			return combat::MatchParticipants(damage::State(), RE::PlayerCharacter::GetSingleton(), a_first, a_second);
		}

		bool CombatTeammate(const RE::TESForm* a_form)
		{
			const auto* actor = a_form->As<RE::Actor>();
			return actor && actor->IsPlayerTeammate();
		}

		const RE::TESObjectREFR* CheckedReference(const void* a_pointer)
		{
			return CheckedReferenceForm(a_pointer, LiveForm);
		}

		void LoadParryDetails(const AdapterTable* a_adapters)
		{
			if (!a_adapters || std::ranges::none_of(a_adapters->Rows(AdapterRole::parryPlugin),
				[](const auto& a_row) { return a_row.Loaded().value_or(false); })) {
				return;
			}
			// Explosions may have no per-form editor ID getter. Use the editor ID registry
			// when it contains the known signal names, and verify they belong to this adapter.
			for (const std::string_view stem : {
				"ParryPerfectPlayer", "ParryPerfectPlayerShield", "ParryPerfectNPC", "ParryPerfectNPCShield",
				"ParryNormalPlayer", "ParryNormalPlayerShield", "ParryNormalNPC", "ParryNormalNPCShield" }) {
				for (const std::string_view suffix : { "", "2", "3", "Sound" }) {
					const auto id = std::format("{}{}", stem, suffix);
					const auto* form = RE::TESForm::LookupByEditorID<RE::BGSExplosion>(id);
					if (form && a_adapters->FindLoadedPlugin(AdapterRole::parryPlugin, form->GetFile(0))) {
						if (const auto details = combat::ParseParryEditorId(id)) {
							g_parryDetails.emplace(form->GetFormID(), *details);
						}
					}
				}
			}
		}

		bool ChangesResource(const RE::EffectSetting& a_effect)
		{
			const auto value = a_effect.data.primaryAV;
			return value == RE::ActorValue::kHealth || value == RE::ActorValue::kMagicka || value == RE::ActorValue::kStamina;
		}

		bool RaisesNow(const RE::MagicItem& a_item, const void* a_effect)
		{
			return std::ranges::any_of(a_item.effects, [a_effect](const RE::Effect* a_entry) {
				return a_entry && a_entry->baseEffect == a_effect && a_entry->GetMagnitude() > 0.0f;
			});
		}

		template <class Item>
		void AddCarriers(RE::TESDataHandler& a_data)
		{
			for (const auto* item : a_data.GetFormArray<Item>()) {
				if (!item) {
					continue;
				}
				for (const auto* effect : item->effects) {
					const auto* base = effect ? effect->baseEffect : nullptr;
					if (base && ChangesResource(*base) && !base->IsDetrimental()) {
						g_effectCarriers.Add(base, *item, RaisesNow);
					}
				}
			}
		}

		void Parry(Recorder& a_recorder, const Observation& a_observed, const RE::TESHitEvent& e,
			const RE::TESForm* a_target, const RE::TESForm& a_source)
		{
			{
				std::lock_guard lock(g_combatMutex);
				if (!g_combat.ObserveParry(a_observed.epoch, e.target.get(), Clock::now())) {
					return;
				}
			}
			Object body;
			body.Form("target", a_target, e.target.get()).Number("sourceId", e.source);
			const auto cached = g_parryDetails.find(e.source);
			const auto details = cached != g_parryDetails.end() ? std::optional(cached->second) :
				combat::ParseParryEditorId(CopyText(a_source.GetFormEditorID(), 128));
			if (details) {
				body.Text("grade", details->grade).Flag("shield", details->shield).Text("who", details->who);
			}
			Emit(a_recorder, a_observed, Kind::parry, Class::normal, std::move(body));
		}

		void Hit(Recorder& a_recorder, const RE::TESHitEvent& e)
		{
			const auto people = CombatCandidates(e.target.get(), e.cause.get());
			if (!people.candidates.Relevant()) {
				return;
			}
			const auto observed = a_recorder.Observe();
			if (!observed.active) {
				return;
			}
			const auto forms = combat::CheckParticipants(people, CheckedReference, CombatTeammate);
			if (!forms) {
				return;
			}
			const auto& [target, cause] = *forms;
			const auto* source = e.source ? RE::TESForm::LookupByID(e.source) : nullptr;
			const auto roles = combat::ClassifyHitSource(a_recorder.Adapters(), source ? source->GetFile(0) : nullptr,
				source && source->Is(RE::FormType::Explosion));
			if (roles.parry) {
				roles.parry->CountHit();
				Parry(a_recorder, observed, e, target, *source);
				return;
			}
			using Flag = RE::TESHitEvent::Flag;
			const auto* projectile = e.projectile ? RE::TESForm::LookupByID(e.projectile) : nullptr;
			Object body(kCombatBodyBytes);
			body.Form("target", target, e.target.get()).Form("cause", cause, e.cause.get())
				.FormId("source", e.source, source).FormId("projectile", e.projectile, projectile)
				.Flag("power", e.flags.any(Flag::kPowerAttack)).Flag("sneak", e.flags.any(Flag::kSneakAttack))
				.Flag("bash", e.flags.any(Flag::kBashAttack)).Flag("blocked", e.flags.any(Flag::kHitBlocked));
			if (roles.modHit) {
				roles.modHit->CountHit();
				body.Flag("modHit", true).Text("modPlugin", roles.modHit->Name());
			}
			Emit(a_recorder, observed, Kind::hit, Class::detail, std::move(body));
		}

		void CriticalHit(Recorder& a_recorder, const RE::CriticalHit::Event& e)
		{
			const auto people = CombatCandidates(e.aggressor);
			if (!people.candidates.Relevant()) {
				return;
			}
			const auto observed = a_recorder.Observe();
			if (!observed.active) {
				return;
			}
			if (const auto forms = combat::CheckParticipants(people, Checked<RE::Actor>, CombatTeammate)) {
				Object body;
				body.Form("aggressor", forms->first, e.aggressor)
					.Form("weapon", Checked<RE::TESObjectWEAP>(e.weapon), e.weapon).Flag("sneakHit", e.sneakHit);
				Emit(a_recorder, observed, Kind::crit, Class::critical, std::move(body));
			}
		}

		template <Kind K, Class C>
		void CombatActorPair(Recorder& a_recorder, const void* a_first, const void* a_second,
			std::string_view a_firstKey, std::string_view a_secondKey)
		{
			const auto people = CombatCandidates(a_first, a_second);
			if (!people.candidates.Relevant()) {
				return;
			}
			const auto observed = a_recorder.Observe();
			if (!observed.active) {
				return;
			}
			if (const auto forms = combat::CheckParticipants(people, Checked<RE::Actor>, CombatTeammate)) {
				Object body;
				body.Form(a_firstKey, forms->first, a_first).Form(a_secondKey, forms->second, a_second);
				Emit(a_recorder, observed, K, C, std::move(body));
			}
		}

		void Disarm(Recorder& a_recorder, const RE::DisarmedEvent::Event& e)
		{
			CombatActorPair<Kind::disarm, Class::critical>(a_recorder, e.source, e.target, "source", "target");
		}

		void Kill(Recorder& a_recorder, const RE::ActorKill::Event& e)
		{
			CombatActorPair<Kind::kill, Class::critical>(a_recorder, e.killer, e.victim, "killer", "victim");
		}

		void SoulTrap(Recorder& a_recorder, const RE::SoulsTrapped::Event& e)
		{
			CombatActorPair<Kind::soulTrap, Class::normal>(a_recorder, e.trapper, e.target, "trapper", "target");
		}

		void BowShot(Recorder& a_recorder, const RE::TESPlayerBowShotEvent& e)
		{
			const auto captured = Clock::now();
			const auto observed = a_recorder.Observe();
			if (!observed.active) {
				return;
			}
			bool fullDraw;
			{
				std::lock_guard lock(g_combatMutex);
				g_combat.ObserveBowTags(observed.epoch, animation::BowSignals(observed.epoch));
				fullDraw = g_combat.TakeFullDraw(observed.epoch, captured);
			}
			Object body;
			body.FormId("weapon", e.weapon, e.weapon ? RE::TESForm::LookupByID<RE::TESObjectWEAP>(e.weapon) : nullptr)
				.FormId("ammo", e.ammo, e.ammo ? RE::TESForm::LookupByID<RE::TESAmmo>(e.ammo) : nullptr)
				.Flag("fullDraw", fullDraw);
			Emit(a_recorder, observed, Kind::bowShot, Class::detail, std::move(body));
		}

		void Action(Recorder& a_recorder, const SKSE::ActionEvent& e)
		{
			using GameAction = SKSE::ActionEvent::Type;
			using ActionType = combat::ActionType;
			static_assert(static_cast<ActionType>(GameAction::kWeaponSwing) == ActionType::weaponSwing);
			static_assert(static_cast<ActionType>(GameAction::kSpellCast) == ActionType::spellCast);
			static_assert(static_cast<ActionType>(GameAction::kSpellFire) == ActionType::spellFire);
			static_assert(static_cast<ActionType>(GameAction::kVoiceCast) == ActionType::voiceCast);
			static_assert(static_cast<ActionType>(GameAction::kVoiceFire) == ActionType::voiceFire);
			static_assert(static_cast<ActionType>(GameAction::kBowDraw) == ActionType::bowDraw);
			static_assert(static_cast<ActionType>(GameAction::kBowRelease) == ActionType::bowRelease);
			static_assert(static_cast<ActionType>(GameAction::kBeginDraw) == ActionType::beginDraw);
			const auto type = static_cast<ActionType>(e.type.get());
			const bool bowSignal = type == ActionType::bowDraw || type == ActionType::bowRelease;
			const auto captured = bowSignal ? Clock::now() : Clock::time_point{};
			if (!combat::RecordsAction(type)) {
				return;
			}
			const auto people = CombatCandidates(e.actor);
			if (!people.candidates.Relevant()) {
				return;
			}
			const auto observed = a_recorder.Observe();
			if (!observed.active) {
				return;
			}
			if (const auto forms = combat::CheckParticipants(people, Checked<RE::Actor>, CombatTeammate)) {
				if (e.actor == people.player && bowSignal) {
					std::lock_guard lock(g_combatMutex);
					g_combat.ObserveBowAction(observed.epoch, type, captured);
				}
				Object body;
				body.Form("actor", forms->first, e.actor).Number("type", std::to_underlying(type))
					.Number("slot", std::to_underlying(e.slot.get())).Form("source", LiveForm(e.sourceForm), e.sourceForm);
				Emit(a_recorder, observed, Kind::action, Class::detail, std::move(body));
			}
		}

		void SpellCast(Recorder& a_recorder, const RE::TESSpellCastEvent& e)
		{
			const auto people = CombatCandidates(e.object.get());
			if (!people.candidates.Relevant()) {
				return;
			}
			const auto observed = a_recorder.Observe();
			if (!observed.active) {
				return;
			}
			if (const auto forms = combat::CheckParticipants(people, Checked<RE::Actor>, CombatTeammate)) {
				Object body;
				body.Form("caster", forms->first, e.object.get())
					.FormId("spell", e.spell, e.spell ? RE::TESForm::LookupByID(e.spell) : nullptr);
				Emit(a_recorder, observed, Kind::spellCast, Class::detail, std::move(body));
			}
		}

		void Shout(Recorder& a_recorder, const Observation& a_observed, const RE::ShoutAttack::Event& e)
		{
			// ShoutAttack is the player notification and carries no actor field.
			Object body;
			body.Form("shout", Checked<RE::TESShout>(e.shout), e.shout);
			Emit(a_recorder, a_observed, Kind::shout, Class::normal, std::move(body));
		}

		void Effect(Recorder& a_recorder, const RE::TESMagicEffectApplyEvent& e)
		{
			const auto people = CombatCandidates(e.target.get(), e.caster.get());
			if (!people.candidates.Relevant()) {
				return;
			}
			const auto observed = a_recorder.Observe();
			if (!observed.active) {
				return;
			}
			const auto* effect = e.magicEffect ? RE::TESForm::LookupByID<RE::EffectSetting>(e.magicEffect) : nullptr;
			if (!effect) {
				return;
			}
			using Archetype = combat::EffectArchetype;
			using GameArchetype = RE::EffectArchetype;
			static_assert(static_cast<Archetype>(GameArchetype::kValueModifier) == Archetype::valueModifier);
			static_assert(static_cast<Archetype>(GameArchetype::kDualValueModifier) == Archetype::dualValueModifier);
			static_assert(static_cast<Archetype>(GameArchetype::kPeakValueModifier) == Archetype::peakValueModifier);
			static_assert(static_cast<Archetype>(GameArchetype::kInvisibility) == Archetype::invisibility);
			static_assert(static_cast<Archetype>(GameArchetype::kWerewolf) == Archetype::werewolf);
			static_assert(static_cast<Archetype>(GameArchetype::kVampireLord) == Archetype::vampireLord);
			static_assert(static_cast<Archetype>(GameArchetype::kEtherealize) == Archetype::etherealize);
			const auto decision = combat::ClassifyEffectSource(a_recorder.Adapters(), effect->GetFile(0), [effect] {
				const bool resource = ChangesResource(*effect);
				using Flag = RE::EffectSetting::EffectSettingData::Flag;
				return combat::EffectTraits{
					.detrimental = effect->IsDetrimental(),
					.archetype = static_cast<Archetype>(effect->GetArchetype()),
					.primaryResource = resource,
					.hiddenInUI = effect->data.flags.any(Flag::kHideInUI),
					.hasName = !effect->fullName.empty(),
					.constantEffect = effect->data.castingType == RE::MagicSystem::CastingType::kConstantEffect,
					.hostile = effect->IsHostile(),
					.raisesValue = !resource || g_effectCarriers.Raises(effect, RaisesNow)
				};
			});
			if (decision.ignored) {
				decision.ignored->CountHit();
				return;
			}
			if (decision.classification.empty()) {
				return;
			}
			const auto forms = combat::CheckParticipants(people, CheckedReference, CombatTeammate);
			if (!forms) {
				return;
			}
			const auto classification = combat::ClassifyEffectTarget(decision, people, forms->first, CombatTeammate);
			if (classification.empty()) {
				return;
			}
			{
				std::lock_guard lock(g_combatMutex);
				if (!g_combat.ObserveEffect(observed.epoch, e.target.get(), e.caster.get(), e.magicEffect, Clock::now())) {
					return;
				}
			}
			Object body(kCombatBodyBytes);
			body.Form("target", forms->first, e.target.get()).Form("caster", forms->second, e.caster.get())
				.Form("effect", effect).Text("classification", classification);
			Emit(a_recorder, observed, Kind::effect, Class::detail, std::move(body));
		}

		void Bleedout(Recorder& a_recorder, const Observation& a_observed, const RE::TESEnterBleedoutEvent& e)
		{
			const auto* actor = Checked<RE::Actor>(e.actor.get());
			if (PlayerSide(a_observed, actor)) {
				Object body;
				body.Form("actor", actor);
				Emit(a_recorder, a_observed, Kind::bleedout, Class::critical, std::move(body));
			}
		}

		void Level(Recorder& a_recorder, const Observation& a_observed, const RE::LevelIncrease::Event& e)
		{
			Object body;
			body.Number("level", e.newLevel);
			Emit(a_recorder, a_observed, Kind::level, Class::critical, std::move(body));
		}

		void Skill(Recorder& a_recorder, const Observation& a_observed, const RE::SkillIncrease::Event& e)
		{
			Object body;
			body.Number("skill", static_cast<int>(e.actorValue));
			if (auto* player = RE::PlayerCharacter::GetSingleton()) {
				body.Number("value", player->AsActorValueOwner()->GetBaseActorValue(e.actorValue));
			}
			Emit(a_recorder, a_observed, Kind::skill, Class::low, std::move(body));
		}

		void Soul(Recorder& a_recorder, const Observation& a_observed, const RE::DragonSoulsGained::Event& e)
		{
			Object body;
			body.Number("souls", e.souls);
			Emit(a_recorder, a_observed, Kind::soul, Class::critical, std::move(body));
		}

		void Book(Recorder& a_recorder, const Observation& a_observed, const RE::BooksRead::Event& e)
		{
			Object body;
			body.Form("book", Checked<RE::TESObjectBOOK>(e.book), e.book).Flag("skillBook", e.skillBook);
			Emit(a_recorder, a_observed, Kind::book, Class::critical, std::move(body));
		}

		void Spell(Recorder& a_recorder, const Observation& a_observed, const RE::SpellsLearned::Event& e)
		{
			// SE's Actor::AddSpell sends its spell argument. AE builds send an unwritten stack slot, so
			// take the entry AddSpell appended to the player's added spells just before sending. Nothing
			// locks that array against other threads, so the entry is copied instead of read in place.
			using SpellType = RE::MagicSystem::SpellType;
			const bool fromEvent = REL::Module::IsSE();
			const void* candidate = nullptr;
			std::string_view unknown;
			if (fromEvent) {
				candidate = e.spell;
			} else if (const auto* player = RE::PlayerCharacter::GetSingleton(); !player) {
				unknown = "noPlayer";
			} else {
				const auto& spells = player->GetActorRuntimeData().addedSpells;
				const auto size = spells.size();
				const auto* data = spells.data();
				if (size == 0) {
					unknown = "empty";
				} else if (!data || !probe::text::CopyExact(data + (size - 1), &candidate, sizeof(candidate))) {
					unknown = "unreadable";
				}
			}

			const RE::SpellItem* spell = nullptr;
			if (unknown.empty()) {
				if (!candidate) {
					unknown = "null";
				} else if (spell = Checked<RE::SpellItem>(candidate); !spell) {
					unknown = "notSpell";
				}
			}

			Object body;
			if (spell) {
				if (const auto type = spell->GetSpellType(); type == SpellType::kSpell || type == SpellType::kLeveledSpell) {
					body.Form("spell", spell);
				} else {
					body.Raw("spell", "null").Text("unknown", "type").Number("spellType", static_cast<int>(type));
				}
			} else {
				body.Raw("spell", "null").Text("unknown", unknown);
			}
			body.Text("source", fromEvent ? "event" : "addedSpells");
			if (!fromEvent) {
				body.Text("confidence", "inferred");
			}
			Emit(a_recorder, a_observed, Kind::spell, Class::critical, std::move(body));
		}

		void Combat(Recorder& a_recorder, const Observation& a_observed, const RE::TESCombatEvent& e)
		{
			const auto* actor = Checked<RE::Actor>(e.actor.get());
			const auto* target = Checked<RE::Actor>(e.targetActor.get());
			const auto actorSide = PlayerSide(a_observed, actor);
			const auto targetSide = PlayerSide(a_observed, target);
			if (actor && !actorSide && targetSide &&
				(e.newState.get() == RE::ACTOR_COMBAT_STATE::kCombat || e.newState.get() == RE::ACTOR_COMBAT_STATE::kSearching)) {
				animation::QueueEnemy(a_observed.epoch, actor->GetFormID());
			}
			if (actorSide || targetSide) {
				Object body;
				body.Form("actor", actor, e.actor.get()).Form("target", target, e.targetActor.get())
					.Number("state", static_cast<int>(e.newState.get()));
				Emit(a_recorder, a_observed, Kind::combat, Class::normal, std::move(body));
			}
		}

		void SwitchRace(Recorder&, const Observation& a_observed, const RE::TESSwitchRaceCompleteEvent& e)
		{
			if (e.subject && e.subject.get() == RE::PlayerCharacter::GetSingleton()) {
				animation::RequestPlayerRefresh(a_observed.epoch);
			}
		}

		void Container(Recorder& a_recorder, const RE::TESContainerChangedEvent& e)
		{
			const auto* player = RE::PlayerCharacter::GetSingleton();
			if (!player || (e.oldContainer != player->GetFormID() && e.newContainer != player->GetFormID())) {
				return;
			}
			const auto observed = a_recorder.Observe();
			if (!observed.active) {
				return;
			}
			Object body;
			body.Number("count", e.itemCount);
			const auto* item = RE::TESForm::LookupByID(e.baseObj);
			if (item && item->IsBoundObject()) {
				body.Form("item", item);
				if (life::MarkItemNoise(a_recorder.Adapters(), item->GetFile(0))) {
					body.Flag("noise", true);
				}
			} else if (e.baseObj) {
				body.Number("itemId", e.baseObj);
			}
			for (const auto& [key, id] : { std::pair{ "from", e.oldContainer }, { "to", e.newContainer } }) {
				if (const auto* form = RE::TESForm::LookupByID(id); form && form->AsReference()) {
					NoteTeammate(observed, form->As<RE::Actor>());
					body.Form(key, form);
				} else if (id) {
					body.Number(std::string(key) + "Id", id);
				}
			}
			Emit(a_recorder, observed, Kind::item, Class::normal, std::move(body));
		}

		void Craft(Recorder& a_recorder, const Observation& a_observed, const RE::ItemCrafted::Event& e)
		{
			const auto* item = LiveForm(e.item);
			Object body;
			body.Form("item", item && item->IsBoundObject() ? item : nullptr, e.item)
				.Flag("f08", e.unk08).Flag("f09", e.unk09).Flag("f0a", e.unk0A);
			if (auto* player = RE::PlayerCharacter::GetSingleton()) {
				if (const auto furniture = player->GetOccupiedFurniture().get()) {
					const auto* ref = Checked<RE::TESObjectREFR>(furniture.get());
					body.Form("furniture", ref, furniture.get());
				}
			}
			Emit(a_recorder, a_observed, Kind::craft, Class::normal, std::move(body));
		}

		template <class E>
		void Rest(Recorder& a_recorder, const Observation& a_observed, const E& e)
		{
			Object body;
			body.Text("mode", std::is_same_v<E, RE::TESSleepStopEvent> ? "sleep" : "wait")
				.Flag("interrupted", e.interrupted);
			Emit(a_recorder, a_observed, Kind::rest, Class::normal, std::move(body));
		}

		void Baseline(Recorder& a_recorder, RE::PlayerCharacter& a_player, const Observation& a_observed);

		enum class MenuId { main, race, map, loading, dialogue, barter };
		constexpr std::array menuNames{
			RE::MainMenu::MENU_NAME, RE::RaceSexMenu::MENU_NAME, RE::MapMenu::MENU_NAME, RE::LoadingMenu::MENU_NAME,
			RE::DialogueMenu::MENU_NAME, RE::BarterMenu::MENU_NAME, RE::ContainerMenu::MENU_NAME,
			RE::CraftingMenu::MENU_NAME, RE::LockpickingMenu::MENU_NAME, RE::SleepWaitMenu::MENU_NAME,
			RE::Console::MENU_NAME, RE::GiftMenu::MENU_NAME
		};
		std::array<const char*, menuNames.size()> g_menuAddresses{};
		const char* g_externalAddress{};

		void BarterMerchant(Recorder& a_recorder, const Observation& a_observed)
		{
			using Ref = RE::NiPointer<RE::TESObjectREFR>;
			const RE::MenuTopicManager* topics = nullptr;
			const auto merchant = life::FindMerchant(
				[](const Ref& a_merchant) { return CheckedReference(a_merchant.get()); },
				[] {
					const auto handle = RE::BarterMenu::GetTargetRefHandle();
					return handle ? RE::TESObjectREFR::LookupByHandle(handle) : Ref{};
				},
				[&] {
					topics = RE::MenuTopicManager::GetSingleton();
					return topics ? topics->speaker.get() : Ref{};
				},
				[&] { return topics ? topics->lastSpeaker.get() : Ref{}; });
			if (!merchant) {
				a_recorder.Counts().barterMerchantMissing.fetch_add(1, std::memory_order_relaxed);
				return;
			}
			Object body;
			body.Form("merchant", merchant.get());
			Emit(a_recorder, a_observed, Kind::barterMerchant, Class::normal, std::move(body));
		}

#if TN_MENU_TRACE
		void TraceInactiveMenu(MenuTraceSample& a_trace, const RE::MenuOpenCloseEvent& a_event) noexcept
		{
			MenuPhaseTimer lookup(&a_trace, MenuPhase::lookup);
			const auto address = StringAddress(a_event.menuName);
			const auto it = std::ranges::find(g_menuAddresses, address);
			lookup.Finish();
			a_trace.address = address;
			a_trace.opening = a_event.opening;
			if (address && it != g_menuAddresses.end()) {
				a_trace.name = menuNames[static_cast<std::size_t>(it - g_menuAddresses.begin())];
			}
		}

		void Menu(Recorder& a_recorder, const RE::MenuOpenCloseEvent& e, MenuTraceSample* a_trace)
#else
		void Menu(Recorder& a_recorder, const RE::MenuOpenCloseEvent& e)
#endif
		{
#if TN_MENU_TRACE
			MenuPhaseTimer lookup(a_trace, MenuPhase::lookup);
#endif
			const auto address = StringAddress(e.menuName);
			const auto it = std::ranges::find(g_menuAddresses, address);
#if TN_MENU_TRACE
			lookup.Finish();
			if (a_trace) {
				a_trace->address = address;
				a_trace->opening = e.opening;
			}
#endif
			if (!address || it == g_menuAddresses.end()) {
				return;
			}
			const auto index = static_cast<std::size_t>(it - g_menuAddresses.begin());
			const auto menu = static_cast<MenuId>(index);
#if TN_MENU_TRACE
			if (a_trace) {
				a_trace->name = menuNames[index];
			}
			MenuPhaseTimer observe(a_trace, MenuPhase::observe);
#endif
			const auto observed = a_recorder.Observe();
#if TN_MENU_TRACE
			observe.Finish();
			if (a_trace) {
				a_trace->active = observed.active;
			}
#endif
			if (menu == MenuId::main) {
#if TN_MENU_TRACE
				MenuPhaseTimer state(a_trace, MenuPhase::state);
#endif
				g_menus.Set(WorldMenu::main, e.opening);
				if (e.opening) {
					g_travel.Take(observed.epoch);
				}
			} else if (menu == MenuId::loading) {
#if TN_MENU_TRACE
				MenuPhaseTimer state(a_trace, MenuPhase::state);
#endif
				g_menus.Set(WorldMenu::loading, e.opening);
				g_travel.Loading(observed.epoch, e.opening);
			}
			if (!observed.active) {
				return;
			}
			if (menu == MenuId::race && !e.opening) {
#if TN_MENU_TRACE
				MenuPhaseTimer baseline(a_trace, MenuPhase::baseline);
#endif
				if (a_recorder.CharacterMenuClosed(observed.epoch)) {
					const auto current = a_recorder.Observe();
					if (current.active && current.epoch == observed.epoch && !current.baseline) {
						if (auto* player = RE::PlayerCharacter::GetSingleton(); player && player->Is3DLoaded()) {
							Baseline(a_recorder, *player, current);
						}
					}
					return;
				}
			}
			if (menu == MenuId::map) {
				std::optional<TravelPlace> place;
				if (auto* player = RE::PlayerCharacter::GetSingleton(); e.opening && player) {
#if TN_MENU_TRACE
					MenuPhaseTimer placeTime(a_trace, MenuPhase::place);
#endif
					const auto formId = [](const RE::TESForm* a_form) { return a_form ? a_form->GetFormID() : 0; };
					place = TravelPlace{ formId(player->GetCurrentLocation()), formId(player->GetParentCell()),
						formId(player->GetWorldspace()) };
				}
				// A fast travel can close the map just before its loading menu opens.
#if TN_MENU_TRACE
				MenuPhaseTimer state(a_trace, MenuPhase::state);
#endif
				g_travel.Map(observed.epoch, e.opening, place);
			}
			if (index >= static_cast<std::size_t>(MenuId::map)) {
#if TN_MENU_TRACE
				MenuPhaseTimer emitTime(a_trace, MenuPhase::emit);
				MenuSubTimer bodyTime(&MenuTraceSignals::emitBodyNs);
#endif
				Object body;
				body.Text("name", menuNames[index]).Flag("opening", e.opening);
#if TN_MENU_TRACE
				if (a_trace) {
					auto json = body.Finish();
					bodyTime.Finish();
					a_trace->emitted = Emit(a_recorder, observed, Kind::menu, Class::low, std::move(json)).has_value();
				} else
#endif
				{
					Emit(a_recorder, observed, Kind::menu, Class::low, std::move(body));
				}
			}
			if (menu == MenuId::barter && e.opening) {
				BarterMerchant(a_recorder, observed);
			}
		}

		void External(Recorder& a_recorder, const SKSE::ModCallbackEvent& e)
		{
			const auto address = StringAddress(e.eventName);
			if (!address || address != g_externalAddress) {
				return;
			}
			const auto* text = StringAddress(e.strArg);
			if (const auto observed = a_recorder.Observe(); observed.active) {
				RecordExternal(a_recorder, observed.epoch, GameDays(), e.numArg, text);
			}
		}

		life::EquipItem EquipType(RE::TESForm* a_item)
		{
			using Item = life::EquipItem;
			if (!a_item) {
				return Item::other;
			}
			static_assert(static_cast<unsigned>(RE::FormType::Book) == 27);
			switch (a_item->GetFormType()) {
			case RE::FormType::Book:
				return Item::book;
			case RE::FormType::AlchemyItem:
				return Item::alchemy;
			case RE::FormType::Weapon:
				return Item::weapon;
			case RE::FormType::Armor:
				return a_item->As<RE::TESObjectARMO>()->IsShield() ? Item::shield : Item::other;
			case RE::FormType::Ammo:
				return a_item->As<RE::TESAmmo>()->IsBolt() ? Item::other : Item::arrow;
			default:
				return Item::other;
			}
		}

		void Equip(Recorder& a_recorder, const RE::TESEquipEvent& e)
		{
			const RE::TESObjectREFR* player = RE::PlayerCharacter::GetSingleton();
			// The event holds this reference. Its current teammate flag also admits newly seen followers.
			if (!life::IsEquipCandidate<RE::Actor>(e.actor.get(), player)) {
				return;
			}
			const auto observed = a_recorder.Observe();
			if (!observed.active) {
				return;
			}
			const auto* actor = Checked<RE::Actor>(e.actor.get());
			if (!PlayerSide(observed, actor)) {
				return;
			}
			auto* item = RE::TESForm::LookupByID(e.baseObject);
			const auto decision = life::ClassifyEquip(EquipType(item), e.baseObject, e.equipped,
				actor == player && actor->IsInCombat());
			if (decision.settle) {
				NoteEquipChange(observed, actor->GetFormID());
			}
			if (decision.consume && (actor == player || actor->Is3DLoaded())) {
				const auto* alchemy = item->As<RE::AlchemyItem>();
				using AV = RE::ActorValue;
				const auto ratio = [actor](AV a_value) {
					const auto current = actor->AsActorValueOwner()->GetActorValue(a_value);
					return life::ResourceRatio(current, actor->GetActorValueMax(a_value));
				};
				Object body;
				body.Form("actor", actor).Form("item", alchemy)
					.Text("kind", life::ConsumableKind(alchemy->IsFood(), alchemy->IsPoison()))
					.Number("hpPct", ratio(AV::kHealth)).Number("mpPct", ratio(AV::kMagicka))
					.Number("spPct", ratio(AV::kStamina));
				Emit(a_recorder, observed, Kind::consume, Class::normal, std::move(body));
			}
			if (decision.combat) {
				Object body;
				body.Form("actor", actor).Form("item", item).Flag("equipped", e.equipped);
				Emit(a_recorder, observed, Kind::equipCombat, Class::detail, std::move(body));
			}
		}

		void Activate(Recorder& a_recorder, const RE::TESActivateEvent& e)
		{
			const auto* player = RE::PlayerCharacter::GetSingleton();
			if (!player || e.actionRef.get() != player || !e.objectActivated) {
				return;
			}
			if (const auto observed = a_recorder.Observe(); observed.active) {
				const auto* target = e.objectActivated.get();
				Object body;
				body.Form("target", CheckedReference(target), target).Flag("sneaking", player->IsSneaking());
				Emit(a_recorder, observed, Kind::activate, Class::detail, std::move(body));
			}
		}

		life::LockPlace LockPlace(const RE::TESObjectREFR& a_ref)
		{
			const auto* cell = a_ref.GetParentCell();
			if (!cell) {
				return {};
			}
			const auto interior = cell->IsInteriorCell();
			return { cell, interior ? nullptr : cell->GetRuntimeData().worldSpace, interior };
		}

		void LockChanged(Recorder& a_recorder, const RE::TESLockChangedEvent& e)
		{
			const RE::TESObjectREFR* player = RE::PlayerCharacter::GetSingleton();
			if (!player) {
				return;
			}
			const auto* target = life::NearbyLockTarget(*player, e.lockedObject.get(), CheckedReference, LockPlace,
				[](const RE::TESObjectREFR& a_ref) { return a_ref.GetPosition(); });
			if (!target) {
				return;
			}
			if (const auto observed = a_recorder.Observe(); observed.active) {
				const auto level = target->GetLockLevel();
				const auto locked = level != RE::LOCK_LEVEL::kUnlocked;
				Object body;
				body.Form("target", target).Flag("locked", locked);
				if (locked) {
					body.Number("level", static_cast<int>(level));
				}
				Emit(a_recorder, observed, Kind::lock, Class::normal, std::move(body));
			}
		}

		template <Kind K, Class C, class E>
		void EmptyLifeEvent(Recorder& a_recorder, const Observation& a_observed, const E&)
		{
			static_assert(std::is_empty_v<E>);
			Emit(a_recorder, a_observed, K, C, Object{});
		}

		RE::BSTEventSource<RE::PoisonedWeapon::Event>* PoisonedWeaponSource()
		{
			// CommonLib declares the event only. The game's poison stat sink registers
			// through this getter on SE 1.5.97, AE 1.6.1170 and AE 1.7.104.
			static const REL::Relocation<decltype(&PoisonedWeaponSource)> get{ RELOCATION_ID(40058, 41069) };
			return get();
		}

		void Pickpocket(Recorder& a_recorder, const Observation& a_observed, const RE::ItemsPickpocketed::Event& e)
		{
			Object body;
			body.Number("numItems", e.numItems);
			Emit(a_recorder, a_observed, Kind::pickpocket, Class::normal, std::move(body));
		}

		void Furniture(Recorder& a_recorder, const RE::TESFurnitureEvent& e)
		{
			const auto* player = RE::PlayerCharacter::GetSingleton();
			if (!player || e.actor.get() != player || !e.targetFurniture) {
				return;
			}
			if (const auto observed = a_recorder.Observe(); observed.active) {
				const auto* target = Checked<RE::TESObjectREFR>(e.targetFurniture.get());
				Object body;
				body.Form("furniture", target, e.targetFurniture.get())
					.Flag("entering", e.type == RE::TESFurnitureEvent::FurnitureEventType::kEnter);
				const auto* base = target ? target->GetBaseObject() : nullptr;
				if (const auto* furniture = base ? base->As<RE::TESFurniture>() : nullptr) {
					const auto bench = furniture->workBenchData.benchType.get();
					if (bench != RE::TESFurniture::WorkBenchData::BenchType::kNone) {
						body.Number("benchType", static_cast<unsigned>(bench));
					}
				}
				Emit(a_recorder, observed, Kind::furniture, Class::detail, std::move(body));
			}
		}

		void TrackedStat(Recorder& a_recorder, const Observation& a_observed, const RE::TESTrackedStatsEvent& e)
		{
			Object body;
			body.Text("stat", CopyText(e.stat)).Number("value", e.value);
			Emit(a_recorder, a_observed, Kind::stat, Class::normal, std::move(body));
		}

		void Baseline(Recorder& a_recorder, RE::PlayerCharacter& a_player, const Observation& a_observed)
		{
			Object body;
			body.Text("name", CopyText(a_player.GetName())).Form("race", a_player.GetRace())
				.Number("level", a_player.GetLevel());
			if (const auto* base = a_player.GetActorBase()) {
				body.Number("sex", static_cast<int>(base->GetSex()));
			}
			const auto [cell, worldspace] = Place(body, a_player);
			const auto days = GameDays();
			if (!a_recorder.RecordEvent(a_observed.epoch, { Kind::baseline, Class::critical, days, body.Finish() },
				a_observed.baselinePhase)) {
				return;
			}
			if (cell) {
				g_cells.Recorded(a_observed, Position(*cell, worldspace), true);
			}

			if (a_observed.existingSaveWithoutRecord) {
				if (auto* forms = RE::TESDataHandler::GetSingleton()) {
					auto completed = forms->GetFormArray<RE::TESQuest>() |
						std::views::filter([](const auto* a_quest) { return a_quest && a_quest->IsCompleted(); }) |
						std::views::transform([](const auto* a_quest) { return Entity(*a_quest); });
					a_recorder.RecordCompletedQuests(a_observed.epoch, days, completed);
				}
			}
		}

		struct PartyState
		{
			Id run;
			Clock::time_point next;
			std::vector<RE::FormID> current;
			std::vector<RE::FormID> departed;
		};

		auto& g_party = *new PartyState{};

		void Party(Recorder& a_recorder, const Observation& a_observed)
		{
			std::vector<RE::FormID> current;
			std::vector<RE::FormID> departed;
			std::string currentJson = "[";
			std::string departedJson = "[";
			for (const auto id : KnownTeammates(a_observed.run)) {
				const RE::NiPointer<RE::Actor> actor(RE::TESForm::LookupByID<RE::Actor>(id));
				if (!actor) {
					continue;
				}
				const bool teammate = actor->IsPlayerTeammate();
				if (!teammate && !actor->Is3DLoaded()) {
					continue;
				}
				auto& ids = teammate ? current : departed;
				auto& json = teammate ? currentJson : departedJson;
				if (!ids.empty()) {
					json += ',';
				}
				ids.push_back(id);
				json += Entity(*actor);
			}
			if (current == g_party.current && departed == g_party.departed) {
				return;
			}
			Object body;
			body.Raw("current", currentJson += ']').Raw("loadedFormer", departedJson += ']');
			if (Emit(a_recorder, a_observed, Kind::party, Class::normal, std::move(body))) {
				g_party.current = std::move(current);
				g_party.departed = std::move(departed);
			}
		}
	}

	MenuSnapshot ObserveMenus()
	{
		return g_menus.Observe();
	}

	void Poll(Recorder& a_recorder, RE::PlayerCharacter& a_player, const Observation& a_observed)
	{
		const auto menus = ObserveMenus();
		if (!menus.loading && !menus.main) {
			if (auto* ui = RE::UI::GetSingleton(); ui && !ui->GameIsPaused()) {
				g_travel.Play(a_observed.epoch);
			}
		}
		if (!a_observed.baseline) {
			Baseline(a_recorder, a_player, a_observed);
		}
		{
			Timing time(a_recorder, Metric::cell);
			Cell(a_recorder, a_observed, a_player);
		}
		if (g_party.run != a_observed.run) {
			g_party = {};
			g_party.run = a_observed.run;
		}
		const auto now = Clock::now();
		if (now >= g_party.next) {
			g_party.next = now + 10s;
			Party(a_recorder, a_observed);
		}
		const auto teammates = KnownTeammates(a_observed.run);
		if (!menus.main && !menus.loading) {
			PollStatBaseline(a_recorder, a_observed);
			PollScene(a_recorder, a_player, a_observed, teammates);
		}
		damage::Poll(a_recorder, a_player, a_observed, teammates);
	}

	std::string LoadEffectCarriers()
	{
		if (auto* data = RE::TESDataHandler::GetSingleton()) {
			AddCarriers<RE::SpellItem>(*data);
			AddCarriers<RE::AlchemyItem>(*data);
			AddCarriers<RE::EnchantmentItem>(*data);
			AddCarriers<RE::ScrollItem>(*data);
			AddCarriers<RE::IngredientItem>(*data);
		}
		return std::format("Beneficial health, magicka and stamina effects {}, not raising at load {}", g_effectCarriers.Size(),
			g_effectCarriers.NotRaising());
	}

	void RegisterEvents()
	{
		// Hold a reference for the process lifetime, including teardown of the engine string pool.
		for (std::size_t i = 0; i < menuNames.size(); ++i) {
			g_menuAddresses[i] = StringAddress(*new RE::BSFixedString(menuNames[i]));
		}
		g_externalAddress = StringAddress(*new RE::BSFixedString("TulliusNovelist_Event"));
		auto* holder = RE::ScriptEventSourceHolder::GetSingleton();
		if (const auto* recorder = ActiveRecorder()) {
			LoadParryDetails(recorder->Adapters());
		}
		Add<RE::TESQuestStartStopEvent, Metric::questStartStop, QuestStartStop>(holder);
		Add<RE::TESQuestStageEvent, Metric::questStage, QuestStage>(holder);
		Add<RE::TESActorLocationChangeEvent, Metric::location, Location>(holder);
		Add<RE::TESDeathEvent, Metric::death, Death>(holder);
		Add<RE::TESEnterBleedoutEvent, Metric::bleedout, Bleedout>(holder);
		Add<RE::TESCombatEvent, Metric::combat, Combat>(holder);
		Add<RE::TESSwitchRaceCompleteEvent, Metric::raceSwitch, SwitchRace>(holder);
		Add<RE::TESHitEvent, Metric::hit, Hit>(holder);
		Add<RE::TESPlayerBowShotEvent, Metric::bowShot, BowShot>(holder);
		Add<RE::TESSpellCastEvent, Metric::spellCast, SpellCast>(holder);
		Add<RE::TESMagicEffectApplyEvent, Metric::effect, Effect>(holder);
		Add<RE::TESContainerChangedEvent, Metric::item, Container>(holder);
		Add<RE::TESSleepStopEvent, Metric::sleep, Rest<RE::TESSleepStopEvent>>(holder);
		Add<RE::TESWaitStopEvent, Metric::wait, Rest<RE::TESWaitStopEvent>>(holder);
		Add<RE::TESEquipEvent, Metric::equip, Equip>(holder);
		Add<RE::TESActivateEvent, Metric::activate, Activate>(holder);
		Add<RE::TESLockChangedEvent, Metric::lock, LockChanged>(holder);
		Add<RE::TESFurnitureEvent, Metric::furniture, Furniture>(holder);
		Add<RE::TESTrackedStatsEvent, Metric::stat, TrackedStat>(holder);
		Add<RE::TESFastTravelEndEvent, Metric::fastTravel, FastTravel>(
			holder ? holder->GetEventSource<RE::TESFastTravelEndEvent>() : nullptr);
		Add<RE::QuestStatus::Event, Metric::questStatus, QuestStatus>(RE::QuestStatus::GetEventSource());
		Add<RE::ObjectiveState::Event, Metric::objective, Objective>(RE::ObjectiveState::GetEventSource());
		Add<RE::LocationDiscovery::Event, Metric::discovered, Discovered>(RE::LocationDiscovery::GetEventSource());
		Add<RE::LocationCleared::Event, Metric::cleared, Cleared>(RE::LocationCleared::GetEventSource());
		Add<RE::LevelIncrease::Event, Metric::level, Level>(RE::LevelIncrease::GetEventSource());
		Add<RE::SkillIncrease::Event, Metric::skill, Skill>(RE::SkillIncrease::GetEventSource());
		Add<RE::DragonSoulsGained::Event, Metric::soul, Soul>(RE::DragonSoulsGained::GetEventSource());
		Add<RE::BooksRead::Event, Metric::book, Book>(RE::BooksRead::GetEventSource());
		Add<RE::SpellsLearned::Event, Metric::spell, Spell>(RE::SpellsLearned::GetEventSource());
		Add<RE::ItemCrafted::Event, Metric::craft, Craft>(RE::ItemCrafted::GetEventSource());
		Add<RE::CriticalHit::Event, Metric::crit, CriticalHit>(RE::CriticalHit::GetEventSource());
		Add<RE::DisarmedEvent::Event, Metric::disarm, Disarm>(RE::DisarmedEvent::GetEventSource());
		Add<RE::ActorKill::Event, Metric::kill, Kill>(RE::ActorKill::GetEventSource());
		Add<RE::ShoutAttack::Event, Metric::shout, Shout>(RE::ShoutAttack::GetEventSource());
		Add<RE::SoulsTrapped::Event, Metric::soulTrap, SoulTrap>(RE::SoulsTrapped::GetEventSource());
		Add<RE::PoisonedWeapon::Event, Metric::poisonApply,
			EmptyLifeEvent<Kind::poisonApply, Class::normal, RE::PoisonedWeapon::Event>>(PoisonedWeaponSource());
		Add<RE::LocksPicked::Event, Metric::lockPicked,
			EmptyLifeEvent<Kind::lockPicked, Class::normal, RE::LocksPicked::Event>>(RE::LocksPicked::QEventSource());
		Add<RE::ItemsPickpocketed::Event, Metric::pickpocket, Pickpocket>(RE::ItemsPickpocketed::GetEventSource());
		Add<RE::ChestsLooted::Event, Metric::chest,
			EmptyLifeEvent<Kind::chest, Class::detail, RE::ChestsLooted::Event>>(RE::ChestsLooted::GetEventSource());
		Add<RE::MenuOpenCloseEvent, Metric::menu, Menu>(RE::UI::GetSingleton());
		Add<SKSE::ModCallbackEvent, Metric::external, External>(SKSE::GetModCallbackEventSource());
		Add<SKSE::ActionEvent, Metric::action, Action>(SKSE::GetActionEventSource());
	}
}
