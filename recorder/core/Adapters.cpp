#include "Adapters.h"
#include "Format.h"

#include <algorithm>
#include <format>

namespace recorder
{
	std::optional<bool> Adapter::Loaded() const noexcept
	{
		if (_role == AdapterRole::animTags) {
			return std::nullopt;
		}
		return _plugin != nullptr;
	}

	AdapterTable::AdapterTable(const AdapterNames& a_names, const LookupPlugin& a_mod, const LookupPlugin& a_lightMod)
	{
		for (std::size_t i = 0; i < _rows.size(); ++i) {
			const auto role = static_cast<AdapterRole>(i);
			auto& rows = _rows[i];
			for (const auto& name : a_names[i]) {
				// A role's JSON object has one member per distinct name spelling.
				if (std::ranges::any_of(rows, [&](const auto& a_row) { return a_row.Name() == name; })) {
					continue;
				}
				const void* plugin = nullptr;
				if (role != AdapterRole::animTags) {
					plugin = a_mod(name);
					if (!plugin) {
						plugin = a_lightMod(name);
					}
				}
				rows.emplace_back(name, role, plugin);
			}
		}
	}

	const std::deque<Adapter>& AdapterTable::Rows(AdapterRole a_role) const noexcept
	{
		return _rows[static_cast<std::size_t>(a_role)];
	}

	const Adapter* AdapterTable::FindLoadedPlugin(AdapterRole a_role, const void* a_plugin) const noexcept
	{
		if (!a_plugin) {
			return nullptr;
		}
		const auto& rows = Rows(a_role);
		const auto row = std::ranges::find(rows, a_plugin, &Adapter::_plugin);
		return row == rows.end() ? nullptr : &*row;
	}

	const Adapter* AdapterTable::FindAnimTag(std::string_view a_tag) const noexcept
	{
		const auto& rows = Rows(AdapterRole::animTags);
		const auto row = std::ranges::find_if(rows, [&](const auto& a_row) { return MatchesAnimTag(a_row.Name(), a_tag); });
		return row == rows.end() ? nullptr : &*row;
	}

	void AdapterTable::AppendJson(std::string& a_out) const
	{
		a_out += '{';
		for (std::size_t i = 0; i < _rows.size(); ++i) {
			if (i) {
				a_out += ',';
			}
			AppendQuoted(a_out, Name(static_cast<AdapterRole>(i)));
			a_out += ":{";
			const auto& rows = _rows[i];
			for (const auto& row : rows) {
				if (&row != &rows.front()) {
					a_out += ',';
				}
				AppendQuoted(a_out, row.Name());
				const auto loaded = row.Loaded();
				a_out += std::format(R"(:{{"kind":"{}","loaded":{},"hits":{}}})",
					row.Kind(), loaded.has_value() ? (*loaded ? "true" : "false") : "null", row.Hits());
			}
			a_out += '}';
		}
		a_out += '}';
	}
}
