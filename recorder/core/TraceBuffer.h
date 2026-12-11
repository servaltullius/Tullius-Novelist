#pragma once

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <utility>

namespace recorder::trace
{
	// Producers publish a slot with Complete. The single consumer may release a
	// prefix only after persisting it. A reservation can never leave a hole on overflow.
	template <class Row, std::size_t Capacity>
	class Buffer
	{
	public:
		struct Slot
		{
			Row row{};
			void Complete() noexcept { ready.store(true, std::memory_order_release); }

		private:
			friend class Buffer;
			std::atomic_bool ready{};
		};

		Slot* Reserve(bool a_countDrop = true) noexcept
		{
			auto position = _reserved.load(std::memory_order_relaxed);
			for (;;) {
				if (position >= _written.load(std::memory_order_acquire) + Capacity) {
					if (a_countDrop) {
						_dropped.fetch_add(1, std::memory_order_relaxed);
					}
					return nullptr;
				}
				if (_reserved.compare_exchange_weak(position, position + 1, std::memory_order_relaxed)) {
					return &_slots[position % Capacity];
				}
			}
		}

		const Row* Ready(std::uint64_t a_position) const noexcept
		{
			const auto& slot = _slots[a_position % Capacity];
			return slot.ready.load(std::memory_order_acquire) ? &slot.row : nullptr;
		}

		template <class Visitor>
		std::uint64_t VisitReadyPrefix(std::uint64_t a_start, std::uint64_t a_end, Visitor&& a_visit) const
		{
			for (; a_start < a_end; ++a_start) {
				const auto* row = Ready(a_start);
				if (!row || !a_visit(*row, a_start)) {
					break;
				}
			}
			return a_start;
		}

		void ReleaseThrough(std::uint64_t a_end) noexcept
		{
			for (auto i = _written.load(std::memory_order_relaxed); i < a_end; ++i) {
				_slots[i % Capacity].ready.store(false, std::memory_order_relaxed);
			}
			_written.store(a_end, std::memory_order_release);
		}

		std::uint64_t Reserved() const noexcept { return _reserved.load(std::memory_order_relaxed); }
		std::uint64_t Dropped() const noexcept { return _dropped.load(std::memory_order_relaxed); }

	private:
		static_assert(Capacity > 0);
		static_assert(std::atomic_uint64_t::is_always_lock_free && std::atomic_bool::is_always_lock_free);
		std::atomic_uint64_t _reserved{};
		std::atomic_uint64_t _written{};
		std::atomic_uint64_t _dropped{};
		Slot _slots[Capacity];
	};

	template <std::int64_t (*ReadQpc)() noexcept>
	class Excluded;

	class Nesting
	{
	public:
		explicit Nesting(bool a_enabled, bool a_root = false) noexcept : _enabled(a_enabled), _root(a_root)
		{
			if (_enabled) {
				_parent = std::exchange(_current, this);
				_depth = _parent && !_root ? _parent->_depth + 1 : 0;
			}
		}

		~Nesting()
		{
			if (_enabled) {
				_current = _parent;
				if (_parent && !_root) {
					// The parent includes this call's interval. Carry exclusions up to
					// depth zero so an original function and its callbacks aren't counted twice.
					_parent->_excludedQpc += _excludedQpc;
				}
			}
		}

		Nesting(const Nesting&) = delete;
		Nesting& operator=(const Nesting&) = delete;

		std::uint32_t Depth() const noexcept { return _depth; }
		std::int64_t ExcludedQpc() const noexcept { return _excludedQpc; }

		void ExcludeRootFromParent(std::int64_t a_elapsed) noexcept
		{
			if (_root && _parent) {
				_parent->_excludedQpc += a_elapsed;
			}
		}

	private:
		template <std::int64_t (*ReadQpc)() noexcept>
		friend class Excluded;

		inline static constinit thread_local Nesting* _current{};
		Nesting* _parent{};
		std::int64_t _excludedQpc{};
		std::uint32_t _depth{};
		bool _enabled;
		bool _root;
	};

	template <std::int64_t (*ReadQpc)() noexcept>
	class Excluded
	{
	public:
		Excluded() noexcept = default;
		~Excluded()
		{
			if (_parent) {
				_parent->_excludedQpc += ReadQpc() - _started;
			}
			Nesting::_current = _parent;
		}

		Excluded(const Excluded&) = delete;
		Excluded& operator=(const Excluded&) = delete;

	private:
		Nesting* _parent{ std::exchange(Nesting::_current, nullptr) };
		std::int64_t _started{ _parent ? ReadQpc() : 0 };
	};
}
