#include "Records.h"

#include <algorithm>
#include <cstring>
#include <fstream>
#include <string_view>
#include <system_error>
#include <vector>

namespace probe::records
{
	namespace
	{
		namespace fs = std::filesystem;

		constexpr std::wstring_view kPrefix = L"TulliusNovelistProbe-";
		constexpr std::size_t       kCompareBytes = 64 * 1024;

		bool IsRecordFile(const fs::path& a_path)
		{
			return a_path.extension() == L".jsonl" && a_path.filename().wstring().starts_with(kPrefix);
		}

		// True only if both files hold exactly a_size bytes and every byte matched.
		bool SameBytes(const fs::path& a_left, const fs::path& a_right, std::uintmax_t a_size)
		{
			std::ifstream left(a_left, std::ios::binary);
			std::ifstream right(a_right, std::ios::binary);
			if (!left || !right) {
				return false;
			}
			std::vector<char> leftBytes(kCompareBytes);
			std::vector<char> rightBytes(kCompareBytes);
			for (std::uintmax_t rest = a_size; rest > 0;) {
				const auto count = static_cast<std::size_t>(std::min<std::uintmax_t>(rest, kCompareBytes));
				if (!left.read(leftBytes.data(), static_cast<std::streamsize>(count)) ||
					!right.read(rightBytes.data(), static_cast<std::streamsize>(count)) ||
					std::memcmp(leftBytes.data(), rightBytes.data(), count) != 0) {
					return false;
				}
				rest -= count;
			}
			constexpr auto kEnd = std::ifstream::traits_type::eof();
			return left.peek() == kEnd && right.peek() == kEnd;
		}

		bool IsCopyOf(const fs::path& a_copy, const fs::path& a_record)
		{
			// A link is not a copy, wherever it leads. (A hard link shows up as the same file below.)
			std::error_code copyEc;
			if (fs::symlink_status(a_copy, copyEc).type() != fs::file_type::regular) {
				return false;
			}
			std::error_code recordEc;
			const auto      copySize = fs::file_size(a_copy, copyEc);
			const auto      recordSize = fs::file_size(a_record, recordEc);
			if (copyEc || recordEc || copySize != recordSize) {
				return false;
			}
			std::error_code sameEc;
			if (fs::equivalent(a_copy, a_record, sameEc) || sameEc) {
				return false;
			}
			return SameBytes(a_copy, a_record, recordSize);
		}
	}

	CleanUpResult CleanUp(const fs::path& a_current, std::size_t a_keepNewest, std::size_t a_maxRemovals)
	{
		CleanUpResult         result;
		std::vector<fs::path> old;
		std::vector<fs::path> subfolders;
		std::error_code       listEc;
		for (fs::directory_iterator it(a_current.parent_path(), listEc), end; !listEc && it != end; it.increment(listEc)) {
			std::error_code ec;
			const auto      type = it->symlink_status(ec).type();  // links and junctions are neither of the two
			if (type == fs::file_type::directory) {
				subfolders.push_back(it->path());
			} else if (type == fs::file_type::regular && IsRecordFile(it->path()) && it->path() != a_current) {
				old.push_back(it->path());
			}
		}
		result.listOk = !listEc;
		result.previousFiles = old.size();
		if (!result.listOk) {
			return result;  // which files are the newest is not known
		}

		// File names carry the launch time, so name order is age order.
		std::ranges::sort(old, {}, [](const fs::path& a_path) { return a_path.filename(); });
		const std::size_t keptOthers = a_keepNewest > 0 ? a_keepNewest - 1 : 0;  // a_current is one of the newest
		const std::size_t candidates = old.size() > keptOthers ? old.size() - keptOthers : 0;
		for (std::size_t i = 0; i < candidates && result.removed + result.removeFailed < a_maxRemovals; ++i) {
			const auto archived = std::ranges::any_of(subfolders, [&](const fs::path& a_folder) {
				return IsCopyOf(a_folder / old[i].filename(), old[i]);
			});
			if (!archived) {
				continue;
			}
			std::error_code ec;
			if (fs::remove(old[i], ec) && !ec) {
				++result.removed;
			} else {
				++result.removeFailed;
			}
		}
		return result;
	}
}
