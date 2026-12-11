#include "FormCheck.h"
#include "LifeRules.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <iostream>
#include <limits>
#include <stdexcept>

namespace
{
	using namespace recorder;
	using namespace recorder::life;
	using namespace std::chrono_literals;

	void Require(bool a_condition, const char* a_message)
	{
		if (!a_condition) {
			throw std::runtime_error(a_message);
		}
	}

	enum class FormType { reference, actorCharacter, placedHazard, container };
	struct Reference;

	struct Form
	{
		explicit Form(FormType a_type) : type(a_type) {}
		virtual ~Form() = default;
		virtual const Reference* AsReference() const { return nullptr; }
		bool Is(FormType a_type) const { return type == a_type; }
		FormType type;
	};

	struct Reference : Form
	{
		static constexpr auto FORMTYPE = FormType::reference;
		explicit Reference(FormType a_type = FORMTYPE) : Form(a_type) {}
		const Reference* AsReference() const override { return this; }

		template <class T>
		const T* As() const { return dynamic_cast<const T*>(this); }
	};

	struct Actor : Reference
	{
		explicit Actor(bool a_teammate) : Reference(FormType::actorCharacter), teammate(a_teammate) {}
		bool IsPlayerTeammate() const { return teammate; }
		bool teammate;
	};

	void EquipCandidate()
	{
		const Actor player(false);
		const Actor newcomer(true);
		const Actor enemy(false);
		const Reference chest;
		const auto candidate = [&](const Reference* a_ref) { return IsEquipCandidate<Actor, Reference>(a_ref, &player); };
		Require(candidate(&newcomer), "U4 equip: a newly seen teammate must reach the settle path");
		Require(candidate(&player) && !candidate(&enemy) && !candidate(&chest) && !candidate(nullptr),
			"U4 equip: the fast filter must admit the player and skip unrelated references");
		std::cout << "U4 equip discovery: player and newly seen teammate reach PlayerSide, unrelated references skipped\n";
	}

	void EquipAndResources()
	{
		Require(ConsumableKind(false, false) == "potion", "U4 consume: potion misclassified");
		Require(ConsumableKind(true, false) == "food", "U4 consume: food misclassified");
		Require(ConsumableKind(false, true) == "poison", "U4 consume: poison misclassified");

		Require(ResourceRatio(75.0f, 150.0f) == 0.5, "U4 consume: incorrect health ratio");
		Require(ResourceRatio(50.0f, 200.0f) == 0.25, "U4 consume: incorrect magicka ratio");
		Require(ResourceRatio(30.0f, 120.0f) == 0.25, "U4 consume: incorrect stamina ratio");
		Require(ResourceRatio(125.0f, 100.0f) == 1.25 && ResourceRatio(0.0f, 100.0f) == 0.0,
			"U4 consume: ratios must preserve the observed values");
		Require(std::isnan(ResourceRatio(100.0f, 0.0f)) && std::isnan(ResourceRatio(100.0f, -1.0f)) &&
			std::isnan(ResourceRatio(std::numeric_limits<float>::infinity(), 100.0f)),
			"U4 consume: invalid resources must serialize as null");

		for (const bool equipped : { false, true }) {
			for (const auto item : { EquipItem::weapon, EquipItem::shield, EquipItem::arrow }) {
				constexpr std::uint32_t gearId = 0x12EB7;
				const auto peace = ClassifyEquip(item, gearId, equipped, false);
				Require(peace.settle && !peace.combat && !peace.consume,
					"U4 equip: out-of-combat gear must only schedule the settle");
				const auto combat = ClassifyEquip(item, gearId, equipped, true);
				Require(combat.settle && combat.combat && !combat.consume,
					"U4 equip: combat gear must record both equip and unequip");
			}
			const auto book = ClassifyEquip(EquipItem::book, 0, equipped, true);
			Require(!book.settle && !book.combat && !book.consume, "U4 equip: books must be excluded");
			const auto alchemy = ClassifyEquip(EquipItem::alchemy, 0, equipped, true);
			Require(!alchemy.settle && !alchemy.combat && alchemy.consume == equipped,
				"U4 equip: alchemy must record only consumption on equip");
			const auto other = ClassifyEquip(EquipItem::other, 0, equipped, true);
			Require(other.settle && !other.combat && !other.consume,
				"U4 equip: other changes must only schedule the settle");
		}
		std::cout << "U4 consume and equip: potion, food, poison, three ratios, combat and settle routing OK\n";
	}

