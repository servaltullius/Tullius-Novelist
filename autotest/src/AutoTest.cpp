#include "PCH.h"

#include <atomic>
#include <chrono>
#include <cmath>
#include <fstream>
#include <map>
#include <mutex>
#include <sstream>
#include <thread>

namespace
{
	namespace fs = std::filesystem;
	using namespace std::chrono;
	using namespace std::chrono_literals;
	using Clock = steady_clock;
	using Utc = sys_time<microseconds>;
	using Fields = std::initializer_list<std::pair<std::string_view, std::string>>;

	struct Destination
	{
		RE::FormID marker;
		RE::FormID location;
	};
	constexpr Destination kRiverwood{ 0x0162A4, 0x013163 }, kWhiterun{ 0x0162CE, 0x018A56 };
	constexpr RE::FormID kSmoke = 0x032AE7, kUnarmed = 0x1F4;
	constexpr RE::FormID kSword = 0x012EB7, kLockpick = 0xA, kClear = 0x81A, kStorm = 0xC8220;
	constexpr RE::FormID kHour = 0x38, kDays = 0x39, kSender = 0x801;
	constexpr auto kEsp = "TulliusNovelistTest.esp";
	constexpr auto kBase = "TN_autotest_base";
	constexpr auto kMarker = "TulliusNovelistAutoTest.marker";
	constexpr auto kLog = "TulliusNovelistAutoTest.log";

	Utc Now() { return floor<microseconds>(system_clock::now()); }
	std::string Iso(Utc a_time) { return std::format("{:%FT%T}Z", a_time); }
	std::string Bool(bool a_value) { return a_value ? "true" : "false"; }

	std::wstring Wide(std::string_view a_text)
	{
		return fs::path(std::u8string_view(reinterpret_cast<const char8_t*>(a_text.data()), a_text.size())).native();
	}

	bool Same(std::string_view a_left, std::string_view a_right)
	{
		const auto left = Wide(a_left);
		const auto right = Wide(a_right);
		return CompareStringOrdinal(left.c_str(), -1, right.c_str(), -1, TRUE) == CSTR_EQUAL;
	}

	std::string_view SaveStem(std::string_view a_name)
	{
		if (const auto separator = a_name.find_last_of("/\\"); separator != a_name.npos) {
			a_name.remove_prefix(separator + 1);
		}
		constexpr std::string_view extension = ".ess";
		const auto lowerAscii = [](char c) { return c >= 'A' && c <= 'Z' ? static_cast<char>(c + ('a' - 'A')) : c; };
		if (a_name.size() >= extension.size() &&
			std::ranges::equal(a_name.substr(a_name.size() - extension.size()), extension, {}, lowerAscii)) {
			a_name.remove_suffix(extension.size());
		}
		return a_name;
	}

	bool ValidSlot(std::string_view a_name)
	{
		return !a_name.empty() && a_name.size() < 256 && a_name.front() != ' ' &&
		       a_name.back() != ' ' && a_name.back() != '.' && SaveStem(a_name) == a_name &&
		       a_name.find_first_of("<>:\"/\\|?*") == a_name.npos &&
		       std::ranges::none_of(a_name, [](unsigned char c) { return c < 32 || c == 127; });
	}

	Utc ParseUtc(std::string_view a_text)
	{
		std::istringstream input{ std::string(a_text) };
		sys_seconds result;
		input >> parse("%FT%TZ", result);
		if (!input || input.peek() != EOF) {
			throw std::runtime_error("invalid marker timestamp");
		}
		return result;
	}

	std::string FormKey(const RE::TESForm* a_form)
	{
		if (!a_form) {
			return "null";
		}
		const auto* file = a_form->GetFile(0);
		return file ? std::format("{}:{:X}", file->fileName, a_form->GetLocalFormID()) :
		              std::format("id:{:08X}", a_form->GetFormID());
	}

	enum class Phase { menu, load, prepare, prepareSave, g0, g1, g2, g3, g4, g5, g6a, g6b, g7, g8, coc, cocHealth };
	struct Step
	{
		Phase phase;
		std::string_view name;
		seconds timeout;
	};
	constexpr Step kStartup{ Phase::menu, "main", 120s };
	constexpr Step kLoad{ Phase::load, "load", 90s };
	constexpr Step kPrepare[]{
		{ Phase::prepare, "P1", 35s }, { Phase::prepareSave, "P2", 30s }
	};
	constexpr Step kGame[]{
		{ Phase::g0, "G0", 20s }, { Phase::g1, "G1", 15s }, { Phase::g2, "G2", 90s },
		{ Phase::g3, "G3", 80s }, { Phase::g4, "G4", 25s }, { Phase::g5, "G5", 12s },
		{ Phase::g6a, "G6a", 75s }, { Phase::g6b, "G6b", 75s },
		{ Phase::g7, "G7", 30s }, { Phase::g8, "G8", 75s }
	};
	constexpr Step kCoc[]{
		{ Phase::coc, "C1", 100s }, { Phase::cocHealth, "C2", 75s }
	};

