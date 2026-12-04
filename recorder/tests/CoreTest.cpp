#include "Recorder.h"
#include "../src/PollState.h"

#include <algorithm>
#include <atomic>
#include <format>
#include <fstream>
#include <iostream>
#include <limits>
#include <sstream>
#include <stdexcept>
#include <syncstream>
#include <vector>
#include <Windows.h>

using namespace recorder;
using namespace std::chrono_literals;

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
		Condition1State(root / "state");
		Condition1Baseline(root / "baseline");
		Condition1CompletedQuests(root / "completed-quests", points);
		Condition3Queue(root / "queue", points);
		Condition3BaselineRetry(root / "baseline-retry", points);
		Condition3PolledCell(root / "polled-cell", points);
		Condition4Failure(root, points, ERROR_DISK_FULL, "disk-full");
		Condition4Failure(root, points, ERROR_ACCESS_DENIED, "access-denied");
		Condition4Failure(root, points, ERROR_PATH_NOT_FOUND, "folder-deleted");
		Condition4Schema(root / "future");
		return 0;
	} catch (const std::exception& error) {
		std::cerr << error.what() << '\n';
		return 1;
	}
}
