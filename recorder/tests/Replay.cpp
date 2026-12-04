#include "Recorder.h"

#include <algorithm>
#include <charconv>
#include <fstream>
#include <iostream>
#include <map>
#include <ranges>
#include <stdexcept>
#include <vector>

using namespace recorder;

namespace
{
	struct Signal
	{
		double ms;
		std::size_t line;
		std::vector<std::string> fields;
	};

	struct Trace
	{
		bool old{};
		std::vector<Signal> signals;
	};

	Trace Read(const std::filesystem::path& a_path)
	{
		std::ifstream file(a_path);
		std::string line;
		constexpr std::string_view header = "# tn-trace 1, probe 0.0.";
		if (!std::getline(file, line) || !line.starts_with(header)) {
			throw std::runtime_error("invalid trace header");
		}
		Trace trace;
		const auto patch = std::stoul(line.substr(header.size()));
		trace.old = patch <= 5;
		for (std::size_t number = 2; std::getline(file, line); ++number) {
			if (line.empty() || line[0] == '#') {
				continue;
			}
			std::vector<std::string> fields;
			for (const auto field : line | std::views::split('\t')) {
				fields.emplace_back(field.begin(), field.end());
			}
			if (fields.size() < 3) {
				throw std::runtime_error("short trace line " + std::to_string(number));
			}
			const auto ms = std::stod(fields.front());
			fields.erase(fields.begin(), fields.begin() + 2);
			trace.signals.push_back({ ms, number, std::move(fields) });
		}
		return trace;
	}

	struct Saved
	{
		Head head;
		bool external{};
	};

	struct Counts
	{
		std::size_t parents{};
		std::size_t starts{};
		std::size_t saves{};
		std::size_t oldParents{};
		std::size_t oldStarts{};
		std::size_t unfinished{};
	};

	class ReplayFile final : public RunFile
	{
	public:
		explicit ReplayFile(std::vector<std::string>& a_starts, std::size_t& a_saves) :
			_starts(a_starts), _saves(a_saves)
		{}

		std::uint32_t Open(const std::filesystem::path& a_path) override { return _file->Open(a_path); }
		std::uint32_t Flush() override { return _file->Flush(); }
		void Close() noexcept override { _file->Close(); }

		std::uint32_t Append(std::string_view a_line) override
		{
			if (const auto error = _file->Append(a_line)) {
				return error;
			}
			if (a_line.starts_with(R"({"k":"run",)")) {
				const auto field = a_line.find(R"("by":")");
				const auto start = field + std::string_view(R"("by":")").size();
				_starts.emplace_back(a_line.substr(start, a_line.find('"', start) - start));
			} else if (a_line.starts_with(R"({"k":"save",)")) {
				++_saves;
			}
			return 0;
		}

	private:
		std::unique_ptr<RunFile> _file{ MakeRunFile() };
		std::vector<std::string>& _starts;
		std::size_t& _saves;
	};

	std::string Parent(const Head& a_head, const std::map<std::string, Saved>& a_points)
	{
		std::string parent = "-";
		std::uint64_t newest = 0;
		for (const auto& [id, saved] : a_points) {
			const auto& point = saved.head.point;
			if (point.run == a_head.point.run && point.cutoff < a_head.point.cutoff &&
				(parent == "-" || point.cutoff > newest)) {
				newest = point.cutoff;
				parent = id;
			}
		}
		if (parent == "-" && a_head.ancestors.front().run) {
			for (const auto& [id, saved] : a_points) {
				if (saved.head.point == a_head.ancestors.front()) {
					return id;
				}
			}
			throw std::runtime_error("co-save refers to an unknown parent point");
		}
		return parent;
	}