	enum class Reply { pending, accepted, rejected };
	// The VM can deliver the result after the main-thread task has finished or timed out.
	class Completion : public RE::BSScript::IStackCallbackFunctor
	{
	public:
		explicit Completion(std::shared_ptr<std::atomic<Reply>> a_reply) : reply(std::move(a_reply)) {}
		void operator()(RE::BSScript::Variable a_value) override
		{
			reply->store(a_value.IsBool() && a_value.GetBool() ? Reply::accepted : Reply::rejected);
		}
		void SetObject(const RE::BSTSmartPointer<RE::BSScript::Object>&) override {}

	private:
		std::shared_ptr<std::atomic<Reply>> reply;
	};

	class AutoTest : public RE::BSTEventSink<RE::MenuOpenCloseEvent>
	{
	public:
		explicit AutoTest(fs::path a_skse) : skse(std::move(a_skse)), pid(GetCurrentProcessId()) {}

		void Log(std::string_view a_stage, std::string_view a_status, Fields a_fields = {})
		{
			std::scoped_lock lock(logMutex);
			std::string line = std::format("{}\t{}\t{}\t{}\t{}", Iso(Now()), pid, runId, a_stage, a_status);
			for (const auto& [key, value] : a_fields) {
				auto clean = value;
				std::ranges::replace_if(clean, [](char c) { return c == '\r' || c == '\n' || c == '\t'; }, ' ');
				line += std::format("\t{}={}", key, clean);
			}
			std::ofstream stream(skse / kLog, std::ios::binary | std::ios::app);
			if (!(stream << line << '\n' << std::flush)) {
				OutputDebugStringA(line.c_str());
				throw std::runtime_error("cannot write autotest log");
			}
		}

		void OnMessage(const SKSE::MessagingInterface::Message& a_message)
		{
			using Message = SKSE::MessagingInterface;
			if (a_message.type == Message::kDataLoaded) {
				Start();
				return;
			}
			if (done.load()) {
				return;
			}
			switch (a_message.type) {
			case Message::kPreLoadGame:
			case Message::kSaveGame: {
				const auto* text = static_cast<const char*>(a_message.data);
				const auto name = text ? SaveStem({ text, ::strnlen(text, a_message.dataLen) }) : std::string_view{};
				if (a_message.type == Message::kPreLoadGame) {
					loadMatched.store(loadRequested.load() && Same(name, save) ? 1 : -1);
				} else if (saveRequested.load() && Same(name, outSave)) {
					saved.store(true);
				}
				break;
			}
			case Message::kPostLoadGame:
				loaded.store(a_message.data ? 1 : -1);
				break;
			default:
				break;
			}
		}

	private:
		RE::BSEventNotifyControl ProcessEvent(const RE::MenuOpenCloseEvent* a_event,
			RE::BSTEventSource<RE::MenuOpenCloseEvent>*) override
		{
			if (a_event && !done.load()) {
				const auto at = Now();
				if (a_event->menuName == RE::Console::MENU_NAME) {
					(a_event->opening ? consoleOpened : consoleClosed).store(at);
				} else if (a_event->menuName == RE::MapMenu::MENU_NAME && !a_event->opening) {
					mapClosed.store(at);
				} else if (a_event->menuName == RE::LoadingMenu::MENU_NAME && a_event->opening) {
					auto empty = Utc{};
					loadingOpened.compare_exchange_strong(empty, at);
				}
			}
			return RE::BSEventNotifyControl::kContinue;
		}

		void Start()
		{
			const auto marker = skse / kMarker;
			if (!fs::exists(marker)) {
				Log("marker", "skip", { { "reason", "no marker" } });
				return;
			}
			const auto claimed = skse / std::format("{}.claimed-{}", kMarker, pid);
			// Windows rename without replacement preserves a prior claim and arbitrates races.
			if (!MoveFileW(marker.c_str(), claimed.c_str())) {
				Log("marker", "fail", { { "reason", std::format("claim failed (Win32 {})", GetLastError()) } });
				return;
			}
			try {
				ReadMarker(claimed);
				Log("marker", "ok", { { "mode", mode }, { "save", save }, { "out_save", outSave } });
				steps.push_back(kStartup);
				if (mode == "coc") {
					steps.insert(steps.end(), std::begin(kCoc), std::end(kCoc));
				} else {
					steps.push_back(kLoad);
					if (mode == "prepare") {
						steps.insert(steps.end(), std::begin(kPrepare), std::end(kPrepare));
					} else {
						steps.insert(steps.end(), std::begin(kGame), std::end(kGame));
					}
				}
				const auto* tasks = SKSE::GetTaskInterface();
				auto* ui = RE::UI::GetSingleton();
				if (!tasks || !ui) {
					throw std::runtime_error("SKSE task interface or UI unavailable");
				}
				ui->AddEventSink<RE::MenuOpenCloseEvent>(this);
				Enter();
				done.store(false);
				std::thread([this, tasks] { Timer(*tasks); }).detach();
			} catch (const std::exception& error) {
				done.store(true);
				Log("marker", "fail", { { "reason", error.what() } });
			}
		}

