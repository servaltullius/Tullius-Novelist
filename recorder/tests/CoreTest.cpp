#include "EntityCache.h"
#include "External.h"
#include "AnimState.h"
#include "Timing.h"
#include "../src/FormKey.h"
#include "../src/GameData.Number.h"
#include "../src/PollState.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <barrier>
#include <cmath>
#include <format>
#include <fstream>
#include <iostream>
#include <latch>
#include <limits>
#include <random>
#include <sstream>
#include <stdexcept>
#include <syncstream>
#include <utility>
#include <vector>
#include <Windows.h>

using namespace recorder;
using namespace std::chrono_literals;

void TestDamage(const std::filesystem::path& a_root);
void TestCombat();
void TestAnim();
void TestLife();

namespace recorder
{
	struct RecorderTestAccess
	{
		static std::unique_lock<std::mutex> Lock(Recorder& a_recorder)
		{
			return std::unique_lock(a_recorder._mutex);
		}

		static std::size_t QueueBytes(Recorder& a_recorder)
		{
			const auto lock = Lock(a_recorder);
			return a_recorder._queuedBytes;
		}

		static constexpr std::size_t GapQueueBytes()
		{
			return Recorder::kItemBytes + sizeof(Recorder::Gap);
		}

		static std::size_t EventQueueBytes(const std::string& a_body)
		{
			return Recorder::kItemBytes + a_body.capacity() + 1;
		}
	};
}

namespace
{
	void Require(bool a_ok, const char* a_message)
	{
		if (!a_ok) {
			throw std::runtime_error(a_message);
		}
	}

	std::optional<std::uint64_t> EventAt(Recorder& a_recorder, unsigned a_number,
		Class a_priority = Class::critical, std::size_t a_payload = 0, Kind a_kind = Kind::level)
	{
		const auto observed = a_recorder.Observe();
		auto body = a_payload ? std::format(R"({{"value":{},"padding":"{}"}})",
			a_number, std::string(a_payload, 'x')) : std::format(R"({{"value":{}}})", a_number);
		return a_recorder.RecordEvent(observed.epoch, { a_kind, a_priority, 3.5, std::move(body) },
			observed.baselinePhase);
	}

	std::optional<Head> Save(Recorder& a_recorder, bool a_ok = true)
	{
		std::optional<Head> head;
		a_recorder.Save([&](const Record& a_record) {
			auto candidate = Decode(kRecordVersion, a_record);
			Require(candidate.state == Cosave::ok, "invalid co-save capture");
			head = candidate.head;
			return a_ok;
		});
		return head;
	}

	std::string PointText(const Point& a_point)
	{
		return std::format("{}:{}", Hex(a_point.run), a_point.cutoff);
	}

	std::string RunText(const std::filesystem::path& a_root, Id a_run)
	{
		const auto suffix = Hex(a_run) + ".jsonl";
		for (const auto& entry : std::filesystem::recursive_directory_iterator(a_root / "runs")) {
			if (entry.path().filename().string().ends_with(suffix)) {
				std::ifstream input(entry.path(), std::ios::binary);
				return { std::istreambuf_iterator<char>(input), {} };
			}
		}
		throw std::runtime_error("run file missing");
	}

	bool Contains(std::string_view a_text, std::string_view a_part)
	{
		return a_text.find(a_part) != std::string_view::npos;
	}

	void WaitForEmptyQueue(Recorder& a_recorder, Clock::time_point a_deadline, std::string_view a_case)
	{
		while (RecorderTestAccess::QueueBytes(a_recorder) != 0) {
			if (Clock::now() >= a_deadline) {
				break;
			}
			std::this_thread::sleep_for(1ms);
		}
		if (Clock::now() >= a_deadline) {
			throw std::runtime_error(std::format("{}: writer missed the drain deadline", a_case));
		}
	}

	void WriterPollsForEvents(const std::filesystem::path& a_root)
	{
		Recorder recorder({ .root = a_root, .runtime = "test" });
		recorder.NewGame();
		const auto run = recorder.Observe().run;
		WaitForEmptyQueue(recorder, Clock::now() + 5s, "default writer startup");
		std::this_thread::sleep_for(100ms);

		const auto started = Clock::now();
		Require(EventAt(recorder, 1, Class::normal) == 1, "writer polling test event was rejected");
		WaitForEmptyQueue(recorder, started + 350ms, "default writer polling");
		Require(Contains(RunText(a_root, run), R"("k":"ev","seq":1,)"), "default writer did not write the ordinary event");
		std::cout << std::format("writer default 50ms polling: ordinary event written in {:.1f} ms (allowance 350 ms)\n",
			std::chrono::duration<double, std::milli>(Clock::now() - started).count());
	}

