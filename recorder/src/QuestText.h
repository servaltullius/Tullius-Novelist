#pragma once

#include "Plugin.h"

namespace recorder::plugin
{
	struct JournalStage
	{
		std::uint16_t stage;
		std::uint8_t item;
	};

	void QueueQuestText(Recorder& a_recorder, std::uint64_t a_epoch, std::uint64_t a_seq,
		RE::FormID a_quest, std::uint32_t a_instance, std::optional<JournalStage> a_stage = std::nullopt);
}
