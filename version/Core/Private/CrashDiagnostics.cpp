#include "CrashDiagnostics.h"

#include <array>
#include <atomic>
#include <bit>
#include <charconv>
#include <filesystem>
#include <memory>

#include <API/Base.h>
#include <IHooks.h>
#include <Logger/Logger.h>
#include <Tools.h>

#include "Helpers.h"

namespace API::CrashDiagnostics
{
	namespace
	{
		DECLARE_HOOK(ReportCrash, int, EXCEPTION_POINTERS*);

		struct HookRecord
		{
			uint64_t begin = 0;
			uint64_t end = 0;
			uint64_t module = 0;
			std::array<char, 64> owner{};
			std::array<char, 144> target{};
		};

		using HookWords = std::array<uint64_t, sizeof(HookRecord) / sizeof(uint64_t)>;

		struct PublishedHook
		{
			std::atomic<uint64_t> revision{0};
			std::array<std::atomic<uint64_t>, std::tuple_size_v<HookWords>> words{};

			void Store(const HookRecord& record) noexcept
			{
				const auto values = std::bit_cast<HookWords>(record);
				revision.fetch_add(1);
				for (size_t i = 0; i < words.size(); ++i)
					words[i].store(values[i]);
				revision.fetch_add(1);
			}

			bool ReadMatching(uint64_t pc, HookRecord& match) const noexcept
			{
				const uint64_t before = revision.load();
				if ((before & 1) != 0)
					return false;

				HookWords values{};
				values[0] = words[0].load();
				values[1] = words[1].load();
				if (!values[0] || pc < values[0] || pc >= values[1])
					return false;

				for (size_t i = 2; i < values.size(); ++i)
					values[i] = words[i].load();
				if (revision.load() != before)
					return false; // a concurrent registration changed this slot
				match = std::bit_cast<HookRecord>(values);
				return true;
			}
		};

		static_assert(std::atomic<uint64_t>::is_always_lock_free);
		constexpr size_t max_hook_records = 1024;
		constexpr size_t max_frames = 24;
		std::array<PublishedHook, max_hook_records> hook_records{};
		std::atomic<bool> hook_table_full{false};
		using CrashFile = std::unique_ptr<void, decltype(&CloseHandle)>;
		CrashFile report_file(nullptr, CloseHandle);
		std::atomic<HANDLE> output_file{INVALID_HANDLE_VALUE};
		std::atomic_flag writing = ATOMIC_FLAG_INIT;
		std::array<char, 12 * 1024> output{};
		size_t output_size = 0;

		void Append(std::string_view text) noexcept
		{
			for (const char c : text)
			{
				if (output_size == output.size())
					break;
				output[output_size++] = c;
			}
		}

		void Label(std::string_view text, size_t limit) noexcept
		{
			for (size_t i = 0; i < text.size() && i < limit && output_size < output.size(); ++i)
			{
				const unsigned char c = text[i];
				output[output_size++] = c < 32 || c == 127 ? '?' : static_cast<char>(c);
			}
		}

		void Number(uint64_t value, int base = 10) noexcept
		{
			char buffer[32];
			const auto result = std::to_chars(buffer, buffer + sizeof buffer, value, base);
			Append({buffer, static_cast<size_t>(result.ptr - buffer)});
		}

		void Address(uint64_t address) noexcept
		{
			Append("0x");
			Number(address, 16);
		}

		template <size_t N>
		void SetLabel(std::array<char, N>& buffer, std::string_view text) noexcept
		{
			for (size_t i = 0; i + 1 < N && i < text.size(); ++i)
				buffer[i] = text[i];
		}

		void AppendActivities() noexcept
		{
			const auto* activity = Activity::Current();
			for (size_t i = 0; activity && i < 8; ++i, activity = activity->previous)
			{
				Append(i == 0 ? "Active " : "  nested in ");
				Label(activity->kind, 40);
				Append(" plugin=");
				Label(activity->plugin.empty() ? std::string_view{"unknown"} : activity->plugin, 96);
				if (activity->owner)
				{
					Append(" base=");
					Address(reinterpret_cast<uintptr_t>(activity->owner));
				}
				if (!activity->callback.empty())
				{
					Append(" callback=");
					Label(activity->callback, 128);
				}
				if (activity->id)
				{
					Append(" id=");
					Number(activity->id);
				}
				Append("\r\n");
			}
		}

