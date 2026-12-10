#include "QuestText.h"
#include "GameData.h"
#include "Text.h"

#include <cmath>
#if TN_QUEST_TRACE
#include <fstream>
#include <Windows.h>
#endif

namespace recorder::plugin
{
	namespace
	{
#if TN_QUEST_TRACE
		struct JournalCall
		{
			std::int64_t ns{};
			std::uint64_t cycles{};
		};

		// Measurement build only: time the engine journal-text call and its thread cycles.
		JournalCall TimedJournalText(RE::TESQuest& a_quest, RE::BSString& a_text, std::uint32_t a_instance)
		{
			ULONG64 before{};
			ULONG64 after{};
			QueryThreadCycleTime(GetCurrentThread(), &before);
			const auto started = Clock::now();
			a_quest.GetJournalTextForInstance(a_text, a_instance);
			const auto ended = Clock::now();
			QueryThreadCycleTime(GetCurrentThread(), &after);
			return { std::chrono::duration_cast<std::chrono::nanoseconds>(ended - started).count(), after - before };
		}

		void NoteJournal(const RE::TESQuest& a_quest, std::uint32_t a_instance, const JournalCall& a_first,
			const JournalCall& a_second, std::size_t a_bytes) noexcept
		{
			try {
				const auto folder = SKSE::log::log_directory();
				if (!folder) {
					return;
				}
				const auto* file = a_quest.GetFile(0);
				std::ofstream out(*folder / "TulliusNovelist-questtrace.log", std::ios::app);
				out << std::format("{}\tpid={}\ttid={}\tquest={}\tinstance={}\tlocalized={}\tfirstNs={}\tfirstCycles={}"
									   "\tsecondNs={}\tsecondCycles={}\tbytes={}\n",
					Timestamp(std::chrono::system_clock::now()), GetCurrentProcessId(), GetCurrentThreadId(), Key(a_quest),
					a_instance, file && file->IsLocalized(), a_first.ns, a_first.cycles, a_second.ns, a_second.cycles,
					a_bytes);
			} catch (...) {
			}
		}
#endif

		std::mutex g_mutex;
		std::uint64_t g_epoch{};
		std::size_t g_pending{};

		void Release()
		{
			std::lock_guard lock(g_mutex);
			--g_pending;
		}

		const RE::BGSQuestInstanceText* FindInstance(const RE::TESQuest& a_quest, std::uint32_t a_instance)
		{
			for (const auto* entry : a_quest.instanceData) {
				if (entry && entry->id == a_instance) {
					return entry;
				}
			}
			return nullptr;
		}

		bool MatchesJournal(const RE::BGSQuestInstanceText* a_entry, const JournalStage& a_stage)
		{
			return a_entry && a_entry->journalStage == a_stage.stage &&
				static_cast<std::uint8_t>(a_entry->journalStageItem) == a_stage.item;
		}

		std::string Aliases(const RE::TESQuest& a_quest, const RE::BGSQuestInstanceText& a_entry)
		{
			std::string json = "[";
			for (const auto& alias : a_entry.stringData) {
				std::string aliasName;
				for (const auto* definition : a_quest.aliases) {
					std::uint32_t id = 0;
					if (definition && probe::text::CopyExact(&definition->aliasID, &id, sizeof(id)) && id == alias.aliasID) {
						const char* name = nullptr;
						if (probe::text::CopyExact(&definition->aliasName, &name, sizeof(name))) {
							aliasName = CopyText(name);
						}
						break;
					}
				}
				const auto* form = RE::TESForm::LookupByID(alias.fullNameFormID);
				const auto* ref = form ? form->AsReference() : nullptr;
				if (json.size() > 1) {
					json += ',';
				}
				json += Object{}.Number("aliasId", alias.aliasID).Text("aliasName", aliasName)
					.Text("name", form ? CopyText(ref ? ref->GetName() : form->GetName()) : std::string{}).Finish();
			}
			json += ']';
			return json;
		}

