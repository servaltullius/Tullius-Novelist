#include "Store.h"

#include <format>
#include <stdexcept>
#include <system_error>
#include <thread>
#include <Windows.h>

namespace recorder
{
	namespace
	{
		class Handle
		{
		public:
			~Handle() { Close(); }
			Handle() = default;
			Handle(const Handle&) = delete;
			Handle& operator=(const Handle&) = delete;

			void Close() noexcept
			{
				if (value != INVALID_HANDLE_VALUE) {
					CloseHandle(value);
					value = INVALID_HANDLE_VALUE;
				}
			}

			HANDLE value{ INVALID_HANDLE_VALUE };
		};

		std::uint32_t Write(HANDLE a_handle, std::string_view a_text)
		{
			if (a_text.size() > MAXDWORD) {
				return ERROR_FILE_TOO_LARGE;
			}
			DWORD written = 0;
			if (!WriteFile(a_handle, a_text.data(), static_cast<DWORD>(a_text.size()), &written, nullptr)) {
				return GetLastError();
			}
			return written == a_text.size() ? ERROR_SUCCESS : ERROR_WRITE_FAULT;
		}

		class WinFile final : public RunFile
		{
		public:
			std::uint32_t Open(const std::filesystem::path& a_path) override
			{
				_handle.value = CreateFileW(a_path.c_str(), GENERIC_WRITE, FILE_SHARE_READ, nullptr,
					CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr);
				return _handle.value == INVALID_HANDLE_VALUE ? GetLastError() : ERROR_SUCCESS;
			}

			std::uint32_t Append(std::string_view a_line) override { return Write(_handle.value, a_line); }
			std::uint32_t Flush() override { return FlushFileBuffers(_handle.value) ? ERROR_SUCCESS : GetLastError(); }
			void Close() noexcept override { _handle.Close(); }

		private:
			Handle _handle;
		};

		std::uint32_t Move(const std::filesystem::path& a_temp, const std::filesystem::path& a_dest,
			std::uint32_t a_flags)
		{
			return MoveFileExW(a_temp.c_str(), a_dest.c_str(), a_flags) ? ERROR_SUCCESS : GetLastError();
		}

		std::filesystem::path Temp(const std::filesystem::path& a_root, std::string_view a_base)
		{
			return a_root / std::format("{}.{}.tmp", a_base, Hex(NewId()));
		}
	}

	std::unique_ptr<RunFile> MakeRunFile()
	{
		return std::make_unique<WinFile>();
	}

	Store::Store(std::filesystem::path a_root, std::unique_ptr<RunFile> a_file, StoreStatus& a_status,
		MoveOperation a_moveFile) :
		_root(std::move(a_root)), _file(std::move(a_file)), _status(a_status),
		_moveFile(a_moveFile ? a_moveFile : Move)
	{}

	std::uint32_t Store::Publish(const std::filesystem::path& a_temp, const std::filesystem::path& a_dest,
		std::string_view a_text, std::uint32_t a_flags)
	{
		using namespace std::chrono_literals;
		Handle handle;
		handle.value = CreateFileW(a_temp.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS,
			FILE_ATTRIBUTE_NORMAL, nullptr);
		if (handle.value == INVALID_HANDLE_VALUE) {
			return GetLastError();
		}
		auto error = Write(handle.value, a_text);
		handle.Close();
		if (!error) {
			error = _moveFile(a_temp, a_dest, a_flags);
			for (const auto delay : { 20ms, 50ms, 100ms }) {
				if (error != ERROR_SHARING_VIOLATION && error != ERROR_ACCESS_DENIED) {
					break;
				}
				std::this_thread::sleep_for(delay);
				error = _moveFile(a_temp, a_dest, a_flags);
			}
		}
		if (error) {
			DeleteFileW(a_temp.c_str());
		}
		return error;
	}

