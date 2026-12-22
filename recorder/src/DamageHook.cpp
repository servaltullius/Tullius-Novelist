#include "DamageHook.h"
#include "GameData.h"
#include "Plugin.h"
#include "Text.h"

#include <Windows.h>

namespace recorder::plugin::damage
{
	namespace
	{
		constexpr auto kHealth = RE::ActorValue::kHealth;
		constexpr std::size_t kSlot = 0x104;
		using DamageFn = void(RE::Actor*, RE::Actor*, float);

		auto& g_state = *new DamageState;
		std::atomic_bool g_installed{};
		std::atomic<DamageFn*> g_actor{};
		std::atomic<DamageFn*> g_character{};
		std::atomic<DamageFn*> g_player{};

		class DamageObserver
		{
		public:
			explicit DamageObserver(Recorder& a_recorder) : _recorder(a_recorder) {}

			DamageSides Filter(const RE::Actor* a_target, const RE::Actor* a_attacker)
			{
				_player = RE::PlayerCharacter::GetSingleton();
				const DamageSides player{ _player && a_target == _player, _player && a_attacker == _player };
				if (player.Relevant()) {
					return player;
				}
				return g_state.TeammateSides(a_target, a_attacker);
			}

			Timing Time()
			{
#if TN_MENU_TRACE
				// DispatchDamage already owns the trace interval. Collect only the health metric here.
				return Timing(_recorder, Metric::damage, nullptr);
#else
				return Timing(_recorder, Metric::damage);
#endif
			}
			Observation Observe() const { return _recorder.Observe(); }

			const RE::Actor* CheckAttacker(const RE::Actor* a_actor) const
			{
				return !a_actor || a_actor == _player ? a_actor : Checked<RE::Actor>(a_actor);
			}

			bool IsPlayerSide(const RE::Actor* a_actor) const
			{
				return a_actor == _player || a_actor->IsPlayerTeammate();
			}

			void Record(const Observation& a_observed, const RE::Actor& a_target, const RE::Actor* a_attacker,
				const RE::Actor* a_unverifiedAttacker, float a_reported, bool a_targetSide)
			{
#if TN_MENU_TRACE
				auto* damage = ActiveDamageTrace();
#endif
				const auto target = a_target.GetFormID();
#if TN_MENU_TRACE
				DamageStageTimer health(damage, &DamageTraceSample::healthNs);
#endif
				const auto hpAfter = a_target.AsActorValueOwner()->GetActorValue(kHealth);
				const auto hpMax = a_target.GetActorValueMax(kHealth);
#if TN_MENU_TRACE
				health.Finish();
#endif
				const DamageSample sample{
					.target = target,
					.reported = a_reported,
					.hpAfter = hpAfter,
					.hpMax = hpMax,
					.player = &a_target == _player,
					.targetSide = a_targetSide,
					.attacker = a_attacker ? std::optional(a_attacker->GetFormID()) : std::nullopt,
					.unverifiedAttacker = reinterpret_cast<std::uintptr_t>(a_unverifiedAttacker)
				};
#if TN_MENU_TRACE
				DamageStageTimer evaluate(damage, &DamageTraceSample::evaluateNs);
#endif
				const auto decision = g_state.Evaluate(a_observed, sample, _recorder.Hooks().bigHitPct);
#if TN_MENU_TRACE
				evaluate.Finish();
#endif
				if (!decision) {
					return;
				}
				const bool crisis = std::ranges::any_of(decision->crisisBands, [](unsigned a_band) { return a_band != 0; });
				if (decision->dot && !crisis) {
					return;
				}
#if TN_MENU_TRACE
				MenuSubTimer attackerTime(&MenuTraceSignals::emitBodyNs);
#endif
				const auto attacker = a_attacker ? Entity(*a_attacker) : std::string("null");
#if TN_MENU_TRACE
				attackerTime.Finish();
				MenuSubTimer gameDays(&MenuTraceSignals::gameDaysNs);
#endif
				const auto days = GameDays();
#if TN_MENU_TRACE
				gameDays.Finish();
				const auto recordEvent = [this, damage, &a_observed, days](Kind a_kind, Class a_class, std::string&& a_body) {
					if (damage) {
						damage->recordAttempted = true;
					}
					DamageStageTimer record(damage, &DamageTraceSample::recordNs);
					_recorder.RecordEvent(a_observed.epoch, { a_kind, a_class, days, std::move(a_body) });
				};
#endif
				if (!decision->dot) {
#if TN_MENU_TRACE
					MenuSubTimer bodyTime(&MenuTraceSignals::emitBodyNs);
#endif
					Object body;
					body.Form("target", &a_target).Raw("attacker", attacker).Number("reported", sample.reported)
						.Number("hpAfter", sample.hpAfter).Number("hpMax", sample.hpMax);
					if (a_unverifiedAttacker) {
						body.Flag("attackerUnverified", true);
					}
					if (decision->ignored) {
						body.Flag("ignored", true);
					}
					if (decision->bigHit) {
						body.Flag("bigHit", true);
					}
					const auto priority = decision->bigHit ? Class::critical : Class::detail;
#if TN_MENU_TRACE
					auto json = body.Finish();
					bodyTime.Finish();
					recordEvent(Kind::damage, priority, std::move(json));
#else
					_recorder.RecordEvent(a_observed.epoch, { Kind::damage, priority, days, body.Finish() });
#endif
				}
				for (const auto band : decision->crisisBands) {
					if (band != 0) {
#if TN_MENU_TRACE
						MenuSubTimer bodyTime(&MenuTraceSignals::emitBodyNs);
#endif
						auto body = Object{}.Number("band", band).Number("hpAfter", sample.hpAfter)
							.Number("hpMax", sample.hpMax).Raw("attacker", attacker).Finish();
#if TN_MENU_TRACE
						bodyTime.Finish();
						recordEvent(Kind::crisis, Class::critical, std::move(body));
#else
						_recorder.RecordEvent(a_observed.epoch, { Kind::crisis, Class::critical, days, std::move(body) });
#endif
					}
				}
			}

