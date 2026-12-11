#pragma once

#include "Adapters.h"
#include "Format.h"
#include "TraceBuffer.h"

#include <algorithm>
#include <mutex>
#include <optional>
#include <unordered_map>
#include <vector>

namespace recorder::anim
{
	using ActorId = std::uint32_t;
	inline constexpr ActorId player = 0;

	struct BowTimes
	{
		std::optional<Clock::time_point> start;
		std::optional<Clock::time_point> drawn;
	};

	class BowTags
	{
	public:
		void Observe(std::string_view a_tag, Clock::time_point a_at) noexcept;
		BowTimes Since(Clock::time_point a_since) const noexcept;

	private:
		using Stamp = std::atomic<Clock::rep>;
		static_assert(Stamp::is_always_lock_free);
		Stamp _start{};
		Stamp _drawn{};
	};

	struct Sample
	{
		static constexpr std::size_t tagCapacity = 128;
		Clock::time_point at;
		std::uint64_t epoch;
		ActorId id;
		std::array<char, tagCapacity> tag;
		std::size_t tagSize;

		std::string_view Tag() const noexcept { return { tag.data(), tagSize }; }
	};

	// The game thread changes epoch and the plugin worker drains. Graph workers capture without locking.
	class Queue
	{
	public:
		static constexpr std::size_t capacity = 512;
		static constexpr std::size_t DrainLimit(std::size_t a_detailPerSec) noexcept
		{
			return std::max<std::size_t>(1, a_detailPerSec / 8);
		}

		void Begin(std::uint64_t a_epoch);
		[[nodiscard]] std::unique_lock<std::mutex> Pause();
		std::uint64_t Epoch() const noexcept { return _captureEpoch.load(std::memory_order_acquire); }

		template <class IsCurrent>
		bool Resume(std::uint64_t a_epoch, IsCurrent a_isCurrent)
		{
			std::lock_guard lock(_consumer);
			if (!a_isCurrent()) {
				return false;
			}
			_captureEpoch.store(a_epoch, std::memory_order_release);
			return true;
		}

		void Capture(const AdapterTable* a_adapters, std::uint64_t a_epoch, Clock::time_point a_at,
			ActorId a_id, std::string_view a_tag) noexcept;

		struct DrainLosses
		{
			std::uint32_t queue{};
			std::uint32_t budget{};
		};

		template <class Visitor>
		DrainLosses Drain(std::uint64_t a_epoch, std::size_t a_limit, Visitor a_visit)
		{
			std::lock_guard lock(_consumer);
			if (!a_epoch || Epoch() != a_epoch) {
				return {};
			}
			DrainLosses losses;
			const auto end = _rows.Reserved();
			while (_read < end) {
				const auto* row = _rows.Ready(_read);
				if (!row) {
					break;
				}
				if (row->epoch == a_epoch) {
					if (a_limit > 0) {
						a_visit(*row);
						--a_limit;
					} else {
						++losses.budget;
					}
				}
				_rows.ReleaseThrough(++_read);
			}
			losses.queue = TakeDropped();
			return losses;
		}

		template <class ReportLosses, class Submit>
		void DrainBatch(std::uint64_t a_epoch, std::size_t a_limit, ReportLosses a_reportLosses, Submit a_submit)
		{
			// Release the consumer lock before handing losses or samples to the recorder.
			std::array<Sample, capacity> samples;
			std::size_t count = 0;
			const auto losses = Drain(a_epoch, a_limit, [&](const Sample& a_sample) {
				samples[count++] = a_sample;
			});
			if (!a_epoch || Epoch() != a_epoch) {
				return;
			}
			a_reportLosses(losses);
			for (const auto& sample : std::span(samples.data(), count)) {
				if (!a_submit(sample)) {
					return;
				}
			}
		}

	private:
		void Drop(std::uint64_t a_epoch) noexcept;
		std::uint32_t TakeDropped() noexcept;

		trace::Buffer<Sample, capacity> _rows;
		std::uint64_t _read{};
		std::mutex _consumer;
		std::atomic_uint64_t _captureEpoch{};
		// High 32 bits identify the epoch, low 32 bits count its lost rows.
		std::atomic_uint64_t _loss{};
	};

	// Stored graph addresses are identity values only.
	using GraphId = std::uintptr_t;

	struct Attachment
	{
		GraphId graph{};

