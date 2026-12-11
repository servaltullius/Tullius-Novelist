#include "Anim.h"
#include "GameData.h"

#include <mutex>
#include <vector>

namespace recorder::plugin::animation
{
	namespace
	{
		using GraphSource = RE::BSTEventSource<RE::BSAnimationGraphEvent>;
		using Ctrl = RE::BSEventNotifyControl;

		anim::BowTags g_bowTags;
		std::atomic<Clock::rep> g_epochStarted{};
		std::atomic<double> g_gameDays{};

		struct PendingEnemies
		{
			static constexpr std::size_t capacity = 256;
			std::mutex mutex;
			std::uint64_t epoch{};
			std::vector<anim::ActorId> ids;
		};

		struct Graphs
		{
			Id run;
			std::uint64_t epoch{};
			anim::Enemies enemies;
			std::vector<anim::ActorId> pending;
			anim::Attachment player;
			unsigned playerPolls{};
			bool enemyLimitLogged{};
		};

		// Sinks and game tasks can still run during process teardown.
		auto& g_queue = *new anim::Queue;
		auto& g_pending = *new PendingEnemies;
		auto& g_graphs = *new Graphs;  // main-thread tasks only

		class GraphSink final : public RE::BSTEventSink<RE::BSAnimationGraphEvent>
		{
		public:
			explicit GraphSink(bool a_player) : _player(a_player) {}

			Ctrl ProcessEvent(const RE::BSAnimationGraphEvent* a_event, GraphSource*) noexcept override
			{
				auto* recorder = ActiveRecorder();
				if (!recorder) {
					return Ctrl::kContinue;
				}
				Timing timing(*recorder, Metric::anim);
				const auto epoch = g_queue.Epoch();
				if (!epoch || !a_event || (!_player && !a_event->holder)) {
					return Ctrl::kContinue;
				}
				const auto captured = Clock::now();
				if (g_queue.Epoch() != epoch) {
					return Ctrl::kContinue;
				}
				// The event owns this BSFixedString during the call. Queue copies
				// the bytes without relying on the lifetime of the engine pool entry.
				const std::string_view tag = a_event->tag;
				if (_player) {
					g_bowTags.Observe(tag, captured);
				}
				const auto id = _player ? anim::player : a_event->holder->GetFormID();
				if (_player || id != anim::player) {
					g_queue.Capture(recorder->Adapters(), epoch, captured, id, tag);
				}
				return Ctrl::kContinue;
			}

		private:
			bool _player;
		};

		auto& g_playerSink = *new GraphSink(true);
		auto& g_enemySink = *new GraphSink(false);

		void RefreshAttachment(anim::Attachment& a_attachment, const RE::Actor* a_actor, bool a_loaded,
			GraphSink& a_sink, bool a_force = false)
		{
			RE::BSAnimationGraphManagerPtr manager;
			const bool hasManager = a_actor && (a_loaded || a_attachment.graph) &&
				a_actor->GetAnimationGraphManager(manager) && manager;
			// A graph can change with the same 3D root. Hold the current manager
			// for observation and sink mutation, and only keep the address as an ID.
			auto* first = a_loaded && hasManager && !manager->graphs.empty() ? manager->graphs.front().get() : nullptr;
			a_attachment.Refresh(reinterpret_cast<anim::GraphId>(first), a_force, [&](bool a_attach) {
				if (!hasManager) {
					return false;
				}
				auto* target = a_attach ? first : nullptr;
				for (const auto& graph : manager->graphs) {
					if (graph && graph.get() != target) {
						graph->RemoveEventSink<RE::BSAnimationGraphEvent>(&a_sink);
					}
				}
				if (target) {
					// AddEventSink already deduplicates under the source's spinlock.
					target->AddEventSink<RE::BSAnimationGraphEvent>(&a_sink);
				}
				return target != nullptr;
			});
		}

		RE::NiPointer<RE::Actor> Resolve(RE::FormID a_id)
		{
			return RE::NiPointer<RE::Actor>(RE::TESForm::LookupByID<RE::Actor>(a_id));
		}