		void ReadMarker(const fs::path& a_claimed)
		{
			if (fs::file_size(a_claimed) > 4096) {
				throw std::runtime_error("marker too large");
			}
			std::ifstream input(a_claimed, std::ios::binary);
			std::map<std::string, std::string> values;
			for (std::string line; std::getline(input, line);) {
				if (line.ends_with('\r')) {
					line.pop_back();
				}
				const auto equals = line.find('=');
				if (equals == line.npos || !values.emplace(line.substr(0, equals), line.substr(equals + 1)).second) {
					throw std::runtime_error("malformed or duplicate marker field");
				}
			}
			const bool hasTimeout = values.contains("timeout_seconds");
			if (values.size() != 6u + hasTimeout) {
				throw std::runtime_error("unexpected marker fields");
			}
			const auto& id = values.at("run_id");
			if (id.size() != 32 || id.find_first_not_of("0123456789abcdef") != id.npos) {
				throw std::runtime_error("invalid run_id");
			}
			runId = id;
			mode = values.at("mode");
			save = values.at("save");
			outSave = values.at("out_save");
			const auto created = ParseUtc(values.at("created"));
			const auto expires = ParseUtc(values.at("expires"));
			const auto now = Now();
			if (expires <= now || created > now || expires <= created) {
				throw std::runtime_error("expired or invalid marker lifetime");
			}
			if (hasTimeout) {
				const auto& value = values.at("timeout_seconds");
				std::size_t used = 0;
				timeoutLimit = seconds(std::stoi(value, &used));
				if (used != value.size() || timeoutLimit < 1s) {
					throw std::runtime_error("invalid timeout_seconds");
				}
			}
			const bool slotsValid = mode == "coc" ? save.empty() && outSave.empty() :
				ValidSlot(save) && ValidSlot(outSave) && !Same(save, outSave) &&
				((mode == "game" && Same(save, kBase) && !Same(outSave, kBase)) ||
				 (mode == "prepare" && Same(outSave, kBase) && !Same(save, kBase)));
			if (!slotsValid) {
				throw std::runtime_error("invalid mode or save slots");
			}
		}

		void Timer(const SKSE::TaskInterface& a_tasks) noexcept
		{
			try {
				while (!done.load()) {
					if (!queued.exchange(true)) {
						a_tasks.AddTask([this] {
							try {
								Tick();
							} catch (const std::exception& error) {
								Fail(error.what());
							} catch (...) {
								Fail("unknown game-thread exception");
							}
							queued.store(false);
						});
					}
					std::this_thread::sleep_for(100ms);
				}
			} catch (...) {
				done.store(true);
				// The main-thread queue is unavailable. Request only engine shutdown from this thread.
				RequestQuit();
				try {
					Log("timer", "fail", { { "reason", "could not queue game-thread task" } });
				} catch (...) {
					OutputDebugStringA("TulliusNovelistAutoTest: timer failed");
				}
			}
		}

		template <class... Args>
		bool Dispatch(const char* a_function, RE::BSTSmartPointer<RE::BSScript::IStackCallbackFunctor>& a_callback,
			Args&&... a_args)
		{
			auto* gameVm = RE::SkyrimVM::GetSingleton();
			auto* vm = gameVm ? gameVm->GetVMRuntimeData().impl.get() : nullptr;
			return vm && vm->DispatchStaticCall("TNAutoTest", a_function,
				RE::MakeFunctionArguments(std::forward<Args>(a_args)...), a_callback);
		}

		template <class... Args>
		void Call(const char* a_function, Args&&... a_args)
		{
			pendingCall = a_function;
			reply = std::make_shared<std::atomic<Reply>>(Reply::pending);
			RE::BSTSmartPointer<RE::BSScript::IStackCallbackFunctor> callback(new Completion(reply));
			if (!Dispatch(a_function, callback, std::forward<Args>(a_args)...)) {
				throw std::runtime_error(std::format("VM dispatch failed: {}", a_function));
			}
		}

		bool Replied() const { return reply && reply->load() == Reply::accepted; }

		static bool RequestQuit() noexcept
		{
			try {
				if (auto* main = RE::Main::GetSingleton()) {
					// The console qqq flag works at the main menu as well.
					main->GetRuntimeData().quitGame = true;
					return true;
				}
			} catch (...) {
				OutputDebugStringA("TulliusNovelistAutoTest: could not set quitGame");
			}
			return false;
		}