	void WriterNotifications(const std::filesystem::path& a_root)
	{
		constexpr auto writerWait = 2s;
		constexpr auto quietTime = 200ms;
		constexpr auto promptTime = 750ms;
		constexpr auto standardQueue = 16u * 1024;
		constexpr auto firstEvent = R"("k":"ev","seq":1,)";
		const auto test = [&](const char* a_case, std::size_t a_queueBytes, auto a_exercise) {
			const auto root = a_root / std::format("writer-{}", a_case);
			auto recorder = std::make_unique<Recorder>(Options{ .root = root, .queueBytes = a_queueBytes,
				.runtime = "test", .writerWait = writerWait });
			recorder->NewGame();
			WaitForEmptyQueue(*recorder, Clock::now() + 5s, "writer notification startup");
			// Give the writer time to enter its empty-queue wait after writing the header.
			std::this_thread::sleep_for(100ms);
			a_exercise(recorder, root, recorder->Observe().run);
		};
		const auto prompt = [&](const auto& a_recorder, const auto& a_store, Id a_run, std::string_view a_row,
			Clock::time_point a_started, const char* a_case) {
			if (a_recorder) {
				WaitForEmptyQueue(*a_recorder, a_started + promptTime, a_case);
			}
			const auto elapsed = Clock::now() - a_started;
			if (elapsed >= promptTime || !Contains(RunText(a_store, a_run), a_row)) {
				throw std::runtime_error(std::format("{}: writer did not promptly write the expected row", a_case));
			}
			std::cout << std::format("writer {}: written in {:.1f} ms (limit 750 ms, wait 2 s)\n",
				a_case, std::chrono::duration<double, std::milli>(elapsed).count());
		};

		test("quiet", standardQueue, [&](auto& a_recorder, const auto& a_store, Id a_run) {
			const auto epoch = a_recorder->Observe().epoch;
			const auto started = Clock::now();
			Require(EventAt(*a_recorder, 1, Class::normal) == 1, "ordinary event was rejected");
			Require(EventAt(*a_recorder, 2, Class::detail) == 2, "detail event was rejected");
			a_recorder->RecordGap(epoch, Kind::level, GapReason::budget);
			a_recorder->RecordGap(epoch, Kind::level, GapReason::oversize); // Enqueues the budget gap.
			std::this_thread::sleep_for(quietTime);
			const auto before = RunText(a_store, a_run);
			Require(!Contains(before, R"("k":"ev")") && !Contains(before, R"("k":"gap")"),
				"ordinary event, detail event, or gap woke the writer");
			WaitForEmptyQueue(*a_recorder, started + 4s, "ordinary/detail/gap polling");
			const auto after = RunText(a_store, a_run);
			Require(Contains(after, firstEvent) && Contains(after, R"("k":"ev","seq":2,)") &&
				Contains(after, R"("k":"gap","first":3,)"), "writer poll did not write ordinary/detail events and gap");
			std::cout << "writer ordinary/detail/gap: absent after 200 ms, written by polling with wait 2 s\n";
		});
		test("critical", standardQueue, [&](auto& a_recorder, const auto& a_store, Id a_run) {
			const auto started = Clock::now();
			Require(EventAt(*a_recorder, 1, Class::critical) == 1, "critical event was rejected");
			prompt(a_recorder, a_store, a_run, firstEvent, started, "critical");
		});
		test("queue-rejection", standardQueue, [&](auto& a_recorder, const auto& a_store, Id a_run) {
			Require(EventAt(*a_recorder, 1, Class::normal) == 1, "queue rejection test could not enqueue a small event");
			std::this_thread::sleep_for(quietTime);
			Require(!Contains(RunText(a_store, a_run), firstEvent), "event drained before queue rejection");
			const auto started = Clock::now();
			Require(!EventAt(*a_recorder, 2, Class::detail, standardQueue), "event over the queue limit was accepted");
			prompt(a_recorder, a_store, a_run, firstEvent, started, "queue-rejection backlog");
			const auto save = Save(*a_recorder);
			Require(save && save->point.cutoff == 2, "queue rejection did not advance the cutoff");
			WaitForEmptyQueue(*a_recorder, Clock::now() + 5s, "queue rejection gap at save");
			Require(Contains(RunText(a_store, a_run), R"("k":"gap","first":2,"last":2,"n":{"level":1},"reason":"queue")"),
				"queue rejection was not written as a queue gap at save");
			std::cout << "writer queue-rejection: queue gap for seq 2 written at save\n";
		});
		for (const bool below : { true, false }) {
			auto body = std::format(R"({{"value":1,"padding":"{}"}})", std::string(16'000, 'x'));
			const auto cost = RecorderTestAccess::EventQueueBytes(body);
			test(below ? "below-quarter" : "quarter", 4 * (cost + below),
				[&](auto& a_recorder, const auto& a_store, Id a_run) {
					const auto epoch = a_recorder->Observe().epoch;
					const auto started = Clock::now();
					Require(a_recorder->RecordEvent(epoch, { Kind::level, Class::normal, 0, std::move(body) }) == 1,
						"queue threshold event was rejected");
					if (below) {
						std::this_thread::sleep_for(quietTime);
						Require(RecorderTestAccess::QueueBytes(*a_recorder) == cost &&
							!Contains(RunText(a_store, a_run), firstEvent), "threshold - 1 woke the writer");
						std::cout << std::format("writer threshold - 1: {} bytes queued, absent after 200 ms\n", cost);
					} else {
						prompt(a_recorder, a_store, a_run, firstEvent, started, "threshold (25%)");
					}
				});
		}
		test("save", standardQueue, [&](auto& a_recorder, const auto& a_store, Id a_run) {
			Require(EventAt(*a_recorder, 1, Class::normal) == 1, "save test event was rejected");
			const auto started = Clock::now();
			Require(Save(*a_recorder).has_value(), "save test did not capture a cutoff");
			prompt(a_recorder, a_store, a_run, R"("k":"save","cutoff":1,)", started, "save");
		});
		test("new-game", standardQueue, [&](auto& a_recorder, const auto& a_store, Id a_run) {
			const auto started = Clock::now();
			a_recorder->NewGame();
			const auto next = a_recorder->Observe().run;
			Require(next != a_run, "new game did not start a different run");
			prompt(a_recorder, a_store, next, R"("by":"newGame")", started, "new game");
		});
		test("load", standardQueue, [&](auto& a_recorder, const auto& a_store, Id a_run) {
			a_recorder->PreLoad();
			const auto started = Clock::now();
			a_recorder->PostLoad(true);
			const auto next = a_recorder->Observe().run;
			Require(next != a_run, "load did not start a different run");
			prompt(a_recorder, a_store, next, R"("by":"load")", started, "load");
		});
		test("revert-coc", standardQueue, [&](auto& a_recorder, const auto& a_store, Id a_run) {
			const auto started = Clock::now();
			a_recorder->Revert();
			prompt(a_recorder, a_store, a_run, R"("k":"end","reason":"revert")", started, "Revert");
			std::this_thread::sleep_for(100ms);
			const auto coc = Clock::now();
			Require(a_recorder->World(a_recorder->Observe().epoch, false, false), "coc did not start a run");
			prompt(a_recorder, a_store, a_recorder->Observe().run, R"("by":"coc")", coc, "coc");
		});
		test("shutdown", standardQueue, [&](auto& a_recorder, const auto& a_store, Id a_run) {
			Require(EventAt(*a_recorder, 1, Class::normal) == 1, "shutdown test event was rejected");
			const auto started = Clock::now();
			a_recorder.reset();
			prompt(a_recorder, a_store, a_run, firstEvent, started, "shutdown");
		});
	}

	void NumberMatchesFormat()
	{
		const auto verify = [](double a_value) {
			const auto expected = std::isfinite(a_value) ? std::format("{}", a_value) : "null";
			std::string json = R"({"number":)";
			plugin::AppendJsonNumber(json, a_value);
			Require(json == R"({"number":)" + expected, "JSON number bytes differ from the previous formatter");
		};
		using Limits = std::numeric_limits<double>;
		constexpr std::array values{ 0.0, -0.0, 42.0, -42.0, -76.125, 0.1, static_cast<double>(0.1f),
			9007199254740991.0, 1e-300, -1e300, Limits::denorm_min(), Limits::min(), Limits::max(), -Limits::max(),
			Limits::quiet_NaN(), Limits::infinity(), -Limits::infinity() };
		constexpr std::array boundaries{ 1e-5, 1e-4, 1e-3, 1e4, 1e5, 1e6 };
		for (const auto value : values) {
			verify(value);
		}
		for (const auto boundary : boundaries) {
			verify(std::nextafter(boundary, 0.0));
			verify(boundary);
			verify(std::nextafter(boundary, Limits::infinity()));
		}
		std::cout << std::format("JSON number formatting: {} values match the previous bytes, including nonfinite values\n",
			values.size() + 3 * boundaries.size());
	}

	void SettingsParsing()
	{
		constexpr std::string_view general =
			"[General]\r\nEnabled=0\r\nStorePath=\"store path\"\r\nQueueKB=128\r\nDetailPerSec=4\r\n";
		constexpr std::string_view newSections = "[Hooks]\nDamageHook=0\nBigHitPct=1\n"
			"[Adapters]\nEnabled=1\nQueueKB=512\nStorePath=ignored\nDetailPerSec=0\n";
		for (const auto& ini : { std::string("\xef\xbb\xbf") + std::string(general) + std::string(newSections),
			std::string(newSections) + std::string(general) }) {
			const auto settings = ParseSettings(ini);
			Require(!settings.enabled && settings.store == "store path" && !settings.invalidStorePath &&
				settings.queueBytes == 256 * 1024 && settings.detailPerSec == 20, "General parsing changed with new sections");
			Require(!settings.hooks.damageHook && settings.hooks.bigHitPct == 1 && settings.warnings.empty(),
				"valid Hooks values were not accepted");
		}
		const auto generalEdges = ParseSettings("[General]\nEnabled=\nStorePath=\xff\nQueueKB=abc\nDetailPerSec=0\n");
		Require(generalEdges.enabled && generalEdges.store.empty() && generalEdges.invalidStorePath &&
			generalEdges.queueBytes == 4096 * 1024 && generalEdges.detailPerSec == 0, "General fallback behavior changed");

		const AdapterNames expectedDefaults{{
			{ "ParryAll.esp" },
			{ "ProjectBroHesThere.esp", "ParagonPerks.esp", "CalamityAffixes.esp", "DynamicBlockHit.esp" },
			{ "HeightSizeFix.esp" },
			{ "hideQuestItems.esp", "buy and sell torches.esp" },
			{ "TKDR_DodgeStart", "TKDR_IframeEnd", "TKDR_DodgeEnd", "TkDodgeStop",
				"MSL_SmallStaggerInitiateOpen", "MSL_MediumStaggerInitiateOpen", "MSL_LargeStaggerInitiateOpen",
				"MSL_LargestStaggerInitiateOpen", "MSL_SmallStaggerTriggerOpen", "MSL_MediumStaggerTriggerOpen",
				"MSL_LargeStaggerTriggerOpen", "MSL_LargestStaggerTriggerOpen", "MSL_RecovWinOpen", "MSL_RecovWinClose",
				"staggerStop", "blockStartOut", "blockStop", "SBF_BlockStart", "SBF_BlockStop", "Maxsu_BlockHitWinOpen",
				"MCO_AttackInitiate", "SBF_NormalAttackStart", "SBF_PowerAttackStart", "SBF_BowAttackStart",
				"SBF_BashStart", "SBF_BashStop", "weaponSwing", "preHitFrame", "HitFrame", "bowDrawStart", "BowDrawn",
				"BowRelease", "arrowRelease", "SkyParkour_Start", "SkyParkour_Stop" }
		}};
		for (const auto ini : { "", "[Hooks]\nDamageHook= \t\nBigHitPct=\n[Adapters]\nParryPlugin=\n"
			"HitTagPlugins=\nEffectIgnorePlugins=\nItemNoisePlugins=\nAnimTags=\n" }) {
			const auto settings = ParseSettings(ini);
			Require(settings.hooks.damageHook && settings.hooks.bigHitPct == 0.25 && settings.warnings.empty(),
				"missing or blank Hooks values did not use defaults");
			Require(settings.adapters == expectedDefaults, "missing or blank Adapters values did not use defaults");
		}

		for (const auto value : { "abc", "0", "1.5", "-1", "0.25tail", "nan", "inf" }) {
			const auto settings = ParseSettings(std::format("[Hooks]\nDamageHook=2\nBigHitPct={}\n", value));
			Require(settings.hooks.damageHook && settings.hooks.bigHitPct == 0.25 && settings.warnings.size() == 2 &&
				Contains(settings.warnings[0], "DamageHook \"2\" (expected 0 or 1)") &&
				Contains(settings.warnings[1], std::format("BigHitPct \"{}\" (expected a number in (0, 1])", value)),
				"invalid Hooks values did not fall back with a key and reason");
		}
		const std::string prefix(63, 'x');
		const auto longValue = prefix + "\xea\xb0\x80" + std::string(200, 'y');
		const auto bounded = ParseSettings(std::format("[Hooks]\nDamageHook={}\nBigHitPct=Z:\\private\\settings\n", longValue));
		Require(bounded.warnings == std::vector<std::string>{
			std::format("Ignoring DamageHook \"{}\" [266 bytes] (expected 0 or 1)", prefix),
			"Ignoring BigHitPct \"<path omitted>\" (expected a number in (0, 1])" },
			"logged settings warnings exposed a path or did not truncate on a UTF-8 boundary");
		std::cout << "settings log: 266-byte value truncated at a 63-byte UTF-8 boundary, path omitted\n";

		for (const auto value : { "a.esp,b.esp", "a*.esp" }) {
			const auto settings = ParseSettings(std::format("[Adapters]\nParryPlugin={}\n", value));
			Require(settings.adapters == expectedDefaults && settings.warnings.size() == 1 &&
				Contains(settings.warnings[0], "ParryPlugin") && Contains(settings.warnings[0], "comma or wildcard"),
				"invalid ParryPlugin did not fall back with a key and reason");
		}
		const auto invalidUtf8 = ParseSettings("[Adapters]\nParryPlugin=Broken\xff.esp\nHitTagPlugins=A\xff.esp,Keep.esp\n"
			"EffectIgnorePlugins=\xc0\xaf\nItemNoisePlugins=\xed\xa0\x80\nAnimTags=Keep,\xf4\x90\x80\x80\n");
		const AdapterNames expectedUtf8{{ { "ParryAll.esp" }, { "Keep.esp" }, {}, {}, { "Keep" } }};
		Require(invalidUtf8.adapters == expectedUtf8 && invalidUtf8.warnings.size() == expectedUtf8.size(),
			"invalid UTF-8 was kept or valid entries in the same list were lost");
		for (std::size_t i = 0; i < invalidUtf8.warnings.size(); ++i) {
			Require(Contains(invalidUtf8.warnings[i], Name(static_cast<AdapterRole>(i))) &&
				Contains(invalidUtf8.warnings[i], "expected valid UTF-8"), "invalid UTF-8 warning lacks key or reason");
		}
		std::cout << "settings adapters: invalid UTF-8 rejected in all roles, ParryPlugin falls back\n";

		const auto settings = ParseSettings("[Hooks]\nBigHitPct=0.125\n[Adapters]\nParryPlugin= Custom.esp\n"
			"HitTagPlugins= , A.esp , a*.esp, , B.esl ,\nEffectIgnorePlugins= bad*.esp\n"
			"ItemNoisePlugins= *, a name.esp\nAnimTags= TkDodgeStop, , MSL_*, X**, A*B, *Tail, *,\n");
		const AdapterNames expectedCustom{{
			{ "Custom.esp" }, { "A.esp", "B.esl" }, {}, { "a name.esp" }, { "TkDodgeStop", "MSL_*" }
		}};
		Require(settings.hooks.bigHitPct == 0.125 && settings.adapters == expectedCustom && settings.warnings.size() == 7,
			"list blanks, whitespace or invalid entries were not handled separately");
		for (std::size_t i = 0; i < 3; ++i) {
			Require(Contains(settings.warnings[i], Name(static_cast<AdapterRole>(i + 1))) &&
				Contains(settings.warnings[i], "invalid in plugin names"), "invalid plugin list entry warning lacks key or reason");
		}
		for (std::size_t i = 3; i < settings.warnings.size(); ++i) {
			Require(Contains(settings.warnings[i], "AnimTags") && Contains(settings.warnings[i], "one wildcard"),
				"invalid animation pattern warning lacks key or reason");
		}
		Require(MatchesAnimTag("TkDodgeStop", "tkdodgeSTOP") && !MatchesAnimTag("TkDodgeStop", "TkDodgeStop2") &&
			MatchesAnimTag("MSL_*", "msl_Trigger") && MatchesAnimTag("MSL_*", "msl_") &&
			!MatchesAnimTag("MSL_*", "MSL") && !MatchesAnimTag("MSL_*", "xMSL_Trigger") &&
			!MatchesAnimTag("*", "anything") && !MatchesAnimTag("A*B", "A*B") &&
			!MatchesAnimTag("\xc3\x84", "\xc3\xa4"), "animation tag matching changed exact, prefix or ASCII rules");
		std::cout << "settings: General order and fallbacks, Hooks validation, adapter defaults, CSV and ASCII tag patterns\n";
	}

	std::string ReadHealth(const std::filesystem::path& a_store)
	{
		std::ifstream file(a_store / "health.json", std::ios::binary);
		Require(static_cast<bool>(file), "could not open health.json");
		return { std::istreambuf_iterator<char>(file), {} };
	}

	void AdapterDiagnostics(const std::filesystem::path& a_root)
	{
		struct Plugin { const char* name; };
		const Plugin full[] = { { "Loaded.esp" } };
		const Plugin light[] = { { "LightFlagged.esp" } };
		const Plugin unloaded{ "Unloaded.esp" };
		const auto lookup = [](std::span<const Plugin> a_files, std::string_view a_name) -> const void* {
			for (const auto& plugin : a_files) {
				// TESDataHandler's loaded full and light lists both check length, then _strnicmp.
				if (a_name.size() == std::char_traits<char>::length(plugin.name) &&
					_strnicmp(plugin.name, a_name.data(), a_name.size()) == 0) {
					return &plugin;
				}
			}
			return nullptr;
		};
		const auto settings = ParseSettings("[Adapters]\nParryPlugin=LoAdEd.EsP\n"
			"HitTagPlugins=lightflagged.esp, LIGHTFLAGGED.ESP, Unloaded.esp, Loaded, LoAdEd.EsP, loaded.esp, LoAdEd.EsP\n"
			"EffectIgnorePlugins=,,,\nItemNoisePlugins=,,\n"
			"AnimTags=Exact, eXACT, Exact*, MSL_*, msl_Trigger, MsL_Trigger*, msl_*, quote\"tag, Tag\xff, Tag\xef\xbf\xbd\n");
		Require(settings.warnings.size() == 8 && std::ranges::count_if(settings.warnings, [](const auto& a_warning) {
			return Contains(a_warning, "already matched by an earlier entry");
		}) == 7, "overlapping adapter entries were not individually warned");
		const auto before = a_root / "adapters-before";
		{
			Recorder recorder({ .root = before, .runtime = "test" });
			Require(!recorder.Adapters(), "adapter table was visible before publication");
			recorder.NewGame();
		}
		Require(!Contains(ReadHealth(before), "\"adapters\""), "adapters appeared before the table was built");

		const auto after = a_root / "adapters-after";
		{
			unsigned fullLookups = 0;
			unsigned lightLookups = 0;
			Recorder recorder({ .root = after, .runtime = "test" });
			recorder.PublishAdapters(std::make_unique<const AdapterTable>(settings.adapters,
				[&](std::string_view a_name) { ++fullLookups; return lookup(full, a_name); },
				[&](std::string_view a_name) { ++lightLookups; return lookup(light, a_name); }));
			const auto* table = recorder.Adapters();
			Require(table && fullLookups == 5 && lightLookups == 3, "loaded lookup order or distinct rows are wrong");
			const auto* parry = table->FindLoadedPlugin(AdapterRole::parryPlugin, &full[0]);
			const auto* samePlugin = table->FindLoadedPlugin(AdapterRole::hitTagPlugins, &full[0]);
			const auto* lightPlugin = table->FindLoadedPlugin(AdapterRole::hitTagPlugins, &light[0]);
			const auto* tag = table->FindAnimTag("msl_Trigger");
			Require(parry && samePlugin && parry != samePlugin && parry->Name() == "LoAdEd.EsP" &&
				parry->Loaded() == true && samePlugin->Loaded() == true && lightPlugin && lightPlugin->Loaded() == true,
				"full and light plugins or distinct adapter roles were not resolved");
			const auto& hits = table->Rows(AdapterRole::hitTagPlugins);
			Require(hits.size() == 4 && hits[1].Loaded() == false && hits[2].Loaded() == false &&
				!table->FindLoadedPlugin(AdapterRole::hitTagPlugins, &unloaded) &&
				!table->FindLoadedPlugin(AdapterRole::hitTagPlugins, nullptr) &&
				!table->FindLoadedPlugin(AdapterRole::parryPlugin, &light[0]),
				"unloaded, extensionless or other-role plugin entered the filter");
			const auto* exact = table->FindAnimTag("EXACT");
			const auto* extension = table->FindAnimTag("ExactExtension");
			Require(tag && tag->Name() == "MSL_*" && !tag->Loaded() && exact && exact->Name() == "Exact" &&
				extension && extension->Name() == "Exact*", "tag order, pattern resolution or tag load state is wrong");
			recorder.NewGame();
			constexpr unsigned threadCount = 8;
			constexpr unsigned increments = 10000;
			std::barrier start(threadCount);
			std::array<std::jthread, threadCount> producers;
			for (auto& thread : producers) {
				thread = std::jthread([&] {
					start.arrive_and_wait();
					for (unsigned i = 0; i < increments; ++i) {
						parry->CountHit();
						tag->CountHit();
					}
				});
			}
			for (auto& thread : producers) {
				thread.join();
			}
			lightPlugin->CountHit();
			Require(parry->Hits() == threadCount * increments && tag->Hits() == threadCount * increments &&
				samePlugin->Hits() == 0, "concurrent hits were lost or counted in another role");
		}
		constexpr auto expected =
			R"("adapters":{"ParryPlugin":{"LoAdEd.EsP":{"kind":"plugin","loaded":true,"hits":80000}},)"
			R"("HitTagPlugins":{"lightflagged.esp":{"kind":"plugin","loaded":true,"hits":1},)"
			R"("Unloaded.esp":{"kind":"plugin","loaded":false,"hits":0},"Loaded":{"kind":"plugin","loaded":false,"hits":0},)"
			R"("LoAdEd.EsP":{"kind":"plugin","loaded":true,"hits":0}},"EffectIgnorePlugins":{},"ItemNoisePlugins":{},)"
			R"("AnimTags":{"Exact":{"kind":"tag","loaded":null,"hits":0},"Exact*":{"kind":"tag","loaded":null,"hits":0},)"
			R"("MSL_*":{"kind":"tag","loaded":null,"hits":80000},"quote\"tag":{"kind":"tag","loaded":null,"hits":0},)"
			"\"Tag\xef\xbf\xbd\":{\"kind\":\"tag\",\"loaded\":null,\"hits\":0}}}}\n";
		const auto health = ReadHealth(after);
		Require(health.ends_with(expected), "health.json adapter roles, names, kinds, load states or hits are wrong");
		std::cout << "adapters: full/light/unloaded and extensionless lookups, role isolation, 80000 concurrent hits, health JSON\n";
		std::cout << "adapters: seven same-role overlaps skipped, original UTF-8 key kept once in health.json\n";
	}

	void StatBaselineDiagnostics(const std::filesystem::path& a_root)
	{
		constexpr std::pair<StatBaselineStatus, std::string_view> states[]{
			{ StatBaselineStatus::pending, "pending" }, { StatBaselineStatus::recorded, "recorded" },
			{ StatBaselineStatus::unsupportedRuntime, "unsupportedRuntime" }, { StatBaselineStatus::failed, "failed" }
		};
		for (const auto& [state, name] : states) {
			const auto store = a_root / std::format("stat-baseline-{}", name);
			{
				Recorder recorder({ .root = store, .runtime = "test" });
				recorder.NewGame();
				if (state != StatBaselineStatus::pending) {
					recorder.Counts().statBaseline.store(state);
				}
			}
			Require(Contains(ReadHealth(store), std::format(R"("statBaseline":"{}")", name)),
				"stat baseline status missing or wrong in health.json");
		}
		std::cout << "statBaseline health.json: pending by default, recorded, unsupportedRuntime, failed\n";
	}

	void StatBaselineNewRun(const std::filesystem::path& a_store)
	{
		Recorder recorder({ .root = a_store, .runtime = "test" });
		recorder.NewGame();
		const auto previous = recorder.Observe().run;
		recorder.SetStatBaselineStatus(previous, StatBaselineStatus::recorded);
		Require(Save(recorder).has_value(), "U4 stat: could not save the first run");
		WaitForEmptyQueue(recorder, Clock::now() + 5s, "stat baseline first publication");
		Require(Contains(ReadHealth(a_store), R"("statBaseline":"recorded")"),
			"U4 stat: the first run must publish recorded");

		recorder.NewGame();
		recorder.SetStatBaselineStatus(previous, StatBaselineStatus::failed);
		const auto next = Save(recorder);
		Require(next && next->point.run != previous, "U4 stat: could not save the new run");
		WaitForEmptyQueue(recorder, Clock::now() + 5s, "stat baseline new-run publication");
		Require(Contains(ReadHealth(a_store), R"("statBaseline":"pending")"),
			"U4 stat: the new run must publish pending before its first poll");
		std::cout << "U4 stat baseline: save publishes pending before the new run's first poll, old run updates ignored\n";
	}

	void KindAndMetricNames()
	{
		constexpr std::pair<Kind, std::string_view> kinds[]{
			{ Kind::baseline, "baseline" }, { Kind::questCompleted, "quest.completed" }, { Kind::questState, "quest.state" },
			{ Kind::questStage, "quest.stage" }, { Kind::questObjective, "quest.objective" }, { Kind::location, "location" },
			{ Kind::discovered, "discovered" }, { Kind::cleared, "cleared" }, { Kind::cell, "cell" }, { Kind::death, "death" },
			{ Kind::bleedout, "bleedout" }, { Kind::level, "level" }, { Kind::soul, "soul" }, { Kind::book, "book" },
			{ Kind::skill, "skill" }, { Kind::spell, "spell.learned" }, { Kind::combat, "combat" }, { Kind::item, "item" },
			{ Kind::craft, "craft" }, { Kind::party, "party" }, { Kind::rest, "rest" }, { Kind::menu, "menu" },
			{ Kind::fastTravel, "fastTravel" }, { Kind::questJournal, "quest.journal" }, { Kind::questInstance, "quest.instance" },
			{ Kind::worldTime, "world.time" }, { Kind::weather, "weather" }, { Kind::equipSnapshot, "equip.snapshot" },
			{ Kind::playerState, "player.state" }, { Kind::external, "external" },
			{ Kind::damage, "damage" }, { Kind::damageDot, "damage.dot" }, { Kind::crisis, "crisis" }, { Kind::hit, "hit" },
			{ Kind::parry, "parry" }, { Kind::crit, "crit" }, { Kind::disarm, "disarm" }, { Kind::kill, "kill" },
			{ Kind::bowShot, "bowShot" }, { Kind::action, "action" }, { Kind::spellCast, "spell.cast" },
			{ Kind::shout, "shout" }, { Kind::effect, "effect" }, { Kind::soulTrap, "soul.trap" }, { Kind::anim, "anim" },
			{ Kind::animActor, "anim.actor" }, { Kind::consume, "consume" }, { Kind::poisonApply, "poison.apply" },
			{ Kind::equipCombat, "equip.combat" }, { Kind::barterMerchant, "barter.merchant" }, { Kind::activate, "activate" },
			{ Kind::lock, "lock" }, { Kind::lockPicked, "lock.picked" }, { Kind::pickpocket, "pickpocket" }, { Kind::chest, "chest" },
			{ Kind::furniture, "furniture" }, { Kind::stat, "stat" }, { Kind::statBaseline, "stat.baseline" }
		};
		static_assert(std::size(kinds) == static_cast<std::size_t>(Kind::count));
		for (std::size_t i = 0; i < std::size(kinds); ++i) {
			const auto [kind, name] = kinds[i];
			Require(static_cast<std::size_t>(kind) == i && Name(kind) == name, "Kind number or serialized name changed");
		}
		std::array<std::string_view, static_cast<std::size_t>(Metric::count)> names;
		for (std::size_t i = 0; i < names.size(); ++i) {
			const auto metric = static_cast<Metric>(i);
			names[i] = MetricName(metric);
			Require(!names[i].empty() && names[i] != "load" && names[i] != "revert", "invalid or trace-only metric name");
#if TN_MENU_TRACE
			Require(TraceMetricName(metric) == names[i], "trace and health metric names diverged");
#endif
		}
		std::ranges::sort(names);
		Require(std::ranges::adjacent_find(names) == names.end(), "duplicate metric name");
		std::cout << "event names: 30 existing Kind numbers, 28 new names, " << names.size() << " distinct metrics\n";
	}

	void AnimationMetrics(const std::filesystem::path& a_store)
	{
#if TN_MENU_TRACE
		auto trace = std::make_unique<TraceCapture>(1'000'000);
#endif
		{
			Recorder recorder({ .root = a_store, .runtime = "test" });
			recorder.NewGame();
#if TN_MENU_TRACE
			SetTraceCalls(trace.get());
#endif
			{
				Timing poll(recorder, Metric::poll);
				Timing animPoll(recorder, Metric::animPoll);
			}
			{
				Timing sink(recorder, Metric::anim);
			}
			{
				Timing refresh(recorder, Metric::raceSwitch);
			}
			std::jthread worker([&] {
				Timing drain(recorder, Metric::animDrain);
			});
			worker.join();
#if TN_MENU_TRACE
			SetTraceCalls(nullptr);
#endif
		}
		const auto health = ReadHealth(a_store);
		for (const auto* name : { "anim", "animPoll", "animDrain", "race.switch", "poll" }) {
			Require(Contains(health, std::format(R"("{}":{{"n":1,)", name)), "U3 metric: histogram missing a timing sample");
		}
#if TN_MENU_TRACE
		const auto* poll = trace->rows.Ready(0);
		const auto* animPoll = trace->rows.Ready(1);
		const auto* sink = trace->rows.Ready(2);
		const auto* refresh = trace->rows.Ready(3);
		const auto* drain = trace->rows.Ready(4);
		Require(poll && poll->metric == "poll" && poll->depth == 0 && animPoll && animPoll->metric == "animPoll" &&
			animPoll->depth == 1 && animPoll->tid == poll->tid && sink && sink->metric == "anim" && sink->depth == 0 &&
			refresh && refresh->metric == "race.switch" && refresh->depth == 0 &&
			drain && drain->metric == "animDrain" && drain->depth == 0 && drain->tid != poll->tid,
			"U3 metric: expected nested animPoll, separate sink and race refresh, and background animDrain");
		std::cout << "U3 trace OK: poll > animPoll, separate anim and race.switch rows, animDrain on worker\n";
#endif
		std::cout << "U3 health OK: poll, animPoll, anim, race.switch, animDrain each measured once\n";
	}

	AdapterTable AnimationAdapters()
	{
		AdapterNames names;
		names[static_cast<std::size_t>(AdapterRole::animTags)] = { "weaponSwing" };
		const auto noPlugin = [](std::string_view) -> const void* { return nullptr; };
		return AdapterTable(names, noPlugin, noPlugin);
	}

	void AnimationCaptureLifecycle(const std::filesystem::path& a_store)
	{
		Recorder recorder({ .root = a_store, .runtime = "test" });
		recorder.NewGame();
		anim::Queue queue;
		const auto adapters = AnimationAdapters();
		const auto& adapter = adapters.Rows(AdapterRole::animTags).front();
		const auto capture = [&](std::uint64_t a_epoch) {
			queue.Capture(&adapters, a_epoch, Clock::now(), anim::player, "weaponSwing");
		};
		const auto open = [&](std::uint64_t a_epoch) {
			return queue.Resume(a_epoch, [&] {
				const auto current = recorder.Observe();
				return current.active && current.epoch == a_epoch;
			});
		};
		const auto first = recorder.Observe().epoch;
		queue.Begin(first);
		Require(open(first), "U3 capture: initial epoch did not open");
		capture(first);

		const auto transition = [&](auto a_change, bool a_activeAfter) {
			const auto previous = recorder.Observe().epoch;
			const auto hits = adapter.Hits();
			{
				const auto paused = queue.Pause();
				capture(previous);
				capture(queue.Epoch());
				Require(queue.Epoch() == 0 && adapter.Hits() == hits, "U3 capture: paused tag counted a hit");
				a_change();
			}
			const auto current = recorder.Observe();
			capture(current.epoch);
			Require(current.epoch > previous && !open(previous) && queue.Epoch() == 0 && adapter.Hits() == hits,
				"U3 capture: a stale poll restarted capture during lifecycle transition");
			queue.Begin(current.epoch);
			Require(open(current.epoch) == a_activeAfter, "U3 capture: poll did not respect the new epoch's active state");
			capture(previous);
			capture(current.epoch);
			std::uint64_t drained = 0;
			queue.Drain(current.epoch, anim::Queue::capacity, [&](const anim::Sample&) { ++drained; });
			const std::uint64_t expected = a_activeAfter ? 1 : 0;
			Require(adapter.Hits() == hits + expected && drained == expected,
				"U3 capture: resume did not accept just the active epoch");
		};
		transition([&] { recorder.PreLoad(); }, false);
		transition([&] { recorder.PostLoad(false); }, true);
		transition([&] { recorder.PreLoad(); }, false);
		transition([&] { recorder.PostLoad(true); }, true);
		transition([&] { recorder.Revert(); }, false);
		transition([&] { recorder.NewGame(); }, true);
		std::cout << "U3 capture OK: PreLoad, failed and successful PostLoad, Revert, NewGame; no paused hits\n";
	}

	void AnimationMappingRetry(const std::filesystem::path& a_store)
	{
		Id run;
		{
			Recorder recorder({ .root = a_store, .queueBytes = 16'384, .runtime = "test" });
			recorder.NewGame();
			const auto observed = recorder.Observe();
			run = observed.run;
			anim::Enemies enemies;
			constexpr anim::EnemyStatus ready{ .alive = true, .inCombat = true, .loaded = true };
			for (anim::ActorId id = 1; id <= anim::Enemies::capacity; ++id) {
				Require(enemies.Track(id, ready).enemy != nullptr, "U3 mapping: actor not tracked");
			}
			auto& enemy = enemies.Tracked().front();
			enemy.attachment.graph = 15;
			unsigned attempts = 0;
			const auto map = [&](const anim::Enemy& a_enemy) {
				Require(a_enemy.id == 1, "U3 mapping: submitted an actor without a graph or mapping history");
				++attempts;
				const auto accepted = attempts == 1 ? EventAt(recorder, 1, Class::detail, 8192, Kind::animActor) :
					recorder.RecordEvent(observed.epoch, { Kind::animActor, Class::detail, 0,
						R"({"id":"00000001","actor":{"key":"id:00000001","name":"Enemy"}})" });
				return accepted.has_value();
			};
			enemies.CheckTracked([](std::size_t) {}, map);
			Require(attempts == 1 && !enemy.mapped, "U3 mapping: queue rejection committed a mapping");
			enemy.attachment.graph = 0;  // The rejected mapping can retry while 3D is absent.
			enemies.CheckTracked([&](std::size_t a_index) {
				Require(enemies.Tracked()[a_index].id != 1, "U3 mapping: the retry poll should exclude actor 1 from rotation");
			}, map);
			Require(attempts == 2 && enemy.mapped, "U3 mapping: retry must run on the next poll without a rotation turn");
			enemies.CheckTracked([](std::size_t) {}, map);
			Require(attempts == 2, "U3 mapping: accepted mapping was submitted again");
			enemies.Refresh(0, {}, [](anim::Attachment&, bool) {});
			const auto reentry = enemies.Track(1, ready);
			Require(reentry.enemy != nullptr, "U3 mapping: same run reentry refused");
			reentry.enemy->attachment.graph = 16;
			enemies.TryMapping(*reentry.enemy, [&] { return map(*reentry.enemy); });
			Require(attempts == 2 && reentry.enemy->mapped, "U3 mapping: accepted mapping was lost on reentry");
			enemies.Reset();
			Require(enemies.Track(1, ready).enemy != nullptr && !enemies.Tracked().front().mapped,
				"U3 mapping: a new run must clear accepted mappings");
		}
		const auto rows = RunText(a_store, run);
		Require(Contains(rows, R"("first":1,"last":1,"n":{"anim.actor":1},"reason":"queue")") &&
			Contains(rows, R"("k":"ev","seq":2,)") && Contains(rows, R"("t":"anim.actor","c":"detail")"),
			"U3 mapping: expected one rejection and one accepted row");
		std::cout << "U3 mapping OK: real queue rejection, retry off rotation without 3D, one acceptance through reentry, new-run reset\n";
	}

	void AnimationDrainBudget(const std::filesystem::path& a_store)
	{
		Id run;
		{
			Recorder recorder({ .root = a_store, .runtime = "test" });
			recorder.NewGame();
			const auto observed = recorder.Observe();
			run = observed.run;
			anim::Queue queue;
			const auto adapters = AnimationAdapters();
			queue.Begin(observed.epoch);
			Require(queue.Resume(observed.epoch, [] { return true; }), "U3 budget: could not open the capture epoch");
			for (std::size_t i = 0; i < anim::Queue::capacity + 3; ++i) {
				queue.Capture(&adapters, observed.epoch, Clock::now(), anim::player, "weaponSwing");
			}
			const auto budget = anim::Queue::DrainLimit(recorder.DetailPerSec());
			Require(budget == 25 && anim::Queue::DrainLimit(20) == 2 && anim::Queue::DrainLimit(0) == 1,
				"U3 budget: wrong drain limit or minimum");
			unsigned sent = 0;
			const auto send = [&](const anim::Sample&) {
				++sent;
				Require(recorder.RecordEvent(observed.epoch, { Kind::anim, Class::detail, 0,
					R"({"id":"player","tag":"weaponSwing","lagMs":0})" }) == sent, "U3 budget: anim record rejected");
			};
			const auto losses = queue.Drain(observed.epoch, budget, send);
			const auto empty = queue.Drain(observed.epoch, budget, send);
			Require(sent == 25 && losses.budget == 487 && losses.queue == 3 && empty.budget == 0 && empty.queue == 0,
				"U3 budget: capped drain must discard and count the excess and the overflow");
			recorder.RecordGap(observed.epoch, Kind::anim, GapReason::queue, losses.queue);
			recorder.RecordGap(observed.epoch, Kind::anim, GapReason::budget, losses.budget);
			recorder.RecordGap(observed.epoch, Kind::anim, GapReason::budget, 0);
			Require(EventAt(recorder, 516) == 516, "U3 budget: batched gaps did not advance the sequence by their counts");
		}
		const auto rows = RunText(a_store, run);
		Require(Contains(rows, R"("first":26,"last":28,"n":{"anim":3},"reason":"queue")") &&
			Contains(rows, R"("first":29,"last":515,"n":{"anim":487},"reason":"budget")"),
			"U3 budget: persisted queue and budget counts or ranges differ");
		std::cout << "U3 budget OK: 25 submitted, 3 queue losses, 487 budget losses, next seq 516\n";
	}

	void AnimationDrainSubmitFailure(const std::filesystem::path& a_store)
	{
		Id run;
		{
			Recorder recorder({ .root = a_store, .runtime = "test" });
			recorder.NewGame();
			const auto observed = recorder.Observe();
			run = observed.run;
			anim::Queue queue;
			const auto adapters = AnimationAdapters();
			queue.Begin(observed.epoch);
			Require(queue.Resume(observed.epoch, [] { return true; }), "U3 drain failure: could not open capture");
			for (std::size_t i = 0; i < anim::Queue::capacity + 3; ++i) {
				queue.Capture(&adapters, observed.epoch, Clock::now(), anim::player, "weaponSwing");
			}
			struct SubmitFailure {};
			bool threw = false;
			try {
				queue.DrainBatch(observed.epoch, anim::Queue::DrainLimit(recorder.DetailPerSec()),
					[&](anim::Queue::DrainLosses a_losses) {
						recorder.RecordGap(observed.epoch, Kind::anim, GapReason::queue, a_losses.queue);
						recorder.RecordGap(observed.epoch, Kind::anim, GapReason::budget, a_losses.budget);
					}, [](const anim::Sample&) -> bool { throw SubmitFailure{}; });
			} catch (const SubmitFailure&) {
				threw = true;
			}
			Require(threw, "U3 drain failure: sample submission did not throw");
			Require(EventAt(recorder, 491) == 491, "U3 drain failure: both gaps must precede the failed submission");
		}
		const auto rows = RunText(a_store, run);
		Require(Contains(rows, R"("first":1,"last":3,"n":{"anim":3},"reason":"queue")") &&
			Contains(rows, R"("first":4,"last":490,"n":{"anim":487},"reason":"budget")") &&
			!Contains(rows, R"("t":"anim","c":"detail")"),
			"U3 drain failure: expected both persisted gaps and no sample row");
		std::cout << "U3 drain failure OK: 3 queue losses and 487 budget losses persisted before submission threw\n";
	}

	void AnimationWorkerShutdown(const std::filesystem::path& a_store)
	{
		Id run;
		{
			const auto adapters = AnimationAdapters();
			anim::Queue queue;
			Recorder recorder({ .root = a_store, .runtime = "test", .detailPerSec = 200 });
			recorder.NewGame();
			const auto observed = recorder.Observe();
			run = observed.run;
			queue.Begin(observed.epoch);
			Require(queue.Resume(observed.epoch, [] { return true; }), "U3 shutdown: capture did not open");
			queue.Capture(&adapters, observed.epoch, Clock::now(), anim::player, "weaponSwing");
			std::latch draining(1), stopRequested(1);
			std::optional<std::uint64_t> accepted;
			{
				// Same ownership order as the plugin's joinable startup path.
				std::jthread worker([&](std::stop_token a_stop) {
					std::stop_callback onStop(a_stop, [&] { stopRequested.count_down(); });
					bool captured = false;
					queue.Drain(observed.epoch, 1, [&](const anim::Sample& a_sample) {
						captured = a_sample.Tag() == "weaponSwing";
					});
					draining.count_down();
					stopRequested.wait();
					if (captured) {
						accepted = recorder.RecordEvent(observed.epoch, { Kind::anim, Class::detail, 0,
							R"({"id":"player","tag":"weaponSwing","lagMs":0})" });
					}
				});
				draining.wait();
			}
			Require(accepted == 1, "U3 shutdown: worker did not finish its in-flight submission before recorder teardown");
		}
		Require(Contains(RunText(a_store, run), R"("t":"anim","c":"detail")"),
			"U3 shutdown: recorder writer did not persist the worker's last submission");
		std::cout << "U3 shutdown OK: request stop, join animation worker, close recorder and persist its last submission\n";
	}

#if TN_MENU_TRACE
	void TraceBufferRecording()
	{
		trace::Buffer<int, 2> buffer;
		auto* first = buffer.Reserve();
		Require(first != nullptr, "first trace reservation failed");
		first->row = 1;
		std::jthread producer([&] {
			if (auto* second = buffer.Reserve()) {
				second->row = 2;
				second->Complete();
			}
		});
		producer.join();

		int persisted[2]{};
		const auto visit = [&](int a_row, std::uint64_t a_position) {
			persisted[a_position] = a_row;
			return true;
		};
		const auto* second = buffer.Ready(1);
		Require(buffer.Reserved() == 2 && second && *second == 2 &&
			buffer.VisitReadyPrefix(0, buffer.Reserved(), visit) == 0 && persisted[1] == 0,
			"writer must wait at the incomplete first slot while a later slot is ready");
		Require(!buffer.Reserve() && !buffer.Reserve() && buffer.Dropped() == 2,
			"overflow did not count both dropped reservations");

		first->Complete();
		const auto written = buffer.VisitReadyPrefix(0, buffer.Reserved(), visit);
		Require(written == 2 && persisted[0] == 1 && persisted[1] == 2,
			"overflow overwrote unread samples or writer changed reservation order");
		Require(!buffer.Reserve() && buffer.Dropped() == 3,
			"reading an uncommitted prefix freed a reservation");
		buffer.ReleaseThrough(written);

		auto* reused = buffer.Reserve();
		Require(reused == first && buffer.Dropped() == 3 && !buffer.Ready(2),
			"the written slot was not reusable or still appeared complete");
		reused->row = 3;
		reused->Complete();
		Require(*buffer.Ready(2) == 3 && buffer.Reserved() == 3, "wrapped slot lost its sample");
		std::cout << "trace buffer: ordered 1,2,3 with 3 drops and no unfinished or overwritten samples\n";
	}

	thread_local std::int64_t g_testQpc{};
	std::int64_t TestQpc() noexcept { return g_testQpc; }

	void TraceNesting()
	{
		using Excluded = trace::Excluded<TestQpc>;
		trace::Nesting poll(true);
		Require(poll.Depth() == 0, "outer trace depth");
		std::uint32_t otherThreadDepth = 1;
		std::jthread other([&] {
			trace::Nesting call(true);
			otherThreadDepth = call.Depth();
		});
		other.join();
		Require(otherThreadDepth == 0, "trace depth leaked across threads");

		{
			trace::Nesting cell(true);
			Require(cell.Depth() == 1, "child trace depth");
			g_testQpc = 100;
			{
				Excluded original;
				trace::Nesting death(true);
				Require(death.Depth() == 0, "callback in original function did not become a root");
				g_testQpc = 110;
				{
					Excluded nestedOriginal;
					trace::Nesting callback(true);
					Require(callback.Depth() == 0, "callback in nested original function was not a root");
					g_testQpc = 120;
				}
				Require(death.ExcludedQpc() == 10, "nested original time was not charged to its own callback");
				g_testQpc = 140;
			}
			trace::Nesting after(true);
			Require(after.Depth() == 2 && cell.ExcludedQpc() == 40,
				"original scope did not restore nesting or exclude its full interval exactly once");
		}
		Require(poll.ExcludedQpc() == 40, "excluded child time was not subtracted from the enclosing root");
		std::cout << "trace nesting: thread-local depths 0,1,0,0,2 and exclusions 10/40 QPC ticks\n";
	}

	void TracePathCost(const std::filesystem::path& a_root)
	{
		constexpr std::uint64_t iterations = 100000;
		LARGE_INTEGER hz{};
		Require(QueryPerformanceFrequency(&hz) != FALSE, "QPC frequency missing");
		auto capture = std::make_unique<TraceCapture>(hz.QuadPart);
		Recorder recorder({ .root = a_root, .runtime = "test" });
		const auto withoutTrace = Clock::now();
		for (std::uint64_t i = 0; i < iterations; ++i) {
			const auto started = Clock::now();
			recorder.Measure(Metric::poll, Clock::now() - started);
		}
		const auto baseline = Clock::now() - withoutTrace;
		SetTraceCalls(capture.get());
		const auto withTrace = Clock::now();
		for (std::uint64_t i = 0; i < iterations; ++i) {
			TraceCall call(Metric::poll);
			const auto started = Clock::now();
			recorder.Measure(Metric::poll, Clock::now() - started);
		}
		const auto traced = Clock::now() - withTrace;
		SetTraceCalls(nullptr);
		Require(capture->rows.Reserved() == iterations && capture->rows.Dropped() == 0 &&
			capture->rows.Ready(iterations - 1) && capture->rows.Ready(iterations - 1)->metric == "poll",
			"trace benchmark did not record its calls");
		const auto baselineNs = std::chrono::duration<double, std::nano>(baseline).count() / iterations;
		const auto tracedNs = std::chrono::duration<double, std::nano>(traced).count() / iterations;
		std::cout << std::format("trace cost ({} poll calls): baseline {:.1f} ns, traced {:.1f} ns, delta {:.1f} ns; "
			"buffer {} bytes\n", iterations, baselineNs, tracedNs, tracedNs - baselineNs, sizeof(TraceCapture));

		for (auto i = iterations; i < kTraceCapacity; ++i) {
			TraceFrame(*capture);
		}
		const auto* lastFrame = capture->rows.Ready(kTraceCapacity - 1);
		Require(lastFrame && lastFrame->frame == kTraceCapacity - iterations, "frame count before overflow");
		TraceFrame(*capture);  // Full buffer: the next frame number still advances.
		Require(capture->droppedFrames.load() == 1 && capture->rows.Dropped() == 0,
			"frame overflow affected the call drop count");
		capture->rows.ReleaseThrough(3);
		TraceFrame(*capture);
		const auto* nextFrame = capture->rows.Ready(kTraceCapacity);
		Require(nextFrame && nextFrame->frame == lastFrame->frame + 2, "frame overflow did not leave a number gap");
		SetTraceCalls(capture.get());
		{
			TraceCall save(Metric::save);
			TraceCall writeRecord(Metric::writeRecord);
		}
		SetTraceCalls(nullptr);
		const auto* save = capture->rows.Ready(kTraceCapacity + 1);
		const auto* writeRecord = capture->rows.Ready(kTraceCapacity + 2);
		Require(save && save->metric == "save" && save->depth == 0 &&
			writeRecord && writeRecord->metric == "writeRecord" && writeRecord->depth == 1,
			"writeRecord trace is not nested under save");
		std::cout << "trace capture: frame overflow left a number gap; save/writeRecord depths 0/1\n";

		// An empty traced call shows how much of the trace's own work lands inside durNs.
		auto empty = std::make_unique<TraceCapture>(hz.QuadPart);
		SetTraceCalls(empty.get());
		for (std::uint64_t i = 0; i < iterations; ++i) {
			TraceCall call(Metric::poll);
		}
		SetTraceCalls(nullptr);
		std::vector<std::int64_t> floors;
		floors.reserve(iterations);
		for (std::uint64_t i = 0; i < iterations; ++i) {
			floors.push_back(empty->rows.Ready(i)->durNs);
		}
		std::ranges::sort(floors);
		Require(floors[iterations / 2] < 200, "an empty traced call keeps more than 200 ns inside durNs");
		std::cout << std::format("trace floor (empty call durNs): p50 {} ns, p99 {} ns\n",
			floors[iterations / 2], floors[iterations * 99 / 100]);
	}

	void MenuTraceRecording(const std::filesystem::path& a_root)
	{
		Recorder recorder({ .root = a_root, .runtime = "test" });
		MenuTraceSignals trace;
		struct RestoreTrace
		{
			MenuTraceSignals* previous;
			~RestoreTrace() { g_menuTraceSignals = previous; }
		} const restore{ std::exchange(g_menuTraceSignals, &trace) };

		recorder.NewGame();
		Require(trace.woke && trace.writerNotification == MenuTraceSignals::WriterNotification::unlocked,
			"menu trace did not record the first queue wake after unlock");
		trace = {};
		trace.phase = MenuPhase::observe;
		const auto observed = recorder.Observe();
		Require(observed.active, "traced observation was inactive");
		trace.phase = MenuPhase::emit;
		const Event menu{ Kind::menu, Class::low, 3.5, R"({"name":"MapMenu","opening":true})" };
		Require(recorder.RecordEvent(observed.epoch, menu) == 1, "traced menu was not recorded");
		Require(!recorder.RecordEvent(observed.epoch + 1, menu), "traced menu with the wrong epoch was recorded");
		Require(trace.writerNotification == MenuTraceSignals::WriterNotification::none && !trace.woke && !trace.notifyNs,
			"quiet or stale menu event was traced as a writer wake");
	}

#endif

	void Condition1State(const std::filesystem::path& a_root)
	{
		Require(Crc32("123456789") == 0xcbf43926, "CRC-32 reference vector");
		Head initial;
		Head resumed;
		Head unreadable;
		Head missing;
		Head unloaded;
		std::vector<Head> branches;
		{
			Recorder recorder({ .root = a_root, .runtime = "test" });
			Require(!Save(recorder), "no-world save produced a point");
			recorder.NewGame();
			initial = *Save(recorder);
			Require(initial.point.cutoff == 0 && *Save(recorder) == initial, "same zero point saved twice");
			recorder.SaveName("one.ESS");
			Require(EventAt(recorder, 1) == 1, "first seq");
			Require(Save(recorder, false)->point.cutoff == 1, "failed callback still captures cutoff");
			Require(recorder.RecordEvent(recorder.Observe().epoch, { Kind::level, Class::critical, 0, "{}", 1 }) == 2,
				"failed save dropped an event");
			const auto old = recorder.Observe();
			recorder.PreLoad();
			Require(!EventAt(recorder, 3), "event reached queue during load");
			recorder.PostLoad(false);
			Require(!recorder.RecordEvent(old.epoch, { Kind::questObjective, Class::critical, 0, "{}" }),
				"stale observation reached resumed run");
			resumed = *Save(recorder);
			Require(resumed.point.run == initial.point.run && resumed.point.cutoff == 2, "load failure lost its run");
			Require(EventAt(recorder, 3) == 3, "load failure reset seq");

			recorder.PreLoad();
			recorder.Revert();
			recorder.World(recorder.Observe().epoch, false, false);
			Require(!recorder.Observe().active, "world observation began a run during load");
			auto data = Encode(resumed);
			Require(data.size() == 232 && data[32] == std::byte{ 2 } && data[33] == std::byte{ 0 },
				"HEAD length or byte order differs");
			Require(Decode(1, data).head == resumed, "HEAD round trip");
			Require(Decode(2, data).state == Cosave::unreadable &&
				Decode(1, std::span(data).first(231)).state == Cosave::unreadable &&
				Decode(1, Record{}).state == Cosave::unreadable, "invalid HEAD accepted");
			recorder.Load(Decode(1, std::span(data).first(231)));
			recorder.PostLoad(true);
			unreadable = *Save(recorder);
			Require(unreadable.character != initial.character && !unreadable.ancestors.front().run,
				"unreadable co-save inherited a character");
			recorder.PreLoad();
			recorder.Load(Decode(1, data));
			recorder.PostLoad(false);
			recorder.PreLoad();
			recorder.PostLoad(true);
			missing = *Save(recorder);
			Require(missing.character != initial.character && missing.character != unreadable.character,
				"missing load callback reused a candidate");

			recorder.PreLoad();
			recorder.Revert();
			recorder.PostLoad(false);
			Require(!Save(recorder), "failed reverted load left a run");
			const auto epoch = recorder.Observe().epoch;
			recorder.World(epoch, true, false);
			recorder.World(epoch, false, true);
			Require(!Save(recorder), "open menu allowed coc");
			recorder.World(epoch, false, false);
			unloaded = *Save(recorder);
			Require(unloaded.point.cutoff == 0, "coc did not start");
			Require(EventAt(recorder, 4, Class::critical, 0, Kind::baseline) == 1 &&
				!EventAt(recorder, 5, Class::critical, 0, Kind::baseline), "baseline was not emitted exactly once");
			Require(!recorder.CharacterMenuClosed(recorder.Observe().epoch), "coc scheduled a second baseline");

			auto parent = resumed;
			for (std::size_t depth = 0; depth < 10; ++depth) {
				recorder.PreLoad();
				recorder.Load(Decode(1, Encode(parent)));
				recorder.PostLoad(true);
				auto child = *Save(recorder);
				Require(child.character == initial.character && child.ancestors.front() == parent.point,
					"load failed to inherit its point or character");
				Require(depth >= 7 || child.ancestors.back() == Point{}, "early ancestry padding");
				branches.push_back(child);
				parent = child;
			}
			Require(branches[7].ancestors.back() == resumed.point &&
				branches[9].ancestors.back() == branches[1].point, "ancestor cap or order");

			// A successful WriteRecord may race a world transition before completion.
			recorder.Save([&](const Record&) {
				recorder.NewGame();
				return true;
			});
		}
		const auto first = RunText(a_root, initial.point.run);
		Require(!Contains(first, R"("cutoff":1)") && Contains(first, R"("cutoff":2,"name":"one")"),
			"save line missing or emitted for a failed write");
		Require(Contains(first, R"("ref":1,)"), "event reference field was lost");
		Require(Contains(RunText(a_root, unreadable.point.run), R"("cosave":"unreadable")") &&
			Contains(RunText(a_root, missing.point.run), R"("cosave":"none")") &&
			Contains(RunText(a_root, unloaded.point.run), R"("by":"coc")"), "start metadata");
		const auto last = RunText(a_root, branches.back().point.run);
		const auto firstSave = last.find(R"("k":"save")");
		Require(firstSave != std::string::npos &&
			last.find(R"("k":"save")", firstSave + 1) == std::string::npos, "stale save line was emitted");
		std::cout << "condition 1 synthetic: failed save, unreadable co-save, no callback, failed loads, same point, zero cutoff, eight ancestors, racing save\n";
	}

	void Condition1Baseline(const std::filesystem::path& a_root)
	{
		Id run;
		{
			Recorder recorder({ .root = a_root, .runtime = "test" });
			recorder.NewGame();
			const auto initial = recorder.Observe();
			run = initial.run;
			Require(!initial.baseline && initial.baselinePhase == BaselinePhase::initial, "initial baseline not pending");
			Require(EventAt(recorder, 1, Class::critical, 0, Kind::baseline) == 1 && recorder.Observe().baseline,
				"new game did not record an initial baseline");
			Require(!recorder.CharacterMenuClosed(initial.epoch - 1), "stale menu close scheduled a baseline");
			Require(recorder.CharacterMenuClosed(initial.epoch), "new game did not schedule a finalized baseline");
			const auto finalized = recorder.Observe();
			Require(!finalized.baseline && finalized.baselinePhase == BaselinePhase::finalized,
				"finalized baseline not pending");
			Require(!recorder.RecordEvent(initial.epoch, { Kind::baseline, Class::critical, 0, "{}" },
				initial.baselinePhase), "stale initial baseline replaced finalized data");
			Require(EventAt(recorder, 2, Class::critical, 0, Kind::baseline) == 2 && recorder.Observe().baseline,
				"finalized baseline was not recorded");
			Require(!recorder.CharacterMenuClosed(initial.epoch) &&
				!EventAt(recorder, 3, Class::critical, 0, Kind::baseline), "duplicate menu close allowed a third baseline");

			const char saveName[]{ '\xb0', '\xa1' };
			recorder.SaveName({ saveName, sizeof(saveName) });
			Require(Save(recorder)->point.cutoff == 2, "baseline save cutoff");
		}
		const auto rows = RunText(a_root, run);
		Require(Contains(rows, R"("t":"baseline","c":"critical","d":{"value":1})") &&
			Contains(rows, R"("t":"baseline","c":"critical","d":{"value":2})"), "new game baselines missing from disk");
		Require(Contains(rows, R"("name":"%B0%A1")"), "unterminated CP949 save name lost bytes");
		std::cout << "condition 1 baseline: initial and finalized recorded once, stale observations refused, CP949 save bytes intact\n";
	}

	void Condition1CompletedQuests(const std::filesystem::path& a_root, std::ostream& a_points)
	{
		Point complete;
		Point dropped;
		{
			Recorder recorder({ .root = a_root, .runtime = "test" });
			recorder.PostLoad(true);
			const auto observed = recorder.Observe();
			Require(observed.existingSaveWithoutRecord, "legacy load did not request the quest list");
			Require(EventAt(recorder, 1, Class::critical, 0, Kind::baseline) == 1, "baseline did not enter queue");
			auto quests = std::views::iota(0, 201) | std::views::transform([](int a_index) {
				return std::format(R"({{"key":"test:{}","name":"quest"}})", a_index);
			});
			recorder.RecordCompletedQuests(observed.epoch, 3.5, quests);
			complete = Save(recorder)->point;
		}
		{
			Recorder recorder({ .root = a_root, .queueBytes = 7000, .runtime = "test" });
			recorder.PostLoad(true);
			const auto observed = recorder.Observe();
			Require(EventAt(recorder, 1, Class::critical, 0, Kind::baseline) == 1,
				"large quest list prevented the baseline");
			auto quests = std::views::iota(0, 101) | std::views::transform([](int a_index) {
				return std::format(R"({{"key":"test:{}","name":"{}"}})", a_index, std::string(150, 'x'));
			});
			recorder.RecordCompletedQuests(observed.epoch, std::numeric_limits<double>::quiet_NaN(), quests);
			dropped = Save(recorder)->point;
		}
		std::vector<std::ptrdiff_t> sizes;
		std::istringstream rows(RunText(a_root, complete.run));
		bool baseline = false;
		for (std::string line; std::getline(rows, line);) {
			if (Contains(line, R"("t":"baseline")")) {
				Require(!Contains(line, R"("completedQuests")"), "quest list is still embedded in the baseline");
				baseline = true;
			} else if (Contains(line, R"("t":"quest.completed","c":"critical")")) {
				Require(baseline, "quest list preceded the baseline");
				sizes.push_back(std::ranges::count(line, '{') - 2);
			}
		}
		Require(sizes == std::vector<std::ptrdiff_t>{ 100, 100, 1 } && complete.cutoff == 4,
			"incorrect completed quest batch sizes");
		const auto limited = RunText(a_root, dropped.run);
		Require(dropped.cutoff == 3 && Contains(limited, R"("k":"gap","first":2,"last":2,"n":{"quest.completed":1})") &&
			Contains(limited, R"("gt":0,"t":"quest.completed","c":"critical")"),
			"dropped quest batch was not skipped or the last batch had an invalid game time");
		a_points << "completed-quests\t" << PointText(complete) << "\t0\n";
		a_points << "completed-quests\t" << PointText(dropped) << "\t2\n";
		std::cout << "condition 1 completed quests: baseline then batches 100/100/1, dropped batch skipped\n";
	}

	class GateFile final : public RunFile
	{
	public:
		explicit GateFile(std::uint32_t a_error = 0) : _error(a_error) {}

		std::uint32_t Open(const std::filesystem::path& a_path) override
		{
			if (_error == ERROR_ACCESS_DENIED || _error == ERROR_PATH_NOT_FOUND) {
				Block();
				return std::exchange(_error, 0u);
			}
			return _file->Open(a_path);
		}

		std::uint32_t Append(std::string_view a_line) override
		{
			if (!_blocked && a_line.starts_with(R"({"k":"ev",)")) {
				Block();
				if (_error) {
					return std::exchange(_error, 0u);
				}
			}
			return _file->Append(a_line);
		}

		std::uint32_t Flush() override
		{
			const auto error = _file->Flush();
			std::lock_guard lock(_mutex);
			_flushed = _released;
			_changed.notify_all();
			return error;
		}
		void Close() noexcept override { _file->Close(); }

		void Wait()
		{
			std::unique_lock lock(_mutex);
			Require(_changed.wait_for(lock, 5s, [&] { return _blocked; }), "writer did not reach file gate");
		}

		void Release()
		{
			std::lock_guard lock(_mutex);
			_released = true;
			_changed.notify_all();
		}

		void WaitFlushed()
		{
			std::unique_lock lock(_mutex);
			Require(_changed.wait_for(lock, 5s, [&] { return _flushed; }), "writer did not flush after release");
		}

	private:
		void Block()
		{
			std::unique_lock lock(_mutex);
			_blocked = true;
			_changed.notify_all();
			_changed.wait_for(lock, 5s, [&] { return _released; });
		}

		std::unique_ptr<RunFile> _file{ MakeRunFile() };
		std::uint32_t _error;
		std::mutex _mutex;
		std::condition_variable _changed;
		bool _blocked{};
		bool _released{};
		bool _flushed{};
	};

	void Condition3BaselineRetry(const std::filesystem::path& a_root, std::ostream& a_points)
	{
		Point dropped;
		{
			auto file = std::make_unique<GateFile>();
			auto* gate = file.get();
			Recorder recorder({ .root = a_root, .queueBytes = 7000, .runtime = "test" }, std::move(file));
			recorder.NewGame();
			Require(EventAt(recorder, 1, Class::critical, 4096) == 1, "blocking event did not enter queue");
			gate->Wait();
			Require(!EventAt(recorder, 2, Class::critical, 4096, Kind::baseline) && !recorder.Observe().baseline,
				"a saturated queue marked the lost baseline as recorded");
			dropped = Save(recorder)->point;
			Require(dropped.cutoff == 2, "dropped baseline did not advance cutoff");
			gate->Release();
			gate->WaitFlushed();
			Require(EventAt(recorder, 3, Class::critical, 4096, Kind::baseline) == 3 && recorder.Observe().baseline,
				"baseline did not enter queue on retry");
		}
		const auto rows = RunText(a_root, dropped.run);
		Require(Contains(rows, R"("k":"gap","first":2,"last":2,"n":{"baseline":1})") &&
			Contains(rows, R"("k":"ev","seq":3,)") && Contains(rows, R"("t":"baseline","c":"critical","d":{"value":3,)"),
			"baseline gap or successful retry missing from disk");
		a_points << "baseline-retry\t" << PointText(dropped) << "\t2\n";
		std::cout << "condition 3 baseline: queue drop counted as a gap and the next attempt recorded\n";
	}

	void Condition3PolledCell(const std::filesystem::path& a_root, std::ostream& a_points)
	{
		using namespace recorder::plugin;
		Point point;
		{
			auto file = std::make_unique<GateFile>();
			auto* gate = file.get();
			Recorder recorder({ .root = a_root, .queueBytes = 7000, .runtime = "test" }, std::move(file));
			MenuState menus;
			const auto epoch = recorder.Observe().epoch;
			const auto observeWorld = [&] {
				const auto menu = menus.Observe();
				return recorder.World(epoch, menu.main, menu.loading);
			};
			Require(!observeWorld(), "initial menu snapshot allowed a coc run");
			menus.Set(WorldMenu::loading, true);
			menus.Set(WorldMenu::main, false);
			Require(!observeWorld(), "loading screen allowed a coc run");
			menus.Set(WorldMenu::loading, false);
			Require(observeWorld(), "closed menus did not permit a coc run");

			CellHistory cells;
			const auto observed = recorder.Observe();
			const CellPosition exterior{ false, 1 };
			const CellPosition interior{ true, 1 };
			Require(EventAt(recorder, 1, Class::critical, 4096, Kind::baseline) == 1, "cell baseline was dropped");
			cells.Recorded(observed, exterior, true);
			Require(!cells.Changed(observed, exterior) && cells.Changed(observed, { false, 2 }),
				"exterior cell boundary or worldspace change misclassified");
			Require(cells.Changed(observed, interior), "entering an interior was missed");
			gate->Wait();
			Require(!EventAt(recorder, 2, Class::critical, 4096, Kind::cell) && cells.Changed(observed, interior),
				"dropped cell transition did not remain pending");
			point = Save(recorder)->point;
			gate->Release();
			gate->WaitFlushed();
			Require(EventAt(recorder, 3, Class::critical, 4096, Kind::cell) == 3, "cell retry was dropped");
			cells.Recorded(observed, interior);
			Require(!cells.Changed(observed, interior) && cells.Changed(observed, { true, 2 }) &&
				cells.Changed(observed, exterior), "interior cell changes or leaving indoors misclassified");
		}
		const auto rows = RunText(a_root, point.run);
		Require(point.cutoff == 2 && Contains(rows, R"("n":{"cell":1})") &&
			Contains(rows, R"("t":"cell","c":"critical","d":{"value":3,)"), "cell gap or retry missing from disk");
		a_points << "polled-cell\t" << PointText(point) << "\t2\n";
		std::cout << "condition 3 polled cell: menu gate, spatial filters, rejected transition retried\n";
	}

	void Condition3Queue(const std::filesystem::path& a_root, std::ostream& a_points)
	{
		constexpr unsigned payload = 4096;
		Point first;
		Point second;
		Point third;
		{
			auto file = std::make_unique<GateFile>();
			auto* gate = file.get();
			Recorder recorder({ .root = a_root, .queueBytes = 16800, .runtime = "test" }, std::move(file));
			// The event in WriteFile still consumes queue capacity.
			Require(EventAt(recorder, 0) == std::nullopt, "accepted event outside run");
			recorder.NewGame();
			Require(EventAt(recorder, 1, Class::critical, payload) == 1, "first critical event dropped");
			gate->Wait();
			Require(!EventAt(recorder, 2, Class::low, payload, Kind::skill), "low event crossed half budget");
			Require(EventAt(recorder, 3, Class::normal, payload, Kind::item) == 3, "normal dropped under budget");
			Require(!EventAt(recorder, 4, Class::normal, payload, Kind::item), "normal crossed 70% budget");
			Require(EventAt(recorder, 5, Class::critical, payload) == 5, "critical dropped under budget");
			Require(!EventAt(recorder, 6, Class::critical, payload), "critical exceeded budget with in-flight event");
			first = Save(recorder)->point;
			Require(!EventAt(recorder, 7, Class::critical, payload), "critical exceeded budget after save");
			second = Save(recorder)->point;
			Require(!EventAt(recorder, 8, Class::low, payload, Kind::skill), "low exceeded budget before end");
			third = { first.run, 8 };
			recorder.Revert();
			gate->Release();
		}
		const auto text = RunText(a_root, first.run);
		Require(first.cutoff == 6 && second.cutoff == 7, "gap cutoff snapshot");
		for (const auto [number, kind] : { std::pair{ 2, "skill" }, { 4, "item" }, { 6, "level" },
			{ 7, "level" }, { 8, "skill" } }) {
			Require(Contains(text, std::format(R"("k":"gap","first":{},"last":{},"n":{{"{}":1}})",
				number, number, kind)), "gap does not cover the exact kind and seq");
		}
		for (unsigned number : { 1, 3, 5 }) {
			Require(Contains(text, std::format(R"("k":"ev","seq":{},)", number)), "accepted event missing");
		}
		Require(Contains(text, R"("reason":"revert","last":8)"), "end did not follow the last gap");
		for (const auto& point : { first, second, third }) {
			a_points << "queue\t" << PointText(point) << "\t2\n";
		}
		std::cout << "condition 3 saturation: 3 retained events, 5 exact gaps, cutoffs 6 and 7 protect gap boundaries\n";
	}

	void Condition4Failure(const std::filesystem::path& a_root, std::ostream& a_points,
		std::uint32_t a_error, const char* a_store)
	{
		const auto path = a_root / a_store;
		Point broken;
		Point recovered;
		double us = 0;
		{
			auto file = std::make_unique<GateFile>(a_error);
			auto* gate = file.get();
			Recorder recorder({ .root = path, .runtime = "test" }, std::move(file));
			recorder.NewGame();
			EventAt(recorder, 1);
			gate->Wait();
			const auto begin = Clock::now();
			const auto head = *Save(recorder);
			us = std::chrono::duration<double, std::micro>(Clock::now() - begin).count();
			broken = head.point;
			gate->Release();
			Require(us < 1000 && broken.cutoff == 1, "save waited for a blocked writer or wrote a wrong cutoff");
			const auto deadline = Clock::now() + 5s;
			while (!recorder.TakeNotice()) {
				Require(Clock::now() < deadline, "missing failure notification");
				std::this_thread::sleep_for(1ms);
			}
			Require(recorder.LastError() == a_error && !recorder.TakeNotice(), "wrong error or duplicate notification");
			Require(EventAt(recorder, 2) == 2 && Save(recorder)->point.cutoff == 2,
				"failure stopped sequence or co-save writes");
			recorder.PreLoad();
			recorder.Revert();
			recorder.Load(Decode(1, Encode(head)));
			recorder.PostLoad(true);
			EventAt(recorder, 3);
			recovered = Save(recorder)->point;
			Require(!recorder.TakeNotice(), "duplicate notification");
		}
		Require(Contains(RunText(path, recovered.run), R"("seq":1,)"), "writer did not recover on next run");
		a_points << a_store << '\t' << PointText(broken) << "\t2\n";
		a_points << a_store << '\t' << PointText(recovered) << "\t2\n";
		std::cout << "condition 4 " << a_store << ": save " << us
			<< " us under blocked file API, co-save intact, one notification, next run recorded\n";
	}

	void Condition4Schema(const std::filesystem::path& a_root)
	{
		std::filesystem::create_directories(a_root);
		const auto marker = a_root / "store.json";
		std::ofstream(marker, std::ios::binary) << "{\"schema\":2}\n";
		{
			Recorder recorder({ .root = a_root, .runtime = "test" });
			recorder.NewGame();
			EventAt(recorder, 1);
			Require(Save(recorder)->point.cutoff == 1, "future schema blocked co-save");
		}
		std::ifstream input(marker, std::ios::binary);
		const std::string text{ std::istreambuf_iterator<char>(input), {} };
		Require(text == "{\"schema\":2}\n" && !std::filesystem::exists(a_root / "runs") &&
			!std::filesystem::exists(a_root / "health.json"), "wrote into a newer schema");
		std::cout << "condition 4 future store: co-save intact, store schema 2 untouched\n";
	}

	void DetailQueueLimit(const std::filesystem::path& a_root, std::ostream& a_points)
	{
		Point point;
		{
			auto file = std::make_unique<GateFile>();
			auto* gate = file.get();
			Recorder recorder({ .root = a_root, .queueBytes = 8192, .runtime = "test", .detailPerSec = 0 },
				std::move(file));
			recorder.NewGame();
			Require(EventAt(recorder, 1) == 1, "could not pin the writer");
			gate->Wait();
			Require(EventAt(recorder, 2, Class::detail, 1000) == 2, "detail below 30% was dropped");
			Require(!EventAt(recorder, 3, Class::detail, 1000), "detail above 30% was accepted");
			Require(EventAt(recorder, 4, Class::low, 1000) == 4, "same event exceeded the low queue limit");
			gate->Release();
			point = Save(recorder)->point;
		}
		Require(point.cutoff == 4, "detail queue drop did not consume seq");
		a_points << "detail-queue\t" << PointText(point) << "\t2\n";
	}

	void DetailBudget(const std::filesystem::path& a_root, std::ostream& a_points)
	{
		Point first;
		Point second;
		{
			auto file = std::make_unique<GateFile>();
			auto* gate = file.get();
			Recorder recorder({ .root = a_root, .queueBytes = 32768, .runtime = "test", .detailPerSec = 2 },
				std::move(file));
			recorder.NewGame();
			const auto epoch = recorder.Observe().epoch;
			Require(EventAt(recorder, 1) == 1, "could not pin the writer before timing the detail window");
			gate->Wait();
			for (unsigned i = 2; i <= 21; ++i) {
				Require(EventAt(recorder, i, Class::detail) == i, "detail limit was not clamped to 20");
			}
			Require(!EventAt(recorder, 22, Class::detail), "21st detail exceeded its budget");
			Require(!EventAt(recorder, 23, Class::detail), "22nd detail exceeded its budget");
			recorder.RecordGap(epoch - 1, Kind::external, GapReason::oversize);
			recorder.RecordGap(epoch, Kind::external, GapReason::oversize);
			Require(!EventAt(recorder, 25, Class::detail, 10000), "detail queue limit did not take precedence");
			Require(!EventAt(recorder, 26, Class::detail), "detail budget reset prematurely");
			recorder.RecordGap(epoch, Kind::external, GapReason::oversize);
			recorder.Save([&](const Record& a_record) {
				first = Decode(kRecordVersion, a_record).head.point;
				recorder.RecordGap(epoch, Kind::external, GapReason::oversize);
				return true;
			});
			gate->Release();
			std::this_thread::sleep_for(1050ms);
			Require(EventAt(recorder, 29, Class::detail) == 29, "detail budget did not renew after a second");
			second = Save(recorder)->point;
			recorder.Revert();
			recorder.NewGame();
			for (unsigned i = 1; i <= 20; ++i) {
				Require(EventAt(recorder, i, Class::detail) == i, "new run inherited previous detail budget");
			}
		}
		Require(first.cutoff == 27 && second.cutoff == 29, "mixed gap cutoff or epoch mismatch");
		a_points << "detail-budget\t" << PointText(first) << "\t2\n";
		a_points << "detail-budget\t" << PointText(second) << "\t2\n";
		{
			Recorder recorder({ .root = a_root / "unlimited", .runtime = "test", .detailPerSec = 0 });
			recorder.NewGame();
			for (unsigned i = 1; i <= 201; ++i) {
				Require(EventAt(recorder, i, Class::detail) == i, "unlimited detail was budgeted");
			}
		}
		std::cout << "A1 detail: queue precedence, mixed gaps, safe cutoffs, renewed and unlimited budget\n";
	}

	void GapQueueBytes(const std::filesystem::path& a_root)
	{
		auto file = std::make_unique<GateFile>();
		auto* gate = file.get();
		Recorder recorder({ .root = a_root, .runtime = "test" }, std::move(file));
		recorder.NewGame();
		Require(EventAt(recorder, 1) == 1, "could not pin the writer before measuring gap bytes");
		gate->Wait();

		const auto epoch = recorder.Observe().epoch;
		const auto before = RecorderTestAccess::QueueBytes(recorder);
		recorder.RecordGap(epoch, Kind::level, GapReason::queue);
		const auto pending = RecorderTestAccess::QueueBytes(recorder);
		recorder.RecordGap(epoch, Kind::external, GapReason::oversize);
		const auto flushed = RecorderTestAccess::QueueBytes(recorder);
		gate->Release();

		Require(pending == before, "pending gap charged queue bytes before it was enqueued");
		constexpr auto expected = RecorderTestAccess::GapQueueBytes();
		const auto charged = flushed - pending;
		if (charged != expected) {
			throw std::runtime_error(std::format("gap queue bytes: expected {}, got {}", expected, charged));
		}
		std::cout << "gap queue bytes: one queued gap charged " << charged << " (kItemBytes + sizeof(Gap))\n";
	}

	void BoundedGapSwitches(const std::filesystem::path& a_root, std::ostream& a_points,
		GapReason a_firstReason, Kind a_secondKind, GapReason a_secondReason)
	{
		constexpr unsigned pairs = 3000;
		constexpr std::size_t limit = 8192;
		auto file = std::make_unique<GateFile>();
		auto* gate = file.get();
		Recorder recorder({ .root = a_root, .queueBytes = limit, .runtime = "test" }, std::move(file));
		recorder.NewGame();
		Require(EventAt(recorder, 1) == 1, "could not pin the writer before alternating drop reasons");
		gate->Wait();
		const auto epoch = recorder.Observe().epoch;
		const auto dropPair = [&] {
			recorder.RecordGap(epoch, Kind::level, a_firstReason);
			recorder.RecordGap(epoch, a_secondKind, a_secondReason);
		};
		for (unsigned i = 0; i < pairs; ++i) {
			dropPair();
		}
		Require(RecorderTestAccess::QueueBytes(recorder) <= limit, "alternating drop reasons exceeded the queue limit");

		Point first;
		recorder.Save([&](const Record& a_record) {
			first = Decode(kRecordVersion, a_record).head.point;
			dropPair();
			return true;
		});
		const auto second = Save(recorder)->point;
		gate->Release();
		recorder.Revert();
		Require(first.cutoff == 1 + 2 * pairs && second.cutoff == first.cutoff + 2,
			"alternating drops lost seqs across a save cutoff");
		for (const auto point : { first, second }) {
			a_points << a_root.filename().string() << '\t' << PointText(point) << "\t2\n";
		}
	}

	void InvalidGapEnums(const std::filesystem::path& a_root)
	{
		Recorder recorder({ .root = a_root, .runtime = "test" });
		recorder.NewGame();
		const auto epoch = recorder.Observe().epoch;
		recorder.RecordGap(epoch, Kind::count, GapReason::queue);
		recorder.RecordGap(epoch, static_cast<Kind>(-1), GapReason::budget);
		Require(EventAt(recorder, 1) == 1, "invalid gap kind modified an empty gap or seq");
		recorder.RecordGap(epoch, Kind::level, GapReason::oversize);
		recorder.RecordGap(epoch, Kind::level, static_cast<GapReason>(-1));
		recorder.RecordGap(epoch, Kind::level, static_cast<GapReason>(3));
		Require(EventAt(recorder, 3) == 3, "invalid gap reason modified a pending gap or seq");
	}

	void GapAcrossLoadAndRevert(const std::filesystem::path& a_root, Kind a_kind, GapReason a_reason)
	{
		Id firstRun;
		{
			Recorder recorder({ .root = a_root, .runtime = "test" });
			recorder.NewGame();
			firstRun = recorder.Observe().run;
			Require(EventAt(recorder, 1) == 1, "could not start gap lifecycle test");
			recorder.PreLoad();
			recorder.RecordGap(recorder.Observe().epoch, a_kind, a_reason);
			recorder.PostLoad(false);
			Require(EventAt(recorder, 2) == 2, "gap during PreLoad consumed a seq");

			recorder.RecordGap(recorder.Observe().epoch, a_kind, a_reason);
			recorder.Revert();
			const auto reverted = recorder.Observe();
			Require(!reverted.run, "Revert left an active run");
			recorder.RecordGap(reverted.epoch, a_kind, a_reason);
			recorder.NewGame();
			Require(EventAt(recorder, 1) == 1, "gap after Revert consumed a seq in the next run");
		}
		const auto gap = Line(std::format(R"({{"k":"gap","first":3,"last":3,"n":{{"{}":1}},"reason":"{}")",
			Name(a_kind), Name(a_reason)));
		const auto end = Line(R"({"k":"end","reason":"revert","last":3)");
		Require(RunText(a_root, firstRun).ends_with(gap + end), "Revert did not write the open gap before end.last");
	}

	void SaveTiming(const std::filesystem::path& a_root)
	{
		Recorder recorder({ .root = a_root, .runtime = "test" });
		recorder.NewGame();
		std::atomic_bool locked{};
		std::atomic_bool returning{};
		std::jthread contender;
		recorder.Save([&](const Record&) {
			contender = std::jthread([&] {
				auto lock = RecorderTestAccess::Lock(recorder);
				locked.store(true);
				locked.notify_one();
				returning.wait(false);
				std::this_thread::sleep_for(50ms);
			});
			locked.wait(false);
			returning.store(true);
			returning.notify_one();
			return true;
		});
	}

	void ExternalPayloads(const std::filesystem::path& a_root, std::ostream& a_points)
	{
		Recorder recorder({ .root = a_root, .runtime = "test" });
		recorder.NewGame();
		const auto epoch = recorder.Observe().epoch;
		const std::string fields = R"("v":1,"kind":"custom","occurrenceId":"42","rating":"general","certainty":"fact","source":"test")";
		const auto submit = [&](const std::string& a_json, float a_version = 1) {
			RecordExternal(recorder, epoch, 3.5, a_version, a_json.c_str());
		};

		submit("{" + fields + "}");
		auto boundary = "{" + fields + R"(,"padding":")";
		boundary.append(4096 - boundary.size() - 2, 'x');
		boundary += "\"}";
		Require(boundary.size() == 4096, "external test input was not sized to 4096 bytes");
		submit(boundary);
		boundary.insert(boundary.size() - 2, 1, 'x');
		submit(boundary);
		std::string korean;
		for (int i = 0; i < 200; ++i) {
			korean += "한";
		}
		submit("{" + fields + R"(,"text":)" + Quote(korean) + "}");
		submit("{" + fields + R"(,"text":)" + Quote(korean + "한") + "}");
		submit("{\r\n" + fields + ",\"other\":[null,true,false,-2.1e+4],\"text\":\"\\uD83D\\uDE00\"}");
		submit("{" + fields + ",}");
		submit("{" + fields + R"(,"source":"duplicate"})");
		submit("{" + fields + R"(,"nested":[{"name":1,"\u006eame":2}]})");
		submit("{" + fields + ",\"invalid\":\"\xc0\x80\"}");
		submit("{" + fields + R"(,"text":"\uD800"})");
		submit("{" + fields + R"(,"text":"\uDC00"})");
		submit("{" + fields + ",\"text\":\"a\tb\"}");
		RecordExternal(recorder, epoch, 3.5, 1.0f, nullptr);
		submit("[" + fields + "]");
		submit("{" + fields + R"(,"other":01})");
		submit("{" + fields + "}", 2);
		submit("{" + fields + "}", std::numeric_limits<float>::quiet_NaN());
		submit(R"({"v":2)" + fields.substr(5) + "}");
		submit(R"({"v":-1)" + fields.substr(5) + "}");
		submit(R"({"v":1e99999999)" + fields.substr(5) + "}");
		submit(R"({"v":"1")" + fields.substr(5) + "}");
		submit(R"({"v":1.00000000000000000001)" + fields.substr(5) + "}");
		submit(R"({"v":0.01e+2)" + fields.substr(5) + "}");
		submit(R"({"v":1,"kind":"custom","occurrenceId":"42","rating":"general","certainty":"fact"})");
		submit(R"({"v":1,"kind":"unknown","occurrenceId":"42","rating":"general","certainty":"fact","source":"test"})");
		submit(R"({"v":1,"kind":"custom","occurrenceId":"","rating":"general","certainty":"fact","source":"test"})");
		submit("{" + fields + R"(,"text":1})");
		const auto point = Save(recorder)->point;
		Require(point.cutoff == 6, "external rejections or acceptances consumed incorrect seqs");
		a_points << "external\t" << PointText(point) << "\t0\n";
	}

	void ExternalDepthAndNumbers(const std::filesystem::path& a_root)
	{
		Recorder recorder({ .root = a_root, .runtime = "test" });
		recorder.NewGame();
		const auto epoch = recorder.Observe().epoch;
		const auto& badJson = recorder.Counts().externalRejected.at(static_cast<std::size_t>(ExternalRejection::badJson));
		const std::string prefix = R"({"v":1,"kind":"custom","occurrenceId":"limits","rating":"general","certainty":"fact","source":"test","extra":)";
		const auto check = [&](std::string a_value, bool a_valid, const char* a_message) {
			const auto before = badJson.load();
			const auto json = prefix + a_value + '}';
			RecordExternal(recorder, epoch, 3.5, 1.0f, json.c_str());
			Require(badJson.load() == before + (a_valid ? 0 : 1), a_message);
		};
		check(std::string(31, '[') + "0" + std::string(31, ']'), true, "JSON depth 32 rejected");
		check(std::string(32, '[') + "0" + std::string(32, ']'), false, "JSON depth 33 accepted");
		std::string nestedObject = "0";
		for (int depth = 2; depth <= 32; ++depth) {
			nestedObject = R"({"key":)" + nestedObject + '}';
		}
		check(nestedObject, true, "JSON object depth 32 rejected");
		check(R"({"key":)" + nestedObject + '}', false, "JSON object depth 33 accepted");
		check("1e308", true, "finite JSON number rejected");
		check("1e309", false, "positive JSON overflow accepted");
		check("-1e309", false, "negative JSON overflow accepted");
		check("-1e-999", true, "JSON underflow rejected");
		Require(Save(recorder)->point.cutoff == 4, "valid depth and number inputs did not enter the queue");
	}

	void ExternalSyntaxAndText(const std::filesystem::path& a_root)
	{
		Recorder recorder({ .root = a_root, .runtime = "test" });
		recorder.NewGame();
		const auto epoch = recorder.Observe().epoch;
		const std::string fields = R"("kind":"custom","occurrenceId":"syntax")";
		const std::string values = R"(,"rating":"general","certainty":"fact","source":"test")";
		const auto withVersion = R"({"v":1,)" + fields;
		const auto body = withVersion + values;
		const auto valid = body + '}';
		const auto submit = [&](const std::string& a_json) {
			RecordExternal(recorder, epoch, 3.5, 1.0f, a_json.c_str());
		};
		const auto reject = [&](const std::string& a_json, ExternalRejection a_reason, const char* a_message) {
			const auto& counter = recorder.Counts().externalRejected.at(static_cast<std::size_t>(a_reason));
			const auto before = counter.load();
			submit(a_json);
			Require(counter.load() == before + 1, a_message);
		};

		using enum ExternalRejection;
		reject(valid + " 1", badJson, "trailing JSON number did not count as badJson");
		reject(valid + "{}", badJson, "trailing JSON object did not count as badJson");
		reject(body + R"(,"extra":[1,]})", badJson, "array trailing comma did not count as badJson");
		reject(body + ",}", badJson, "object trailing comma did not count as badJson");
		reject(body + R"(,"text":"\x"})", badJson, "unknown escape did not count as badJson");
		reject(body + R"(,"text":"\u123"})", badJson, "short Unicode escape did not count as badJson");
		reject(body + R"(,"text":"\uD83D\u0041"})", badJson, "invalid surrogate pair did not count as badJson");
		reject('{' + fields + values + '}', badSchema, "missing v did not count as badSchema");
		reject(withVersion + R"(,"rating":"invalid","certainty":"fact","source":"test"})",
			badSchema, "invalid rating did not count as badSchema");
		reject(withVersion + R"(,"rating":"general","certainty":"invalid","source":"test"})",
			badSchema, "invalid certainty did not count as badSchema");
		reject(withVersion + R"(,"rating":"general","certainty":"fact","source":""})",
			badSchema, "empty source did not count as badSchema");

		submit(body + ",\"text\":\"line\xe2\x80\xa8" "paragraph\xe2\x80\xa9" "end\"}");
		Require(Save(recorder)->point.cutoff == 1, "raw Unicode line and paragraph separators were not accepted");

		constexpr std::string_view smile = "\xf0\x9f\x98\x80";
		std::string emoji;
		for (int i = 0; i < 200; ++i) {
			emoji += smile;
		}
		submit(body + R"(,"text":)" + Quote(emoji) + '}');
		emoji += smile;
		reject(body + R"(,"text":)" + Quote(emoji) + '}', badSchema, "201 four-byte characters did not count as badSchema");
		Require(Save(recorder)->point.cutoff == 2, "200 four-byte characters were not accepted at the boundary");
		std::cout << "A1 external: syntax and schema rejections, Unicode separators and 200 four-byte code points\n";
	}

	unsigned g_moveAttempts{};
	unsigned g_moveFailures{};
	std::uint32_t g_moveError{ ERROR_SHARING_VIOLATION };

	std::uint32_t ShareViolation(const std::filesystem::path& a_temp, const std::filesystem::path& a_dest,
		std::uint32_t a_flags)
	{
		if (++g_moveAttempts <= g_moveFailures) {
			return g_moveError;
		}
		return MoveFileExW(a_temp.c_str(), a_dest.c_str(), a_flags) ? ERROR_SUCCESS : GetLastError();
	}

	void PublishRetry(const std::filesystem::path& a_root)
	{
		StoreStatus status;
		Store store(a_root, MakeRunFile(), status, ShareViolation);
		g_moveError = ERROR_SHARING_VIOLATION;
		g_moveAttempts = 0;
		g_moveFailures = 3;
		const auto started = Clock::now();
		store.Begin(NewId(), std::chrono::system_clock::now());
		Require(store.Open() && g_moveAttempts == 4 && Clock::now() - started >= 170ms &&
			std::filesystem::is_regular_file(a_root / "store.json"), "marker failed to publish on last retry");

		g_moveError = ERROR_ACCESS_DENIED;
		g_moveAttempts = 0;
		g_moveFailures = 2;
		store.Health("{}", 123, R"("journalDropped":0)");
		Require(g_moveAttempts == 3 && std::filesystem::is_regular_file(a_root / "health.json"),
			"health failed to publish after transient access denied");
		g_moveError = ERROR_DISK_FULL;
		g_moveAttempts = 0;
		g_moveFailures = 4;
		store.Health("{}", 456, R"("journalDropped":0)");
		Require(g_moveAttempts == 1 && store.Open(), "non-retryable publish error should not retry");
		g_moveError = ERROR_SHARING_VIOLATION;
		g_moveAttempts = 0;
		g_moveFailures = 4;
		store.Health("{}", 456, R"("journalDropped":0)");
		Require(g_moveAttempts == 4 && store.Open(), "health exceeded the three-retry cap");
		std::ifstream health(a_root / "health.json", std::ios::binary);
		const std::string text{ std::istreambuf_iterator<char>(health), {} };
		Require(Contains(text, R"("queuePeakBytes":123,)"), "failed publish replaced the previous health file");
		for (const auto& entry : std::filesystem::directory_iterator(a_root)) {
			Require(entry.path().extension() != ".tmp", "failed publish leaked a temporary file");
		}
		store.Close();
	}

	void FormKeyMatchesFormat()
	{
		const std::string_view prefixes[]{ "", "Skyrim.esm", "100%25.esp", "한글.esp", "%C7%D1.esp",
			std::string_view("a\0b", 3) };
		const std::uint32_t ids[]{ 0, 1, 0xF, 0x10, 0xFF, 0x100, 0xFFF, 0x1000,
			0xFFFFFF, 0x1000000, 0xFE000FFF, 0xFF000123, 0xFFFFFFFF };
		for (const auto id : ids) {
			for (const auto prefix : prefixes) {
				Require(plugin::FormKey(prefix, id) == std::format("{}:{:X}", prefix, id),
					"plugin form key changed bytes");
			}
			Require(plugin::FormKey("dyn", id, true) == std::format("dyn:{:08X}", id), "dynamic form key changed bytes");
			Require(plugin::FormKey("id", id, true) == std::format("id:{:08X}", id), "fileless form key changed bytes");
		}
	}

	void FileKeyCacheConcurrent()
	{
		constexpr std::size_t fileCount = 4;
		constexpr std::size_t workerCount = 8;
		const std::array<int, fileCount> files{};
		const std::array<std::string_view, fileCount> prefixes{
			"Skyrim.esm", "ExampleWithALongFilename.esp", "100%25.esl", "Update.esm"
		};
		plugin::FileKeyCache<fileCount> cache;
		std::atomic_uint reads{};
		const auto read = [&](std::size_t a_index) {
			++reads;
			return std::string(prefixes[a_index]);
		};
		std::array<std::array<std::string_view, fileCount>, workerCount> seen{};
		std::barrier start(static_cast<std::ptrdiff_t>(workerCount));
		std::array<std::jthread, workerCount> workers;
		for (std::size_t worker = 0; worker < workerCount; ++worker) {
			workers[worker] = std::jthread([&, worker] {
				std::string fallback;
				start.arrive_and_wait();
				seen[worker][0] = cache.Get(&files[0], fallback, [&] { return read(0); });
				for (std::size_t step = 0; step < fileCount - 1; ++step) {
					const auto index = 1 + (worker + step) % (fileCount - 1);
					seen[worker][index] = cache.Get(&files[index], fallback, [&] { return read(index); });
				}
			});
		}
		for (auto& worker : workers) {
			worker.join();
		}
		const auto initialReads = reads.load();
		Require(initialReads >= fileCount, "file key cache skipped a required read");
		for (std::size_t index = 0; index < fileCount; ++index) {
			std::string fallback;
			const auto hit = cache.Get(&files[index], fallback, [&] { return read(index); });
			Require(hit == prefixes[index], "file key cache returned the wrong prefix");
			for (const auto& worker : seen) {
				Require(worker[index] == hit && worker[index].data() == hit.data(),
					"concurrent lookups did not return the same published prefix");
			}
		}
		Require(reads == initialReads, "file key cache read again on a hit");
	}

	void FileKeyCacheFallback()
	{
		plugin::FileKeyCache<1> cache;
		const int first = 1;
		const int second = 2;
		std::string fallback;
		Require(cache.Get(&first, fallback, [] { return std::string{}; }).empty(),
			"empty file name did not return an empty prefix");
		Require(cache.Get(&first, fallback, [] { return std::string("First.esm"); }) == "First.esm",
			"empty file name was cached");
		Require(cache.Get(&second, fallback, [] { return std::string("Second.esm"); }) == "Second.esm",
			"full file key cache did not use the uncached prefix");
		Require(cache.Get(&second, fallback, [] { return std::string("SecondAgain.esm"); }) == "SecondAgain.esm",
			"full file key cache retained an uncached prefix");
		Require(cache.Get(&first, fallback, [] { return std::string{}; }) == "First.esm",
			"full file key cache lost a published prefix");
	}

	void EntityCacheIdentityAndBytes()
	{
		const auto now = Clock::now();
		EntityCache<1> cache(now);
		int player, base, otherBase, otherForm;
		const char firstName[] = "한\"글\\\n";
		const char sameNameAtNewAddress[] = "한\"글\\\n";
		EntityIdentity identity{ &player, 20, 3, &base, firstName, EntityCacheGeneration() };
		unsigned builds = 0;
		const auto get = [&](std::string_view a_key) {
			std::string json;
			if (!cache.Append(identity, now, json)) {
				++builds;
				json = FormatEntity(a_key, identity.name);
				cache.Store(identity, now, identity.name, json, true, false);
			}
			return json;
		};

		const auto first = get("player");
		Require(first == R"({"key":"player","name":"한\"글\\\n"})" && get("player") == first && builds == 1,
			"entity cache did not preserve byte-identical player JSON on a hit");
		identity.name = sameNameAtNewAddress;
		Require(get("player") == first && builds == 2, "entity cache did not rebuild for a changed name pointer");
		identity.formId = 0xFF000123;
		const auto oldActorKey = "ref=dyn:FF000123;base=Skyrim.esm:3";
		const auto actorJson = get(oldActorKey);
		Require(actorJson == R"({"key":"ref=dyn:FF000123;base=Skyrim.esm:3","name":"한\"글\\\n"})" && builds == 3,
			"entity cache did not rebuild for a changed FormID");
		identity.actorBase = &otherBase;
		Require(get(oldActorKey) == actorJson && builds == 4, "entity cache did not rebuild for a changed base address");
		identity.actorBaseId = 4;
		const auto newActorKey = "ref=dyn:FF000123;base=Skyrim.esm:4";
		Require(get(newActorKey) == R"({"key":"ref=dyn:FF000123;base=Skyrim.esm:4","name":"한\"글\\\n"})" && builds == 5,
			"entity cache did not rebuild for a new base FormID at the same address");
		const auto previous = identity;
		identity.form = &otherForm;
		get(newActorKey);
		std::string json = "{";
		Require(builds == 6 && !cache.Append(previous, now, json) && json == "{" && cache.Append(identity, now, json) &&
			json == "{" + get(newActorKey),
			"entity cache retained an evicted form, matched two form addresses or did not append to the body");
		std::cout << "entity cache: identical JSON on hits, miss for changed base FormID at same address, bounded eviction\n";
	}

	void EntityCacheExpiry(const std::filesystem::path& a_root)
	{
		EntityCachePoll poll;
		const auto now = Clock::now();
		EntityCache<1> cache(now);
		int player;
		char name[] = "Alice";
		EntityIdentity identity{ .form = &player, .formId = 20, .name = name };
		poll.ObservePlayerName(name, name);
		const auto verifyExpiry = [&](auto a_action, const char* a_failure) {
			identity.generation = EntityCacheGeneration();
			const auto previous = FormatEntity("player", name);
			cache.Store(identity, now, name, previous, true, false);
			std::string cached;
			Require(cache.Append(identity, now, cached) && cached == previous, "could not prime the entity cache");
			a_action();
			identity.generation = EntityCacheGeneration();
			Require(!cache.Append(identity, now, cached), a_failure);
		};
		const auto generation = EntityCacheGeneration();
		poll.ObservePlayerName(name, name);
		Require(EntityCacheGeneration() == generation, "cache generation changed for an unchanged name");
		verifyExpiry([&] {
			std::copy_n("Sofia", sizeof(name), name);
			poll.ObservePlayerName(name, name);
		}, "entity cache kept the old name at a reused address");
		cache.Store(identity, now, name, FormatEntity("player", name), true, false);
		std::string renamed;
		Require(cache.Append(identity, now, renamed) && renamed == R"({"key":"player","name":"Sofia"})",
			"entity cache did not accept the new name");
		const char movedName[] = "Sofia";
		verifyExpiry([&] { poll.ObservePlayerName(movedName, movedName); },
			"player name sampling missed a changed pointer with the same text");

		Recorder recorder({ .root = a_root, .runtime = "test" });
		verifyExpiry([&] { recorder.NewGame(); }, "new game did not expire the entity cache");
		verifyExpiry([&] { recorder.PreLoad(); }, "PreLoad did not expire the entity cache");
		verifyExpiry([&] { recorder.PostLoad(false); }, "failed load did not expire the entity cache");
		recorder.PreLoad();
		verifyExpiry([&] { recorder.PostLoad(true); }, "load did not expire the entity cache");
		verifyExpiry([&] { recorder.Revert(); }, "Revert did not expire the entity cache");
		verifyExpiry([&] {
			Require(recorder.World(recorder.Observe().epoch, false, false), "entity cache test could not start a coc run");
		}, "coc did not expire the entity cache");
		std::cout << "entity cache generation: same-address rename and pointer change expire immediately, "
			"new game, PreLoad, failed/successful load, Revert and coc expire\n";
	}

	// The cache compares form addresses and never reads them, so fixed ones keep the slots the same on every run.
	const void* FakeForm(std::size_t a_index)
	{
		return reinterpret_cast<const void*>(0x10000 + a_index * 0x20);
	}

	void EntityCacheNameRecheck()
	{
		constexpr std::size_t capacity = 64;
		const auto started = Clock::now();
		EntityCache<capacity> cache(started);
		std::array<std::string, 8> names;
		std::vector<EntityIdentity> identities;
		for (std::size_t i = 0; i < names.size(); ++i) {
			names[i] = std::format("Name{}", i);
			identities.push_back({ .form = FakeForm(i), .formId = static_cast<std::uint32_t>(i + 1),
				.name = names[i].c_str(), .generation = EntityCacheGeneration() });
			cache.Store(identities[i], started, names[i], FormatEntity(std::to_string(i), names[i]), true, false);
		}
		unsigned reads = 0;
		const char* unreadable = nullptr;
		const auto read = [&](const char* a_name) -> std::optional<std::string> {
			++reads;
			return a_name == unreadable ? std::nullopt : std::optional<std::string>(a_name);
		};
		auto now = started;
		const auto cached = [&](std::size_t a_index) {
			std::string json;
			return cache.Append(identities[a_index], now, json) && json == FormatEntity(std::to_string(a_index), names[a_index]);
		};
		for (std::size_t i = 0; i < names.size(); ++i) {
			Require(cached(i), "entity name recheck test lost an entry to a slot collision");
		}

		// The worker wakes every 250 ms. Unchanged names stay cached however many periods pass.
		const auto run = [&](Clock::duration a_time) {
			for (const auto end = now + a_time; now < end;) {
				now += 250ms;
				cache.RecheckNames(now, read);
			}
		};
		run(cache.recheckPeriod);
		Require(reads == names.size(), "one period has to read every cached name exactly once");
		run(100s);
		for (std::size_t i = 0; i < names.size(); ++i) {
			Require(cached(i), "an unchanged entity left the cache after the recheck period");
		}

		// Same address, same length, new bytes: the old JSON may stay for one period at most.
		names[3][0] = 'G';
		unreadable = names[5].c_str();
		run(cache.recheckPeriod);
		std::string json;
		Require(!cache.Append(identities[3], now, json), "a name changed in place kept the old JSON for a whole period");
		Require(!cache.Append(identities[5], now, json), "an unreadable name kept its cached JSON");
		Require(cached(0) && cached(7), "the recheck dropped an entity whose name did not change");
		cache.Store(identities[3], now, names[3], FormatEntity("3", names[3]), true, false);
		Require(cached(3), "the entity cache did not accept the renamed entity");

		// A long stall costs one pass over the table. A load during the pass stops the reads.
		reads = 0;
		now += 10min;
		Require(!cached(0), "a hit used a name that was last read 10 minutes ago");
		cache.RecheckNames(now, read);
		Require(reads == names.size() - 1, "a stalled worker has to read each cached name once");
		Require(cached(0), "the recheck did not renew an unchanged name after a stall");
		reads = 0;
		now += 10min;
		cache.RecheckNames(now, [&](const char* a_name) {
			InvalidateEntityCache();
			return read(a_name);
		});
		Require(reads == 1, "the recheck kept reading names of a generation that expired during the pass");
		reads = 0;
		run(cache.recheckPeriod);
		Require(reads == 0, "the recheck read names of an expired generation");
		std::cout << "entity name recheck: unchanged names stay cached for 120 s, a rename in place or an unreadable name "
			"drops within one pass, one pass after a stall, a load stops the pass\n";
	}

	// Rename at random times under a worker that is late by random amounts. However late it is, a
	// lookup must never return a name that was replaced more than 30 s ago.
	void EntityCacheNameAge()
	{
		std::mt19937 random(20261223);
		const auto milliseconds = [&](int a_low, int a_high) {
			return std::chrono::milliseconds(std::uniform_int_distribution(a_low, a_high)(random));
		};
		std::size_t stale = 0;
		for (unsigned round = 0; round < 200; ++round) {
			const auto started = Clock::now();
			EntityCache<64> cache(started);
			char name[] = "Name0";
			const EntityIdentity identity{ .form = FakeForm(round % 64), .formId = 1, .name = name,
				.generation = EntityCacheGeneration() };
			const auto stalls = round % 2 == 1;
			auto now = started;
			auto wake = started;
			auto rename = started + milliseconds(1, 60'000);
			auto renamed = started;
			std::string previous;
			unsigned builds = 0;
			for (const auto end = started + 5min; now < end; now += milliseconds(1, 400)) {
				if (now >= rename) {
					previous = FormatEntity("key", name);
					++name[4];
					renamed = now;
					rename = now + (stalls ? milliseconds(31'000, 90'000) : 10min);
				}
				if (now >= wake) {
					cache.RecheckNames(now, [](const char* a_name) { return std::optional<std::string>(a_name); });
					wake = now + (stalls && random() % 40 == 0 ? milliseconds(5'000, 60'000) : milliseconds(250, 1'500));
				}
				std::string json;
				if (!cache.Append(identity, now, json)) {
					++builds;
					cache.Store(identity, now, name, FormatEntity("key", name), true, false);
				} else if (json == previous) {
					++stale;
					Require(now - renamed <= 30s, "a name changed in place was still returned after 30 s");
				} else {
					Require(json == FormatEntity("key", name), "the entity cache returned a name the form never had");
				}
			}
			Require(stalls || builds <= 2, "a worker that is at most 1.5 s late let an unchanged name expire");
		}
		Require(stale > 0, "the name age test never saw a replaced name");
		std::cout << "entity name age: 200 random runs, replaced names returned for at most 30 s even while the worker stalls\n";
	}

	void EntityCacheLateStore()
	{
		const auto started = Clock::now();
		EntityCache<1> cache(started);
		char name[] = "Alice";
		const EntityIdentity identity{ .form = FakeForm(0), .formId = 1, .name = name, .generation = EntityCacheGeneration() };
		const auto oldJson = FormatEntity("key", name);
		const std::string oldName = name;
		std::copy_n("Sofia", sizeof(name), name);
		const auto newJson = FormatEntity("key", name);
		std::string json;

		// This thread copied "Alice" at the start and stores it after another thread stored "Sofia".
		cache.Store(identity, started + 1ms, name, newJson, true, false);
		cache.Store(identity, started, oldName, oldJson, true, false);
		Require(cache.Append(identity, started + 2ms, json) && json == newJson, "a late store put the old name back");

		// The same store during a recheck: the pass must not judge the entry it did not read.
		cache.RecheckNames(started + 30s, [&](const char*) {
			cache.Store(identity, started + 31s, name, newJson, true, false);
			return std::optional(oldName);
		});
		json.clear();
		Require(cache.Append(identity, started + 60s, json) && json == newJson, "the recheck dropped an entry stored after its read");

		// Without a newer entry the old name is accepted, but only until 30 s after it was copied.
		InvalidateEntityCache();
		auto alone = identity;
		alone.generation = EntityCacheGeneration();
		cache.Store(alone, started, oldName, oldJson, true, false);
		Require(cache.Append(alone, started + 30s, json) && !cache.Append(alone, started + 30s + 1ms, json),
			"the age of a late store was not counted from its copy");
		std::cout << "entity cache late store: an older copy never replaces a newer name, age counts from the copy\n";
	}

	void EntityCacheConcurrent()
	{
		const auto now = Clock::now();
		EntityCache<16> cache(now);
		constexpr std::size_t forms = 64;
		const std::string name(40, 'n');
		const auto generation = EntityCacheGeneration();
		const auto identity = [&](std::size_t a_index) {
			return EntityIdentity{ .form = FakeForm(a_index), .formId = static_cast<std::uint32_t>(a_index + 1),
				.name = name.c_str(), .generation = generation };
		};
		cache.Store(identity(0), now, name, FormatEntity("0", name), true, false);
		const auto stored = [&] {
			std::string json;
			return cache.Append(identity(0), now, json) && json == FormatEntity("0", name);
		};
		bool shared = stored();
		std::jthread([&] { shared = shared && stored(); }).join();
		Require(shared, "an entity stored on one thread was built again on another");

		std::atomic_bool wrong{};
		std::atomic_uint64_t hits{};
		{
			std::vector<std::jthread> threads;
			for (std::size_t t = 0; t < 6; ++t) {
				threads.emplace_back([&, t] {
					for (std::size_t i = 0; i < 20000; ++i) {
						const auto index = (i * 7 + t) % forms;
						const auto expected = FormatEntity(std::to_string(index), name);
						std::string json;
						if (cache.Append(identity(index), now, json)) {
							if (json != expected) {
								wrong = true;
							}
							++hits;
						} else {
							cache.Store(identity(index), now, name, expected, true, false);
						}
					}
				});
			}
			threads.emplace_back([&] {
				for (std::size_t i = 0; i < 2000; ++i) {
					// Every other pass reports a changed name, so entries are also dropped under load.
					cache.RecheckNames(now + (i + 1) * 2s, [&](const char*) { return std::optional<std::string>(i % 2 ? name : "x"); });
				}
			});
		}
		Require(!wrong, "a concurrent entity cache read returned another entity's JSON");
		Require(hits > 0, "the concurrent entity cache test never hit the cache");
		std::cout << "entity cache threads: one build serves every thread, " << hits << " concurrent hits returned their own JSON\n";
	}

	void EntityCacheCopyAndKeyFailures()
	{
		const auto now = Clock::now();
		EntityCache<1> cache(now);
		int form;
		std::string cached;
		const char name[] = "Lydia";
		const EntityIdentity identity{ .form = &form, .name = name, .generation = EntityCacheGeneration() };
		cache.Store(identity, now, "", FormatEntity("Skyrim.esm:1", ""), false, false);
		Require(!cache.Append(identity, now, cached), "entity cache stored JSON after a failed name copy");
		cache.Store(identity, now, name, FormatEntity(":1", name), true, true);
		Require(!cache.Append(identity, now, cached), "entity cache stored JSON with a fallback key");
		const auto json = FormatEntity("Skyrim.esm:1", name);
		cache.Store(identity, now, name, json, true, false);
		Require(cache.Append(identity, now, cached) && cached == json, "entity cache did not cache successful name and key reads");
		std::cout << "entity cache admission: failed name copy skipped, fallback key skipped, successful name/key stored\n";
	}

	void AppendQuotedMatchesQuote()
	{
		struct Sample
		{
			std::string_view text;
			std::string_view quoted;
		};
		const Sample samples[]{
			{ "", R"("")" },
			{ R"(a"b\c)", R"("a\"b\\c")" },
			{ std::string_view("a\0\b\f\n\r\t\x1F\x7F", 9), R"("a\u0000\u0008\u000c\n\r\t\u001f\u007f")" },
			{ "\xC2\x80\xC2\x9F\xC2\xA0", "\"\\u0080\\u009f\xC2\xA0\"" },
			{ "\xE2\x80\xA8\xE2\x80\xA9", R"("\u2028\u2029")" },
			{ "한글\xF0\x9F\x98\x80", "\"한글\xF0\x9F\x98\x80\"" },
			{ "\xFF\xC0\xAF\xED\xA0\x80", R"("\ufffd\ufffd\ufffd\ufffd\ufffd\ufffd")" },
			{ "\xE2\x80", R"("\ufffd\ufffd")" },
			{ "\xE2!\x82", R"("\ufffd!\ufffd")" }
		};
		const std::string field = R"({"field":)";
		for (const auto& sample : samples) {
			auto json = field;
			AppendQuoted(json, sample.text);
			Require(json == field + Quote(sample.text), "append changed Quote output bytes");
			Require(std::string_view(json).substr(field.size()) == sample.quoted, "quoted text changed legacy escape bytes");
		}
	}

	void TravelOriginState()
	{
		const auto t0 = Clock::now();
		recorder::plugin::TravelOrigin travel;
		const plugin::TravelPlace origin{ 1, 2, 3 };
		travel.Map(1, true, origin, t0);
		travel.Map(1, false, {}, t0);
		travel.Play(1, t0 + 200ms);
		Require(travel.Take(1) == origin, "short grace window after map close dropped origin prematurely");
		travel.Map(1, true, origin, t0);
		travel.Map(1, false, {}, t0);
		travel.Play(1, t0 + 1100ms);
		Require(!travel.Take(1), "map-only visit retained a travel origin past grace window");
		travel.Map(1, true, origin, t0);
		travel.Map(1, false, {}, t0);
		travel.Move(1);
		Require(!travel.Take(1), "walk move without loading retained a travel origin");
		travel.Map(1, true, origin, t0);
		travel.Map(1, false, {}, t0);
		travel.Loading(1, true, t0);
		travel.Loading(1, false, t0 + 100ms);
		travel.Move(1);
		travel.Play(1, t0 + 500ms);
		Require(travel.Take(1) == origin && !travel.Take(1), "fast travel failed to preserve origin across load-close move");
		travel.Map(1, true, plugin::TravelPlace{ 4, 5, 6 }, t0);
		travel.Map(1, false, {}, t0);
		travel.Loading(1, true, t0);
		travel.Loading(1, false, t0 + 100ms);
		travel.Play(1, t0 + 2500ms);
		Require(!travel.Take(1), "non-fast-travel loading did not expire travel origin");
		travel.Map(1, true, origin, t0);
		Require(!travel.Take(2), "new epoch reused a travel origin");
		travel.Map(1, true, origin, t0);
		Require(!travel.Take(2), "stale map event reopened a travel origin");
		travel.Map(2, true, plugin::TravelPlace{}, t0);
		travel.Map(2, false, {}, t0);
		travel.Play(2, t0 + 200ms);
		Require(travel.Take(2) == plugin::TravelPlace{}, "captured place with all zero IDs was lost");
		travel.Map(2, true, {}, t0);
		Require(!travel.Take(2), "opening the map without a player created an origin");
	}

	void EquipScheduleState()
	{
		recorder::plugin::EquipSchedule equipment;
		const Observation run{ 1, true, NewId(), true, false };
		const auto t0 = Clock::time_point{};
		const std::uint32_t actor = 42;
		const std::vector onlyActor{ actor };

		equipment.Ensure(run, actor, false, t0);
		Require(equipment.TakeDue(run, t0 + 2s).empty(), "unchanged actor with a snapshot was rescheduled");
		equipment.Ensure(run, actor, true, t0);
		equipment.Ensure(run, actor, true, t0 + 1s);
		Require(equipment.TakeDue(run, t0 + 1499ms).empty(), "baseline was due before settling");
		Require(equipment.TakeDue(run, t0 + 1500ms) == onlyActor, "repeated baseline request postponed the deadline");
		Require(equipment.TakeDue(run, t0 + 2s).empty(), "due reservation was consumed twice");

		equipment.Changed(run, actor, t0 + 2s);
		equipment.Changed(run, actor, t0 + 3s);
		Require(equipment.TakeDue(run, t0 + 3500ms).empty(), "new equip event did not extend the deadline");
		equipment.Changed(run, actor, t0 + 4s);
		equipment.Changed(run, actor, t0 + 5s);
		equipment.Changed(run, actor, t0 + 6s);
		Require(equipment.TakeDue(run, t0 + 6999ms).empty(), "equip deadline was earlier than the 5-second cap");
		Require(equipment.TakeDue(run, t0 + 7s) == onlyActor, "equip burst exceeded the 5-second cap");

		equipment.Unavailable(run, actor);
		Require(equipment.TakeDue(run, t0 + 10s).empty(), "unavailable actor was retried before reappearing");
		const Observation laterEpoch{ 2, true, run.run, true, false };
		equipment.Ensure(laterEpoch, actor, false, t0 + 10s);
		Require(equipment.TakeDue(laterEpoch, t0 + 11499ms).empty(), "returning actor did not get a fresh deadline");
		Require(equipment.TakeDue(laterEpoch, t0 + 11500ms) == onlyActor,
			"returning actor with a snapshot lost its pending observation");

		equipment.Changed(laterEpoch, actor, t0 + 12s);
		equipment.Unavailable(laterEpoch, actor);
		equipment.Ensure(laterEpoch, actor, true, t0 + 13s);
		Require(equipment.TakeDue(run, t0 + 14s).empty(), "old epoch consumed the current reservation");
		Require(equipment.TakeDue(laterEpoch, t0 + 13500ms) == onlyActor,
			"unavailability or retry replaced a newer equip burst");

		equipment.Unavailable(laterEpoch, actor);
		equipment.Changed(laterEpoch, actor + 1, t0 + 14s);
		const Observation nextRun{ 3, true, NewId(), false, false };
		equipment.Ensure(nextRun, actor, false, t0 + 15s);
		equipment.Unavailable(laterEpoch, actor);
		equipment.Changed(laterEpoch, actor + 1, t0 + 15s);
		equipment.Ensure(nextRun, actor, false, t0 + 16s);
		Require(equipment.TakeDue(nextRun, t0 + 18s).empty(), "new run inherited an old equip reservation or retry");

		equipment.Unavailable(nextRun, actor);
		equipment.Changed(nextRun, actor, t0 + 19s);
		Require(equipment.TakeDue(nextRun, t0 + 20499ms).empty(), "equip change bypassed settling after unavailability");
		Require(equipment.TakeDue(nextRun, t0 + 20500ms) == onlyActor, "equip change did not restore an unavailable actor");

		equipment.Ensure(nextRun, actor, true, t0 + 21s);
		equipment.Changed(nextRun, actor, t0 + 22s);
		equipment.Changed(nextRun, actor, t0 + 20s);
		Require(equipment.TakeDue(nextRun, t0 + 23499ms).empty(), "older equip change shortened an existing deadline");
		equipment.Changed(nextRun, actor, t0 + 23s);
		equipment.Changed(nextRun, actor, t0 + 24s);
		equipment.Changed(nextRun, actor, t0 + 25s);
		Require(equipment.TakeDue(nextRun, t0 + 25999ms).empty(), "equip burst settled before the cap from Ensure");
		Require(equipment.TakeDue(nextRun, t0 + 26s) == onlyActor, "equip burst did not cap at five seconds from Ensure");
		std::cout << "A1 equip: settled baseline, burst cap, returning teammate, epoch and run transitions\n";
	}

	void PauseForKill(const char* a_mark)
	{
		std::osyncstream(std::cout) << a_mark << std::endl;
		for (;;) {
			std::this_thread::sleep_for(1s);
		}
	}

	class CrashFile final : public RunFile
	{
	public:
		explicit CrashFile(bool a_half) : _half(a_half) {}
		std::uint32_t Open(const std::filesystem::path& a_path) override { return _file->Open(a_path); }
		std::uint32_t Flush() override { return _file->Flush(); }
		void Close() noexcept override { _file->Close(); }

		std::uint32_t Append(std::string_view a_line) override
		{
			if (a_line.starts_with(R"({"k":"ev","seq":2,)")) {
				if (_half) {
					Require(_file->Append(a_line.substr(0, a_line.size() / 2)) == 0, "partial WriteFile failed");
					PauseForKill("HALF");
				}
				PauseForKill("BLOCK");
			}
			return _file->Append(a_line);
		}

	private:
		const bool _half;
		std::unique_ptr<RunFile> _file{ MakeRunFile() };
	};

	void CrashChild(const std::filesystem::path& a_root, std::wstring_view a_mode)
	{
		auto file = a_mode == L"random" ? MakeRunFile() : std::make_unique<CrashFile>(a_mode == L"half");
		Recorder recorder({ .root = a_root, .runtime = "crash-test" }, std::move(file));
		recorder.NewGame();
		for (unsigned i = 1; i <= 64; ++i) {
			Require(EventAt(recorder, i) == i, "child dropped an event");
			if (i % 4 == 0 || i == 2) {
				recorder.Save([&](const Record& a_record) {
					const auto decoded = Decode(kRecordVersion, a_record);
					std::string message = "POINT " + PointText(decoded.head.point) + ' ';
					for (const auto byte : a_record) {
						message += std::format("{:02x}", std::to_integer<unsigned>(byte));
					}
					std::osyncstream(std::cout) << message << std::endl;
					if (a_mode == L"save") {
						PauseForKill("SAVE");
					}
					return true;
				});
			}
			std::osyncstream(std::cout) << "EVENT " << i << std::endl;
			std::this_thread::sleep_for(1ms);
		}
		PauseForKill("DONE");
	}
}

int wmain(int argc, wchar_t* argv[])
{
	try {
		if (argc == 4 && std::wstring_view(argv[1]) == L"--crash-child") {
			CrashChild(argv[2], argv[3]);
			return 1;
		}
		if (argc != 2) {
			std::cerr << "usage: recorder_core_test <new store directory>\n";
			return 1;
		}
		const std::filesystem::path root(argv[1]);
		Require(std::filesystem::create_directories(root), "test output directory must be new");
		std::ofstream points(root / "points.tsv");
		Require(static_cast<bool>(points), "could not create point manifest");
		SettingsParsing();
		WriterPollsForEvents(root / "writer-polling");
		WriterNotifications(root);
		NumberMatchesFormat();
		AdapterDiagnostics(root);
		StatBaselineDiagnostics(root);
		StatBaselineNewRun(root / "stat-baseline-new-run");
		KindAndMetricNames();
		Condition1State(root / "state");
		TestDamage(root / "damage-lifecycle");
		TestCombat();
		TestAnim();
		TestLife();
		AnimationCaptureLifecycle(root / "anim-lifecycle");
		AnimationMappingRetry(root / "anim-mapping");
		AnimationDrainBudget(root / "anim-budget");
		AnimationDrainSubmitFailure(root / "anim-drain-failure");
		AnimationWorkerShutdown(root / "anim-shutdown");
		AnimationMetrics(root / "anim-metrics");
		Condition1Baseline(root / "baseline");
		Condition1CompletedQuests(root / "completed-quests", points);
		Condition3Queue(root / "queue", points);
		Condition3BaselineRetry(root / "baseline-retry", points);
		Condition3PolledCell(root / "polled-cell", points);
		Condition4Failure(root, points, ERROR_DISK_FULL, "disk-full");
		Condition4Failure(root, points, ERROR_ACCESS_DENIED, "access-denied");
		Condition4Failure(root, points, ERROR_PATH_NOT_FOUND, "folder-deleted");
		Condition4Schema(root / "future");
		DetailQueueLimit(root / "detail-queue", points);
		DetailBudget(root / "detail-budget", points);
		GapQueueBytes(root / "gap-queue-bytes");
		BoundedGapSwitches(root / "gap-queue-oversize", points, GapReason::queue, Kind::external, GapReason::oversize);
		BoundedGapSwitches(root / "gap-queue-budget", points, GapReason::queue, Kind::menu, GapReason::budget);
		BoundedGapSwitches(root / "gap-budget-oversize", points, GapReason::budget, Kind::external, GapReason::oversize);
		InvalidGapEnums(root / "invalid-gap-enums");
		GapAcrossLoadAndRevert(root / "gap-revert-budget", Kind::menu, GapReason::budget);
		GapAcrossLoadAndRevert(root / "gap-revert-oversize", Kind::external, GapReason::oversize);
		SaveTiming(root / "save-timing");
		ExternalPayloads(root / "external", points);
		ExternalDepthAndNumbers(root / "external-depth-numbers");
		ExternalSyntaxAndText(root / "external-syntax-text");
		PublishRetry(root / "publish");
		FormKeyMatchesFormat();
		FileKeyCacheConcurrent();
		FileKeyCacheFallback();
		EntityCacheIdentityAndBytes();
		EntityCacheExpiry(root / "entity-cache-expiry");
		EntityCacheNameRecheck();
		EntityCacheNameAge();
		EntityCacheLateStore();
		EntityCacheConcurrent();
		EntityCacheCopyAndKeyFailures();
		AppendQuotedMatchesQuote();
		TravelOriginState();
		EquipScheduleState();
#if TN_MENU_TRACE
		MenuTraceRecording(root / "menu-trace");
		TraceBufferRecording();
		TraceNesting();
		TracePathCost(root / "trace-cost");
#endif
		return 0;
	} catch (const std::exception& error) {
		std::cerr << error.what() << '\n';
		return 1;
	}
}