		void UseSession(const Observation& a_observed, const RE::PlayerCharacter* a_player)
		{
			if (g_graphs.epoch == a_observed.epoch) {
				return;
			}
			g_queue.Begin(a_observed.epoch);
			if (g_graphs.run != a_observed.run) {
				// A new run follows a load or new game, which destroys every old enemy graph and
				// the sink with it. The old FormIDs may now name unrelated references, so only forget them.
				RefreshAttachment(g_graphs.player, a_player, false, g_playerSink);
				g_graphs.enemies.Reset();
				g_graphs.run = a_observed.run;
				g_graphs.enemyLimitLogged = false;
			}
			g_graphs.epoch = a_observed.epoch;
			g_graphs.enemies.ClearDeferred();
			g_graphs.playerPolls = 0;
			{
				std::lock_guard lock(g_pending.mutex);
				if (g_pending.epoch < a_observed.epoch) {
					g_pending.ids.clear();
					g_pending.epoch = a_observed.epoch;
				}
			}
		}

		void EnsurePlayer(RE::PlayerCharacter* a_player, bool a_force)
		{
			RefreshAttachment(g_graphs.player, a_player, a_player && a_player->Is3DLoaded(), g_playerSink, a_force);
		}

		anim::EnemyStatus InspectEnemy(const RE::Actor* a_actor, const RE::PlayerCharacter* a_player)
		{
			if (!a_actor || a_actor->IsDead()) {
				return {};
			}
			if (a_actor == a_player || a_actor->IsPlayerTeammate()) {
				return { .alive = true, .playerSide = true };
			}
			if (!a_actor->IsInCombat()) {
				return { .alive = true };
			}
			return { .alive = true, .inCombat = true, .loaded = a_actor->Is3DLoaded() };
		}

		void EnsureEnemies(Recorder& a_recorder, const Observation& a_observed, const RE::PlayerCharacter* a_player)
		{
			auto& enemies = g_graphs.enemies;
			// One rejection stops mapping submissions until the next poll.
			bool mappingRejected = false;
			const auto submitMapping = [&](const anim::Enemy& a_enemy, RE::Actor* a_actor) {
				Object body;
				body.Text("id", std::format("{:08X}", a_enemy.id)).Form("actor", a_actor);
				const bool accepted = a_recorder.RecordEvent(a_observed.epoch, { Kind::animActor, Class::detail, GameDays(), body.Finish() }).has_value();
				mappingRejected = !accepted;
				return accepted;
			};
			enemies.CheckTracked([&](std::size_t a_index) {
				const auto actor = Resolve(enemies.Tracked()[a_index].id);
				const auto status = InspectEnemy(actor.get(), a_player);
				enemies.Refresh(a_index, status, [&](anim::Attachment& a_attachment, bool a_loaded) {
					RefreshAttachment(a_attachment, actor.get(), a_loaded, g_enemySink);
				});
			}, [&](const anim::Enemy& a_enemy) {
				if (mappingRejected) {
					return false;
				}
				const auto actor = Resolve(a_enemy.id);
				return InspectEnemy(actor.get(), a_player).Eligible() && submitMapping(a_enemy, actor.get());
			});
			if (enemies.Tracked().size() < anim::Enemies::capacity) {
				g_graphs.enemyLimitLogged = false;
			}

			auto& pending = g_graphs.pending;
			pending.clear();
			{
				std::lock_guard lock(g_pending.mutex);
				if (g_pending.epoch == a_observed.epoch) {
					pending.swap(g_pending.ids);
				}
			}
			const bool capacityLimited = enemies.PollCandidates(pending, [&](anim::ActorId id) {
				const auto actor = Resolve(id);
				const auto status = InspectEnemy(actor.get(), a_player);
				const auto [admission, enemy] = enemies.Track(id, status);
				if (enemy) {
					RefreshAttachment(enemy->attachment, actor.get(), true, g_enemySink);
					// Create the history entry even after a rejection, so this actor
					// can retry if its graph is gone by the next poll.
					enemies.TryMapping(*enemy, [&] {
						return !mappingRejected && submitMapping(*enemy, actor.get());
					});
				}
				return admission;
			});
			if (capacityLimited && !g_graphs.enemyLimitLogged) {
				g_graphs.enemyLimitLogged = true;
				NoteEnemyLimit();
			}
		}
	}