		void Finish()
		{
			if (!RequestQuit()) {
				throw std::runtime_error("Main singleton unavailable");
			}
			Log("quit", "ok", { { "out_save", outSave } });
			done.store(true);
		}

		void Fail(std::string_view a_reason) noexcept
		{
			done.store(true);
			const auto stage = index < steps.size() ? steps[index].name : "quit";
			try {
				Log(stage, "fail", { { "reason", std::string(a_reason) }, { "out_save", outSave } });
			} catch (...) {
				OutputDebugStringA("TulliusNovelistAutoTest: failure log write failed");
			}
			for (auto i = index + 1; i < steps.size(); ++i) {
				try {
					Log(steps[i].name, "skip", { { "reason", std::string(stage) } });
				} catch (...) {
					OutputDebugStringA("TulliusNovelistAutoTest: skip log write failed");
				}
			}
			try {
				if (auto* ui = RE::UI::GetSingleton()) {
					for (const auto menu : { RE::Console::MENU_NAME, RE::MapMenu::MENU_NAME, RE::SleepWaitMenu::MENU_NAME,
						     RE::ContainerMenu::MENU_NAME, RE::LockpickingMenu::MENU_NAME }) {
						if (ui->IsMenuOpen(menu)) {
							Menu(menu, false);
						}
					}
				}
			} catch (...) {
				OutputDebugStringA("TulliusNovelistAutoTest: failure while closing menus");
			}
			const bool quitting = RequestQuit();
			try {
				if (quitting) {
					Log("quit", "ok", { { "out_save", outSave } });
				} else {
					Log("quit", "fail", { { "reason", "Main singleton unavailable" } });
				}
			} catch (...) {
				OutputDebugStringA("TulliusNovelistAutoTest: quit log write failed");
			}
		}

		void Enter()
		{
			const auto& step = steps[index];
			part = 0;
			goodSince = {};
			reply.reset();
			pendingCall = {};
			deadline = Clock::now() + std::min(step.timeout, timeoutLimit);
			Log(step.name, "start");
		}

		void Advance(Fields a_fields = {})
		{
			lastOk = Now();
			Log(steps[index].name, "ok", a_fields);
			if (++index == steps.size()) {
				Finish();
			} else {
				Enter();
			}
		}

		void NextPart()
		{
			++part;
			goodSince = {};
			partSince = Clock::now();
		}

		bool Stable(bool a_ready, Clock::duration a_delay)
		{
			if (!a_ready) {
				goodSince = {};
				return false;
			}
			const auto now = Clock::now();
			if (goodSince == Clock::time_point{}) {
				goodSince = now;
			}
			return now - goodSince >= a_delay;
		}

		static void Menu(std::string_view a_menu, bool a_open)
		{
			auto* queue = RE::UIMessageQueue::GetSingleton();
			if (!queue) {
				throw std::runtime_error("UIMessageQueue unavailable");
			}
			queue->AddMessage(a_menu, a_open ? RE::UI_MESSAGE_TYPE::kShow : RE::UI_MESSAGE_TYPE::kHide, nullptr);
		}

		static bool WorldReady(RE::UI& a_ui, const RE::PlayerCharacter* a_player)
		{
			const auto* controls = RE::ControlMap::GetSingleton();
			return a_player && !a_player->IsDead() && a_player->GetParentCell() && a_player->Is3DLoaded() &&
			       controls && controls->IsMovementControlsEnabled() && !a_ui.GameIsPaused() &&
			       !a_ui.IsMenuOpen(RE::MainMenu::MENU_NAME) && !a_ui.IsMenuOpen(RE::LoadingMenu::MENU_NAME) &&
			       !a_ui.IsMenuOpen(RE::FaderMenu::MENU_NAME);
		}

		static bool AtMarker(RE::PlayerCharacter& a_player, Destination a_target)
		{
			const auto* marker = RE::TESForm::LookupByID<RE::TESObjectREFR>(a_target.marker);
			const auto* location = a_player.GetCurrentLocation();
			// A fast-travel arrival point can lie well over 2048 units from the map marker (Riverwood), so allow two cells.
			return marker && a_player.GetParentCell() && !a_player.GetParentCell()->IsInteriorCell() &&
			       location && location->GetFormID() == a_target.location && a_player.GetWorldspace() == marker->GetWorldspace() &&
			       a_player.GetPosition().GetDistance(marker->GetPosition()) <= 8192.0f;
		}

		static float MarkerDistance(RE::PlayerCharacter& a_player, RE::FormID a_marker)
		{
			const auto* marker = RE::TESForm::LookupByID<RE::TESObjectREFR>(a_marker);
			return marker ? a_player.GetPosition().GetDistance(marker->GetPosition()) : -1.0f;
		}

		static RE::FormID RightHand(const RE::PlayerCharacter& a_player)
		{
			const auto* equipped = a_player.GetEquippedObject(false);
			return equipped ? equipped->GetFormID() : 0;
		}

