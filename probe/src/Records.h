#pragma once

#include <cstddef>
#include <cstdint>
#include <filesystem>

// Clean-up of old record files. Does not depend on the game, so it is tested on its own
// (probe/tests/RecordsTest.cpp).
namespace probe::records
{
	struct CleanUpResult
	{
		bool          listOk{ false };     // the folder could be listed to the end; if not, nothing is removed
		std::uint64_t previousFiles{ 0 };  // record files other than a_current, before the clean-up
		std::uint64_t removed{ 0 };
		std::uint64_t removeFailed{ 0 };
	};

	// Removes old record files that have been archived: a file goes only if a folder directly
	// inside its own folder holds a copy with the same name and the same bytes (links do not count).
	// Files not archived yet are kept however old they are and however many there are.
	// (Until 0.0.12 age decided, and records were lost before they were archived:
	// docs/stage0-results.md J, N and R.)
	//
	// The newest a_keepNewest files, a_current included, are kept either way. At most a_maxRemovals
	// files go per call, oldest first, so that a launch after a big archiving does not read all of it.
	// Subfolders and files of any other name are left alone.
	CleanUpResult CleanUp(const std::filesystem::path& a_current, std::size_t a_keepNewest, std::size_t a_maxRemovals);
}
