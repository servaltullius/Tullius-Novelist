#pragma once

#include "Recorder.h"

#include <algorithm>
#include <unordered_map>
#include <utility>
#include <vector>

namespace recorder::plugin
{
	enum class WorldMenu : unsigned { main = 1, loading = 2 };

	struct MenuSnapshot
	{
		bool main;
		bool loading;
	};

	class MenuState
	{
	public:
		void Set(WorldMenu a_menu, bool a_open)
		{
			const auto mask = static_cast<unsigned>(a_menu);
			if (a_open) {
				_open.fetch_or(mask);
			} else {
				_open.fetch_and(~mask);
			}
		}

		MenuSnapshot Observe() const
		{
			const auto flags = _open.load();
			return { (flags & static_cast<unsigned>(WorldMenu::main)) != 0,
				(flags & static_cast<unsigned>(WorldMenu::loading)) != 0 };
		}

	private:
		std::atomic_uint _open{ static_cast<unsigned>(WorldMenu::main) };
	};

	struct TravelPlace
	{
		std::uint32_t location{};
		std::uint32_t cell{};
		std::uint32_t worldspace{};

		bool operator==(const TravelPlace&) const = default;
	};

	class TravelOrigin
	{
	public:
		void Map(std::uint64_t a_epoch, bool a_open, std::optional<TravelPlace> a_place = {}, Clock::time_point a_now = Clock::now())
		{
			std::lock_guard lock(_mutex);
			if (!UseEpoch(a_epoch)) {
				return;
			}
			_mapOpen = a_open;
			if (a_open) {
				_place = a_place;
				_sawLoading = false;
				_mapClosed.reset();
				_loadingClosed.reset();
			} else if (_place) {
				_mapClosed = a_now;
			}
		}

		void Loading(std::uint64_t a_epoch, bool a_open, Clock::time_point a_now = Clock::now())
		{
			std::lock_guard lock(_mutex);
			if (!UseEpoch(a_epoch)) {
				return;
			}
			if (a_open) {
				_sawLoading = true;
				_loadingClosed.reset();
			} else if (_sawLoading) {
				_loadingClosed = a_now;
			}
		}

		void Move(std::uint64_t a_epoch)
		{
			std::lock_guard lock(_mutex);
			if (UseEpoch(a_epoch) && !_sawLoading) {
				_place.reset();
				_mapClosed.reset();
			}
		}

		void Play(std::uint64_t a_epoch, Clock::time_point a_now = Clock::now())
		{
			using namespace std::chrono_literals;
			std::lock_guard lock(_mutex);
			if (!UseEpoch(a_epoch) || _mapOpen) {
				return;
			}
			const auto mapExpired = !_sawLoading && (!_mapClosed || a_now - *_mapClosed >= 1s);
			const auto loadExpired = _sawLoading && _loadingClosed && a_now - *_loadingClosed >= 2s;
			if (mapExpired || loadExpired) {
				_place.reset();
				_sawLoading = false;
				_mapClosed.reset();
				_loadingClosed.reset();
			}
		}

		std::optional<TravelPlace> Take(std::uint64_t a_epoch)
		{
			std::lock_guard lock(_mutex);
			if (!UseEpoch(a_epoch)) {
				return {};
			}
			_sawLoading = false;
			_mapClosed.reset();
			_loadingClosed.reset();
			return std::exchange(_place, {});
		}

	private:
		bool UseEpoch(std::uint64_t a_epoch)
		{
			if (a_epoch < _epoch) {
				return false;
			}
			if (a_epoch != _epoch) {
				_epoch = a_epoch;
				_mapOpen = false;
				_sawLoading = false;
				_mapClosed.reset();
				_loadingClosed.reset();
				_place.reset();
			}
			return true;
		}

		std::mutex _mutex;
		std::uint64_t _epoch{};
		bool _mapOpen{};
		bool _sawLoading{};
		std::optional<Clock::time_point> _mapClosed;
		std::optional<Clock::time_point> _loadingClosed;
		std::optional<TravelPlace> _place;
	};

	class EquipSchedule
	{
	public:
		void Changed(const Observation& a_observed, std::uint32_t a_actor, Clock::time_point a_now)
		{
			std::lock_guard lock(_mutex);
			if (!UseRun(a_observed)) {
				return;
			}
			auto& pending = _pending[a_actor];
			if (!pending) {
				pending = Pending{ a_now, a_now + settle };
			}
			pending->due = std::max(pending->due, std::min(a_now + settle, pending->first + std::chrono::seconds(5)));
		}

		void Ensure(const Observation& a_observed, std::uint32_t a_actor, bool a_needsSnapshot, Clock::time_point a_now)
		{
			std::lock_guard lock(_mutex);
			if (!UseRun(a_observed)) {
				return;
			}
			const auto it = _pending.find(a_actor);
			if (it != _pending.end()) {
				if (!it->second) {
					it->second = Pending{ a_now, a_now + settle };
				}
			} else if (a_needsSnapshot) {
				_pending.emplace(a_actor, Pending{ a_now, a_now + settle });
			}
		}

		std::vector<std::uint32_t> TakeDue(const Observation& a_observed, Clock::time_point a_now)
		{
			std::lock_guard lock(_mutex);
			std::vector<std::uint32_t> due;
			if (UseRun(a_observed)) {
				for (const auto& [id, pending] : _pending) {
					if (pending && pending->due <= a_now) {
						due.push_back(id);
					}
				}
				for (const auto id : due) {
					_pending.erase(id);
				}
			}
			return due;
		}

		void Unavailable(const Observation& a_observed, std::uint32_t a_actor)
		{
			std::lock_guard lock(_mutex);
			if (UseRun(a_observed)) {
				_pending.try_emplace(a_actor, std::nullopt);
			}
		}

	private:
		bool UseRun(const Observation& a_observed)
		{
			if (a_observed.epoch < _epoch) {
				return false;
			}
			_epoch = a_observed.epoch;
			if (_run != a_observed.run) {
				_run = a_observed.run;
				_pending.clear();
			}
			return true;
		}

		struct Pending
		{
			Clock::time_point first;
			Clock::time_point due;
		};

		static constexpr std::chrono::milliseconds settle{ 1500 };
		std::mutex _mutex;
		Id _run;
		std::uint64_t _epoch{};
		// An empty value waits for the actor to become available again.
		std::unordered_map<std::uint32_t, std::optional<Pending>> _pending;
	};

	struct CellPosition
	{
		bool interior;
		std::uint32_t space;
		bool operator==(const CellPosition&) const = default;
	};

	class CellHistory
	{
	public:
		bool Changed(const Observation& a_observed, CellPosition a_position) const
		{
			std::lock_guard lock(_mutex);
			return _run == a_observed.run && a_observed.epoch >= _epoch && _last && *_last != a_position;
		}

		void Recorded(const Observation& a_observed, CellPosition a_position, bool a_baseline = false)
		{
			std::lock_guard lock(_mutex);
			if (a_observed.epoch < _epoch) {
				return;
			}
			_epoch = a_observed.epoch;
			if (_run != a_observed.run) {
				_run = a_observed.run;
				_last.reset();
			}
			// Only the first accepted baseline supplies the starting location.
			if (!a_baseline || !_last) {
				_last = a_position;
			}
		}

	private:
		mutable std::mutex _mutex;
		Id _run;
		std::uint64_t _epoch{};
		std::optional<CellPosition> _last;
	};
}
