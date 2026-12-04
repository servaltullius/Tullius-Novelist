#pragma once

#include "Recorder.h"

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
