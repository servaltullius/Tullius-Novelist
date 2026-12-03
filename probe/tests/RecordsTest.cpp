// Tests for probe/src/Records.cpp without the game. Build and run:
//   cmake --build --preset vs2022-release --target probe_records_test
//   G:/skyrim-build/TulliusNovelist/build/<preset dir>/probe_records_test.exe
// package_probe runs it before making the zip. Exit code 0 means every check passed.
// Works in a folder of its own under the temp folder and removes it at the end.

#include "Records.h"

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <format>
#include <fstream>
#include <iterator>
#include <string>

#ifndef NOMINMAX
#	define NOMINMAX
#endif
#include <Windows.h>

namespace
{
	namespace fs = std::filesystem;
	using probe::records::CleanUp;

	int g_failed = 0;
	int g_passed = 0;

	void Check(bool a_ok, const char* a_what)
	{
		std::printf("%s  %s\n", a_ok ? "ok  " : "FAIL", a_what);
		if (a_ok) {
			++g_passed;
		} else {
			++g_failed;
		}
	}

	void Write(const fs::path& a_path, const std::string& a_text)
	{
		fs::create_directories(a_path.parent_path());
		std::ofstream(a_path, std::ios::binary | std::ios::trunc) << a_text;
	}

	std::string Read(const fs::path& a_path)
	{
		std::ifstream file(a_path, std::ios::binary);
		return { std::istreambuf_iterator<char>(file), {} };
	}

	// A fresh record folder: records 0 (oldest) to a_count - 1, all written long ago, and this run's file.
	struct Folder
	{
		Folder(const fs::path& a_root, const char* a_name, int a_count) :
			dir(a_root / a_name), archive(dir / L"이전 기록 0.0.12"), count(a_count)
		{
			for (int i = 0; i < a_count; ++i) {
				Write(Record(i), Text(i));
				fs::last_write_time(Record(i), fs::file_time_type::clock::now() - std::chrono::days(365));
			}
			Write(Current(), "this run\n");
			fs::create_directories(archive);
		}

		static std::string Name(int a_index) { return std::format("TulliusNovelistProbe-20260101-{:06}.jsonl", a_index); }
		static std::string Text(int a_index) { return std::format("record {}\n", a_index); }

		fs::path Record(int a_index) const { return dir / Name(a_index); }
		fs::path Current() const { return dir / "TulliusNovelistProbe-20260102-000000.jsonl"; }
		void     Archive(int a_index) const { fs::copy_file(Record(a_index), archive / Name(a_index)); }

		// Records a_first to the newest are all still there, and the older ones are all gone.
		bool OnlyFrom(int a_first) const
		{
			for (int i = 0; i < count; ++i) {
				if (fs::exists(Record(i)) != (i >= a_first)) {
					return false;
				}
			}
			return fs::exists(Current());
		}

		fs::path dir;
		fs::path archive;
		int      count;
	};

	void TestUnarchivedStay(const fs::path& a_root)
	{
		const Folder folder(a_root, "unarchived", 30);
		const auto   result = CleanUp(folder.Current(), 5, 100);
		Check(folder.OnlyFrom(0), "old records without a copy are all kept");
		Check(result.listOk && result.previousFiles == 30 && result.removed == 0 && result.removeFailed == 0,
			"counts: 30 previous, none removed");
	}

	void TestArchivedGo(const fs::path& a_root)
	{
		const Folder folder(a_root, "archived", 30);
		for (int i = 0; i < 30; ++i) {
			folder.Archive(i);
		}
		const auto first = CleanUp(folder.Current(), 5, 10);
		Check(first.removed == 10 && folder.OnlyFrom(10), "one call removes at most the limit, oldest first");
		const auto second = CleanUp(folder.Current(), 5, 100);
		Check(second.previousFiles == 20 && second.removed == 16 && folder.OnlyFrom(26),
			"the newest 5 stay (this run and 4 others) although archived");
		const auto third = CleanUp(folder.Current(), 5, 100);
		Check(third.removed == 0 && folder.OnlyFrom(26), "a further call removes nothing");
		bool archiveIntact = true;
		for (int i = 0; i < 30; ++i) {
			archiveIntact = archiveIntact && Read(folder.archive / Folder::Name(i)) == Folder::Text(i);
		}
		Check(archiveIntact, "the archived copies are untouched");
	}

	void TestOnlySomeArchived(const fs::path& a_root)
	{
		const Folder folder(a_root, "some", 10);
		folder.Archive(7);
		const auto result = CleanUp(folder.Current(), 1, 1);
		Check(result.removed == 1 && !fs::exists(folder.Record(7)) && fs::exists(folder.Record(0)) && fs::exists(folder.Record(9)),
			"records without a copy do not use up the limit");
	}

