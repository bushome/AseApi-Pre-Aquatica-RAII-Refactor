#include "CrashDiagnostics.h"
#include "Helpers.h"
#include <IHooks.h>
#include <Logger/Logger.h>
#include <Tools.h>

#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <thread>

namespace Diagnostics = API::CrashDiagnostics;
using CrashHandler = int (*)(EXCEPTION_POINTERS*);

bool enabled = true;
bool symbol_exists = true;
bool hook_installs = true;
int original_calls = 0;
EXCEPTION_POINTERS* forwarded = nullptr;
CrashHandler installed = nullptr;
std::string test_dir;

void Check(bool passed, const char* message)
{
    if (!passed)
    {
        std::cerr << message << "\n";
        std::exit(1);
    }
}

int Original(EXCEPTION_POINTERS* pointers)
{
    ++original_calls;
    forwarded = pointers;
    return 73;
}

class FakeHooks final : public ArkApi::IHooks
{
    bool DisableHook(const std::string&, LPVOID) override { return false; }

    bool SetHookInternal(const std::string& name, LPVOID detour, LPVOID* original) override
    {
        Check(name == "Global.ReportCrash", "Incorrect native hook");
        if (!hook_installs)
            return false;
        *original = reinterpret_cast<LPVOID>(&Original);
        installed = reinterpret_cast<CrashHandler>(detour);
        return true;
    }
};

ArkApi::IHooks& APIENTRY ArkApi::GetHooks()
{
    static FakeHooks hooks;
    return hooks;
}

std::vector<spdlog::sink_ptr>& APIENTRY GetLogSinksV2()
{
    static std::vector<spdlog::sink_ptr> sinks;
    return sinks;
}

spdlog::level::level_enum APIENTRY GetLogFlushLevel() { return spdlog::level::off; }
bool FindNativeOffset(const char* name, intptr_t*)
{
    Check(std::string_view{name} == "Global.ReportCrash", "Incorrect native lookup");
    return symbol_exists;
}
std::string ArkApi::Tools::GetCurrentDir() { return test_dir; }
nlohmann::json API::ReadSettings(std::string*) { return nlohmann::json::object(); }
bool API::GetSettingBool(const nlohmann::json&, const char* key, bool default_value)
{
    Check(std::string_view{key} == "CrashDiagnostics" && default_value, "Unexpected config key or default");
    return enabled;
}
std::string API::GetModuleName(HMODULE) { return "TestPlugin"; }

__declspec(noinline) void TestDetour()
{
    CONTEXT context{};
    RtlCaptureContext(&context);
    EXCEPTION_RECORD record{};
    record.ExceptionCode = 0xe0000001;
    record.ExceptionAddress = reinterpret_cast<void*>(context.Rip);
    EXCEPTION_POINTERS pointers{&record, &context};
    Check(installed(&pointers) == 73 && forwarded == &pointers, "ReportCrash return or pointer changed");
}

std::string ReadLog(const std::filesystem::path& path)
{
    std::ifstream file(path, std::ios::binary);
    return {std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>()};
}

int main(int argc, char** argv)
{
    Check(argc == 3, "Expected scratch directory and mode");
    test_dir = argv[1];
    const std::string_view mode = argv[2];
    enabled = mode != "disabled";
    symbol_exists = mode != "missing";
    hook_installs = mode != "attach-failed";
    const auto path = std::filesystem::path(test_dir) / "logs" / "AseApiCrashContext.log";
    Check(!std::filesystem::exists(path), "Use a fresh scratch directory for the test log");
    Log::Get().Init("CrashDiagnosticsHarness");
    Diagnostics::Initialize();
    const HMODULE module = GetModuleHandleW(nullptr);

    if (mode != "enabled")
    {
        Check(installed == nullptr, "Installed diagnostics without its prerequisites");
        Check(!std::filesystem::exists(path) || ReadLog(path).empty(), "Reported despite missing prerequisites");
        Check(Diagnostics::TrackDetour(reinterpret_cast<LPVOID>(&TestDetour), module, "Test.Target") == -1,
              "Tracked detour while disabled");
        std::cout << mode << " passed\n";
        return 0;
    }

    Check(installed != nullptr, "Diagnostics hook was not installed");
    Check(Diagnostics::Activity::Current() == nullptr, "Activity was already present");
    const int slot = Diagnostics::TrackDetour(reinterpret_cast<LPVOID>(&TestDetour), module, "Test.Target");
    Check(slot >= 0, "Could not register test detour");
    {
        const Diagnostics::Activity outer("tick callback", module, "OuterPlugin", "MainTick");
        {
            const Diagnostics::Activity inner("async timer", module, "TestPlugin", "Nested\nName", 42);
            std::thread other([] { Check(Diagnostics::Activity::Current() == nullptr, "Cross-thread activity leaked"); });
            other.join();
            TestDetour();
        }
        Check(Diagnostics::Activity::Current() == &outer, "Nested activity was not restored");
    }

    Check(Diagnostics::Activity::Current() == nullptr, "Activity was not cleared");
    const auto first = ReadLog(path);
    Check(first.find("Active async timer plugin=TestPlugin") != std::string::npos, "Missing active callback");
    Check(first.find("callback=Nested?Name id=42") != std::string::npos, "Missing sanitized callback or ID");
    Check(first.find("nested in tick callback plugin=OuterPlugin") != std::string::npos, "Missing outer callback");
    Check(first.find("callback=MainTick") != std::string::npos, "Missing outer callback label");
    Check(first.find("Exception code=0xe0000001") != std::string::npos, "Missing exception code");
    Check(first.find("  #1 pc=") != std::string::npos, "Stack did not unwind beyond first frame");
    Check(first.find("registered detour plugin=TestPlugin target=Test.Target") != std::string::npos, "Missing detour");

    Diagnostics::UntrackDetour(slot);
    TestDetour();
    auto second = ReadLog(path).substr(first.size());
    Check(second.find("Exception code=0xe0000001") != std::string::npos, "Second report was not appended");
    Check(second.find("registered detour") == std::string::npos, "Untracked detour appeared");
    Check(second.find("Active ") == std::string::npos, "Expired activity appeared");
    Check(installed(nullptr) == 73 && forwarded == nullptr && original_calls == 3, "Missing-context forwarding failed");
    std::cout << "enabled passed\n";
}
