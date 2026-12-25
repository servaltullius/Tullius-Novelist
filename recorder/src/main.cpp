#include "Anim.h"
#include "DamageHook.h"
#include "GameData.h"
#include "Text.h"
#if TN_MENU_TRACE
#include "MenuTrace.h"
#endif

#include <cstring>
#include <fstream>
#include <iterator>
#include <mutex>
#include <thread>
#include <Windows.h>

namespace recorder::plugin
{
	namespace
	{
		using namespace std::chrono_literals;

		constexpr auto kPlugins = L"Data/SKSE/Plugins";
		constexpr auto kLogName = L"TulliusNovelist.log";

		std::atomic<Recorder*> g_recorder{};
		std::atomic_bool g_dataLoaded{};
		std::atomic_bool g_pending{};
		std::atomic_uint32_t g_callbackErrors{};
		std::atomic_uint32_t g_enemyLimits{};
		std::atomic_uint32_t g_writeFailures{};
		std::atomic<double> g_lastWriteFailureUs{};
		const std::string* g_notice{};
		AdapterNames g_adapterNames;
		std::filesystem::path g_startupLog;

		std::string_view Trim(std::string_view a_text)
		{
			constexpr std::string_view whitespace = " \t\r\n";
			const auto first = a_text.find_first_not_of(whitespace);
			return first == std::string_view::npos ? std::string_view{} :
				a_text.substr(first, a_text.find_last_not_of(whitespace) - first + 1);
		}

		Settings ReadSettings(const std::filesystem::path& a_plugins)
		{
			std::ifstream input(a_plugins / "TulliusNovelist.ini", std::ios::binary);
			const std::string ini{ std::istreambuf_iterator<char>(input), {} };
			return ParseSettings(ini);
		}

		std::string ReadNotice(const std::filesystem::path& a_path)
		{
			std::ifstream input(a_path, std::ios::binary);
			std::string text;
			std::getline(input, text);
			auto view = std::string_view(text);
			if (view.starts_with("\xef\xbb\xbf")) {
				view.remove_prefix(3);
			}
			return view.size() <= 1024 && probe::text::IsCleanText(view) ? std::string(Trim(view)) : std::string{};
		}

		void Log(const std::filesystem::path& a_file, std::string_view a_message)
		{
			if (a_file.empty()) {
				return;
			}
			static std::mutex mutex;
			const std::lock_guard lock(mutex);
			std::error_code error;
			const auto size = std::filesystem::file_size(a_file, error);
			constexpr auto limit = 64 * 1024;
			const auto mode = !error && size > limit ? std::ios::trunc : std::ios::app;
			std::ofstream file(a_file, mode);
			file << Timestamp(std::chrono::system_clock::now()) << ' ' << a_message << '\n';
		}

#if TN_MENU_TRACE
		void LogTrace(const std::filesystem::path& a_log, std::string_view a_message)
		{
			// StartTrace includes the trace file's full path in its success message.
			Log(a_log, a_message.starts_with("trace on ") ? "trace on" : a_message);
		}
#endif

		void LogSettings(const std::filesystem::path& a_log, const Settings& a_settings)
		{
			for (const auto& warning : a_settings.warnings) {
				Log(a_log, warning);
			}
			if (a_settings.invalidStorePath) {
				Log(a_log, "Ignoring StorePath that is not valid UTF-8");
			}
			Log(a_log, std::format("[General] Enabled={} StorePath={} QueueKB={} DetailPerSec={}",
				a_settings.enabled ? 1 : 0, a_settings.store.empty() ? "default" : "custom",
				a_settings.queueBytes / 1024, a_settings.detailPerSec));
			Log(a_log, std::format("[Hooks] DamageHook={} BigHitPct={}",
				a_settings.hooks.damageHook ? 1 : 0, a_settings.hooks.bigHitPct));
			for (std::size_t i = 0; i < a_settings.adapters.size(); ++i) {
				std::string values;
				for (const auto& name : a_settings.adapters[i]) {
					if (!values.empty()) {
						values += ", ";
					}
					values += QuoteSettingForLog(name);
				}
				Log(a_log, std::format("[Adapters] {}=[{}]", Name(static_cast<AdapterRole>(i)), values));
			}
		}