		static RE::FormID CurrentWeather()
		{
			const auto* sky = RE::Sky::GetSingleton();
			return sky && sky->currentWeather ? sky->currentWeather->GetFormID() : 0;
		}

		static std::int64_t Lockpicks(RE::PlayerCharacter& a_player)
		{
			auto counts = a_player.GetInventoryCounts([](const RE::TESBoundObject& object) {
				return object.GetFormID() == kLockpick;
			});
			return counts.empty() ? 0 : counts.begin()->second;
		}

		void Tick()
		{
			if (done.load()) {
				return;
			}
			if (reply && reply->load() == Reply::rejected) {
				throw std::runtime_error(std::format("Papyrus {} returned false", pendingCall));
			}
			if (Clock::now() >= deadline) {
				auto reason = std::format("timeout at substep {}", part);
				if (!pendingCall.empty()) {
					reason += std::format(" while confirming Papyrus {}", pendingCall);
				}
				throw std::runtime_error(reason);
			}
			auto* ui = RE::UI::GetSingleton();
			auto* player = RE::PlayerCharacter::GetSingleton();
			auto* manager = RE::BGSSaveLoadManager::GetSingleton();
			if (!ui || !manager) {
				return;
			}
			const auto ready = WorldReady(*ui, player);
			const auto busy = manager->GetRuntimeData().thread.isBusy;
			switch (steps[index].phase) {
			case Phase::menu: {
				const bool mainOpen = ui->IsMenuOpen(RE::MainMenu::MENU_NAME);
				const bool loading = ui->IsMenuOpen(RE::LoadingMenu::MENU_NAME);
				const bool messageBox = ui->IsMenuOpen(RE::MessageBoxMenu::MENU_NAME);
				// The modal and fader states are recorded only: the main menu itself can keep the UI modal.
				Fields state{ { "main_menu", Bool(mainOpen) }, { "loading", Bool(loading) },
					{ "message_box", Bool(messageBox) }, { "busy", Bool(busy) },
					{ "modal", Bool(ui->IsModalMenuOpen()) }, { "fader", Bool(ui->IsMenuOpen(RE::FaderMenu::MENU_NAME)) } };
				if (Stable(mainOpen && !loading && !messageBox && !busy, 2s)) {
					Advance(state);
				} else if (Clock::now() >= nextWaitLog) {
					nextWaitLog = Clock::now() + 10s;
					Log(steps[index].name, "wait", state);
				}
				break;
			}
			case Phase::load:
				if (part == 0) {
					loadRequested.store(true);
					NextPart();
					// True loads past plugins the save needs but the profile lacks. False makes the engine ask first, and the load counts as failed.
					manager->Load(save.c_str(), true);
				} else if (loadMatched.load() < 0 || loaded.load() < 0) {
					throw std::runtime_error("save load failed or kPreLoadGame named a different slot");
				} else if (Stable(loadMatched.load() > 0 && loaded.load() > 0 && ready && !busy, 3s)) {
					Advance({ { "save", save } });
				}
				break;
			case Phase::prepare:
				if (player) {
					Prepare(*player, ready);
				}
				break;
			case Phase::prepareSave:
			case Phase::g7:
				Save(ready, busy);
				break;
			case Phase::g0:
				if (player) {
					Setup(*player, ready);
				}
				break;
			case Phase::g1:
				if (Stable(ready, 5s)) {
					Advance();
				}
				break;
			case Phase::g2:
				Menus(*ui);
				break;
			case Phase::g3:
				if (player && ready) {
					Scene(*player);
				} else {
					goodSince = {};
				}
				break;
			case Phase::g4:
				if (part == 0 && ready) {
					Call("AdvanceQuest");
					NextPart();
				} else if (Stable(Replied() && ready, 2s)) {
					Advance();
				}
				break;
			case Phase::g5:
				SendEvents(player, ready);
				break;
			case Phase::g6a:
			case Phase::g6b:
				if (player) {
					Travel(*ui, *player, ready, steps[index].phase == Phase::g6a);
				}
				break;
			case Phase::g8:
			case Phase::cocHealth:
				if (HealthAfter(healthAfter)) {
					Advance();
				}
				break;
			case Phase::coc:
				Coc(player, ready);
				break;
			}
		}

		void Prepare(RE::PlayerCharacter& a_player, bool a_ready)
		{
			if (!a_ready) {
				return;
			}
			switch (part) {
			case 0:
				Call("DisableAutosaves");
				NextPart();
				break;
			case 1:
				if (Replied()) {
					Call("MoveToRiverwood");
					NextPart();
				}
				break;
			case 2:
				if (Replied() && AtMarker(a_player, kRiverwood)) {
					startPicks = Lockpicks(a_player);
					Call("PrepareEquipment");
					NextPart();
				}
				break;
			case 3:
				if (Replied() && RightHand(a_player) == kSword && Lockpicks(a_player) >= startPicks + 5) {
					Call("QuestUnstarted");
					NextPart();
				}
				break;
			case 4:
				if (Replied() && AtMarker(a_player, kRiverwood)) {
					Advance({ { "destination", "Riverwood" }, { "location", FormKey(a_player.GetCurrentLocation()) },
						{ "cell", FormKey(a_player.GetParentCell()) }, { "worldspace", FormKey(a_player.GetWorldspace()) } });
				}
				break;
			}
		}