	void UnarmedEquip()
	{
		for (const bool equipped : { false, true }) {
			const auto unarmed = ClassifyEquip(EquipItem::weapon, 0x1F4, equipped, true);
			Require(unarmed.settle && !unarmed.combat && !unarmed.consume,
				"U4 equip: Skyrim.esm:1F4 must only schedule the settle");
			Require(ClassifyEquip(EquipItem::weapon, 0x010001F4, equipped, true).combat,
				"U4 equip: a different weapon with the same local ID must still record");
		}
		std::cout << "U4 unarmed: 000001F4 equip and unequip only settle, 010001F4 still records\n";
	}

	void LockFilter()
	{
		int cell = 0;
		int otherCell = 0;
		int world = 0;
		int otherWorld = 0;
		const LockPlace room{ &cell, nullptr, true };
		const LockPlace outside{ &cell, &world, false };
		Require(SameLockSpace(room, room) && WithinLockDistance(1023.0, 0.0, 0.0),
			"U4 lock: a nearby target in the same interior must pass");
		Require(WithinLockDistance(0.0, 0.0, 1024.0), "U4 lock: 1024 units must be included");
		Require(!WithinLockDistance(1024.01, 0.0, 0.0) && !WithinLockDistance(900.0, 800.0, 0.0),
			"U4 lock: a target beyond 1024 units must be rejected");
		Require(!WithinLockDistance(0.0, std::numeric_limits<double>::quiet_NaN(), 0.0),
			"U4 lock: an invalid position must be rejected");
		Require(!SameLockSpace(room, { &otherCell, nullptr, true }), "U4 lock: a different interior must be rejected");
		Require(SameLockSpace(outside, { &otherCell, &world, false }),
			"U4 lock: exterior cells in the same worldspace must pass");
		Require(!SameLockSpace(outside, { &otherCell, &otherWorld, false }),
			"U4 lock: a different worldspace must be rejected");
		Require(!SameLockSpace(room, outside) && !SameLockSpace(outside, room),
			"U4 lock: mixed interiors and exteriors must be rejected");
		Require(!SameLockSpace(room, { nullptr, nullptr, true }) &&
			!SameLockSpace({ &cell, nullptr, false }, { &cell, nullptr, false }),
			"U4 lock: unknown cell or exterior worldspace must be rejected");
		std::cout << "U4 lock: interior, exterior, mixed spaces, missing cells and 1024-unit boundary OK\n";
	}

	void LockValidationOrder()
	{
		struct Position { float x, y, z; };
		const Reference player;
		const Reference door;
		const int cell = 0;
		const auto callsFor = [&](bool a_registered, float a_distance) {
			std::string calls;
			const auto* nearby = NearbyLockTarget(player, &door,
				[&](const Reference* a_ref) {
					calls += 'V';
					return a_registered ? a_ref : nullptr;
				}, [&](const Reference&) {
					calls += 'C';
					return LockPlace{ &cell, nullptr, true };
				}, [&](const Reference& a_ref) {
					calls += 'P';
					return Position{ &a_ref == &door ? a_distance : 0.0f, 0.0f, 0.0f };
				});
			if (nearby) {
				Require(nearby == &door, "U4 lock: a different target was returned");
				calls += 'L';
			}
			return calls;
		};
		Require(callsFor(false, 128.0f) == "V", "U4 lock: an unregistered target must fail before cell or position reads");
		Require(callsFor(true, 1024.0f) == "VCCPPL" && callsFor(true, 1025.0f) == "VCCPP",
			"U4 lock: read the verified target's lock only within range");
		std::cout << "U4 lock validation: rejected target has no reads, verified target reaches lock state only in range\n";
	}

