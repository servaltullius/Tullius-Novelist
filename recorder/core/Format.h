#pragma once

#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <string_view>

namespace recorder
{
	using Clock = std::chrono::steady_clock;

	struct Id
	{
		std::array<std::byte, 16> bytes{};
		bool operator==(const Id&) const = default;
		explicit operator bool() const;
	};

	struct Point
	{
		Id run;
		std::uint64_t cutoff{};
		bool operator==(const Point&) const = default;
	};

	struct Head
	{
		Id character;
		Point point;
		std::array<Point, 8> ancestors{};
		bool operator==(const Head&) const = default;
	};

	inline constexpr std::uint32_t kPluginId = 0x544E564C;  // TNVL
	inline constexpr std::uint32_t kRecordType = 0x48454144;  // HEAD
	inline constexpr std::uint32_t kRecordVersion = 1;
	inline constexpr std::size_t kHeadSize = 232;
	using Record = std::array<std::byte, kHeadSize>;

	enum class Cosave { none, ok, unreadable };
	struct Candidate
	{
		Cosave state{};
		Head head;
	};

	enum class Start { load, newGame, coc };
	enum class Reason { load, newGame, revert };
	enum class Class { critical, normal, low, detail };
	enum class GapReason { queue, budget, oversize };

	enum class Kind
	{
		baseline, questCompleted, questState, questStage, questObjective, location, discovered,
		cleared, cell, death, bleedout, level, soul, book, skill, spell, combat, item, craft,
		party, rest, menu, fastTravel, questJournal, questInstance, worldTime, weather,
		equipSnapshot, playerState, external,
		damage, damageDot, crisis, hit, parry, crit, disarm, kill, bowShot, action, spellCast,
		shout, effect, soulTrap, anim, animActor, consume, poisonApply, equipCombat, barterMerchant,
		activate, lock, lockPicked, pickpocket, chest, furniture, stat, statBaseline, count
	};

	Id NewId();
	std::string Hex(Id a_id);
	std::string_view Name(Kind a_kind);
	std::string_view Name(Start a_start);
	std::string_view Name(Cosave a_cosave);
	std::string_view Name(Reason a_reason);
	std::string_view Name(Class a_class);
	std::string_view Name(GapReason a_reason);
	Record Encode(const Head& a_head);
	Candidate Decode(std::uint32_t a_version, std::span<const std::byte> a_bytes);
	std::uint32_t Crc32(std::string_view a_text);
	std::string Line(std::string a_prefix);
	// a_text must not overlap a_out.
	void AppendQuoted(std::string& a_out, std::string_view a_text);
	std::string Quote(std::string_view a_text);
	std::string Timestamp(std::chrono::system_clock::time_point a_time);
	std::string FileTimestamp(std::chrono::system_clock::time_point a_time);
}
