#pragma once

#include "Format.h"

#include <atomic>
#include <filesystem>
#include <memory>
#include <string>

namespace recorder
{
	// Win32 error codes, with zero indicating success.
	class RunFile
	{
	public:
		virtual ~RunFile() = default;
		virtual std::uint32_t Open(const std::filesystem::path& a_path) = 0;
		virtual std::uint32_t Append(std::string_view a_line) = 0;
		virtual std::uint32_t Flush() = 0;
		virtual void Close() noexcept = 0;
	};

	std::unique_ptr<RunFile> MakeRunFile();

	enum class StoreState { idle, recording, stopped };
	struct StoreStatus
	{
		std::atomic<StoreState> state{ StoreState::idle };
		std::atomic<std::uint32_t> lastError{};
		std::atomic_bool notify{};
	};

	class Store
	{
	public:
		using MoveOperation = std::uint32_t (*)(const std::filesystem::path&, const std::filesystem::path&, std::uint32_t);
		Store(std::filesystem::path a_root, std::unique_ptr<RunFile> a_file, StoreStatus& a_status,
			MoveOperation a_moveFile = nullptr);
		void Begin(Id a_run, std::chrono::system_clock::time_point a_at);
		void Append(std::string_view a_line);
		void Flush();
		void Close();
		void Fail(std::uint32_t a_error);
		void Health(std::string_view a_performance, std::size_t a_queuePeak, std::string_view a_diagnostics);
		bool Open() const { return _open; }

	private:
		std::uint32_t CheckSchema();
		std::uint32_t Publish(const std::filesystem::path& a_temp, const std::filesystem::path& a_dest,
			std::string_view a_text, std::uint32_t a_flags);

		std::filesystem::path _root;
		std::filesystem::path _healthTemp;
		std::unique_ptr<RunFile> _file;
		StoreStatus& _status;
		MoveOperation _moveFile;
		bool _open{};
		bool _reported{};
	};
}
