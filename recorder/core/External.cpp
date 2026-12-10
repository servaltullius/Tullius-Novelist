#include "External.h"
#include "Text.h"

#include <algorithm>
#include <atomic>
#include <charconv>
#include <clocale>
#include <cmath>
#include <cstdlib>
#include <set>
#include <utility>
#include <vector>

namespace recorder
{
	namespace
	{
		class Payload
		{
		public:
			explicit Payload(std::string_view a_text) : _rest(a_text) {}

			std::optional<ExternalRejection> Validate()
			{
				if (!probe::text::IsUtf8(_rest) || !Consume('{')) {
					return ExternalRejection::badJson;
				}
				std::vector<Frame> stack;
				stack.emplace_back(true);
				while (!stack.empty()) {
					auto& frame = stack.back();
					const auto close = frame.object ? '}' : ']';
					if ((frame.step == Step::first || frame.step == Step::separator) && Consume(close)) {
						stack.pop_back();
						continue;
					}
					if (frame.step == Step::separator && !Consume(',')) {
						return ExternalRejection::badJson;
					}
					frame.step = Step::separator;

					std::string key;
					if (frame.object && (!String(key) || !frame.keys.insert(key).second || !Consume(':'))) {
						return ExternalRejection::badJson;
					}
					const auto field = stack.size() == 1 ? Field(key) : -1;
					std::string value;
					auto type = Peek();
					if (type == '[' || type == '{') {
						constexpr std::size_t maxDepth = 32;
						if (stack.size() >= maxDepth) {
							return ExternalRejection::badJson;
						}
						_rest.remove_prefix(1);
						stack.emplace_back(type == '{');
					} else if (type == '"') {
						if (!String(value)) {
							return ExternalRejection::badJson;
						}
					} else if (type == 'n' || type == 't' || type == 'f') {
						const std::string_view literal = type == 'n' ? "null" : type == 't' ? "true" : "false";
						if (!_rest.starts_with(literal)) {
							return ExternalRejection::badJson;
						}
						_rest.remove_prefix(literal.size());
					} else {
						const auto start = _rest;
						if (!Number()) {
							return ExternalRejection::badJson;
						}
						type = '#';
						if (field == 0) {
							value = start.substr(0, start.size() - _rest.size());
						}
					}
					if (field >= 0) {
						CheckField(static_cast<std::size_t>(field), type, value);
					}
				}
				if (Peek() != '\0') {
					return ExternalRejection::badJson;
				}
				if (_badVersion) {
					return ExternalRejection::badVersion;
				}
				if (_badSchema || !_fields[0] || !_fields[1] || !_fields[2] || !_fields[3] || !_fields[4] || !_fields[5]) {
					return ExternalRejection::badSchema;
				}
				return std::nullopt;
			}

		private:
			enum class Step { first, separator };
			struct Frame
			{
				explicit Frame(bool a_object) : object(a_object) {}
				bool object;
				Step step{ Step::first };
				std::set<std::string> keys;
			};

			char Peek()
			{
				constexpr std::string_view whitespace = " \t\r\n";
				const auto pos = _rest.find_first_not_of(whitespace);
				_rest.remove_prefix(pos == std::string_view::npos ? _rest.size() : pos);
				return _rest.empty() ? '\0' : _rest.front();
			}

			bool Consume(char a_char)
			{
				if (Peek() != a_char) {
					return false;
				}
				_rest.remove_prefix(1);
				return true;
			}

			bool Hex4(std::uint32_t& a_value)
			{
				if (_rest.size() < 4) {
					return false;
				}
				const auto* end = _rest.data() + 4;
				const auto parsed = std::from_chars(_rest.data(), end, a_value, 16);
				if (parsed.ec != std::errc{} || parsed.ptr != end) {
					return false;
				}
				_rest.remove_prefix(4);
				return true;
			}