	void TestDifferentCopies(const fs::path& a_root)
	{
		const Folder folder(a_root, "different", 7);
		Write(folder.archive / Folder::Name(0), "record");          // copied while the game was still writing
		Write(folder.archive / Folder::Name(1), "record X\n");      // same size, other text
		Write(folder.archive / Folder::Name(2), std::string(9, '\0'));  // same size, never filled in
		Write(folder.archive / "sub" / Folder::Name(3), Folder::Text(3));  // two levels down
		Write(folder.archive / "renamed.jsonl", Folder::Text(4));
		fs::create_directories(folder.archive / Folder::Name(5));  // a folder with the record's name
		Write(folder.archive / Folder::Name(6), Folder::Text(6) + "more\n");
		const auto result = CleanUp(folder.Current(), 1, 100);
		Check(result.removed == 0 && result.removeFailed == 0 && folder.OnlyFrom(0),
			"short, different, zero-filled, nested, renamed, longer or folder copies do not count");
		Write(folder.dir / "second archive" / Folder::Name(0), Folder::Text(0));
		Check(CleanUp(folder.Current(), 1, 100).removed == 1 && folder.OnlyFrom(1),
			"a good copy in another subfolder counts although the first one is damaged");
	}

	void TestLargeCopies(const fs::path& a_root)
	{
		const Folder      folder(a_root, "large", 3);
		const std::string text(200'000, 'a');
		for (int i = 0; i < 3; ++i) {
			Write(folder.Record(i), text);
			folder.Archive(i);
		}
		std::string lastByte = text;
		lastByte.back() = 'b';
		Write(folder.archive / Folder::Name(0), lastByte);
		const auto result = CleanUp(folder.Current(), 1, 100);
		Check(result.removed == 2 && fs::exists(folder.Record(0)) && !fs::exists(folder.Record(1)) && !fs::exists(folder.Record(2)),
			"records of several compare blocks: a difference in the last byte keeps the record");
	}

	void TestLinks(const fs::path& a_root)
	{
		const Folder folder(a_root, "links", 4);
		fs::create_hard_link(folder.Record(0), folder.archive / Folder::Name(0));
		const auto outside = a_root / "outside";
		Write(outside / Folder::Name(2), Folder::Text(2));
		const auto junction = [&](const char* a_name, const fs::path& a_target, int a_index) {
			const auto link = folder.dir / a_name;
			const auto command = std::format(L"mklink /J \"{}\" \"{}\" >nul", link.wstring(), a_target.wstring());
			return ::_wsystem(command.c_str()) == 0 && fs::exists(link / Folder::Name(a_index));
		};
		Check(junction("loop", folder.dir, 1) && junction("elsewhere", outside, 2),
			"junctions to the record folder and to another folder made");
		const auto result = CleanUp(folder.Current(), 1, 100);
		Check(result.removed == 0 && result.removeFailed == 0 && folder.OnlyFrom(0),
			"what a hard link or a junction leads to does not count as a copy");
		// The links only, before the folder is removed as a whole.
		Check(fs::remove(folder.dir / "loop") && fs::remove(folder.dir / "elsewhere") && folder.OnlyFrom(0),
			"junctions removed, records still there");
	}

	void TestOtherFiles(const fs::path& a_root)
	{
		const Folder folder(a_root, "other", 2);
		const char*  others[] = { "startup-last.jsonl", "TulliusNovelistProbe-20260101-000000.txt", "Other-20260101-000000.jsonl" };
		for (const auto* name : others) {
			Write(folder.dir / name, "x");
			Write(folder.archive / name, "x");
		}
		for (int i = 0; i < 2; ++i) {
			folder.Archive(i);
		}
		const auto result = CleanUp(folder.Current(), 0, 100);
		bool       kept = fs::exists(folder.Current());
		for (const auto* name : others) {
			kept = kept && fs::exists(folder.dir / name);
		}
		Check(result.previousFiles == 2 && result.removed == 2 && kept, "files of other names and this run's file are left alone");
	}

	void TestFailures(const fs::path& a_root)
	{
		const Folder folder(a_root, "locked", 3);
		for (int i = 0; i < 3; ++i) {
			folder.Archive(i);
		}
		// Readable by others but not deletable while this handle is open.
		const HANDLE handle = ::CreateFileW(folder.Record(0).c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr);
		const auto   result = CleanUp(folder.Current(), 1, 2);
		Check(handle != INVALID_HANDLE_VALUE && result.removed == 1 && result.removeFailed == 1 && fs::exists(folder.Record(0)) &&
				  fs::exists(folder.Record(2)),
			"a record in use stays, is counted, and uses up the limit");
		if (handle != INVALID_HANDLE_VALUE) {
			::CloseHandle(handle);
		}
		const auto missing = CleanUp(a_root / "no such folder" / Folder::Name(0), 5, 100);
		Check(!missing.listOk && missing.previousFiles == 0 && missing.removed == 0 && !fs::exists(a_root / "no such folder"),
			"a missing folder is reported, not created");
	}
}

int main()
{
	const auto root = fs::temp_directory_path() / std::format("probe_records_test_{}", ::GetCurrentProcessId());
	try {
		TestUnarchivedStay(root);
		TestArchivedGo(root);
		TestOnlySomeArchived(root);
		TestDifferentCopies(root);
		TestLargeCopies(root);
		TestLinks(root);
		TestOtherFiles(root);
		TestFailures(root);
	} catch (const std::exception& e) {
		std::printf("exception: %s\n", e.what());
		++g_failed;
	}
	std::error_code ec;
	fs::remove_all(root, ec);
	std::printf("%s (%d passed, %d failed)\n", g_failed == 0 ? "all passed" : "FAILED", g_passed, g_failed);
	return g_failed == 0 ? 0 : 1;
}