		void InitializeAdapters(Recorder& a_recorder)
		{
			if (a_recorder.Adapters()) {
				return;
			}
			auto* data = RE::TESDataHandler::GetSingleton();
			auto table = std::make_unique<const AdapterTable>(g_adapterNames,
				[data](std::string_view a_name) { return data ? data->LookupLoadedModByName(a_name) : nullptr; },
				[data](std::string_view a_name) { return data ? data->LookupLoadedLightModByName(a_name) : nullptr; });
			for (std::size_t i = 0; i < g_adapterNames.size(); ++i) {
				const auto role = static_cast<AdapterRole>(i);
				for (const auto& row : table->Rows(role)) {
					const auto loaded = row.Loaded();
					Log(g_startupLog, std::format("Adapter {} {} kind={} loaded={}", Name(role), QuoteSettingForLog(row.Name()),
						row.Kind(), loaded.has_value() ? (*loaded ? "true" : "false") : "null"));
				}
			}
			a_recorder.PublishAdapters(std::move(table));
		}

		void Notify()
		{
			if (g_notice && !g_notice->empty()) {
				RE::SendHUDMessage::ShowHUDMessage(g_notice->c_str());
			}
		}

		void Tick() noexcept
		{
			try {
				auto* recorder = ActiveRecorder();
				if (recorder) {
					Timing timing(*recorder, Metric::poll);
					const auto observed = recorder->Observe();
					auto current = observed;
					auto* player = RE::PlayerCharacter::GetSingleton();
					if (player && player->Is3DLoaded()) {
						const auto menus = ObserveMenus();
						if (!menus.loading && recorder->TakeNotice()) {
							Notify();
						}
						bool started = false;
						if (!observed.active) {
							started = damage::State().StartWorld(*recorder, observed, menus.main, menus.loading);
							if (started) {
								damage::InstallOnce(recorder->Hooks(), g_startupLog, Log);
							}
						}
						current = recorder->Observe();
						if (current.active && current.epoch == observed.epoch + static_cast<unsigned>(started)) {
							Poll(*recorder, *player, current);
						}
					}
					{
						Timing animationTiming(*recorder, Metric::animPoll);
						animation::Poll(*recorder, player, current);
					}
				}
			} catch (...) {
				CallbackError();
			}
			g_pending.store(false);
		}

		void Worker(std::stop_token a_stop, Recorder* a_recorder, std::filesystem::path a_log) noexcept
		{
			try {
				std::uint32_t lastError = 0;
				while (!a_stop.stop_requested()) {
					std::this_thread::sleep_for(250ms);
					if (a_stop.stop_requested()) {
						break;
					}
					if (const auto error = a_recorder->LastError(); error && error != lastError) {
						lastError = error;
						Log(a_log, std::format("Store stopped (error {})", error));
					}
					if (const auto errors = g_callbackErrors.exchange(0)) {
						Log(a_log, std::format("Recorder callback errors: {}", errors));
					}
					if (const auto limits = g_enemyLimits.exchange(0)) {
						Log(a_log, std::format("Animation enemy graph limit reached (max={}, occurrences={})",
							anim::Enemies::capacity, limits));
					}
					if (const auto failures = g_writeFailures.exchange(0)) {
						Log(a_log, std::format("Co-save WriteRecord failures: {} (last callback {:.3f} us)",
							failures, g_lastWriteFailureUs.load()));
					}
					try {
						RecheckEntityNames();
						const auto observed = a_recorder->Observe();
						if (observed.active) {
							animation::Drain(*a_recorder, observed.epoch);
						}
					} catch (...) {
						CallbackError();
					}
					if (g_dataLoaded.load() && !g_pending.exchange(true)) {
						if (auto* tasks = SKSE::GetTaskInterface()) {
							try {
								tasks->AddTask(Tick);
							} catch (...) {
								g_pending.store(false);
								CallbackError();
							}
						} else {
							g_pending.store(false);
						}
					}
				}
			} catch (...) {
				try {
					Log(a_log, "Recorder worker stopped");
				} catch (...) {
				}
			}
		}

