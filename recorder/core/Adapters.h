#pragma once

#include "Settings.h"

#include <atomic>
#include <cstdint>
#include <deque>
#include <functional>
#include <optional>

namespace recorder
{
	class Adapter
	{
	public:
		Adapter(std::string_view a_name, AdapterRole a_role, const void* a_plugin) :
			_name(a_name), _role(a_role), _plugin(a_plugin)
		{}

		std::string_view Name() const noexcept { return _name; }
		std::string_view Kind() const noexcept { return _role == AdapterRole::animTags ? "tag" : "plugin"; }
		std::optional<bool> Loaded() const noexcept;
		std::uint64_t Hits() const noexcept { return _hits.load(std::memory_order_relaxed); }
		void CountHit() const noexcept { _hits.fetch_add(1, std::memory_order_relaxed); }

	private:
		friend class AdapterTable;
		std::string _name;
		AdapterRole _role;
		const void* _plugin;
		static_assert(std::atomic_uint64_t::is_always_lock_free);
		mutable std::atomic_uint64_t _hits{};
	};

	class AdapterTable
	{
	public:
		using LookupPlugin = std::function<const void*(std::string_view)>;
		AdapterTable(const AdapterNames& a_names, const LookupPlugin& a_mod, const LookupPlugin& a_lightMod);

		const std::deque<Adapter>& Rows(AdapterRole a_role) const noexcept;
		// Look up by the handle returned at startup (a TESFile pointer in the game).
		const Adapter* FindLoadedPlugin(AdapterRole a_role, const void* a_plugin) const noexcept;
		const Adapter* FindAnimTag(std::string_view a_tag) const noexcept;
		void AppendJson(std::string& a_out) const;

	private:
		std::array<std::deque<Adapter>, static_cast<std::size_t>(AdapterRole::count)> _rows;
	};
}