		std::string Globals(const RE::BGSQuestInstanceText& a_entry)
		{
			std::string json = "[";
			for (const auto& value : a_entry.valueData) {
				const auto* global = Checked<RE::TESGlobal>(value.global);
				if (!global || !std::isfinite(value.value)) {
					continue;
				}
				if (json.size() > 1) {
					json += ',';
				}
				json += Object{}.Text("key", Key(*global)).Text("editorId", CopyText(global->GetFormEditorID()))
					.Number("value", value.value).Finish();
			}
			json += ']';
			return json;
		}

		void ReadQuestText(Recorder& a_recorder, std::uint64_t a_epoch, std::uint64_t a_seq,
			RE::FormID a_quest, std::uint32_t a_instance, const std::optional<JournalStage>& a_stage)
		{
			Timing timing(a_recorder, a_stage ? Metric::questJournal : Metric::questInstance);
			const auto observed = a_recorder.Observe();
			if (!observed.active || observed.epoch != a_epoch) {
				return;
			}
			auto* quest = RE::TESForm::LookupByID<RE::TESQuest>(a_quest);
			const auto* entry = quest ? FindInstance(*quest, a_instance) : nullptr;
			if (!entry) {
				a_recorder.Counts().questTextMissing.fetch_add(1);
				return;
			}
			if (a_stage && !MatchesJournal(entry, *a_stage)) {
				a_recorder.Counts().journalMismatch.fetch_add(1);
				return;
			}
			Object body;
			body.Form("quest", quest).Number("instance", a_instance);
			if (a_stage) {
				RE::BSString text;
#if TN_QUEST_TRACE
				const auto first = TimedJournalText(*quest, text, a_instance);
				RE::BSString again;
				const auto second = TimedJournalText(*quest, again, a_instance);
				NoteJournal(*quest, a_instance, first, second, text.size());
#else
				quest->GetJournalTextForInstance(text, a_instance);
#endif
				entry = FindInstance(*quest, a_instance);
				if (!MatchesJournal(entry, *a_stage)) {
					a_recorder.Counts().journalMismatch.fetch_add(1);
					if (!entry) {
						a_recorder.Counts().questTextMissing.fetch_add(1);
					}
					return;
				}
				const auto copied = text.empty() ? std::string{} : CopyText(text.c_str(), 8192);
				if (copied.empty()) {
					a_recorder.Counts().journalEmpty.fetch_add(1);
					return;
				}
				body.Number("stage", a_stage->stage).Number("item", a_stage->item).Text("text", copied);
				a_recorder.RecordEvent(a_epoch, { Kind::questJournal, Class::critical, GameDays(), body.Finish(), a_seq });
			} else {
				body.Raw("aliases", Aliases(*quest, *entry)).Raw("globals", Globals(*entry));
				a_recorder.RecordEvent(a_epoch, { Kind::questInstance, Class::critical, GameDays(), body.Finish(), a_seq });
			}
		}
	}

	void QueueQuestText(Recorder& a_recorder, std::uint64_t a_epoch, std::uint64_t a_seq,
		RE::FormID a_quest, std::uint32_t a_instance, std::optional<JournalStage> a_stage)
	{
		{
			std::lock_guard lock(g_mutex);
			if (a_epoch < g_epoch) {
				return;
			}
			g_epoch = a_epoch;
			if (g_pending >= 64) {
				a_recorder.Counts().journalDropped.fetch_add(1);
				return;
			}
			++g_pending;
		}
		try {
			if (const auto* tasks = SKSE::GetTaskInterface()) {
				tasks->AddTask([&a_recorder, a_epoch, a_seq, a_quest, a_instance, a_stage] {
					try {
						ReadQuestText(a_recorder, a_epoch, a_seq, a_quest, a_instance, a_stage);
					} catch (...) {
						CallbackError();
					}
					Release();
				});
				return;
			}
		} catch (...) {
			Release();
			a_recorder.Counts().journalDropped.fetch_add(1);
			throw;
		}
		Release();
		a_recorder.Counts().journalDropped.fetch_add(1);
	}
}