		void OnSave(SKSE::SerializationInterface* a_serialization) noexcept
		{
#if TN_MENU_TRACE
			TraceCall trace(Metric::save);
#endif
			const auto started = Clock::now();
			try {
				if (auto* recorder = ActiveRecorder(); recorder && a_serialization) {
					bool writeFailed = false;
					recorder->Save([&](const Record& a_data) {
						bool written;
						{
#if TN_MENU_TRACE
							TraceCall writeRecordTrace(Metric::writeRecord);
#endif
							written = a_serialization->WriteRecord(kRecordType, kRecordVersion, a_data.data(),
								static_cast<std::uint32_t>(a_data.size()));
						}
						writeFailed = !written;
						return written;
					}, started);
					if (writeFailed) {
						const auto elapsed = Clock::now() - started;
						g_lastWriteFailureUs.store(std::chrono::duration<double, std::micro>(elapsed).count());
						g_writeFailures.fetch_add(1);
					}
				}
			} catch (...) {
				CallbackError();
			}
		}

		void OnLoad(SKSE::SerializationInterface* a_serialization) noexcept
		{
#if TN_MENU_TRACE
			TraceCall trace("load");
#endif
			try {
				auto* recorder = ActiveRecorder();
				if (!recorder || !a_serialization) {
					return;
				}
				Candidate candidate;
				std::uint32_t type = 0;
				std::uint32_t version = 0;
				std::uint32_t length = 0;
				while (a_serialization->GetNextRecordInfo(type, version, length)) {
					candidate = { Cosave::unreadable, {} };
					if (type != kRecordType) {
						continue;
					}
					if (version == kRecordVersion && length == kHeadSize) {
						Record data;
						if (a_serialization->ReadRecordData(data.data(), length) == length) {
							candidate = Decode(version, data);
						}
					}
					break;
				}
				recorder->Load(candidate);
			} catch (...) {
				CallbackError();
			}
		}

		template <class Change>
		void Transition(Recorder& a_recorder, Change a_change)
		{
			const auto capturePaused = animation::PauseCapture();
			damage::State().Transition(a_recorder, a_change);
		}

		void OnRevert(SKSE::SerializationInterface*) noexcept
		{
#if TN_MENU_TRACE
			TraceCall trace("revert");
#endif
			try {
				if (auto* recorder = ActiveRecorder()) {
					Transition(*recorder, [&] { recorder->Revert(); });
				}
			} catch (...) {
				CallbackError();
			}
		}

		void OnMessage(SKSE::MessagingInterface::Message* a_message) noexcept
		{
			if (!a_message) {
				return;
			}
			try {
				using Message = SKSE::MessagingInterface;
				auto* recorder = ActiveRecorder();
				if (!recorder) {
					return;
				}
				switch (a_message->type) {
				case Message::kDataLoaded:
					if (!g_dataLoaded.load()) {
						InitializeAdapters(*recorder);
						Log(g_startupLog, LoadEffectCarriers());
						RegisterEvents();
						g_dataLoaded.store(true);
					}
					break;
				case Message::kPreLoadGame:
					damage::Flush(*recorder);
					Transition(*recorder, [&] { recorder->PreLoad(); });
					break;
				case Message::kPostLoadGame: {
					const bool ok = a_message->data != nullptr;
					Transition(*recorder, [&] { recorder->PostLoad(ok); });
					if (ok) {
						damage::InstallOnce(recorder->Hooks(), g_startupLog, Log);
					}
					break;
				}
				case Message::kNewGame:
					Transition(*recorder, [&] { recorder->NewGame(); });
					damage::InstallOnce(recorder->Hooks(), g_startupLog, Log);
					break;
				case Message::kSaveGame: {
					damage::Flush(*recorder);
					const auto* bytes = static_cast<const char*>(a_message->data);
					recorder->SaveName(bytes ? std::string_view(bytes, ::strnlen(bytes, a_message->dataLen)) :
						std::string_view{});
					break;
				}
				default:
					break;
				}
			} catch (...) {
				CallbackError();
			}
		}
	}