		void AppendFrame(size_t depth, uint64_t pc, uint64_t lookup_pc, uint64_t image) noexcept
		{
			Append("  #");
			Number(depth);
			Append(" pc=");
			Address(pc);
			if (image && pc >= image)
			{
				Append(" image=");
				Address(image);
				Append(" rva=");
				Address(pc - image);
			}

			HookRecord hook;
			for (const auto& slot : hook_records)
			{
				if (!slot.ReadMatching(lookup_pc, hook))
					continue;

				Append(" registered detour plugin=");
				Label(hook.owner.front() ? hook.owner.data() : "unknown", hook.owner.size());
				Append(" target=");
				Label(hook.target.data(), hook.target.size());
				if (!image && hook.module && pc >= hook.module)
				{
					Append(" rva=");
					Address(pc - hook.module);
				}
				break;
			}
			Append("\r\n");
		}

		void AppendStack(const CONTEXT& exception_context) noexcept
		{
			CONTEXT frame = exception_context;
			ULONG_PTR low = 0;
			ULONG_PTR high = 0;
			GetCurrentThreadStackLimits(&low, &high);
			Append("Exception stack:\r\n");

			for (size_t depth = 0; depth < max_frames && frame.Rip; ++depth)
			{
				const uint64_t pc = frame.Rip;
				// Attribute return addresses to the call instruction. Unwind from the actual control PC.
				const uint64_t call_pc = depth == 0 ? pc : pc - 1;
				DWORD64 image = 0;
				const auto entry = RtlLookupFunctionEntry(pc, &image, nullptr);
				AppendFrame(depth, pc, call_pc, image);

				const uint64_t stack = frame.Rsp;
				if (stack < low || stack >= high || high - stack < sizeof(uint64_t) || stack % alignof(uint64_t) != 0)
					break;
				if (entry)
				{
					PVOID handler_data = nullptr;
					DWORD64 establisher = 0;
					RtlVirtualUnwind(UNW_FLAG_NHANDLER, image, pc, entry, &frame, &handler_data, &establisher, nullptr);
				}
				else
				{
					frame.Rip = *reinterpret_cast<const uint64_t*>(stack);
					frame.Rsp += sizeof(uint64_t);
				}
				if (frame.Rsp <= stack || frame.Rsp > high)
					break;
			}
		}

		void Collect(EXCEPTION_POINTERS* exception) noexcept
		{
			SYSTEMTIME utc{};
			GetSystemTime(&utc);
			Append("\r\nAseApi crash context UTC ");
			Number(utc.wYear);
			Append("-");
			Number(utc.wMonth);
			Append("-");
			Number(utc.wDay);
			Append(" ");
			Number(utc.wHour);
			Append(":");
			Number(utc.wMinute);
			Append(":");
			Number(utc.wSecond);
			Append(" pid=");
			Number(GetCurrentProcessId());
			Append(" tid=");
			Number(GetCurrentThreadId());
			Append("\r\n");
			AppendActivities();

			if (hook_table_full.load(std::memory_order_relaxed))
				Append("The detour index has reached capacity.\r\n");
			if (!exception)
				return;
			if (exception->ExceptionRecord)
			{
				Append("Exception code=");
				Address(exception->ExceptionRecord->ExceptionCode);
				Append(" address=");
				Address(reinterpret_cast<uintptr_t>(exception->ExceptionRecord->ExceptionAddress));
				Append("\r\n");
			}
			if (exception->ContextRecord && (exception->ContextRecord->ContextFlags & CONTEXT_CONTROL) == CONTEXT_CONTROL)
				AppendStack(*exception->ContextRecord);
		}