	bool Replay(const std::filesystem::path& a_path, const std::filesystem::path& a_store, Counts& a_counts)
	{
		const auto trace = Read(a_path);
		std::map<std::string, Saved> points;
		std::vector<std::string> starts;
		std::vector<std::pair<std::size_t, std::string>> expectedStarts;
		std::size_t diskSaves = 0;
		std::size_t localSaves = 0;
		bool matched = true;
		bool mainMenu = true;
		bool loadingMenu = false;
		bool pendingLoad = false;
		bool newGame = false;
		std::optional<double> observeAt;
		const auto label = a_path.filename().string();
		auto mismatch = [&](std::size_t a_line, const std::string& a_detail) {
			std::cerr << label << ':' << a_line << ": " << a_detail << '\n';
			matched = false;
		};

		// A co-save loaded before its ID is produced by this trace came from outside it.
		for (const auto& signal : trace.signals) {
			const auto& fields = signal.fields;
			const auto& op = fields.front();
			if (op == "csload" && fields.at(1) != "-" && !points.contains(fields.at(1))) {
				points.emplace(fields.at(1), Saved{ Head{ NewId(), { NewId(), 0 }, {} }, true });
			} else if (op == "cssave" && fields.at(3) == "ok") {
				points.try_emplace(fields.at(1));
			}
		}
		std::erase_if(points, [](const auto& a_entry) { return !a_entry.second.external; });

		{
			const auto store = a_store / (a_path.stem() += '-' + Hex(NewId()));
			Recorder recorder({ .root = store, .runtime = "trace" }, std::make_unique<ReplayFile>(starts, diskSaves));
			auto observe = [&] {
				auto snapshot = recorder.Observe();
				if (!snapshot.active) {
					recorder.World(snapshot.epoch, mainMenu, loadingMenu);
				}
				observeAt.reset();
			};
			for (const auto& signal : trace.signals) {
				if (observeAt && signal.ms >= *observeAt) {
					observe();
				}
				const auto& fields = signal.fields;
				const auto& op = fields.front();
				if (op == "preload") {
					recorder.PreLoad();
					pendingLoad = true;
				} else if (op == "postload") {
					recorder.PostLoad(fields.at(1) == "ok");
					pendingLoad = false;
					if (fields.at(1) == "ok") {
						newGame = false;
					}
				} else if (op == "newgame") {
					recorder.NewGame();
					pendingLoad = false;
					newGame = true;
				} else if (op == "revert") {
					recorder.Revert();
					observeAt.reset();
				} else if (op == "csload") {
					const auto& id = fields.at(1);
					recorder.Load(id == "-" ? Candidate{} : Decode(kRecordVersion, Encode(points.at(id).head)));
				} else if (op == "savegame") {
					recorder.SaveName(fields.at(1));
				} else if (op == "cssave") {
					const auto& id = fields.at(1);
					const auto ok = fields.at(3) == "ok";
					const auto observed = recorder.Observe();
					const auto seq = recorder.RecordEvent(observed.epoch, { Kind::level, Class::critical, 0, "{}" });
					std::optional<Head> saved;
					recorder.Save([&](const Record& a_record) {
						if (ok) {
							const auto decoded = Decode(kRecordVersion, a_record);
							if (decoded.state == Cosave::ok) {
								saved = decoded.head;
							}
						}
						return ok;
					});
					if (ok) {
						++localSaves;
						if (!saved) {
							mismatch(signal.line, "successful save created no point");
							continue;
						}
						if (!seq || saved->point.cutoff != *seq) {
							mismatch(signal.line, "point does not include the event before this save");
						}
						const auto parent = Parent(*saved, points);
						std::cout << label << ':' << signal.line << " save " << id << " parent " << parent << '\n';
						if (trace.old && newGame) {
							++a_counts.oldParents;
						} else {
							++a_counts.parents;
							if (parent != fields.at(2)) {
								mismatch(signal.line, id + " expected parent " + fields.at(2) + ", got " + parent);
							}
						}
						newGame = false;
						if (!points.emplace(id, Saved{ *saved }).second) {
							mismatch(signal.line, "duplicate save ID " + id);
						}
					}
				} else if (op == "menu") {
					const auto open = fields.at(2) == "open";
					if (fields.at(1) == "main") {
						mainMenu = open;
					} else {
						loadingMenu = open;
					}
					// The trace has no 3D sample. Wait out the menu-to-loading gap before
					// supplying a synthetic 3D observation from the two menu signals.
					if (!mainMenu && !loadingMenu) {
						observeAt = signal.ms + 9;
					} else {
						observeAt.reset();
					}
				} else if (op == "start") {
					const auto& by = fields.at(1);
					expectedStarts.emplace_back(signal.line, by == "world" ? "coc" : by);
				} else if (op != "delete") {
					throw std::runtime_error("unknown signal on line " + std::to_string(signal.line));
				}
			}
			if (observeAt) {
				observe();
			}
			if (pendingLoad) {
				++a_counts.unfinished;
			}
		}

		std::cout << label << " starts";
		for (const auto& start : starts) {
			std::cout << ' ' << start;
		}
		std::cout << " | saves " << diskSaves << '/' << localSaves << '\n';
		a_counts.saves += diskSaves;
		if (diskSaves != localSaves) {
			mismatch(0, "disk save count differs from successful callbacks");
		}
		if (trace.old) {
			a_counts.oldStarts += starts.size();
		} else {
			a_counts.starts += std::min(starts.size(), expectedStarts.size());
			for (std::size_t i = 0; i < std::min(starts.size(), expectedStarts.size()); ++i) {
				if (starts[i] != expectedStarts[i].second) {
					mismatch(expectedStarts[i].first, "expected start " + expectedStarts[i].second + ", got " + starts[i]);
				}
			}
			for (std::size_t i = starts.size(); i < expectedStarts.size(); ++i) {
				mismatch(expectedStarts[i].first, "missing start " + expectedStarts[i].second);
			}
			if (starts.size() > expectedStarts.size()) {
				mismatch(0, "unexpected start " + starts[expectedStarts.size()]);
			}
		}
		return matched;
	}
}

int wmain(int argc, wchar_t* argv[])
{
	if (argc < 4 || std::wstring_view(argv[1]) != L"--store") {
		std::cerr << "usage: recorder_replay --store <folder> <trace>...\n";
		return 1;
	}
	Counts counts;
	bool passed = true;
	for (int i = 3; i < argc; ++i) {
		try {
			passed = Replay(argv[i], argv[2], counts) && passed;
		} catch (const std::exception& error) {
			std::cerr << std::filesystem::path(argv[i]).filename().string() << ": " << error.what() << '\n';
			passed = false;
		}
	}
	std::cout << "condition 1: compared " << counts.parents << " parents, " << counts.starts
		<< " starts, " << counts.saves << " save lines; excluded " << counts.oldParents
		<< " old new-game parents, " << counts.oldStarts << " old starts, "
		<< counts.unfinished << " unfinished loads\n";
	return passed ? 0 : 1;
}