	Recorder* ActiveRecorder() noexcept
	{
		return g_recorder.load();
	}

	void CallbackError() noexcept
	{
		g_callbackErrors.fetch_add(1, std::memory_order_relaxed);
	}

	void animation::NoteEnemyLimit() noexcept
	{
		g_enemyLimits.fetch_add(1, std::memory_order_relaxed);
	}
}

SKSEPluginLoad(const SKSE::LoadInterface* a_skse)
{
	try {
		using namespace recorder;
		using namespace recorder::plugin;
		const auto started = Clock::now();
		SKSE::Init(a_skse, false);
		const auto* messaging = SKSE::GetMessagingInterface();
		const auto* serialization = SKSE::GetSerializationInterface();
		if (!messaging || !serialization || !SKSE::GetTaskInterface()) {
			return false;
		}
		const std::filesystem::path plugins(kPlugins);
		auto settings = ReadSettings(plugins);
		std::filesystem::path log;
		const auto logFolder = SKSE::log::log_directory();
		if (logFolder) {
			log = *logFolder / kLogName;
		}
		const auto runtime = a_skse->RuntimeVersion();
		auto version = std::format("{}.{}.{}.{}", runtime.major(), runtime.minor(), runtime.patch(), runtime.build());
		Log(log, std::format("TulliusNovelist {} runtime {} enabled={}", TN_RECORDER_VERSION, version, settings.enabled));
		LogSettings(log, settings);
		if (!settings.enabled) {
#if TN_MENU_TRACE
			StartTrace(log, LogTrace, false);
#endif
			return true;
		}
		if (settings.store.empty() && logFolder) {
			settings.store = logFolder->parent_path() / "TulliusNovelist";
		}

		const auto lang = plugins / "TulliusNovelist/lang";
		auto english = ReadNotice(lang / "en.txt");
		auto korean = ReadNotice(lang / "ko.txt");
		if (english.empty() || korean.empty()) {
			Log(log, "Notification resource missing or invalid");
		}
		const auto koreanUI = PRIMARYLANGID(GetUserDefaultUILanguage()) == LANG_KOREAN;
		auto notice = std::make_unique<const std::string>((koreanUI && !korean.empty()) || english.empty() ?
			std::move(korean) : std::move(english));
		auto recorder = std::make_unique<Recorder>(Options{ std::move(settings.store), settings.queueBytes,
			TN_RECORDER_VERSION, std::move(version), started, settings.detailPerSec, settings.hooks });
#if TN_MENU_TRACE
		const auto traceLog = log;
#endif
		g_adapterNames = std::move(settings.adapters);
		g_startupLog = log;
		// Until registration succeeds, the jthread stops and joins before the local recorder is destroyed.
		auto worker = std::jthread(Worker, recorder.get(), std::move(log));
		g_notice = notice.get();
		g_recorder.store(recorder.get());
		if (!messaging->RegisterListener(OnMessage)) {
			g_recorder.store(nullptr);
			g_notice = nullptr;
			return false;
		}
		serialization->SetUniqueID(kPluginId);
		serialization->SetSaveCallback(OnSave);
		serialization->SetLoadCallback(OnLoad);
		serialization->SetRevertCallback(OnRevert);
		// SKSE does not provide a shutdown callback. The recorder and animation ring
		// have process lifetime, like the sinks and the detached worker that use them.
		notice.release();
		recorder.release();
		worker.detach();
#if TN_MENU_TRACE
		StartTrace(traceLog, LogTrace, true);
#endif
		return true;
	} catch (...) {
		return false;
	}
}
