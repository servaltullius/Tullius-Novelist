#pragma once

#include "Recorder.h"

namespace recorder
{
	// a_text may refer to a released game string. Copy it through the bounded text reader.
	void RecordExternal(Recorder& a_recorder, std::uint64_t a_epoch, double a_gameDays,
		float a_version, const char* a_text);
}
