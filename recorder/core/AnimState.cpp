#include "AnimState.h"

#include <algorithm>
#include <limits>

namespace recorder::anim
{
	void BowTags::Observe(std::string_view a_tag, Clock::time_point a_at) noexcept
	{
		Stamp* latest;
		if (MatchesAnimTag("bowDrawStart", a_tag)) {
			latest = &_start;
		} else if (MatchesAnimTag("BowDrawn", a_tag)) {
			latest = &_drawn;
		} else {
			return;
		}
		const auto captured = a_at.time_since_epoch().count();
		auto previous = latest->load(std::memory_order_relaxed);
		while (previous < captured &&
			!latest->compare_exchange_weak(previous, captured, std::memory_order_relaxed)) {
		}
	}

	BowTimes BowTags::Since(Clock::time_point a_since) const noexcept
	{
		const auto read = [&](const Stamp& a_stamp) -> std::optional<Clock::time_point> {
			const auto stamp = a_stamp.load(std::memory_order_relaxed);
			const Clock::time_point captured{ Clock::duration{ stamp } };
			return stamp != 0 && captured > a_since ? std::optional(captured) : std::nullopt;
		};
		return { read(_start), read(_drawn) };
	}

	namespace
	{
		constexpr auto maxLoss = std::numeric_limits<std::uint32_t>::max();

		constexpr std::uint64_t LossEpoch(std::uint64_t a_epoch) noexcept { return a_epoch << 32; }
	}

	void Queue::Begin(std::uint64_t a_epoch)
	{
		std::lock_guard lock(_consumer);
		_captureEpoch.store(0, std::memory_order_release);
		_loss.store(LossEpoch(a_epoch), std::memory_order_relaxed);
		// Discard ready samples from the previous epoch. An in-flight producer
		// can still finish a slot, which Drain will skip using the row's epoch.
		const auto end = _rows.Reserved();
		while (_read < end && _rows.Ready(_read)) {
			_rows.ReleaseThrough(++_read);
		}
	}

	std::unique_lock<std::mutex> Queue::Pause()
	{
		std::unique_lock lock(_consumer);
		_captureEpoch.store(0, std::memory_order_release);
		return lock;
	}

	void Queue::Capture(const AdapterTable* a_adapters, std::uint64_t a_epoch, Clock::time_point a_at,
		ActorId a_id, std::string_view a_tag) noexcept
	{
		const auto* match = a_adapters ? a_adapters->FindAnimTag(a_tag) : nullptr;
		if (!match || !a_epoch || a_epoch != Epoch()) {
			return;
		}
		match->CountHit();
		if (auto* slot = _rows.Reserve(false)) {
			auto& sample = slot->row;
			sample.at = a_at;
			sample.epoch = a_epoch;
			sample.id = a_id;
			sample.tagSize = std::min(a_tag.size(), sample.tag.size());
			a_tag.copy(sample.tag.data(), sample.tagSize);
			slot->Complete();
		} else {
			Drop(a_epoch);
		}
	}

	void Queue::Drop(std::uint64_t a_epoch) noexcept
	{
		const auto epoch = LossEpoch(a_epoch);
		auto loss = _loss.load(std::memory_order_relaxed);
		while ((loss & ~std::uint64_t{ maxLoss }) == epoch && static_cast<std::uint32_t>(loss) != maxLoss &&
			!_loss.compare_exchange_weak(loss, loss + 1, std::memory_order_relaxed)) {
		}
	}

	std::uint32_t Queue::TakeDropped() noexcept
	{
		return static_cast<std::uint32_t>(_loss.fetch_and(~std::uint64_t{ maxLoss }, std::memory_order_relaxed));
	}

	bool Enemies::Contains(ActorId a_id) const noexcept
	{
		return std::ranges::contains(std::span(_tracked.data(), _count), a_id, &Enemy::id);
	}

	Enemies::TrackResult Enemies::Track(ActorId a_id, EnemyStatus a_status)
	{
		if (!a_status.Eligible() || Contains(a_id)) {
			return { Admission::ignored };
		}
		if (!a_status.loaded) {
			return { Admission::unloaded };
		}
		if (_count == capacity) {
			return { Admission::full };
		}
		const auto prior = _mappings.find(a_id);
		// Admission already inspects the actor. Put it just behind the last
		// checked actor in rotation order, keeping the next turn in place.
		const auto index = _nextCheck == 0 ? _count : _nextCheck;
		auto* added = _tracked.data() + index;
		if (index != _count) {
			std::move_backward(added, _tracked.data() + _count, _tracked.data() + _count + 1);
			++_nextCheck;
		}
		*added = { a_id, {}, prior != _mappings.end() && prior->second };
		++_count;
		return { Admission::added, added };
	}

	void Enemies::Remove(std::size_t a_index)
	{
		const auto& enemy = _tracked[a_index];
		if (!enemy.mapped) {
			_mappings.erase(enemy.id);
		}
		// Preserve the order of the remaining actors so removals cannot skip a turn.
		auto removed = _tracked.begin() + a_index;
		std::move(removed + 1, _tracked.begin() + _count, removed);
		--_count;
		if (_nextCheck > a_index) {
			--_nextCheck;
		}
		if (_nextCheck == _count) {
			_nextCheck = 0;
		}
	}

	void Enemies::Reset()
	{
		_count = 0;
		_nextCheck = 0;
		_mappings.clear();
		ClearDeferred();
	}
}
