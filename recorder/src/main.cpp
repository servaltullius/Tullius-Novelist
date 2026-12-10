#include "GameData.h"
#include "Text.h"
#if TN_MENU_TRACE
#include "MenuTrace.h"
#endif

#include <charconv>
#include <cstring>
#include <fstream>
#include <limits>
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
		std::atomic_uint32_t g_writeFailures{};
		std::atomic<double> g_lastWriteFailureUs{};
		const std::string* g_notice{};

		struct Settings
		{
			bool enabled = true;
			bool invalidStorePath{};
			std::filesystem::path store;
			std::size_t queueBytes = 4096 * 1024;
			std::size_t detailPerSec = 200;
		};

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
			Settings options;
			bool general = false;
			for (std::string line; std::getline(input, line);) {
				auto text = std::string_view(line);
				if (text.starts_with("\xef\xbb\xbf")) {
					text.remove_prefix(3);
				}
				text = Trim(text);
				if (text.empty() || text.starts_with(';') || text.starts_with('#')) {
					continue;
				}
				if (text.starts_with('[')) {
					general = text == "[General]";
					continue;
				}
				const auto equals = text.find('=');
				if (!general || equals == std::string_view::npos) {
					continue;
				}
				const auto key = Trim(text.substr(0, equals));
				auto value = Trim(text.substr(equals + 1));
				if (key == "Enabled") {
					options.enabled = value != "0";
				} else if (key == "StorePath") {
					if (value.size() >= 2 && value.front() == '"' && value.back() == '"') {
						value = value.substr(1, value.size() - 2);
					}
					if (probe::text::IsUtf8(value)) {
						options.store = std::filesystem::path(std::u8string(value.begin(), value.end()));
					} else {
						options.invalidStorePath = true;
					}
				} else if (key == "QueueKB") {
					std::int64_t kb = 0;
					const auto parsed = std::from_chars(value.data(), value.data() + value.size(), kb);
					if (parsed.ec == std::errc{} && parsed.ptr == value.data() + value.size()) {
						const auto clamped = std::clamp<std::int64_t>(kb, 256,
							static_cast<std::int64_t>(std::numeric_limits<std::size_t>::max() / 1024));
						options.queueBytes = static_cast<std::size_t>(clamped) * 1024;
					}
				} else if (key == "DetailPerSec") {
					std::size_t limit = 0;
					const auto parsed = std::from_chars(value.data(), value.data() + value.size(), limit);
					if (parsed.ec == std::errc{} && parsed.ptr == value.data() + value.size()) {
						options.detailPerSec = limit ? std::max<std::size_t>(20, limit) : 0;
					}
				}
			}
			return options;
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
					if (auto* player = RE::PlayerCharacter::GetSingleton(); player && player->Is3DLoaded()) {
						const auto menus = ObserveMenus();
						if (!menus.loading && recorder->TakeNotice()) {
							Notify();
						}
						bool started = false;
						if (!observed.active) {
							started = recorder->World(observed.epoch, menus.main, menus.loading);
						}
						const auto current = recorder->Observe();
						if (current.active && current.epoch == observed.epoch + static_cast<unsigned>(started)) {
							Poll(*recorder, *player, current);
						}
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
					if (const auto error = a_recorder->LastError(); error && error != lastError) {
						lastError = error;
						Log(a_log, std::format("Store stopped (error {})", error));
					}
					if (const auto errors = g_callbackErrors.exchange(0)) {
						Log(a_log, std::format("Recorder callback errors: {}", errors));
					}
					if (const auto failures = g_writeFailures.exchange(0)) {
						Log(a_log, std::format("Co-save WriteRecord failures: {} (last callback {:.3f} us)",
							failures, g_lastWriteFailureUs.load()));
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

		void OnRevert(SKSE::SerializationInterface*) noexcept
		{
#if TN_MENU_TRACE
			TraceCall trace("revert");
#endif
			try {
				if (auto* recorder = ActiveRecorder()) {
					recorder->Revert();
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
				if (a_message->type == Message::kDataLoaded) {
					RegisterEvents();
					g_dataLoaded.store(true);
					return;
				}
				auto* recorder = ActiveRecorder();
				if (!recorder) {
					return;
				}
				switch (a_message->type) {
				case Message::kPreLoadGame:
					recorder->PreLoad();
					break;
				case Message::kPostLoadGame:
					recorder->PostLoad(a_message->data != nullptr);
					break;
				case Message::kNewGame:
					recorder->NewGame();
					break;
				case Message::kSaveGame: {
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
		if (const auto folder = SKSE::log::log_directory()) {
			log = *folder / kLogName;
			if (settings.store.empty()) {
				settings.store = folder->parent_path() / "TulliusNovelist";
			}
		}
		const auto runtime = a_skse->RuntimeVersion();
		auto version = std::format("{}.{}.{}.{}", runtime.major(), runtime.minor(), runtime.patch(), runtime.build());
		Log(log, std::format("TulliusNovelist {} runtime {} enabled={}", TN_RECORDER_VERSION, version, settings.enabled));
		if (settings.invalidStorePath) {
			Log(log, "Ignoring StorePath that is not valid UTF-8");
		}
		if (!settings.enabled) {
#if TN_MENU_TRACE
			StartTrace(log, Log, false);
#endif
			return true;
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
			TN_RECORDER_VERSION, std::move(version), started, settings.detailPerSec });
#if TN_MENU_TRACE
		const auto traceLog = log;
#endif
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
		// SKSE does not provide a shutdown callback. Keep the worker's data alive through process exit.
		notice.release();
		recorder.release();
		worker.detach();
#if TN_MENU_TRACE
		StartTrace(traceLog, Log, true);
#endif
		return true;
	} catch (...) {
		return false;
	}
}
