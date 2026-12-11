#pragma once

#include "Format.h"

#include <array>
#include <atomic>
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
		explicit EntityCachePoll(Clock::time_point a_now) : _nextExpiry(a_now + std::chrono::seconds(30)) {}

		void ExpirePeriodically(Clock::time_point a_now)
		{
			if (a_now >= _nextExpiry) {
				_nextExpiry = a_now + std::chrono::seconds(30);
				InvalidateEntityCache();
			}
		}

		void ObservePlayerName(const char* a_address, std::string a_name)
		{
			if (_nameAddress != a_address || _name != a_name) {
				_nameAddress = a_address;
				_name = std::move(a_name);
				InvalidateEntityCache();
			}
		}

	private:
		Clock::time_point _nextExpiry;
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

	template <std::size_t Capacity>
	class EntityCache
	{
		static_assert(Capacity > 0);

		struct Entry
		{
			EntityIdentity identity;
			std::string json;
		};

	public:
		const std::string* Find(const EntityIdentity& a_identity) const noexcept
		{
			const auto& slot = _slots[Index(a_identity.form)];
			return slot.identity.form && slot.identity == a_identity ? &slot.json : nullptr;
		}

		void Store(const EntityIdentity& a_identity, std::string_view a_json, bool a_nameCopied, bool a_keyFallback)
		{
			if (a_nameCopied && !a_keyFallback) {
				_slots[Index(a_identity.form)] = { a_identity, std::string(a_json) };
			}
		}

	private:
		static std::size_t Index(const void* a_form) noexcept
		{
			const auto address = static_cast<std::uint64_t>(reinterpret_cast<std::uintptr_t>(a_form));
			const auto mixed = (address >> 4) * std::uint64_t{ 0x9E3779B97F4A7C15 };
			return static_cast<std::size_t>((mixed >> 32) % Capacity);
		}

		std::array<Entry, Capacity> _slots{};
	};
}
