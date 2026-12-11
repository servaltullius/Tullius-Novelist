#include "World.h"
#include "DamageHook.h"
#include "GameData.h"
#include "LifeRules.h"
#include "Text.h"

#include <algorithm>
#include <cmath>
#include <limits>
#include <unordered_map>

namespace recorder::plugin
{
	namespace
	{
		struct TimeSample
		{
			std::int64_t hourKey;
			double days;
		};

		struct WeatherSample
		{
			RE::FormID id;
			std::string key;
		};

		struct Scene
		{
			Id run;
			std::optional<TimeSample> time;
			std::optional<WeatherSample> weather;
			Clock::time_point nextPlayer;
			Clock::time_point nextTeammates;
			std::array<std::optional<bool>, 5> player;
			std::unordered_map<RE::FormID, std::string> snapshots;
		};

		auto& g_scene = *new Scene{};
		auto& g_equip = *new EquipSchedule;
		life::StatBaselineRetry g_statBaseline;

		bool RecordStatBaseline(Recorder& a_recorder, const Observation& a_observed)
		{
			Timing time(a_recorder, Metric::statBaseline);
			// P1 and the runtime follow-up verified these globals and the 0x20-byte stride.
			// The caller gates these relocations by exact runtime and runs on the game thread.
			static const REL::Relocation<const std::uint8_t*> initialized{ RELOCATION_ID(514502, 400661) };
			const auto ready = *initialized;
			if (!ready) {
				return false;
			}
			static const REL::Relocation<const std::uint32_t*> count{ RELOCATION_ID(514505, 400664) };
			const auto size = *count;
			if (!life::StatTableReady(ready, size)) {
				return false;
			}
			static const REL::Relocation<const life::StatEntryBytes* const*> table{ RELOCATION_ID(514503, 400662) };
			const auto* entries = *table;
			if (!entries) {
				return false;
			}
			std::vector<life::StatEntryBytes> snapshot(size);
			if (!probe::text::CopyExact(entries, snapshot.data(), snapshot.size() * sizeof(snapshot.front()))) {
				return false;
			}
			Object stats;
			for (const auto& bytes : snapshot) {
				if (const auto entry = life::DecodeStatEntry(bytes)) {
					const auto name = CopyText(reinterpret_cast<const char*>(entry->nameAddress));
					if (!name.empty()) {
						stats.Number(name, entry->value);
					}
				}
			}
			auto body = Object{}.Raw("stats", stats.Finish()).Finish();
			return a_recorder.RecordEvent(a_observed.epoch, { Kind::statBaseline, Class::normal, GameDays(),
				std::move(body) }).has_value();
		}

		void SampleTime(Recorder& a_recorder, const Observation& a_observed)
		{
			const auto* calendar = RE::Calendar::GetSingleton();
			if (!calendar || !calendar->gameYear || !calendar->gameMonth || !calendar->gameDay) {
				return;
			}
			const double days = calendar->GetDaysPassed();
			const double hour = calendar->GetHour();
			const double rawYear = calendar->gameYear->value;
			const double rawMonth = calendar->gameMonth->value;
			const double rawDay = calendar->gameDay->value;
			if (!std::isfinite(days) || !std::isfinite(hour) || hour < 0 || hour > 24 ||
				!std::isfinite(rawYear) || rawYear < 0 || rawYear > std::numeric_limits<std::uint32_t>::max() ||
				!std::isfinite(rawMonth) || rawMonth < 0 || rawMonth > 11 ||
				!std::isfinite(rawDay) || rawDay < 1 || rawDay > 31) {
				return;
			}
			const auto year = static_cast<std::int64_t>(rawYear);
			const auto month = static_cast<std::int64_t>(rawMonth);
			const auto day = static_cast<std::int64_t>(rawDay);
			const auto hourKey = ((year * 12 + month) * 32 + day) * 24 + static_cast<std::int64_t>(hour);
			const auto& last = g_scene.time;
			const auto delta = last ? (days - last->days) * 24 : 0;
			if (last && hourKey == last->hourKey && std::abs(delta) < 1) {
				return;
			}
			const double timescale = calendar->timeScale ? static_cast<double>(calendar->timeScale->value) : 0.0;
			Object body;
			body.Number("year", year).Number("month", month).Number("day", day)
				.Number("hour", std::round(hour * 100) / 100).Number("timescale", timescale)
				.Flag("baseline", !last);
			if (last) {
				body.Number("deltaHours", std::round(delta * 100) / 100);
			}
			if (a_recorder.RecordEvent(a_observed.epoch, { Kind::worldTime, Class::normal, days, body.Finish() })) {
				g_scene.time = TimeSample{ hourKey, days };
			}
		}

