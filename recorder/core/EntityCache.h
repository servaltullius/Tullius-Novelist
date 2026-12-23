#pragma once

#include "Format.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <mutex>
#include <optional>
#include <shared_mutex>
#include <string>
#include <utility>

namespace recorder
{
	inline constinit std::atomic_uint64_t g_entityCacheGeneration{};

	inline std::uint64_t EntityCacheGeneration() noexcept
	{
		return g_entityCacheGeneration.load(std::memory_order_acquire);
	}

	inline void InvalidateEntityCache() noexcept
	{
		g_entityCacheGeneration.fetch_add(1, std::memory_order_release);
	}

	// Used by the polling task only. Damage callbacks read just the atomic generation.
	class EntityCachePoll
	{
	public:
		void ObservePlayerName(const char* a_address, std::string a_name)
		{
			if (_nameAddress != a_address || _name != a_name) {
				_nameAddress = a_address;
				_name = std::move(a_name);
				InvalidateEntityCache();
			}
		}

	private:
		const char* _nameAddress{};
		std::string _name;
	};

	struct EntityIdentity
	{
		const void* form{};
		std::uint32_t formId{};
		std::uint32_t actorBaseId{};
		const void* actorBase{};
		const char* name{};
		std::uint64_t generation{};

		bool operator==(const EntityIdentity&) const noexcept = default;
	};

	inline std::string FormatEntity(std::string_view a_key, std::string_view a_name)
	{
		std::string json = R"({"key":)";
		AppendQuoted(json, a_key);
		json += R"(,"name":)";
		AppendQuoted(json, a_name);
		json += '}';
		return json;
	}

	// One table for every thread. Combat events reach the sinks on several job threads, and a table
	// per thread built the same entity once on each of them.
	template <std::size_t Capacity>
	class EntityCache
	{
		static_assert(Capacity > 0);

		struct Entry
		{
			EntityIdentity identity;
			std::string name;
			std::string json;
			Clock::time_point nameRead{};
		};

	public:
		// The identity holds the address of the name, not its bytes, so a rename in place would keep
		// the old JSON. A hit is refused once the bytes were read longer ago than this. The recheck
		// runs faster, so a late worker does not make live entries expire.
		static constexpr std::chrono::seconds maxNameAge{ 30 };
		static constexpr std::chrono::seconds recheckPeriod{ 20 };

		explicit EntityCache(Clock::time_point a_now) : _recheckedUntil(a_now) {}

		bool Append(const EntityIdentity& a_identity, Clock::time_point a_now, std::string& a_out) const
		{
			std::shared_lock lock(_mutex);
			const auto& slot = _slots[Index(a_identity.form)];
			if (!slot.identity.form || slot.identity != a_identity || a_now - slot.nameRead > maxNameAge) {
				return false;
			}
			a_out += slot.json;
			return true;
		}

		// a_nameRead is a time before the name was copied. A thread that copied the name earlier and
		// finished later must not put the old name back over a newer one.
		void Store(const EntityIdentity& a_identity, Clock::time_point a_nameRead, std::string_view a_name,
			std::string_view a_json, bool a_nameCopied, bool a_keyFallback)
		{
			if (a_nameCopied && !a_keyFallback) {
				Entry entry{ a_identity, std::string(a_name), std::string(a_json), a_nameRead };
				std::lock_guard lock(_mutex);
				auto& slot = _slots[Index(a_identity.form)];
				if (slot.identity != a_identity || slot.nameRead <= a_nameRead) {
					std::swap(slot, entry);
				}
			}
		}

		// Read every name again once per period. An entry whose name is unchanged stays valid from
		// a_now on, and the others are dropped.
		// Called by the worker thread only; a_readName returns std::optional<std::string>.
		template <class ReadName>
		void RecheckNames(Clock::time_point a_now, ReadName a_readName)
		{
			constexpr auto step = std::chrono::duration_cast<Clock::duration>(recheckPeriod) / Capacity;
			const auto due = (a_now - _recheckedUntil) / step;
			if (due <= 0) {
				return;
			}
			_recheckedUntil += due * step;
			for (auto left = std::min(static_cast<std::size_t>(due), Capacity); left > 0; --left) {
				auto& slot = _slots[_nextRecheck];
				_nextRecheck = (_nextRecheck + 1) % Capacity;
				const auto [identity, nameRead] = [&] {
					std::shared_lock lock(_mutex);
					return std::pair(slot.identity, slot.nameRead);
				}();
				// A load can start during the pass, so compare with the current generation every time.
				if (!identity.form || identity.generation != EntityCacheGeneration()) {
					continue;
				}
				const std::optional<std::string> name = a_readName(identity.name);
				Entry dropped;
				std::lock_guard lock(_mutex);
				if (slot.identity != identity || slot.nameRead != nameRead) {
					continue;
				}
				if (name && slot.name == *name) {
					slot.nameRead = std::max(nameRead, a_now);
				} else {
					std::swap(slot, dropped);
				}
			}
		}

	private:
		static std::size_t Index(const void* a_form) noexcept
		{
			const auto address = static_cast<std::uint64_t>(reinterpret_cast<std::uintptr_t>(a_form));
			const auto mixed = (address >> 4) * std::uint64_t{ 0x9E3779B97F4A7C15 };
			return static_cast<std::size_t>((mixed >> 32) % Capacity);
		}

		mutable std::shared_mutex _mutex;
		std::array<Entry, Capacity> _slots{};
		Clock::time_point _recheckedUntil;
		std::size_t _nextRecheck{};
	};
}