			bool Unicode(std::string& a_value)
			{
				std::uint32_t point;
				if (!Hex4(point) || (point >= 0xdc00 && point <= 0xdfff)) {
					return false;
				}
				if (point >= 0xd800 && point <= 0xdbff) {
					if (!_rest.starts_with("\\u")) {
						return false;
					}
					_rest.remove_prefix(2);
					std::uint32_t low;
					if (!Hex4(low) || low < 0xdc00 || low > 0xdfff) {
						return false;
					}
					point = 0x10000 + ((point - 0xd800) << 10) + low - 0xdc00;
				}
				if (point < 0x80) {
					a_value += static_cast<char>(point);
					return true;
				}
				const auto continuation = [&](unsigned a_shift) {
					a_value += static_cast<char>(0x80 | ((point >> a_shift) & 0x3f));
				};
				if (point < 0x800) {
					a_value += static_cast<char>(0xc0 | (point >> 6));
				} else if (point < 0x10000) {
					a_value += static_cast<char>(0xe0 | (point >> 12));
					continuation(6);
				} else {
					a_value += static_cast<char>(0xf0 | (point >> 18));
					continuation(12);
					continuation(6);
				}
				continuation(0);
				return true;
			}

			bool String(std::string& a_value)
			{
				if (!Consume('"')) {
					return false;
				}
				while (!_rest.empty()) {
					const auto byte = _rest.front();
					_rest.remove_prefix(1);
					if (byte == '"') {
						return true;
					}
					if (static_cast<unsigned char>(byte) < 0x20) {
						return false;
					}
					if (byte != '\\') {
						a_value += byte;
						continue;
					}
					if (_rest.empty()) {
						return false;
					}
					const auto escape = _rest.front();
					_rest.remove_prefix(1);
					if (escape == 'u') {
						if (!Unicode(a_value)) {
							return false;
						}
					} else {
						const auto index = std::string_view("\"\\/bfnrt").find(escape);
						if (index == std::string_view::npos) {
							return false;
						}
						a_value += "\"\\/\b\f\n\r\t"[index];
					}
				}
				return false;
			}

			bool Number()
			{
				const auto start = _rest;
				const auto take = [&](char a_char) {
					if (!_rest.empty() && _rest.front() == a_char) {
						_rest.remove_prefix(1);
						return true;
					}
					return false;
				};
				const auto digits = [&] {
					const auto end = _rest.find_first_not_of("0123456789");
					const auto length = end == std::string_view::npos ? _rest.size() : end;
					_rest.remove_prefix(length);
					return length != 0;
				};
				take('-');
				if (!take('0') && !digits()) {
					return false;
				}
				if (take('.') && !digits()) {
					return false;
				}
				if (take('e') || take('E')) {
					if (!take('+')) {
						take('-');
					}
					if (!digits()) {
						return false;
					}
				}
				// Keep the JSON locale alive through DLL teardown, when sinks may still run.
				static constinit std::atomic<_locale_t> cachedLocale{ nullptr };
				auto locale = cachedLocale.load(std::memory_order_acquire);
				if (!locale) {
					locale = _create_locale(LC_NUMERIC, "C");
					if (!locale) {
						return false;
					}
					_locale_t expected = nullptr;
					if (!cachedLocale.compare_exchange_strong(expected, locale,
						std::memory_order_acq_rel, std::memory_order_acquire)) {
						_free_locale(locale);
						locale = expected;
					}
				}
				// Check the magnitude, allowing underflow to zero.
				const std::string number(start.substr(0, start.size() - _rest.size()));
				return std::isfinite(_strtod_l(number.c_str(), nullptr, locale));
			}

			static int Field(std::string_view a_key)
			{
				constexpr std::array<std::string_view, 7> keys{
					"v", "kind", "occurrenceId", "rating", "certainty", "source", "text"
				};
				const auto it = std::ranges::find(keys, a_key);
				return it == keys.end() ? -1 : static_cast<int>(it - keys.begin());
			}