	void QueueEnemy(std::uint64_t a_epoch, RE::FormID a_id)
	{
		std::lock_guard lock(g_pending.mutex);
		if (a_epoch < g_pending.epoch) {
			return;
		}
		if (a_epoch != g_pending.epoch) {
			g_pending.ids.clear();
			g_pending.epoch = a_epoch;
		}
		if (g_pending.ids.size() < PendingEnemies::capacity && !std::ranges::contains(g_pending.ids, a_id)) {
			g_pending.ids.push_back(a_id);
		}
	}

	void RequestPlayerRefresh(std::uint64_t a_epoch)
	{
		// The race event provides no thread guarantee. Schedule the graph
		// change in the next SKSE task pass, separate from the 250 ms poll.
		if (const auto* tasks = SKSE::GetTaskInterface()) {
			tasks->AddTask([a_epoch] {
				try {
					if (auto* recorder = ActiveRecorder()) {
						Timing timing(*recorder, Metric::raceSwitch);
						const auto observed = recorder->Observe();
						if (observed.active && observed.epoch == a_epoch) {
							EnsurePlayer(RE::PlayerCharacter::GetSingleton(), true);
						}
					}
				} catch (...) {
					CallbackError();
				}
			});
		}
	}

	std::unique_lock<std::mutex> PauseCapture()
	{
		return g_queue.Pause();
	}

	anim::BowTimes BowSignals(std::uint64_t a_epoch) noexcept
	{
		if (!a_epoch || g_queue.Epoch() != a_epoch) {
			return {};
		}
		const Clock::time_point since{ Clock::duration{ g_epochStarted.load(std::memory_order_relaxed) } };
		const auto times = g_bowTags.Since(since);
		return g_queue.Epoch() == a_epoch ? times : anim::BowTimes{};
	}

	void Poll(Recorder& a_recorder, RE::PlayerCharacter* a_player, const Observation& a_observed)
	{
		const bool newEpoch = g_graphs.epoch != a_observed.epoch;
		UseSession(a_observed, a_player);
		if (!a_observed.active) {
			return;
		}
		// Calendar reads stay on the game thread. Publish the first snapshot before opening the epoch.
		g_gameDays.store(GameDays(), std::memory_order_relaxed);
		if (g_queue.Epoch() != a_observed.epoch) {
			g_epochStarted.store(Clock::now().time_since_epoch().count(), std::memory_order_relaxed);
			if (!g_queue.Resume(a_observed.epoch, [&] {
					const auto current = a_recorder.Observe();
					return current.active && current.epoch == a_observed.epoch;
				})) {
				return;
			}
		}
		const bool periodic = ++g_graphs.playerPolls == 60;
		if (periodic) {
			g_graphs.playerPolls = 0;
		}
		EnsurePlayer(a_player, newEpoch || periodic);
		EnsureEnemies(a_recorder, a_observed, a_player);
	}

	void Drain(Recorder& a_recorder, std::uint64_t a_epoch)
	{
		if (!a_epoch || g_queue.Epoch() != a_epoch) {
			return;
		}
		Timing timing(a_recorder, Metric::animDrain);
		const auto days = g_gameDays.load(std::memory_order_relaxed);
		const auto budget = anim::Queue::DrainLimit(a_recorder.DetailPerSec());
		g_queue.DrainBatch(a_epoch, budget, [&](anim::Queue::DrainLosses a_losses) {
			a_recorder.RecordGap(a_epoch, Kind::anim, GapReason::queue, a_losses.queue);
			a_recorder.RecordGap(a_epoch, Kind::anim, GapReason::budget, a_losses.budget);
		}, [&](const anim::Sample& a_sample) {
			const auto id = a_sample.id == anim::player ? "player" : std::format("{:08X}", a_sample.id);
			const auto lag = std::chrono::duration<double, std::milli>(Clock::now() - a_sample.at).count();
			Object body;
			body.Text("id", id).Text("tag", a_sample.Tag()).Number("lagMs", lag);
			if (g_queue.Epoch() != a_epoch) {
				return false;
			}
			a_recorder.RecordEvent(a_epoch, { Kind::anim, Class::detail, days, body.Finish() });
			return true;
		});
	}
}