		void WriteReport(EXCEPTION_POINTERS* exception) noexcept
		{
			const HANDLE file = output_file.load();
			if (file == INVALID_HANDLE_VALUE || writing.test_and_set())
				return;

			output_size = 0;
			// Leave any part already collected intact if the crash damaged the stack or unwind metadata.
			__try
			{
				Collect(exception);
			}
			__except (EXCEPTION_EXECUTE_HANDLER)
			{
				Append("\r\nCrash context collection stopped while reading damaged process state.\r\n");
			}
			DWORD written = 0;
			WriteFile(file, output.data(), static_cast<DWORD>(output_size), &written, nullptr);
			writing.clear();
		}

		int Hook_ReportCrash(EXCEPTION_POINTERS* exception)
		{
			WriteReport(exception);
			return ReportCrash_original(exception);
		}
	}

	void Initialize() noexcept
	{
		if (output_file.load(std::memory_order_relaxed) != INVALID_HANDLE_VALUE)
			return;

		CrashFile file(nullptr, CloseHandle);
		try
		{
			if (!GetSettingBool(ReadSettings(), "CrashDiagnostics", true))
				return;

			if (!FindNativeOffset("Global.ReportCrash", nullptr))
			{
				Log::GetLog()->warn("Crash diagnostics unavailable: ReportCrash is missing from the server PDB");
				return;
			}

			const auto path = std::filesystem::path(Tools::GetCurrentDir()) / "logs" / "AseApiCrashContext.log";
			std::filesystem::create_directories(path.parent_path());
			const HANDLE handle = CreateFileW(path.c_str(), FILE_APPEND_DATA, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
			                                nullptr, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
			if (handle == INVALID_HANDLE_VALUE)
			{
				Log::GetLog()->warn("Crash diagnostics unavailable: could not open logs/AseApiCrashContext.log");
				return;
			}

			file.reset(handle);
			output_file.store(handle);
			if (ArkApi::GetHooks().SetHook("Global.ReportCrash", &Hook_ReportCrash, &ReportCrash_original))
			{
				report_file = std::move(file);
				return;
			}

			output_file.store(INVALID_HANDLE_VALUE);
			Log::GetLog()->warn("Crash diagnostics unavailable: could not install ReportCrash hook");
		}
		catch (...)
		{
			output_file.store(INVALID_HANDLE_VALUE);
		}
	}

	std::string OwnerName(HMODULE owner) noexcept
	{
		if (output_file.load(std::memory_order_relaxed) == INVALID_HANDLE_VALUE)
			return {};

		try
		{
			return GetModuleName(owner);
		}
		catch (...)
		{
			return {};
		}
	}

	int TrackDetour(LPVOID detour, HMODULE owner, std::string_view target) noexcept
	{
		if (output_file.load(std::memory_order_relaxed) == INVALID_HANDLE_VALUE)
			return -1;

		try
		{
			HookRecord record;
			const auto pc = reinterpret_cast<uintptr_t>(detour);
			record.begin = pc;
			record.end = pc + 1; // only the entry address is known for a leaf detour
			record.module = reinterpret_cast<uintptr_t>(owner);
			DWORD64 image = 0;
			if (const auto function = RtlLookupFunctionEntry(pc, &image, nullptr))
			{
				record.begin = image + function->BeginAddress;
				record.end = image + function->EndAddress;
			}
			SetLabel(record.owner, OwnerName(owner));
			SetLabel(record.target, target);

			for (size_t i = 0; i < hook_records.size(); ++i)
			{
				if (hook_records[i].words[0].load(std::memory_order_relaxed) != 0)
					continue;
				hook_records[i].Store(record);
				return static_cast<int>(i);
			}
			hook_table_full.store(true, std::memory_order_relaxed);
		}
		catch (...)
		{
			// The diagnostic index is best effort and must never interfere with registration.
		}
		return -1;
	}

	void UntrackDetour(int slot) noexcept
	{
		if (slot >= 0 && static_cast<size_t>(slot) < hook_records.size())
			hook_records[slot].Store(HookRecord{});
	}
}
