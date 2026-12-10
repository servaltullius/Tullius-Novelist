#pragma once

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <utility>

namespace recorder::plugin
{
	inline std::string FormKey(std::string_view a_prefix, std::uint32_t a_id, bool a_pad = false)
	{
		constexpr char digits[] = "0123456789ABCDEF";
		char hex[8];
		const auto end = hex + sizeof(hex);
		auto first = end;
		do {
			*--first = digits[a_id & 0xF];
			a_id >>= 4;
		} while (a_id != 0);
		while (a_pad && first != hex) {
			*--first = '0';
		}
		const std::string_view suffix(first, end);
		std::string key;
		key.reserve(a_prefix.size() + 1 + suffix.size());
		key.append(a_prefix).push_back(':');
		key.append(suffix);
		return key;
	}

	// Keys must stay at the same address with the same name for the lifetime of this cache.
	template <std::size_t Capacity>
	class FileKeyCache
	{
		struct Entry
		{
			const void* file;
			std::string prefix;
		};

		static_assert(Capacity > 0);
		static_assert(std::atomic<const Entry*>::is_always_lock_free);

	public:
		~FileKeyCache()
		{
			for (const auto& slot : _slots) {
				delete slot.load(std::memory_order_relaxed);
			}
		}

		// A miss may use a_fallback for the returned view when we cannot cache the prefix.
		template <class ReadPrefix>
		std::string_view Get(const void* a_file, std::string& a_fallback, ReadPrefix a_read)
		{
			const auto address = static_cast<std::uint64_t>(reinterpret_cast<std::uintptr_t>(a_file));
			// Use the high bits of a multiplicative hash to spread aligned file addresses.
			const auto mixed = (address >> 4) * std::uint64_t{ 0x9E3779B97F4A7C15 };
			auto index = static_cast<std::size_t>((mixed >> 32) % Capacity);
			std::unique_ptr<Entry> pending;
			for (std::size_t visited = 0; visited < Capacity; ++visited) {
				auto& slot = _slots[index];
				auto entry = slot.load(std::memory_order_acquire);
				if (!entry) {
					if (!pending) {
						auto prefix = a_read();
						if (prefix.empty()) {
							return {};
						}
						pending = std::make_unique<Entry>(Entry{ a_file, std::move(prefix) });
					}
					// Slots only go from empty to occupied. A failed CAS yields the published entry
					// at this slot, which must be checked before probing any farther.
					if (slot.compare_exchange_strong(entry, pending.get(), std::memory_order_acq_rel,
							std::memory_order_acquire)) {
						return pending.release()->prefix;
					}
				}
				if (entry->file == a_file) {
					return entry->prefix;
				}
				index = (index + 1) % Capacity;
			}
			a_fallback = pending ? std::move(pending->prefix) : a_read();
			return a_fallback;
		}

	private:
		std::array<std::atomic<const Entry*>, Capacity> _slots{};
	};
}
