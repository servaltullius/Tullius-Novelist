#include "Format.h"
#include "Text.h"

#include <algorithm>
#include <bit>
#include <cstring>
#include <format>
#include <system_error>
#include <Windows.h>
#include <bcrypt.h>

namespace recorder
{
	Id::operator bool() const
	{
		return std::ranges::any_of(bytes, [](std::byte a_byte) { return a_byte != std::byte{}; });
	}

	Id NewId()
	{
		Id id;
		const auto status = BCryptGenRandom(nullptr, reinterpret_cast<PUCHAR>(id.bytes.data()),
			static_cast<ULONG>(id.bytes.size()), BCRYPT_USE_SYSTEM_PREFERRED_RNG);
		if (status < 0) {
			throw std::system_error(static_cast<int>(status), std::system_category(), "BCryptGenRandom");
		}
		id.bytes[6] = (id.bytes[6] & std::byte{ 0x0f }) | std::byte{ 0x40 };
		id.bytes[8] = (id.bytes[8] & std::byte{ 0x3f }) | std::byte{ 0x80 };
		return id;
	}

	std::string Hex(Id a_id)
	{
		constexpr std::string_view digits = "0123456789abcdef";
		std::string result(32, '0');
		std::size_t pos = 0;
		for (auto byte : a_id.bytes) {
			const auto value = std::to_integer<unsigned>(byte);
			result[pos++] = digits[value >> 4];
			result[pos++] = digits[value & 0xf];
		}
		return result;
	}

	std::string_view Name(Kind a_kind)
	{
		constexpr std::array names{
			"baseline", "quest.completed", "quest.state", "quest.stage", "quest.objective",
			"location", "discovered", "cleared", "cell", "death", "bleedout", "level", "soul",
			"book", "skill", "spell.learned", "combat", "item", "craft", "party", "rest", "menu",
			"fastTravel", "quest.journal", "quest.instance", "world.time", "weather", "equip.snapshot",
			"player.state", "external",
			"damage", "damage.dot", "crisis", "hit", "parry", "crit", "disarm", "kill", "bowShot",
			"action", "spell.cast", "shout", "effect", "soul.trap", "anim", "anim.actor", "consume",
			"poison.apply", "equip.combat", "barter.merchant", "activate", "lock", "lock.picked",
			"pickpocket", "chest", "furniture", "stat", "stat.baseline"
		};
		static_assert(names.size() == static_cast<std::size_t>(Kind::count));
		return names.at(static_cast<std::size_t>(a_kind));
	}

	std::string_view Name(Start a_start)
	{
		constexpr std::array names{ "load", "newGame", "coc" };
		return names.at(static_cast<std::size_t>(a_start));
	}

	std::string_view Name(Cosave a_cosave)
	{
		constexpr std::array names{ "none", "ok", "unreadable" };
		return names.at(static_cast<std::size_t>(a_cosave));
	}

	std::string_view Name(Reason a_reason)
	{
		constexpr std::array names{ "load", "newGame", "revert" };
		return names.at(static_cast<std::size_t>(a_reason));
	}

	std::string_view Name(Class a_class)
	{
		constexpr std::array names{ "critical", "normal", "low", "detail" };
		return names.at(static_cast<std::size_t>(a_class));
	}

	std::string_view Name(GapReason a_reason)
	{
		constexpr std::array names{ "queue", "budget", "oversize" };
		return names.at(static_cast<std::size_t>(a_reason));
	}

	Record Encode(const Head& a_head)
	{
		static_assert(std::endian::native == std::endian::little);
		Record bytes;
		auto* pos = bytes.data();
		auto put = [&pos](const auto& a_value) {
			std::memcpy(pos, &a_value, sizeof(a_value));
			pos += sizeof(a_value);
		};
		put(a_head.character.bytes);
		put(a_head.point.run.bytes);
		put(a_head.point.cutoff);
		for (const auto& point : a_head.ancestors) {
			put(point.run.bytes);
			put(point.cutoff);
		}
		return bytes;
	}

	Candidate Decode(std::uint32_t a_version, std::span<const std::byte> a_bytes)
	{
		if (a_version != kRecordVersion || a_bytes.size() != kHeadSize) {
			return { Cosave::unreadable, {} };
		}
		Head head;
		const auto* pos = a_bytes.data();
		auto get = [&pos](auto& a_value) {
			std::memcpy(&a_value, pos, sizeof(a_value));
			pos += sizeof(a_value);
		};
		get(head.character.bytes);
		get(head.point.run.bytes);
		get(head.point.cutoff);
		for (auto& point : head.ancestors) {
			get(point.run.bytes);
			get(point.cutoff);
		}
		if (!head.character || !head.point.run) {
			return { Cosave::unreadable, {} };
		}
		return { Cosave::ok, head };
	}

	std::uint32_t Crc32(std::string_view a_text)
	{
		static constexpr auto table = [] {
			std::array<std::uint32_t, 256> result{};
			for (std::uint32_t i = 0; i < result.size(); ++i) {
				auto crc = i;
				for (int bit = 0; bit < 8; ++bit) {
					crc = (crc >> 1) ^ ((crc & 1) ? 0xedb88320u : 0u);
				}
				result[i] = crc;
			}
			return result;
		}();
		std::uint32_t crc = 0xffffffffu;
		for (const auto byte : a_text) {
			crc = (crc >> 8) ^ table[(crc ^ static_cast<unsigned char>(byte)) & 0xff];
		}
		return crc ^ 0xffffffffu;
	}

	std::string Line(std::string a_prefix)
	{
		a_prefix += std::format(",\"crc\":\"{:08x}\"}}\n", Crc32(a_prefix));
		return a_prefix;
	}

	void AppendQuoted(std::string& a_out, std::string_view a_text)
	{
		a_out += '"';
		probe::text::AppendJsonEscape(a_out, a_text);
		a_out += '"';
	}

	std::string Quote(std::string_view a_text)
	{
		return "\"" + probe::text::JsonEscape(a_text) + '"';
	}

	std::string Timestamp(std::chrono::system_clock::time_point a_time)
	{
		return std::format("{:%FT%T}Z", std::chrono::floor<std::chrono::milliseconds>(a_time));
	}

	std::string FileTimestamp(std::chrono::system_clock::time_point a_time)
	{
		return std::format("{:%Y%m%d-%H%M%S}", std::chrono::floor<std::chrono::seconds>(a_time));
	}
}