		void Setup(RE::PlayerCharacter& a_player, bool a_ready)
		{
			if (!a_ready) {
				return;
			}
			if (part == 0) {
				Call("DisableAutosaves");
				NextPart();
			} else if (part == 1 && Replied()) {
				if (!AtMarker(a_player, kRiverwood) || RightHand(a_player) != kSword || Lockpicks(a_player) < 5) {
					throw std::runtime_error("base save must have the player at Riverwood with an iron sword and five lockpicks");
				}
				Call("QuestUnstarted");
				NextPart();
			} else if (part == 2 && Replied()) {
				startGod = RE::PlayerCharacter::IsGodMode();
				startSneak = a_player.IsSneaking();
				if (startGod) {
					Call("GodMode", false);
				}
				NextPart();
			} else if (part == 3 && Replied() && !RE::PlayerCharacter::IsGodMode()) {
				const auto* hour = RE::TESForm::LookupByID<RE::TESGlobal>(kHour);
				const auto* days = RE::TESForm::LookupByID<RE::TESGlobal>(kDays);
				if (!hour || !days) {
					throw std::runtime_error("calendar globals unavailable");
				}
				Advance({ { "weather", FormKey(RE::TESForm::LookupByID(CurrentWeather())) },
					{ "hour", std::to_string(hour->value) }, { "days", std::to_string(days->value) },
					{ "god_mode", Bool(startGod) }, { "sneaking", Bool(startSneak) },
					{ "right_hand", FormKey(a_player.GetEquippedObject(false)) } });
			}
		}

		void Menus(RE::UI& a_ui)
		{
			constexpr std::string_view names[]{ RE::Console::MENU_NAME, RE::MapMenu::MENU_NAME,
				RE::ContainerMenu::MENU_NAME, RE::LockpickingMenu::MENU_NAME, RE::SleepWaitMenu::MENU_NAME };
			const auto menuIndex = part / 3;
			const auto name = names[menuIndex];
			const bool chest = menuIndex == 2 || menuIndex == 3;
			const bool open = a_ui.IsMenuOpen(name);
			switch (part % 3) {
			case 0:
				if (open) {
					throw std::runtime_error(std::format("{} was already open", name));
				}
				if (chest) {
					Call("ActivateChest", menuIndex == 3);
				} else {
					Menu(name, true);
				}
				NextPart();
				break;
			case 1:
				if (Stable(open && (!chest || Replied()), 300ms)) {
					// A simulated Tab press did not always close the chest menus, so every menu closes by message.
					Menu(name, false);
					closeAttempts = 0;
					NextPart();
				} else if (menuIndex == 4 && !open && Clock::now() - partSince >= 2s) {
					Log("G2.wait", "skip", { { "reason", "Sleep/Wait Menu did not open" } });
					CompleteMenus();
				} else if (Clock::now() - partSince >= 12s) {
					throw std::runtime_error(std::format("{} did not open", name));
				}
				break;
			case 2:
				if (!open) {
					if (menuIndex == 4) {
						CompleteMenus();
					} else {
						NextPart();
					}
				} else if (Clock::now() - partSince >= 12s) {
					throw std::runtime_error(std::format("{} did not close", name));
				} else if (Clock::now() - partSince >= 3s * (closeAttempts + 1)) {
					// Retry with the Tab key and the close message in turn; "wait" rows are diagnostics.
					++closeAttempts;
					if (chest && closeAttempts % 2 == 1) {
						Call("CloseChestMenu", std::string(name));
					} else {
						Menu(name, false);
					}
					Log(steps[index].name, "wait", { { "menu", std::string(name) },
						{ "close_attempt", std::to_string(closeAttempts) } });
				}
				break;
			}
		}

		void CompleteMenus()
		{
			const auto opened = consoleOpened.load();
			const auto closed = consoleClosed.load();
			if (opened == Utc{} || closed <= opened) {
				throw std::runtime_error("Console event times unavailable");
			}
			Advance({ { "console_opened", Iso(opened) }, { "console_closed", Iso(closed) } });
		}