	void MerchantSelection()
	{
		const Actor npc(false);
		const Reference chest;
		const Reference hazard(FormType::placedHazard);
		const Reference unregistered;
		const Form baseContainer(FormType::container);
		const std::array<const Form*, 4> registry{ &npc, &chest, &hazard, &baseContainer };
		const auto live = [&](const void* a_raw) -> const Form* {
			const auto match = std::ranges::find(registry, a_raw);
			return match == registry.end() ? nullptr : *match;
		};
		const auto check = [&](const Form* a_form) { return CheckedReferenceForm(a_form, live); };
		Require(!npc.Is(Reference::FORMTYPE) && check(&npc) == &npc && check(&chest) == &chest &&
			check(&hazard) == &hazard, "U4 reference: NPC, container reference and placed hazard must pass");
		Require(!check(&baseContainer) && !check(&unregistered) && !check(nullptr),
			"U4 reference: a base container, unregistered reference and null must fail");

		struct Case
		{
			std::array<const Form*, 3> candidates;
			const Form* expected;
			std::string_view order;
		};
		const Case cases[]{
			{ { &npc, &chest, &hazard }, &npc, "T" },
			{ { &unregistered, &chest, &npc }, &chest, "TS" },
			{ { &baseContainer, nullptr, &npc }, &npc, "TSL" },
			{ { nullptr, &unregistered, &hazard }, &hazard, "TSL" },
			{ { &unregistered, &baseContainer, nullptr }, nullptr, "TSL" },
			{ { nullptr, nullptr, &unregistered }, nullptr, "TSL" }
		};
		for (const auto& test : cases) {
			std::string calls;
			const auto resolve = [&](std::size_t a_index) {
				return [&, a_index] {
					calls += "TSL"[a_index];
					return test.candidates[a_index];
				};
			};
			Require(FindMerchant(check, resolve(0), resolve(1), resolve(2)) == test.expected && calls == test.order,
				"U4 barter: merchant sources must be queried in order and stop at the first validated reference");
		}
		std::cout << "U4 barter references: NPC, chest and hazard accepted, invalid candidates fall through in order\n";
	}

	void ItemNoise()
	{
		int normalFile = 0;
		int lightFile = 0;
		int otherFile = 0;
		AdapterNames names;
		using enum AdapterRole;
		names[static_cast<std::size_t>(itemNoisePlugins)] = { "Torches.esp", "Noise.esl", "Unloaded.esp" };
		names[static_cast<std::size_t>(hitTagPlugins)] = { "Other.esp", "Torches.esp" };
		const AdapterTable adapters(names,
			[&](std::string_view a_name) -> const void* {
				if (a_name == "Torches.esp") {
					return &normalFile;
				}
				return a_name == "Other.esp" ? &otherFile : nullptr;
			},
			[&](std::string_view a_name) -> const void* { return a_name == "Noise.esl" ? &lightFile : nullptr; });
		Require(MarkItemNoise(&adapters, &normalFile) && MarkItemNoise(&adapters, &normalFile) &&
			MarkItemNoise(&adapters, &lightFile), "U4 item: loaded normal and light origins must set noise");
		Require(!MarkItemNoise(&adapters, nullptr) && !MarkItemNoise(&adapters, &otherFile) &&
			!MarkItemNoise(nullptr, &normalFile), "U4 item: unknown or unrelated origin must omit noise");
		const auto& rows = adapters.Rows(itemNoisePlugins);
		Require(rows.size() == 3 && rows[0].Hits() == 2 && rows[1].Hits() == 1 && rows[2].Hits() == 0 &&
			!rows[2].Loaded().value_or(true) && adapters.Rows(hitTagPlugins)[1].Hits() == 0,
			"U4 item: hits must apply only to the matching loaded ItemNoise row");
		std::cout << "U4 ItemNoise: marks and per-row hits OK\n";
	}