		std::string WeatherKinds(const RE::TESWeather* a_weather)
		{
			if (!a_weather) {
				return {};
			}
			using Flag = RE::TESWeather::WeatherDataFlag;
			constexpr std::pair<Flag, std::string_view> flags[]{
				{ Flag::kPleasant, "pleasant" }, { Flag::kCloudy, "cloudy" }, { Flag::kRainy, "rainy" },
				{ Flag::kSnow, "snow" }, { Flag::kPermAurora, "aurora" }
			};
			std::string kinds;
			for (const auto& [flag, name] : flags) {
				if (a_weather->data.flags.any(flag)) {
					if (!kinds.empty()) {
						kinds += ',';
					}
					kinds += name;
				}
			}
			return kinds;
		}

		std::string_view SkyMode(RE::Sky::Mode a_mode)
		{
			switch (a_mode) {
			case RE::Sky::Mode::kInterior: return "interior";
			case RE::Sky::Mode::kSkyDomeOnly: return "skyDomeOnly";
			case RE::Sky::Mode::kFull: return "full";
			default: return "none";
			}
		}

		void SampleWeather(Recorder& a_recorder, const Observation& a_observed, double a_days)
		{
			const auto* sky = RE::Sky::GetSingleton();
			if (!sky) {
				return;
			}
			const auto* weather = sky->currentWeather;
			const auto id = weather ? weather->GetFormID() : 0;
			const auto& last = g_scene.weather;
			if (last && last->id == id) {
				return;
			}
			auto key = weather ? Quote(Key(*weather)) : std::string("null");
			Object body;
			body.Raw("weather", key).Text("editorId", weather ? CopyText(weather->GetFormEditorID()) : std::string{})
				.Text("kinds", WeatherKinds(weather)).Text("skyMode", SkyMode(sky->mode.get())).Flag("baseline", !last);
			if (last) {
				body.Raw("previous", last->key);
			}
			if (a_recorder.RecordEvent(a_observed.epoch, { Kind::weather, Class::normal, a_days, body.Finish() })) {
				g_scene.weather = WeatherSample{ id, std::move(key) };
			}
		}

		std::string Worn(RE::Actor& a_actor)
		{
			// noInit reads inventory changes already present on the actor.
			auto inventory = a_actor.GetInventory([](RE::TESBoundObject& a_object) {
				return a_object.IsArmor() || a_object.IsWeapon() || a_object.IsAmmo() || a_object.Is(RE::FormType::Light);
			}, true);
			std::vector<std::pair<std::string, std::string>> items;
			for (const auto& [object, data] : inventory) {
				const auto& [count, entry] = data;
				if (count <= 0 || !entry || !entry->extraLists) {
					continue;
				}
				bool right = false;
				bool left = false;
				std::string shown;
				float health = 1.0f;
				for (const auto* list : *entry->extraLists) {
					if (!list) {
						continue;
					}
					const auto wornRight = list->HasType<RE::ExtraWorn>();
					const auto wornLeft = list->HasType<RE::ExtraWornLeft>();
					if (!wornRight && !wornLeft) {
						continue;
					}
					right |= wornRight;
					left |= wornLeft;
					if (shown.empty()) {
						if (const auto* text = list->GetByType<RE::ExtraTextDisplayData>()) {
							shown = CopyText(text->displayName);
						}
					}
					if (const auto* temper = list->GetByType<RE::ExtraHealth>()) {
						health = temper->health;
					}
				}
				if (!right && !left) {
					continue;
				}
				auto key = Key(*object);
				const auto name = CopyText(object->GetName());
				Object item;
				item.Text("key", key).Text("name", name).Number("type", static_cast<unsigned>(object->GetFormType()));
				if (!shown.empty() && shown != name) {
					item.Text("shown", shown);
				}
				if (std::isfinite(health) && std::abs(health - 1.0f) >= 0.001f) {
					item.Number("health", std::round(static_cast<double>(health) * 1000) / 1000);
				}
				if (const auto* armor = object->As<RE::TESObjectARMO>(); armor) {
					item.Text("slots", std::format("{:08X}", armor->GetSlotMask().underlying()));
					if (armor->GetFormFlags() & RE::TESObjectARMO::RecordFlags::kNonPlayable) {
						item.Flag("playable", false);
					}
				} else if ((object->IsWeapon() || object->IsAmmo()) && !object->GetPlayable()) {
					item.Flag("playable", false);
				}
				if (left) {
					item.Text("hand", right ? "both" : "left");
				}
				items.emplace_back(std::move(key), item.Finish());
			}
			std::ranges::sort(items);
			std::string json = "[";
			for (const auto& item : items) {
				if (json.size() > 1) {
					json += ',';
				}
				json += item.second;
			}
			json += ']';
			return json;
		}

