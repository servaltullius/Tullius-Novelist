#include "LifeRules.h"

#include <cmath>
#include <cstring>
#include <limits>

namespace recorder::life
{
	constexpr std::uint32_t kUnarmedWeaponFormId = 0x1F4;  // Skyrim.esm's automatic unarmed weapon.

	EquipDecision ClassifyEquip(EquipItem a_item, std::uint32_t a_formId, bool a_equipped,
		bool a_playerInCombat) noexcept
	{
		switch (a_item) {
		case EquipItem::book:
			return {};
		case EquipItem::alchemy:
			return { .consume = a_equipped };
		case EquipItem::weapon:
		case EquipItem::shield:
		case EquipItem::arrow:
			return { .settle = true, .combat = a_playerInCombat && a_formId != kUnarmedWeaponFormId };
		default:
			return { .settle = true };
		}
	}

	std::string_view ConsumableKind(bool a_food, bool a_poison) noexcept
	{
		if (a_food) {
			return "food";
		}
		return a_poison ? "poison" : "potion";
	}

	double ResourceRatio(float a_current, float a_max) noexcept
	{
		if (!std::isfinite(a_current) || !std::isfinite(a_max) || a_max <= 0.0f) {
			return std::numeric_limits<double>::quiet_NaN();
		}
		return static_cast<double>(a_current) / a_max;
	}

	bool MarkItemNoise(const AdapterTable* a_adapters, const void* a_origin) noexcept
	{
		if (a_adapters) {
			if (const auto* match = a_adapters->FindLoadedPlugin(AdapterRole::itemNoisePlugins, a_origin)) {
				match->CountHit();
				return true;
			}
		}
		return false;
	}

	bool SameLockSpace(LockPlace a_player, LockPlace a_target) noexcept
	{
		if (!a_player.cell || !a_target.cell || a_player.interior != a_target.interior) {
			return false;
		}
		if (a_player.interior) {
			return a_player.cell == a_target.cell;
		}
		return a_player.worldspace && a_player.worldspace == a_target.worldspace;
	}

	bool WithinLockDistance(double a_dx, double a_dy, double a_dz) noexcept
	{
		return a_dx * a_dx + a_dy * a_dy + a_dz * a_dz <= 1024.0 * 1024.0;
	}

	bool SupportsStatBaseline(std::array<std::uint16_t, 4> a_runtime) noexcept
	{
		return a_runtime == std::array<std::uint16_t, 4>{ 1, 5, 97, 0 } ||
		       a_runtime == std::array<std::uint16_t, 4>{ 1, 6, 1170, 0 } ||
		       a_runtime == std::array<std::uint16_t, 4>{ 1, 7, 104, 0 };
	}

	bool StatTableReady(std::uint8_t a_initialized, std::uint32_t a_count) noexcept
	{
		return a_initialized != 0 && a_count >= 1 && a_count <= 2048;
	}

	std::optional<StatEntry> DecodeStatEntry(const StatEntryBytes& a_bytes) noexcept
	{
		StatEntry entry{};
		std::memcpy(&entry.nameAddress, a_bytes.data(), sizeof(entry.nameAddress));
		if (!entry.nameAddress) {
			return {};
		}
		std::memcpy(&entry.value, a_bytes.data() + 0x10, sizeof(entry.value));
		return entry;
	}
}