	std::uint32_t Store::CheckSchema()
	{
		std::error_code error;
		std::filesystem::create_directories(_root, error);
		if (error) {
			return static_cast<std::uint32_t>(error.value());
		}

		const auto path = _root / "store.json";
		Handle handle;
		handle.value = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
			nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
		if (handle.value == INVALID_HANDLE_VALUE) {
			const auto openError = GetLastError();
			if (openError != ERROR_FILE_NOT_FOUND) {
				return openError;
			}
			const auto publishError = Publish(Temp(_root, "store"), path, "{\"schema\":1}\n", MOVEFILE_WRITE_THROUGH);
			if (publishError != ERROR_ALREADY_EXISTS && publishError != ERROR_FILE_EXISTS) {
				return publishError;
			}
			handle.value = CreateFileW(path.c_str(), GENERIC_READ,
				FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING,
				FILE_ATTRIBUTE_NORMAL, nullptr);
			if (handle.value == INVALID_HANDLE_VALUE) {
				return GetLastError();
			}
		}

		char bytes[256];
		DWORD read = 0;
		if (!ReadFile(handle.value, bytes, sizeof(bytes), &read, nullptr)) {
			return GetLastError();
		}
		// The schema-1 marker contains one field. Accept JSON whitespace around its tokens.
		std::string_view source(bytes, read);
		constexpr std::string_view whitespace = " \r\n\t";
		for (const auto token : { "{", "\"schema\"", ":", "1", "}" }) {
			auto start = source.find_first_not_of(whitespace);
			if (start == std::string_view::npos || !source.substr(start).starts_with(token)) {
				return ERROR_REVISION_MISMATCH;
			}
			source.remove_prefix(start + std::string_view(token).size());
		}
		return read == sizeof(bytes) || source.find_first_not_of(whitespace) != std::string_view::npos ?
			ERROR_REVISION_MISMATCH : ERROR_SUCCESS;
	}

	void Store::Begin(Id a_run, std::chrono::system_clock::time_point a_at)
	{
		Close();
		const auto schema = CheckSchema();
		if (schema) {
			_healthTemp.clear();
			Fail(schema);
			return;
		}
		_healthTemp = Temp(_root, "health");
		const auto date = Timestamp(a_at);
		const auto dir = _root / "runs" / date.substr(0, 7);
		std::error_code error;
		std::filesystem::create_directories(dir, error);
		if (error) {
			Fail(static_cast<std::uint32_t>(error.value()));
			return;
		}
		const auto result = _file->Open(dir / std::format("{}-{}.jsonl", FileTimestamp(a_at), Hex(a_run)));
		if (result) {
			Fail(result);
			return;
		}
		_open = true;
		_status.state.store(StoreState::recording);
	}

	void Store::Append(std::string_view a_line)
	{
		if (_open) {
			if (const auto error = _file->Append(a_line)) {
				Fail(error);
			}
		}
	}

	void Store::Flush()
	{
		if (_open) {
			if (const auto error = _file->Flush()) {
				Fail(error);
			}
		}
	}

	void Store::Close()
	{
		if (_open) {
			_file->Close();
			_open = false;
			_status.state.store(StoreState::idle);
		}
	}

	void Store::Fail(std::uint32_t a_error)
	{
		Close();
		_status.lastError.store(a_error);
		_status.state.store(StoreState::stopped);
		if (!_reported) {
			_reported = true;
			_status.notify.store(true);
		}
	}

	void Store::Health(std::string_view a_performance, std::size_t a_queuePeak, std::string_view a_diagnostics)
	{
		if (_healthTemp.empty()) {
			return;
		}
		constexpr std::array states{ "idle", "recording", "stopped" };
		const auto state = states.at(static_cast<std::size_t>(_status.state.load()));
		const auto health = std::format(
			"{{\"schema\":1,\"state\":\"{}\",\"lastError\":{},\"queuePeakBytes\":{},\"perf\":{},{}}}\n",
			state, _status.lastError.load(), a_queuePeak, a_performance, a_diagnostics);
		Publish(_healthTemp, _root / "health.json", health, MOVEFILE_REPLACE_EXISTING);
	}
}