			// Compare the JSON number to one exactly, without rounding near-one values.
			static bool VersionOne(std::string_view a_value)
			{
				const auto exponentStart = a_value.find_first_of("eE");
				const auto mantissa = a_value.substr(0, exponentStart);
				const auto one = mantissa.find_first_not_of("0.");
				if (one == std::string_view::npos || mantissa[one] != '1' ||
					mantissa.find_first_not_of("0.", one + 1) != std::string_view::npos) {
					return false;
				}
				const auto dot = mantissa.find('.');
				const auto point = static_cast<int>(dot == std::string_view::npos ? mantissa.size() : dot);
				const auto digit = static_cast<int>(one);
				const auto neededExponent = digit - point + (digit < point ? 1 : 0);
				if (exponentStart == std::string_view::npos) {
					return neededExponent == 0;
				}
				auto exponentText = a_value.substr(exponentStart + 1);
				if (exponentText.starts_with('+')) {
					exponentText.remove_prefix(1);
				}
				int exponent = 0;
				const auto* end = exponentText.data() + exponentText.size();
				const auto parsed = std::from_chars(exponentText.data(), end, exponent);
				return parsed.ec == std::errc{} && parsed.ptr == end && exponent == neededExponent;
			}

			void CheckField(std::size_t a_field, char a_type, std::string_view a_value)
			{
				_fields[a_field] = true;
				if (a_field == 0) {
					_badVersion = a_type != '#' || !VersionOne(a_value);
					return;
				}
				if (a_type != '"') {
					_badSchema = true;
					return;
				}
				switch (a_field) {
				case 1:
					_badSchema |= a_value != "intimate" && a_value != "defeat" && a_value != "custom";
					break;
				case 2:
				case 5:
					_badSchema |= a_value.empty();
					break;
				case 3:
					_badSchema |= a_value != "general" && a_value != "adult";
					break;
				case 4:
					_badSchema |= a_value != "fact" && a_value != "estimate";
					break;
				case 6: {
					std::size_t points = 0;
					for (std::size_t pos = 0; pos < a_value.size(); ++points) {
						pos += probe::text::Utf8SequenceLength(a_value, pos);
					}
					_badSchema |= points > 200;
					break;
				}
				}
			}

			std::string_view _rest;
			std::array<bool, 7> _fields{};
			bool _badVersion{};
			bool _badSchema{};
		};
	}

	void RecordExternal(Recorder& a_recorder, std::uint64_t a_epoch, double a_gameDays,
		float a_version, const char* a_text)
	{
		constexpr std::size_t maxBytes = 4096;
		const auto reject = [&](ExternalRejection a_rejection) {
			a_recorder.Counts().externalRejected[static_cast<std::size_t>(a_rejection)].fetch_add(1);
		};
		if (a_version != 1.0f) {
			reject(ExternalRejection::badVersion);
			return;
		}
		std::string json;
		const auto read = probe::text::CopyCString(a_text, maxBytes + 1, json);
		if (read == probe::text::Read::tooLong || json.size() > maxBytes) {
			a_recorder.RecordGap(a_epoch, Kind::external, GapReason::oversize);
			reject(ExternalRejection::oversize);
		} else if (read != probe::text::Read::ok) {
			reject(ExternalRejection::badJson);
		} else if (const auto rejection = Payload(json).Validate()) {
			reject(*rejection);
		} else {
			// Raw line breaks in a valid input can occur only between JSON tokens.
			std::ranges::replace(json, '\r', ' ');
			std::ranges::replace(json, '\n', ' ');
			// Valid JSON allows these Unicode separators only inside strings.
			constexpr std::pair<std::string_view, std::string_view> separators[]{
				{ "\xe2\x80\xa8", R"(\u2028)" }, { "\xe2\x80\xa9", R"(\u2029)" }
			};
			for (const auto& [raw, escaped] : separators) {
				for (auto pos = json.find(raw); pos != std::string::npos; pos = json.find(raw, pos + escaped.size())) {
					json.replace(pos, raw.size(), escaped);
				}
			}
			a_recorder.RecordEvent(a_epoch, { Kind::external, Class::critical, a_gameDays, std::move(json) });
		}
	}
}
