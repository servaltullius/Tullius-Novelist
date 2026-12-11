#pragma once

#include <charconv>
#include <cmath>
#include <string>

namespace recorder::plugin
{
	inline void AppendJsonNumber(std::string& a_json, double a_value)
	{
		if (!std::isfinite(a_value)) {
			a_json += "null";
			return;
		}

		// The shortest representation is at most 24 characters for a double.
		char buffer[32];
		const auto end = std::to_chars(buffer, buffer + sizeof(buffer), a_value).ptr;
		a_json.append(buffer, end);
	}
}
