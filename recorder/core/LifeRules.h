#pragma once

#include "Recorder.h"

namespace recorder::life
{
	enum class EquipItem { other, book, alchemy, weapon, shield, arrow };

	struct EquipDecision
	{
		bool consume;
		bool settle;
		bool combat;
	};

	template <class Actor, class Reference>
	bool IsEquipCandidate(const Reference* a_ref, const Reference* a_player)
	{
		if (!a_ref || a_ref == a_player) {
			return a_ref != nullptr;
		}
		const auto* actor = a_ref->template As<Actor>();
		return actor && actor->IsPlayerTeammate();
	}

	EquipDecision ClassifyEquip(EquipItem a_item, std::uint32_t a_formId, bool a_equipped,
		bool a_playerInCombat) noexcept;
	std::string_view ConsumableKind(bool a_food, bool a_poison) noexcept;
	double ResourceRatio(float a_current, float a_max) noexcept;

	bool MarkItemNoise(const AdapterTable* a_adapters, const void* a_origin) noexcept;

	// Keep the selected reference alive through serialization and query each source at most once.
	template <class Check, class Target, class Speaker, class LastSpeaker>
	auto FindMerchant(Check a_check, Target a_target, Speaker a_speaker, LastSpeaker a_lastSpeaker)
	{
		if (auto merchant = a_target(); merchant && a_check(merchant)) {
			return merchant;
		}
		if (auto merchant = a_speaker(); merchant && a_check(merchant)) {
			return merchant;
		}
		if (auto merchant = a_lastSpeaker(); merchant && a_check(merchant)) {
			return merchant;
		}
		return decltype(a_target()){};
	}

	struct LockPlace
	{
		const void* cell;
		const void* worldspace;
		bool interior;
	};

	bool SameLockSpace(LockPlace a_player, LockPlace a_target) noexcept;
	bool WithinLockDistance(double a_dx, double a_dy, double a_dz) noexcept;

	template <class Reference, class Check, class Place, class Position>
	const Reference* NearbyLockTarget(const Reference& a_player, const Reference* a_rawTarget,
		Check a_check, Place a_place, Position a_position)
	{
		const auto* target = a_check(a_rawTarget);
		if (!target || !SameLockSpace(a_place(a_player), a_place(*target))) {
			return nullptr;
		}
		const auto from = a_position(a_player);
		const auto to = a_position(*target);
		return WithinLockDistance(static_cast<double>(from.x) - to.x,
			static_cast<double>(from.y) - to.y, static_cast<double>(from.z) - to.z) ? target : nullptr;
	}

	using StatEntryBytes = std::array<std::byte, 0x20>;
	struct StatEntry
	{
		std::uintptr_t nameAddress;
		std::int32_t value;
	};

	bool SupportsStatBaseline(std::array<std::uint16_t, 4> a_runtime) noexcept;
	bool StatTableReady(std::uint8_t a_initialized, std::uint32_t a_count) noexcept;
	std::optional<StatEntry> DecodeStatEntry(const StatEntryBytes& a_bytes) noexcept;

	// Main-thread polls retry a missing table or a rejected submission for five seconds.
	class StatBaselineRetry
	{
	public:
		template <class Record>
		StatBaselineStatus Poll(const Observation& a_observed, bool a_supported, Clock::time_point a_now,
			Record a_record)
		{
			if (!a_observed.active) {
				return _status;
			}
			if (_run != a_observed.run) {
				_run = a_observed.run;
				_firstAttempt.reset();
				_status = StatBaselineStatus::pending;
			}
			if (_status != StatBaselineStatus::pending) {
				return _status;
			}
			if (!a_supported) {
				_status = StatBaselineStatus::unsupportedRuntime;
			} else if (a_observed.baseline) {
				if (!_firstAttempt) {
					_firstAttempt = a_now;
				}
				if (a_record()) {
					_status = StatBaselineStatus::recorded;
				} else if (a_now - *_firstAttempt >= std::chrono::seconds(5)) {
					_status = StatBaselineStatus::failed;
				}
			}
			return _status;
		}

	private:
		Id _run{};
		std::optional<Clock::time_point> _firstAttempt;
		StatBaselineStatus _status{ StatBaselineStatus::pending };
	};
}