		void Scene(RE::PlayerCharacter& a_player)
		{
			const auto* hour = RE::TESForm::LookupByID<RE::TESGlobal>(kHour);
			const auto* days = RE::TESForm::LookupByID<RE::TESGlobal>(kDays);
			if (!hour || !days) {
				throw std::runtime_error("calendar globals unavailable");
			}
			switch (part) {
			case 0:
				hourBefore = hour->value;
				daysBefore = days->value;
				weatherStart = CurrentWeather();
				if (!weatherStart) {
					throw std::runtime_error("starting weather unavailable");
				}
				weatherA = weatherStart == kClear ? kStorm : kClear;
				weatherB = weatherA == kClear ? kStorm : kClear;
				Call("AdvanceTime");
				NextPart();
				break;
			case 1:
				if (Replied() && std::abs((days->value - daysBefore) * 24.0 - 2.0) <= 0.1 &&
					std::abs(std::remainder(hour->value - hourBefore - 2.0, 24.0)) <= 0.1) {
					Call("ForceWeather", static_cast<int>(weatherA));
					NextPart();
				}
				break;
			case 2:
				if (Stable(Replied() && CurrentWeather() == weatherA, 1500ms)) {
					Call("ForceWeather", static_cast<int>(weatherB));
					NextPart();
				}
				break;
			case 3:
				if (Stable(Replied() && CurrentWeather() == weatherB, 1500ms)) {
					Call("GodMode", true);
					NextPart();
				}
				break;
			case 4:
				if (Stable(Replied() && RE::PlayerCharacter::IsGodMode(), 1500ms)) {
					Call("GodMode", false);
					NextPart();
				}
				break;
			case 5:
				if (Stable(Replied() && !RE::PlayerCharacter::IsGodMode(), 1500ms)) {
					sneakBefore = a_player.IsSneaking();
					if (!sneakBefore) {
						Call("Sneak");
					}
					NextPart();
				}
				break;
			case 6:
				if (Stable(Replied() && a_player.IsSneaking(), 1500ms)) {
					Call("EquipSword", false);
					NextPart();
				}
				break;
			case 7: {
				// Some load orders equip an unarmed weapon form when the sword is removed.
				const auto* hand = a_player.GetEquippedObject(false);
				if (Stable(Replied() && (!hand || hand->GetFormID() == kUnarmed), 3s)) {
					releasedHand = FormKey(hand);
					Call("EquipSword", true);
					NextPart();
				}
				break;
			}
			case 8:
				if (Stable(Replied() && RightHand(a_player) == kSword, 3s)) {
					Advance({ { "weather_start", FormKey(RE::TESForm::LookupByID(weatherStart)) },
						{ "weather_a", FormKey(RE::TESForm::LookupByID(weatherA)) },
						{ "weather_b", FormKey(RE::TESForm::LookupByID(weatherB)) },
						{ "sneaking_before", Bool(sneakBefore) }, { "released_hand", releasedHand } });
				}
				break;
			}
		}

		void SendEvents(RE::PlayerCharacter* a_player, bool a_ready)
		{
			if (part == 0 && a_ready) {
				Call("SendEvents");
				NextPart();
			} else if (part == 1 && a_ready) {
				auto* data = RE::TESDataHandler::GetSingleton();
				auto* sender = data ? data->LookupForm<RE::SpellItem>(kSender, kEsp) : nullptr;
				if (Replied() && sender && a_player && !a_player->HasSpell(sender)) {
					NextPart();
				} else if (Clock::now() - partSince >= 10s) {
					throw std::runtime_error("sender spell did not remove itself in 10 seconds");
				}
			} else if (part == 2 && Stable(a_ready, 1s)) {
				Advance();
			}
		}

		void Travel(RE::UI& a_ui, RE::PlayerCharacter& a_player, bool a_ready, bool a_stale)
		{
			const auto target = a_stale ? kWhiterun : kRiverwood;
			const auto origin = a_stale ? kRiverwood : kWhiterun;
			const bool mapOpen = a_ui.IsMenuOpen(RE::MapMenu::MENU_NAME);
			switch (part) {
			case 0:
				if (a_ready) {
					if (mapOpen || !AtMarker(a_player, origin)) {
						throw std::runtime_error("unexpected fast-travel origin or MapMenu already open");
					}
					mapClosed.store(Utc{});
					loadingOpened.store(Utc{});
					Menu(RE::MapMenu::MENU_NAME, true);
					NextPart();
				}
				break;
			case 1:
				if (mapOpen) {
					Menu(RE::MapMenu::MENU_NAME, false);
					NextPart();
				}
				break;
			case 2:
				if (Stable(!mapOpen && mapClosed.load() != Utc{} && a_ready, a_stale ? 2500ms : 0ms)) {
					Call("Travel", static_cast<int>(target.marker));
					NextPart();
				}
				break;
			case 3:
				if (Stable(Replied() && a_ready && AtMarker(a_player, target), 3s)) {
					const auto closed = mapClosed.load();
					const auto loading = loadingOpened.load();
					if (closed == Utc{} || (a_stale && loading <= closed)) {
						throw std::runtime_error("travel menu timing incomplete");
					}
					Advance({ { "map_closed", Iso(closed) },
						{ "loading_open", loading != Utc{} ? Iso(loading) : "unobserved" },
						{ "loading_ms", loading > closed ? std::to_string(duration_cast<milliseconds>(loading - closed).count()) : "unobserved" },
						{ "destination", a_stale ? "Whiterun" : "Riverwood" },
						{ "arrived", Iso(Now()) }, { "location", FormKey(a_player.GetCurrentLocation()) },
						{ "cell", FormKey(a_player.GetParentCell()) }, { "worldspace", FormKey(a_player.GetWorldspace()) },
						{ "marker_distance", std::to_string(static_cast<int>(MarkerDistance(a_player, target.marker))) } });
				} else if (Clock::now() - partSince >= 10s && Clock::now() >= nextWaitLog) {
					nextWaitLog = Clock::now() + 10s;
					Log(steps[index].name, "wait", { { "replied", Bool(Replied()) }, { "ready", Bool(a_ready) },
						{ "worldspace", FormKey(a_player.GetWorldspace()) },
						{ "marker_distance", std::to_string(static_cast<int>(MarkerDistance(a_player, target.marker))) } });
				}
				break;
			}
		}

