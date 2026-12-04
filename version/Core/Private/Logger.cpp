#include <Logger/Logger.h>

#include <spdlog/details/log_msg_buffer.h>
#include <spdlog/sinks/rotating_file_sink.h>
#include <spdlog/sinks/wincolor_sink.h>

#include <Tools.h>
#include <json.hpp>

#include <condition_variable>
#include <ctime>
#include <deque>
#include <memory>
#include <mutex>
#include <thread>
#include <utility>

#include "Helpers.h"

std::string GetLogName()
{
	static const std::string log_name = API::GetSettingString(API::ReadSettings(), "StaticLogPath", "");
	return log_name;
}

spdlog::level::level_enum GetLogFlushLevel()
{
	static const spdlog::level::level_enum level = API::GetSettingBool(API::ReadSettings(), "FlushLogsImmediately", true)
		                                               ? spdlog::level::info
		                                               : spdlog::level::warn;
	return level;
}

namespace
{
	// Queue owning records so formatting and console writes both happen off the calling thread.
	// The file sink stays synchronous, including when the console queue is full.
	class AsyncConsoleSink final : public spdlog::sinks::sink
	{
	public:
		AsyncConsoleSink() : state_(std::make_shared<State>())
		{
			// The worker lives for the game process and never waits on the loader lock at shutdown.
			std::thread(&AsyncConsoleSink::Run, state_).detach();
		}

		void log(const spdlog::details::log_msg& message) override
		{
			{
				std::lock_guard lock(state_->mutex);
				if (state_->queue.size() >= kMaxQueuedLines)
				{
					++state_->dropped;
					return;
				}
				state_->queue.emplace_back(message);
			}
			state_->wake.notify_one();
		}

		void flush() override {}

		void set_pattern(const std::string& pattern) override
		{
			state_->console.set_pattern(pattern);
		}

		void set_formatter(std::unique_ptr<spdlog::formatter> formatter) override
		{
			state_->console.set_formatter(std::move(formatter));
		}

	private:
		static constexpr size_t kMaxQueuedLines = 50000;
		using Queue = std::deque<spdlog::details::log_msg_buffer>;

		struct State
		{
			spdlog::sinks::wincolor_stdout_sink_mt console;
			std::mutex mutex;
			std::condition_variable wake;
			Queue queue;
			size_t dropped = 0;
		};

		static void Run(std::shared_ptr<State> state)
		{
			Queue batch;
			for (;;)
			{
				size_t dropped = 0;
				{
					std::unique_lock lock(state->mutex);
					state->wake.wait(lock, [&state] { return !state->queue.empty() || state->dropped != 0; });
					batch.swap(state->queue);
					std::swap(dropped, state->dropped);
				}

				try
				{
					for (const auto& message : batch)
						state->console.log(message);
					if (dropped != 0)
					{
						const auto warning = fmt::format("{} console log lines were dropped; the log file has them all", dropped);
						state->console.log(spdlog::details::log_msg("AseApi", spdlog::level::warn, warning));
					}
				}
				catch (...)
				{
					// A failed console write must never end the worker or the server.
				}
				batch.clear();
			}
		}

		std::shared_ptr<State> state_;
	};

	spdlog::sink_ptr MakeConsoleSink()
	{
		// "AsyncConsoleLog": false in config.json's settings writes console lines on the calling thread, as before.
		if (API::GetSettingBool(API::ReadSettings(), "AsyncConsoleLog", true))
		{
			try
			{
				return std::make_shared<AsyncConsoleSink>();
			}
			catch (const std::exception&)
			{
				// No worker thread could be started: fall back to writing on the calling thread.
			}
		}
		return std::make_shared<spdlog::sinks::wincolor_stdout_sink_mt>();
	}
} // namespace

std::vector<spdlog::sink_ptr>& GetLogSinksV2()
{
	static auto sinks = []
	{
		auto console = MakeConsoleSink();
		console->set_pattern("%^%D %R [%n][%l] %v%$");

		std::string file_path = GetLogName();
		if (file_path.empty())
		{
			const auto now = spdlog::details::os::localtime();
			file_path = API::Tools::GetCurrentDir() + fmt::format(
				"/logs/ArkApi_{}_{:04}-{:02}-{:02}_{:02}-{:02}.log",
				GetCurrentProcessId(), now.tm_year + 1900, now.tm_mon + 1, now.tm_mday, now.tm_hour, now.tm_min);
		}
		auto file = std::make_shared<spdlog::sinks::rotating_file_sink_mt>(file_path, 1024 * 1024, 5);
		file->set_pattern("%D %R [%n][%l] %v");
		return std::vector<spdlog::sink_ptr>{ std::move(console), std::move(file) };
	}();
	return sinks;
}