			void Error() const noexcept { CallbackError(); }

		private:
			Recorder& _recorder;
			const RE::PlayerCharacter* _player{};
		};

		template <std::atomic<DamageFn*>& Previous>
		void Thunk(RE::Actor* a_target, RE::Actor* a_attacker, float a_reported)
		{
			// Installation occurs after SKSEPlugin_Load publishes the process-lifetime recorder.
			DamageObserver observer(*ActiveRecorder());
			DispatchDamage(observer, Previous.load(), a_target, a_attacker, a_reported);
		}

		std::string ModuleName(std::uintptr_t a_address)
		{
			HMODULE module{};
			if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
					reinterpret_cast<LPCWSTR>(a_address), &module)) {
				return {};
			}
			wchar_t path[32768];
			const auto length = GetModuleFileNameW(module, path, static_cast<DWORD>(std::size(path)));
			if (length == 0 || length == std::size(path)) {
				return {};
			}
			const auto file = std::filesystem::path(std::wstring_view(path, length)).filename().u8string();
			return { file.begin(), file.end() };
		}

		template <std::atomic<DamageFn*>& Previous>
		std::uintptr_t Install(REL::Relocation<std::uintptr_t> a_vtable)
		{
			const auto* entries = reinterpret_cast<const std::uintptr_t*>(a_vtable.address());
			const auto seen = entries[kSlot];
			// A worker may enter as soon as the vtable points to the thunk.
			Previous.store(reinterpret_cast<DamageFn*>(seen));
			const auto previous = a_vtable.write_vfunc(kSlot, Thunk<Previous>);
			if (previous != seen) {
				Previous.store(reinterpret_cast<DamageFn*>(previous));
			}
			return previous;
		}

		bool CheckCopiedPlayerHeader(const RE::PlayerCharacter* a_player)
		{
			alignas(8) std::array<std::byte, sizeof(RE::TESForm)> header;
			return a_player && probe::text::CopyExact(a_player, header.data(), header.size()) &&
				!Checked<RE::Actor>(header.data());
		}

		class HealthEffectVisitor final : public RE::MagicTarget::ForEachActiveEffectVisitor
		{
		public:
			RE::BSContainer::ForEachResult Accept(RE::ActiveEffect* a_effect) override
			{
				using Result = RE::BSContainer::ForEachResult;
				try {
					const auto* base = a_effect ? a_effect->GetBaseObject() : nullptr;
					if (!base) {
						return Result::kContinue;
					}
					const bool healthRelated = base->data.primaryAV == kHealth || base->data.secondaryAV == kHealth;
					const bool inactive = a_effect->flags.any(RE::ActiveEffect::Flag::kInactive);
					const auto selection = SelectHealthEffect(healthRelated, inactive, a_effect->magnitude, _count);
					if (selection == HealthEffectSelection::skip) {
						return Result::kContinue;
					}
					if (selection == HealthEffectSelection::truncate) {
						truncated = true;
						return Result::kStop;
					}
					auto item = Object{}.Form("effect", base)
						.Raw("spell", a_effect->spell ? Entity(*a_effect->spell) : std::string("null"))
						.Number("archetype", static_cast<int>(base->GetArchetype()))
						.Number("magnitude", a_effect->magnitude).Flag("detrimental", base->IsDetrimental())
						.Flag("inactive", inactive)
						.Number("elapsed", a_effect->elapsedSeconds).Number("duration", a_effect->duration).Finish();
					if (_count != 0) {
						item.insert(item.begin(), ',');
					}
					json += item;
					++_count;
					return Result::kContinue;
				} catch (...) {
					// Return normally so the engine visitor can release its lock.
					CallbackError();
					return Result::kStop;
				}
			}

			std::string json{ "[" };
			bool truncated{};

		private:
			std::size_t _count{};
		};

		void RecordSummaries(Recorder& a_recorder, const Observation& a_observed, const std::vector<DotSummary>& a_summaries)
		{
			for (const auto& summary : a_summaries) {
				const RE::NiPointer<RE::Actor> actor(RE::TESForm::LookupByID<RE::Actor>(summary.target));
				const RE::NiPointer<RE::Actor> attacker(
					summary.attacker ? RE::TESForm::LookupByID<RE::Actor>(*summary.attacker) : nullptr);
				Object body;
				body.Raw("target", actor ? Entity(*actor) : std::string("null"))
					.Raw("attacker", attacker ? Entity(*attacker) : std::string("null"))
					.Number("ticks", summary.ticks).Number("total", summary.total).Number("minHpAfter", summary.minHpAfter)
					.Number("hpMax", summary.hpMax);
				if (summary.partial) {
					body.Flag("partial", true);
				}
				if (summary.NeedsHealthEffects()) {
					HealthEffectVisitor effects;
					if (auto* magic = actor ? actor->AsMagicTarget() : nullptr) {
						magic->VisitEffects(effects);
					}
					body.Raw("healthEffects", effects.json += ']');
					if (effects.truncated) {
						body.Flag("healthEffectsTruncated", true);
					}
				}
				a_recorder.RecordEvent(a_observed.epoch, { Kind::damageDot, Class::detail, GameDays(), body.Finish() });
			}
		}
	}

	DamageState& State() noexcept
	{
		return g_state;
	}

	void InstallOnce(const HookSettings& a_hooks, const std::filesystem::path& a_log,
		void (*a_writeLog)(const std::filesystem::path&, std::string_view))
	{
		if (!BeginInstall(g_installed, a_hooks, a_log, a_writeLog)) {
			return;
		}
		// Resolve the singleton relocation before any worker can enter the hook.
		const auto* player = RE::PlayerCharacter::GetSingleton();
		const std::pair<std::string_view, std::uintptr_t> slots[]{
			{ "Actor", Install<g_actor>(REL::Relocation<std::uintptr_t>{ RE::VTABLE_Actor[0] }) },
			{ "Character", Install<g_character>(REL::Relocation<std::uintptr_t>{ RE::VTABLE_Character[0] }) },
			{ "PlayerCharacter", Install<g_player>(REL::Relocation<std::uintptr_t>{ RE::VTABLE_PlayerCharacter[0] }) }
		};
		for (const auto& [name, previous] : slots) {
			const auto module = ModuleName(previous);
			a_writeLog(a_log, std::format("damage hook {} slot=0x104 previous={} module={}",
				name, RawValue(previous), module.empty() ? "-" : module));
		}
		const bool live = player && Checked<RE::Actor>(player) == player;
		const bool copyRejected = CheckCopiedPlayerHeader(player);
		a_writeLog(a_log, std::format("damage LiveForm self-test pass={} livePlayer={} headerCopyRejected={}",
			live && copyRejected, live, copyRejected));
	}

	void Flush(Recorder& a_recorder) noexcept
	{
		// The caller must still run its own transition when this fails.
		try {
			const auto observed = a_recorder.Observe();
			RecordSummaries(a_recorder, observed, g_state.TakeDue(observed, Clock::now(), true));
		} catch (...) {
			CallbackError();
		}
	}

	void Poll(Recorder& a_recorder, RE::PlayerCharacter& a_player, const Observation& a_observed,
		std::span<const std::uint32_t> a_teammates)
	{
		std::array<const void*, DamageState::teammateCapacity> teammates{};
		std::size_t count = 0;
		for (const auto id : a_teammates) {
			const RE::NiPointer<RE::Actor> actor(RE::TESForm::LookupByID<RE::Actor>(id));
			if (actor && actor.get() != &a_player && actor->Is3DLoaded() && actor->IsPlayerTeammate()) {
				teammates[count++] = actor.get();
				if (count == teammates.size()) {
					break;
				}
			}
		}
		g_state.Poll(a_recorder, a_observed, std::span(teammates).first(count), [&] {
			RecordSummaries(a_recorder, a_observed, g_state.TakeDue(a_observed, Clock::now()));
		});
	}
}