		void Save(bool a_ready, bool a_busy)
		{
			if (part == 0 && a_ready && !a_busy) {
				saveRequested.store(true);
				Call("SaveSlot", std::string(outSave));
				NextPart();
			} else if (Stable(Replied() && saved.load() && a_ready && !a_busy, 3s)) {
				Advance({ { "out_save", outSave } });
				healthAfter = lastOk;
			}
		}

		void Coc(RE::PlayerCharacter* a_player, bool a_ready)
		{
			if (part == 0) {
				auto* script = RE::IFormFactory::Create<RE::Script>();
				if (!script) {
					throw std::runtime_error("could not create coc script");
				}
				std::unique_ptr<RE::Script> command(script);
				command->SetCommand("coc QASmoke");
				command->CompileAndRun(nullptr);
				NextPart();
			} else if (Stable(a_ready && a_player && a_player->GetParentCell()->GetFormID() == kSmoke, 8s)) {
				Advance({ { "cell", FormKey(a_player->GetParentCell()) } });
				healthAfter = lastOk;
			}
		}

		bool HealthAfter(Utc a_threshold) const
		{
			std::error_code error;
			const auto write = fs::last_write_time(skse.parent_path() / "TulliusNovelist" / "health.json", error);
			return !error && clock_cast<system_clock>(write) > a_threshold;
		}

		fs::path skse;
		DWORD pid;
		std::mutex logMutex;
		std::string runId = "-";
		std::string mode, save, outSave, releasedHand;
		std::atomic_bool done{ true }, queued{}, loadRequested{}, saveRequested{}, saved{};
		std::atomic_int loadMatched{}, loaded{};
		std::atomic<Utc> consoleOpened{}, consoleClosed{}, mapClosed{}, loadingOpened{};
		std::vector<Step> steps;
		std::size_t index{};
		int part{}, closeAttempts{};
		seconds timeoutLimit = seconds::max();
		Clock::time_point deadline{}, goodSince{}, partSince{}, nextWaitLog{};
		Utc lastOk{}, healthAfter{};
		std::shared_ptr<std::atomic<Reply>> reply;
		std::string_view pendingCall;
		std::int64_t startPicks{};
		bool startGod{}, startSneak{}, sneakBefore{};
		float hourBefore{}, daysBefore{};
		RE::FormID weatherStart{}, weatherA{}, weatherB{};
	};

	// SKSE and UI retain callbacks through shutdown.
	AutoTest* g_test = nullptr;

	void OnMessage(SKSE::MessagingInterface::Message* a_message) noexcept
	{
		try {
			if (a_message) {
				g_test->OnMessage(*a_message);
			}
		} catch (const std::exception& error) {
			try {
				g_test->Log("message", "fail", { { "reason", error.what() } });
			} catch (...) {
				OutputDebugStringA("TulliusNovelistAutoTest: message logging failed");
			}
		} catch (...) {
			OutputDebugStringA("TulliusNovelistAutoTest: unknown messaging exception");
		}
	}
}

SKSEPluginLoad(const SKSE::LoadInterface* a_skse)
{
	try {
		const auto path = SKSE::log::log_directory();
		if (!path || a_skse->IsEditor()) {
			return false;
		}
		g_test = new AutoTest(*path);
		SKSE::Init(a_skse, false);
		const auto* messaging = SKSE::GetMessagingInterface();
		return messaging && messaging->RegisterListener(OnMessage);
	} catch (const std::exception& error) {
		try {
			if (g_test) {
				g_test->Log("plugin", "fail", { { "reason", error.what() } });
			}
		} catch (...) {
			OutputDebugStringA("TulliusNovelistAutoTest: plugin load logging failed");
		}
		return false;
	} catch (...) {
		OutputDebugStringA("TulliusNovelistAutoTest: unknown plugin load exception");
		return false;
	}
}