		void SampleEquip(Recorder& a_recorder, RE::PlayerCharacter& a_player, const Observation& a_observed,
			std::span<const RE::FormID> a_teammates, Clock::time_point a_now, double a_days)
		{
			const auto playerId = a_player.GetFormID();
			if (a_player.Is3DLoaded()) {
				g_equip.Ensure(a_observed, playerId, !g_scene.snapshots.contains(playerId), a_now);
			}
			if (a_now >= g_scene.nextTeammates) {
				g_scene.nextTeammates = a_now + 1s;
				for (const auto id : a_teammates) {
					const RE::NiPointer<RE::Actor> actor(RE::TESForm::LookupByID<RE::Actor>(id));
					if (actor && actor.get() != &a_player && actor->Is3DLoaded() && actor->IsPlayerTeammate()) {
						g_equip.Ensure(a_observed, id, !g_scene.snapshots.contains(id), a_now);
					}
				}
			}

			for (const auto id : g_equip.TakeDue(a_observed, a_now)) {
				const RE::NiPointer<RE::Actor> actor(RE::TESForm::LookupByID<RE::Actor>(id));
				if (!actor || !actor->Is3DLoaded() || (actor.get() != &a_player && !actor->IsPlayerTeammate())) {
					g_equip.Unavailable(a_observed, id);
					continue;
				}
				const auto entity = [](const RE::TESForm* a_form) {
					return a_form ? Entity(*a_form) : std::string("null");
				};
				auto content = Object{}.Raw("rightHand", entity(actor->GetEquippedObject(false)))
					.Raw("leftHand", entity(actor->GetEquippedObject(true)))
					.Raw("power", entity(actor->GetActorRuntimeData().selectedPower)).Raw("worn", Worn(*actor)).Finish();
				const auto last = g_scene.snapshots.find(id);
				const auto baseline = last == g_scene.snapshots.end();
				if (!baseline && last->second == content) {
					continue;
				}
				auto body = Object{}.Form("actor", actor.get()).Flag("baseline", baseline).Finish();
				body.back() = ',';
				body.append(content, 1, std::string::npos);
				if (a_recorder.RecordEvent(a_observed.epoch, { Kind::equipSnapshot, Class::normal, a_days, std::move(body) })) {
					g_scene.snapshots.insert_or_assign(id, std::move(content));
				} else {
					// Preserve the pending observation unless a newer equip burst has already started.
					g_equip.Ensure(a_observed, id, true, a_now);
				}
			}
		}

		void SamplePlayer(Recorder& a_recorder, RE::PlayerCharacter& a_player, const Observation& a_observed,
			Clock::time_point a_now, double a_days)
		{
			if (a_now < g_scene.nextPlayer) {
				return;
			}
			g_scene.nextPlayer = a_now + 500ms;

			SamplePlayerName(a_player);
			if (a_recorder.Hooks().damageHook) {
				constexpr auto health = RE::ActorValue::kHealth;
				auto& damageState = damage::State();
				const auto revision = damageState.CrisisRevision();
				damageState.Recover(a_observed, revision, a_player.AsActorValueOwner()->GetActorValue(health),
					a_player.GetActorValueMax(health));
			}

			constexpr std::array what{ "sneaking", "mounted", "swimming", "killMove", "godMode" };
			const std::array values{ a_player.IsSneaking(), a_player.IsOnMount(), a_player.AsActorState()->IsSwimming(),
				a_player.IsInKillMove(), RE::PlayerCharacter::IsGodMode() };
			for (std::size_t i = 0; i < what.size(); ++i) {
				auto& last = g_scene.player[i];
				if (last == values[i]) {
					continue;
				}
				auto body = Object{}.Text("what", what[i]).Flag("value", values[i]).Flag("baseline", !last).Finish();
				const auto priority = i < 3 ? Class::low : Class::normal;
				if (a_recorder.RecordEvent(a_observed.epoch, { Kind::playerState, priority, a_days, std::move(body) })) {
					last = values[i];
				}
			}
		}
	}

	void NoteEquipChange(const Observation& a_observed, RE::FormID a_actor)
	{
		g_equip.Changed(a_observed, a_actor, Clock::now());
	}

	void PollStatBaseline(Recorder& a_recorder, const Observation& a_observed)
	{
		static const bool supported = [] {
			const auto version = REL::Module::get().version();
			return life::SupportsStatBaseline({ version[0], version[1], version[2], version[3] });
		}();
		const auto status = g_statBaseline.Poll(a_observed, supported, Clock::now(),
			[&] { return RecordStatBaseline(a_recorder, a_observed); });
		a_recorder.SetStatBaselineStatus(a_observed.run, status);
	}

	void PollScene(Recorder& a_recorder, RE::PlayerCharacter& a_player, const Observation& a_observed,
		std::span<const RE::FormID> a_teammates)
	{
		if (g_scene.run != a_observed.run) {
			g_scene = {};
			g_scene.run = a_observed.run;
		}
		const auto now = Clock::now();
		const auto days = GameDays();
		SampleTime(a_recorder, a_observed);
		SampleWeather(a_recorder, a_observed, days);
		SamplePlayer(a_recorder, a_player, a_observed, now, days);
		SampleEquip(a_recorder, a_player, a_observed, a_teammates, now, days);
	}
}