	void StatBaseline()
	{
		Require(SupportsStatBaseline({ 1, 5, 97, 0 }) && SupportsStatBaseline({ 1, 6, 1170, 0 }) &&
			SupportsStatBaseline({ 1, 7, 104, 0 }), "U4 stat: verified runtimes must be supported");
		Require(!SupportsStatBaseline({ 1, 6, 640, 0 }) && !SupportsStatBaseline({ 1, 6, 1170, 1 }),
			"U4 stat: unverified revisions must be excluded");
		Require(!StatTableReady(0, 1) && !StatTableReady(1, 0) && !StatTableReady(1, 2049),
			"U4 stat: array must be ready and within count bounds");
		Require(StatTableReady(1, 1) && StatTableReady(1, 2048), "U4 stat: valid count bounds must be included");

		std::array<StatEntryBytes, 2> entries{};
		const char name[] = "Locations Discovered";
		const auto address = reinterpret_cast<std::uintptr_t>(name);
		constexpr std::int32_t value = -42;
		constexpr std::int32_t decoy = 100;
		std::memcpy(entries[1].data(), &address, sizeof(address));
		std::memcpy(entries[1].data() + 0x08, &decoy, sizeof(decoy));
		std::memcpy(entries[1].data() + 0x10, &value, sizeof(value));
		const auto decoded = DecodeStatEntry(entries[1]);
		Require(!DecodeStatEntry(entries[0]) && decoded && decoded->nameAddress == address && decoded->value == -42,
			"U4 stat: null names and signed values at +0x10 must decode correctly");

		StatBaselineRetry retry;
		using enum StatBaselineStatus;
		Observation observed{ .epoch = 1, .active = true };
		observed.run.bytes[0] = std::byte{ 1 };
		const Clock::time_point start{};
		int calls = 0;
		std::uint8_t ready = 0;
		std::uint32_t count = 10;
		const auto attempt = [&] {
			++calls;
			return StatTableReady(ready, count);
		};
		Require(retry.Poll(observed, true, start, attempt) == pending && calls == 0,
			"U4 stat: must wait for the run baseline");
		observed.baseline = true;
		Require(retry.Poll(observed, true, start + 10s, attempt) == pending && calls == 1,
			"U4 stat: an uninitialized table must stay pending on the first attempt");
		ready = 1;
		Require(retry.Poll(observed, true, start + 11s, attempt) == recorded && calls == 2,
			"U4 stat: a ready table must record on retry");
		++observed.epoch;
		Require(retry.Poll(observed, true, start + 12s, attempt) == recorded && calls == 2,
			"U4 stat: must record only once per run, across epoch changes");

		observed.run.bytes[0] = std::byte{ 2 };
		Require(retry.Poll(observed, false, start, attempt) == unsupportedRuntime && calls == 2,
			"U4 stat: unsupported runtimes must not access the table");
		observed.run.bytes[0] = std::byte{ 3 };
		count = 2049;
		Require(retry.Poll(observed, true, start, attempt) == pending &&
			retry.Poll(observed, true, start + 4999ms, attempt) == pending,
			"U4 stat: an invalid array must stay pending within the retry window");
		Require(retry.Poll(observed, true, start + 5s, attempt) == failed && calls == 5,
			"U4 stat: a persistently invalid array must fail at the timeout");
		count = 10;
		Require(retry.Poll(observed, true, start + 6s, attempt) == failed && calls == 5,
			"U4 stat: a failed run must stop retrying");
		std::cout << "U4 stat baseline: runtime allowlist, array layout, null names, count bounds and retry state OK\n";
	}
}

void TestLife()
{
	EquipCandidate();
	EquipAndResources();
	UnarmedEquip();
	LockFilter();
	LockValidationOrder();
	MerchantSelection();
	ItemNoise();
	StatBaseline();
}