		template <class SetSink>
		void Refresh(GraphId a_current, bool a_force, SetSink a_setSink)
		{
			if (!a_current) {
				if (graph) {
					a_setSink(false);
					graph = 0;
				}
			} else if (a_force || graph != a_current) {
				graph = a_setSink(true) ? a_current : 0;
			}
		}
	};

	struct EnemyStatus
	{
		bool alive{};
		bool inCombat{};
		bool playerSide{};
		bool loaded{};

		bool Eligible() const noexcept { return alive && inCombat && !playerSide; }
	};

	struct Enemy
	{
		ActorId id;
		Attachment attachment;
		bool mapped;
	};

	// Tracking can survive the loss of 3D. Accepted mappings survive leaving combat.
	class Enemies
	{
	public:
		static constexpr std::size_t capacity = 32;
		static constexpr std::size_t checksPerPoll = 4;
		static constexpr std::size_t deferredCapacity = 32;

		enum class Admission { ignored, added, full, unloaded };
		struct TrackResult
		{
			Admission admission;
			Enemy* enemy{};
		};

		TrackResult Track(ActorId a_id, EnemyStatus a_status);
		bool Contains(ActorId a_id) const noexcept;
		std::span<Enemy> Tracked() noexcept { return { _tracked.data(), _count }; }

		template <class Check, class Submit>
		void CheckTracked(Check a_check, Submit a_submit)
		{
			const auto checks = std::min(_count, checksPerPoll);
			for (std::size_t checked = 0; checked < checks; ++checked) {
				const auto index = _nextCheck;
				_nextCheck = index + 1 == _count ? 0 : index + 1;
				a_check(index);
			}
			for (auto& enemy : Tracked()) {
				TryMapping(enemy, [&] { return a_submit(enemy); });
			}
		}

		template <class Admit>
		bool PollCandidates(std::span<const ActorId> a_pending, Admit a_admit)
		{
			// Notifications can duplicate candidates removed or evicted during this poll.
			std::array<ActorId, deferredCapacity> deferredAtStart;
			const auto snapshotSize = a_pending.empty() ? 0 : _deferred.size();
			const std::span<const ActorId> previouslyDeferred(deferredAtStart.data(), snapshotSize);
			if (snapshotSize != 0) {
				std::ranges::copy(_deferred, deferredAtStart.begin());
			}
			auto candidate = _deferred.begin();
			while (_count < capacity && candidate != _deferred.end()) {
				if (!Contains(*candidate) && a_admit(*candidate) == Admission::unloaded) {
					++candidate;
				} else {
					candidate = _deferred.erase(candidate);
				}
			}
			bool capacityLimited = candidate != _deferred.end();
			for (const auto id : a_pending) {
				if (Contains(id) || std::ranges::contains(previouslyDeferred, id) || std::ranges::contains(_deferred, id)) {
					continue;
				}
				if (_count < capacity) {
					a_admit(id);
					continue;
				}
				capacityLimited = true;
				if (_deferred.size() == deferredCapacity) {
					std::move(_deferred.begin() + 1, _deferred.end(), _deferred.begin());
					_deferred.back() = id;
				} else {
					_deferred.push_back(id);
				}
			}
			return capacityLimited;
		}

		void ClearDeferred() noexcept { _deferred.clear(); }

		template <class UpdateAttachment>
		bool Refresh(std::size_t a_index, EnemyStatus a_status, UpdateAttachment a_update)
		{
			const bool keep = a_status.Eligible();
			a_update(_tracked[a_index].attachment, keep && a_status.loaded);
			if (!keep) {
				Remove(a_index);
			}
			return keep;
		}

		template <class Submit>
		void TryMapping(Enemy& a_enemy, Submit a_submit)
		{
			if (a_enemy.mapped) {
				return;
			}
			// Allocate the history entry before submitting, so an accepted event
			// can always be committed. A rejected mapping can retry without 3D.
			const auto entry = a_enemy.attachment.graph ? _mappings.try_emplace(a_enemy.id, false).first :
				_mappings.find(a_enemy.id);
			if (entry != _mappings.end() && a_submit()) {
				entry->second = true;
				a_enemy.mapped = true;
			}
		}

		void Reset();

	private:
		void Remove(std::size_t a_index);

		std::array<Enemy, capacity> _tracked{};
		std::size_t _count{};
		std::size_t _nextCheck{};
		std::unordered_map<ActorId, bool> _mappings;
		std::vector<ActorId> _deferred;
	};
}
