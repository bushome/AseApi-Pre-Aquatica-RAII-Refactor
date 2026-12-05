#include "PluginManager.h"

#include <fstream>
#include <functional>
#include <sstream>
#include <unordered_set>

#include <API/BuildIdentity.h>
#include <Logger/Logger.h>
#include <Tools.h>

#include "../Commands.h"
#include "../CrashDiagnostics.h"
#include "../Helpers.h"
#include "../Hooks.h"
#include "../IBaseApi.h"

namespace API
{
	namespace
	{
		struct PluginFiles
		{
			std::filesystem::path active;
			std::filesystem::path update;
			std::filesystem::path pending;
			std::filesystem::path backup;
			std::filesystem::path staging;
			std::filesystem::path failed;
			std::filesystem::path first_install;

			explicit PluginFiles(const std::string& path)
				: active(path), update(path + ".ArkApi"), pending(path + ".ArkApi.pending"),
				  backup(path + ".ArkApi.bak"), staging(path + ".ArkApi.stage"), failed(path + ".ArkApi.failed"),
				  first_install(path + ".ArkApi.new")
			{}
		};

		void MovePluginFile(const std::filesystem::path& from, const std::filesystem::path& to, DWORD flags)
		{
			if (!MoveFileExW(from.c_str(), to.c_str(), flags | MOVEFILE_WRITE_THROUGH))
				throw std::filesystem::filesystem_error("Could not move plugin file", from, to,
					std::error_code(static_cast<int>(GetLastError()), std::system_category()));
		}
	}

	PluginManager& PluginManager::Get()
	{
		static PluginManager instance;
		return instance;
	}

	nlohmann::json PluginManager::GetAllPDBConfigs()
	{
		namespace fs = std::filesystem;

		const std::string dir_path = GetPluginsDir();

		auto result = nlohmann::json({});

		for (const auto& dir_name : fs::directory_iterator(dir_path))
		{
			const auto& path = dir_name.path();
			const auto filename = path.filename().generic_string();

			try
			{
				const auto plugin_pdb_config = ReadPluginPDBConfig(filename);
				MergePdbConfig(result, plugin_pdb_config);
			}
			catch (const std::exception& error)
			{
				Log::GetLog()->warn("({}) {}", __FUNCTION__, error.what());
			}
		}

		return result;
	}

	nlohmann::json PluginManager::ReadPluginPDBConfig(const std::string& plugin_name)
	{
		namespace fs = std::filesystem;

		auto plugin_pdb_config = nlohmann::json({});

		const std::string dir_path = GetPluginsDir() + "/" + plugin_name;
		const std::string config_path = dir_path + "/PdbConfig.json";

		if (!fs::exists(config_path))
		{
			return plugin_pdb_config;
		}

		std::ifstream file{config_path};
		if (file.is_open())
		{
			file >> plugin_pdb_config;
			file.close();
		}

		return plugin_pdb_config;
	}

	std::string PluginManager::GetPluginsDir()
	{
		return Tools::GetCurrentDir() + "/" + game_api->GetApiName() + "/Plugins";
	}

	bool PluginManager::IsValidPluginName(const std::string& plugin_name)
	{
		if (plugin_name.empty() || plugin_name.back() == '.' || plugin_name.back() == ' '
			|| plugin_name.find("..") != std::string::npos)
		{
			return false;
		}

		return std::none_of(plugin_name.begin(), plugin_name.end(), [](char c)
		{
			return c == '/' || c == '\\' || c == ':' || static_cast<unsigned char>(c) < 0x20;
		});
	}

	void PluginManager::LoadAllPlugins()
	{
		namespace fs = std::filesystem;

		const std::string dir_path = GetPluginsDir();

		struct Candidate
		{
			std::string name;
			std::vector<std::string> dependencies;
		};

		std::vector<Candidate> candidates;

		std::error_code ec;
		for (fs::directory_iterator iter(dir_path, ec), end; !ec && iter != end; iter.increment(ec))
		{
			const auto& path = iter->path();

			std::error_code dir_ec;
			if (!fs::is_directory(path, dir_ec))
			{
				continue;
			}

			const auto filename = path.filename().generic_string();

			candidates.push_back({filename, ReadPluginInfo(filename)["Dependencies"].get<std::vector<std::string>>()});
		}

		if (ec)
		{
			Log::GetLog()->error("({}) Failed to read {}: {}", __FUNCTION__, dir_path, ec.message());
		}

		// directory order, a plugin's dependencies from the folder load right before it
		const char* const function_name = __FUNCTION__;
		std::unordered_set<std::string> attempted;

		const auto load = [&](const Candidate& candidate)
		{
			attempted.insert(candidate.name);

			try
			{
				std::stringstream stream;

				const auto plugin = RunReload(candidate.name);

				stream << "Loaded plugin " << (plugin->full_name.empty() ? plugin->name : plugin->full_name) << " V" <<
					plugin->version << " (" << plugin->description << ")";

				Log::GetLog()->info(stream.str());
			}
			catch (const std::exception& error)
			{
				Log::GetLog()->warn("({}) {}", function_name, error.what());
			}
		};

		std::unordered_map<std::string, const Candidate*> by_name;
		for (const auto& candidate : candidates)
		{
			by_name.emplace(candidate.name, &candidate);
		}

		std::unordered_set<std::string> visiting;
		std::function<void(const Candidate&)> load_with_dependencies = [&](const Candidate& candidate)
		{
			if (attempted.count(candidate.name) != 0)
			{
				return;
			}

			if (!visiting.insert(candidate.name).second)
			{
				Log::GetLog()->error("Plugin {} has circular dependencies, loading it anyway", candidate.name);
				return;
			}

			for (const std::string& dependency : candidate.dependencies)
			{
				const auto iter = by_name.find(dependency);
				if (iter != by_name.end())
				{
					load_with_dependencies(*iter->second);
				}
			}

			visiting.erase(candidate.name);
			for (const auto& dependency : candidate.dependencies)
			{
				if (attempted.contains(dependency) && !IsPluginLoaded(dependency))
				{
					attempted.insert(candidate.name);
					Log::GetLog()->error("Plugin {} cannot start because {} failed to load", candidate.name, dependency);
					return;
				}
			}
			load(candidate);
		};

		for (const auto& candidate : candidates)
		{
			load_with_dependencies(candidate);
		}

		CheckPluginsDependencies();

		// Set auto plugins reloading
		std::string error;
		const auto settings = ReadSettings(&error);
		if (!error.empty())
		{
			Log::GetLog()->error(error);
		}

		enable_plugin_reload_ = GetSettingBool(settings, "AutomaticPluginReloading", false);
		if (enable_plugin_reload_)
		{
			reload_sleep_seconds_ = GetSettingInt(settings, "AutomaticPluginReloadSeconds", 5);
			save_world_before_reload_ = GetSettingBool(settings, "SaveWorldBeforePluginReload", true);
		}

		Log::GetLog()->info("Loaded all plugins\n");
	}

	std::shared_ptr<Plugin> PluginManager::LoadPlugin(const std::string& plugin_name) noexcept(false)
	{
		namespace fs = std::filesystem;

		if (!static_cast<ArkApi::Commands&>(*game_api->GetCommands()).IsGameThread())
			throw std::runtime_error("Plugin loading must run on the game thread");

		if (!IsValidPluginName(plugin_name))
		{
			throw std::runtime_error("Invalid plugin name " + plugin_name);
		}

		const std::string dir_path = GetPluginsDir() + "/" + plugin_name;
		const std::string full_dll_path = dir_path + "/" + plugin_name + ".dll";

		std::error_code ec;
		if (!fs::exists(full_dll_path, ec))
		{
			throw std::runtime_error("Plugin " + plugin_name + " does not exist");
		}

		if (FindPlugin(plugin_name))
		{
			throw std::runtime_error("Plugin " + plugin_name + " was already loaded");
		}

		// the previous instance has to be gone, otherwise LoadLibrary would hand back the old image
		for (auto iter = pending_free_.begin(); iter != pending_free_.end(); ++iter)
		{
			if (_stricmp(iter->name.c_str(), plugin_name.c_str()) == 0)
			{
				if (!TryFreeLibrary(*iter))
				{
					throw std::runtime_error("Plugin " + plugin_name + " is still unloading, try again");
				}

				pending_free_.erase(iter);
				break;
			}
		}

		auto plugin_info = ReadPluginInfo(plugin_name);

		// Check version
		const auto required_version = static_cast<float>(plugin_info["MinApiVersion"]);
		if (required_version != .0f && game_api->GetVersion() < required_version)
		{
			throw std::runtime_error("Plugin " + plugin_name + " requires newer API version!");
		}

		for (const auto& dependency : plugin_info["Dependencies"])
		{
			const auto required = FindPlugin(dependency.get_ref<const std::string&>());
			if (required && required->phase != Plugin::Phase::Ready)
				throw std::runtime_error("Plugin " + dependency.get<std::string>() + " is not ready");
		}

		auto plugin = std::make_shared<Plugin>(nullptr, plugin_name, plugin_info["FullName"],
		                                       plugin_info["Description"], plugin_info["Version"],
		                                       plugin_info["MinApiVersion"],
		                                       plugin_info["Dependencies"], plugin_info["PreventUnloading"]);

#ifdef ARK_GAME
		const auto abi = plugin_info.find("ApiAbiGeneration");
		if (abi != plugin_info.end()
			&& (!abi->is_number_integer() || *abi != ASEAPI_PLUGIN_ABI_GENERATION))
		{
			throw std::runtime_error("Plugin " + plugin_name + " requires a different API ABI generation (this API: "
				+ std::to_string(ASEAPI_PLUGIN_ABI_GENERATION) + ")");
		}
#endif

		{
			std::lock_guard lock(plugins_mutex_);
			loaded_plugins_.push_back(plugin);
		}

		DWORD load_error = ERROR_SUCCESS;
		{
			const CrashDiagnostics::Activity activity("DLL load", nullptr, plugin_name);
			plugin->h_module = LoadLibraryA(full_dll_path.c_str());
			if (!plugin->h_module)
				load_error = GetLastError();
		}
		if (!plugin->h_module)
		{
			ForgetPlugin(plugin);
			throw std::runtime_error(
				"Failed to load plugin - " + plugin_name + "\nError code: " + std::to_string(load_error));
		}

		// Plugin_Init runs after LoadLibrary completes and releases the loader lock.
		using PluginEntry = void(__fastcall*)();
		const auto init = reinterpret_cast<PluginEntry>(GetProcAddress(plugin->h_module, "Plugin_Init"));
		if (init)
		{
			std::string failure;
			try
			{
				const CrashDiagnostics::Activity activity("plugin init", plugin->h_module, plugin_name);
				init();
			}
			catch (const std::exception& error)
			{
				plugin->phase = Plugin::Phase::InitFailed;
				failure = error.what();
			}
			catch (...)
			{
				plugin->phase = Plugin::Phase::InitFailed;
				failure = "unknown exception";
			}

			if (plugin->phase == Plugin::Phase::InitFailed)
			{
				dynamic_cast<Hooks&>(*game_api->GetHooks()).PauseModuleHooks(plugin->h_module);
				if (GetSettingBool(ReadSettings(), "UnloadPluginOnInitFailure", false))
				{
					try
					{
						UnloadPlugin(plugin_name);
					}
					catch (const std::exception& error)
					{
						Log::GetLog()->warn("Failed to clean up {} after init failure: {}", plugin_name, error.what());
					}
				}
				if (FindPlugin(plugin_name))
					RemovePluginRegistrations(plugin->h_module);
				throw std::runtime_error("Plugin_Init of " + plugin_name + " failed"
					+ (failure.empty() ? std::string{} : ": " + failure));
			}
		}

		plugin->phase = Plugin::Phase::Ready;
		return plugin;
	}

	void PluginManager::UnloadPlugin(const std::string& plugin_name) noexcept(false)
	{
		auto& commands = static_cast<ArkApi::Commands&>(*game_api->GetCommands());
		if (!commands.IsGameThread())
			throw std::runtime_error("Plugin unloading must run on the game thread");

		const auto plugin = FindPlugin(plugin_name);
		if (!plugin)
		{
			throw std::runtime_error("Plugin " + plugin_name + " is not loaded");
		}

		const auto phase = plugin->phase.load();
		if (phase == Plugin::Phase::TeardownFailed)
			throw std::runtime_error("Plugin " + plugin_name + " requires a server restart after failed teardown");
		if (phase == Plugin::Phase::Loading || phase == Plugin::Phase::Unloading)
			throw std::runtime_error("Plugin " + plugin_name + " is already in a lifecycle callback");
		if (plugin->prevent_unloading)
			throw std::runtime_error("Plugin " + plugin_name + " requires a server restart (PreventUnloading=true)");

		auto dispatch_lock = commands.TryLockDispatch();
		if (!dispatch_lock.owns_lock() || IsModuleOnStack(plugin->h_module))
			throw std::runtime_error("Plugin " + plugin_name + " is still executing, try again");

		for (const auto& other : loaded_plugins_)
		{
			if (other != plugin && other->phase != Plugin::Phase::InitFailed
				&& std::find(other->dependencies.begin(), other->dependencies.end(), plugin_name) != other->dependencies.end())
			{
				throw std::runtime_error("Plugin " + other->name + " depends on " + plugin_name);
			}
		}

		if (HasModuleTimerThreads(plugin->h_module))
		{
			CancelModuleTimers(plugin->h_module);
			if (HasModuleTimerThreads(plugin->h_module))
				throw std::runtime_error("Plugin " + plugin_name + " has an asynchronous timer worker, try again");
		}

		// Prevent fresh engine-hook entries before inspecting stacks. Owned background workers
		// without an engine frame are stopped by the plugin's cleanup export.
		PendingFree pending{plugin->h_module, plugin_name};
		pending_free_.reserve(pending_free_.size() + 1);
		auto& hooks = dynamic_cast<Hooks&>(*game_api->GetHooks());
		hooks.PauseModuleHooks(plugin->h_module);
		if (HasForeignModuleFrames(plugin->h_module, true))
		{
			if (phase == Plugin::Phase::Ready)
				hooks.ResumeModuleHooks(plugin->h_module);
			throw std::runtime_error("Plugin " + plugin_name + " has an active engine call, try again");
		}

		plugin->phase = Plugin::Phase::Unloading;

		// Calls Plugin_Unload (if found) just before unloading DLL to let DLL gracefully clean up
		// Note: DllMain callbacks during FreeLibrary is load-locked so we cannot do things like WaitForMultipleObjects on threads
		using pfnPluginUnload = void(__fastcall*)();
		const auto pfn_unload = reinterpret_cast<pfnPluginUnload>(GetProcAddress(plugin->h_module, "Plugin_Unload"));
		if (pfn_unload != nullptr)
		{
			std::string unload_error;

			try
			{
				const CrashDiagnostics::Activity activity("plugin unload", plugin->h_module, plugin->name);
				pfn_unload();
			}
			catch (const std::exception& error)
			{
				plugin->phase = Plugin::Phase::TeardownFailed;
				unload_error = error.what();
			}
			catch (...)
			{
				plugin->phase = Plugin::Phase::TeardownFailed;
				unload_error = "unknown exception";
			}

			// its cleanup did not finish, threads may still run in it, so it stays loaded
			if (plugin->phase == Plugin::Phase::TeardownFailed)
			{
				// A partial cleanup is unsafe to resume; leave the module mapped with its registrations purged.
				RemovePluginRegistrations(plugin->h_module);
				throw std::runtime_error("Failed to unload plugin - " + plugin_name
					+ (unload_error.empty() ? std::string{} : ": " + unload_error));
			}
		}

		RemovePluginRegistrations(plugin->h_module);

		// The image may still be on the stack. Transfer its reference to the deferred queue.
		pending_free_.push_back(std::move(pending));
		ForgetPlugin(plugin);
	}

	void PluginManager::RemovePluginRegistrations(HMODULE module)
	{
		dynamic_cast<ArkApi::Commands&>(*game_api->GetCommands()).RemoveModuleCommands(module);
		dynamic_cast<Hooks&>(*game_api->GetHooks()).RemoveModuleHooks(module);
		CancelModuleTimers(module);
		CancelModuleRequests(module);
	}

	bool PluginManager::TryFreeLibrary(PendingFree& pending)
	{
		auto& commands = dynamic_cast<ArkApi::Commands&>(*game_api->GetCommands());
		auto dispatch_lock = commands.TryLockDispatch();
		if (!dispatch_lock.owns_lock())
			return false;

		if (!pending.released)
		{
			if (IsModuleOnStack(pending.module) || HasModuleTimerThreads(pending.module)
				|| HasForeignModuleFrames(pending.module, false))
				return false;

			const CrashDiagnostics::Activity activity("DLL unload", pending.module, pending.name);
			if (FreeLibrary(pending.module) == 0)
			{
				Log::GetLog()->error("Failed to unload plugin - {}\nError code: {}", pending.name, GetLastError());
				return false;
			}
			pending.released = true;
		}

		if (GetModuleFromAddress(pending.module) == pending.module)
			return false; // an external reference still owns this image; never release it twice

		dynamic_cast<Hooks&>(*game_api->GetHooks()).ResumeModuleHooks(pending.module);
		return true;
	}

	bool PluginManager::IsPendingFree(const std::string& plugin_name) const
	{
		return std::any_of(pending_free_.begin(), pending_free_.end(), [&plugin_name](const PendingFree& pending)
		{
			return _stricmp(pending.name.c_str(), plugin_name.c_str()) == 0;
		});
	}

	void PluginManager::ProcessPendingPlugins()
	{
		if (pending_free_.empty() && pending_reloads_.empty())
		{
			return;
		}

		for (auto iter = pending_free_.begin(); iter != pending_free_.end();)
		{
			if (TryFreeLibrary(*iter))
			{
				iter = pending_free_.erase(iter);
				continue;
			}

			if (++iter->attempts == 1000)
			{
				Log::GetLog()->warn("Plugin {} can not be freed yet, its code is still in use", iter->name);
			}

			++iter;
		}

		const auto reloads = pending_reloads_;
		for (const auto& reload : reloads)
		{
			if (!reload.unloaded)
			{
				try
				{
					UnloadPlugin(reload.name);
				}
				catch (const std::exception& error)
				{
					Log::GetLog()->warn("({}) {}", __FUNCTION__, error.what());
					std::erase_if(pending_reloads_, [&](const PendingReload& r) { return r.name == reload.name; });
					continue;
				}

				for (auto& r : pending_reloads_)
				{
					if (r.name == reload.name)
					{
						r.unloaded = true;
					}
				}

				continue;
			}

			if (IsPendingFree(reload.name))
			{
				continue;
			}

			std::erase_if(pending_reloads_, [&](const PendingReload& r) { return r.name == reload.name; });
			try
			{
				if (reload.restoring)
					RestorePluginFiles(reload.name);
				const auto plugin = reload.restoring ? LoadPlugin(reload.name) : RunReload(reload.name);
				Log::GetLog()->info("Loaded plugin {} V{}", plugin->name, plugin->version);
			}
			catch (const std::exception& error)
			{
				Log::GetLog()->error("Plugin {} update: {}", reload.name, error.what());
			}
		}
	}

	void PluginManager::RestorePluginFiles(const std::string& plugin_name)
	{
		namespace fs = std::filesystem;
		const PluginFiles files(GetPluginsDir() + "/" + plugin_name + "/" + plugin_name + ".dll");
		if (!fs::exists(files.pending))
			return;

		if (fs::exists(files.backup))
		{
			fs::copy_file(files.backup, files.staging, fs::copy_options::overwrite_existing);
			MovePluginFile(files.staging, files.active, MOVEFILE_REPLACE_EXISTING);
			Log::GetLog()->warn("Restored the previous DLL for {}", plugin_name);
		}
		else if (fs::exists(files.first_install))
		{
			fs::remove(files.active);
		}

		fs::remove(files.backup);
		fs::remove(files.first_install);
		MovePluginFile(files.pending, files.failed, MOVEFILE_REPLACE_EXISTING);
	}

	std::shared_ptr<Plugin> PluginManager::RunReload(const std::string& plugin_name)
	{
		namespace fs = std::filesystem;

		if (!IsValidPluginName(plugin_name))
			throw std::runtime_error("Invalid plugin name " + plugin_name);

		const PluginFiles files(GetPluginsDir() + "/" + plugin_name + "/" + plugin_name + ".dll");
		if (fs::exists(files.pending))
		{
			// Recover an interrupted replacement before considering a newly supplied update.
			RestorePluginFiles(plugin_name);
			return LoadPlugin(plugin_name);
		}
		if (!fs::exists(files.update))
			return LoadPlugin(plugin_name);
		if (fs::exists(files.backup))
		{
			Log::GetLog()->warn("Plugin {} update is waiting for its existing .ArkApi.bak to be cleared", plugin_name);
			return LoadPlugin(plugin_name);
		}

		bool had_original = false;
		fs::remove(files.first_install); // discard any marker left after a completed rollback
		try
		{
			// Claim this update by rename. A later upload keeps its own .ArkApi path.
			MovePluginFile(files.update, files.pending, 0);
			had_original = fs::exists(files.active);
			if (had_original)
			{
				fs::copy_file(files.active, files.staging, fs::copy_options::overwrite_existing);
				MovePluginFile(files.staging, files.backup, 0);
			}
			else
			{
				std::ofstream marker(files.first_install, std::ios::binary);
				marker.close();
				if (!marker)
					throw std::runtime_error("Could not record that this is the first install");
			}
			fs::copy_file(files.pending, files.staging, fs::copy_options::overwrite_existing);
			MovePluginFile(files.staging, files.active, MOVEFILE_REPLACE_EXISTING);
		}
		catch (const std::exception& error)
		{
			Log::GetLog()->error("Could not stage update for {}: {}", plugin_name, error.what());
			if (fs::exists(files.pending))
			{
				// The active file is untouched. Only the candidate needs to be retained.
				fs::remove(files.backup);
				fs::remove(files.first_install);
				MovePluginFile(files.pending, files.failed, MOVEFILE_REPLACE_EXISTING);
			}
			return LoadPlugin(plugin_name);
		}

		std::shared_ptr<Plugin> plugin;
		try
		{
			plugin = LoadPlugin(plugin_name);
		}
		catch (const std::exception& error)
		{
			Log::GetLog()->error("Replacement for {} failed: {}", plugin_name, error.what());
			if (IsPendingFree(plugin_name))
			{
				pending_reloads_.push_back({plugin_name, true, true});
				throw std::runtime_error("Restoration is waiting for the failed DLL to unmap");
			}
			if (FindPlugin(plugin_name))
				throw std::runtime_error("Failed image is still mapped. The pending update and backup are preserved for restart");

			RestorePluginFiles(plugin_name);
			if (!had_original)
				throw;
			return LoadPlugin(plugin_name);
		}

		// Commit the update only after Plugin_Init succeeds.
		std::error_code cleanup_error;
		fs::remove(files.backup, cleanup_error);
		if (!cleanup_error)
			fs::remove(files.first_install, cleanup_error);
		if (!cleanup_error)
			fs::remove(files.pending, cleanup_error);
		if (cleanup_error)
			Log::GetLog()->warn("Plugin {} is ready but its update files could not be cleared: {}",
			                    plugin_name, cleanup_error.message());
		return plugin;
	}

	nlohmann::json PluginManager::ReadPluginInfo(const std::string& plugin_name)
	{
		nlohmann::json plugin_info_result({});
		nlohmann::json plugin_info = nlohmann::json::object();

		const std::string dir_path = GetPluginsDir() + "/" + plugin_name;
		const std::string config_path = dir_path + "/PluginInfo.json";

		std::ifstream file{config_path};
		if (file.is_open())
		{
			plugin_info = nlohmann::json::parse(file, nullptr, false);
			file.close();

			if (plugin_info.is_discarded() || !plugin_info.is_object())
			{
				Log::GetLog()->warn("({}) PluginInfo.json of {} is not valid JSON", __FUNCTION__, plugin_name);
				plugin_info = nlohmann::json::object();
			}
		}

		const char* const function_name = __FUNCTION__;
		const auto read = [&](const char* key, auto default_value, auto is_type)
		{
			const auto iter = plugin_info.find(key);
			if (iter == plugin_info.end())
			{
				plugin_info_result[key] = default_value;
			}
			else if (!is_type(*iter))
			{
				Log::GetLog()->warn("({}) {} in PluginInfo.json of {} has the wrong type", function_name, key,
				                    plugin_name);
				plugin_info_result[key] = default_value;
			}
			else
			{
				plugin_info_result[key] = *iter;
			}
		};

		const auto is_string = [](const nlohmann::json& value) { return value.is_string(); };
		const auto is_number = [](const nlohmann::json& value) { return value.is_number(); };
		const auto is_string_array = [](const nlohmann::json& value)
		{
			return value.is_array() && std::all_of(value.begin(), value.end(),
			                                       [](const nlohmann::json& item) { return item.is_string(); });
		};

		read("FullName", "", is_string);
		read("Description", "No description", is_string);
		read("Version", 1.00f, is_number);
		read("MinApiVersion", .0f, is_number);
		read("Dependencies", std::vector<std::string>{}, is_string_array);
		read("PreventUnloading", false, [](const nlohmann::json& value) { return value.is_boolean(); });
		if (const auto abi = plugin_info.find("ApiAbiGeneration"); abi != plugin_info.end())
			plugin_info_result["ApiAbiGeneration"] = *abi;

		return plugin_info_result;
	}

	void PluginManager::CheckPluginsDependencies()
	{
		for (const auto& plugin : loaded_plugins_)
		{
			if (plugin->phase != Plugin::Phase::Ready || plugin->dependencies.empty())
			{
				continue;
			}

			for (const std::string& dependency : plugin->dependencies)
			{
				if (!IsPluginLoaded(dependency))
				{
					Log::GetLog()->error("Plugin {} is  missing! {} might not work correctly", dependency,
					                     plugin->name);
				}
			}
		}
	}

	std::shared_ptr<Plugin> PluginManager::FindPlugin(const std::string& plugin_name)
	{
		std::lock_guard lock(plugins_mutex_);
		const auto iter = std::find_if(loaded_plugins_.begin(), loaded_plugins_.end(), [&](const auto& plugin)
		{
			return _stricmp(plugin->name.c_str(), plugin_name.c_str()) == 0;
		});
		return iter == loaded_plugins_.end() ? nullptr : *iter;
	}

	void PluginManager::ForgetPlugin(const std::shared_ptr<Plugin>& plugin)
	{
		std::lock_guard lock(plugins_mutex_);
		std::erase(loaded_plugins_, plugin);
	}

	bool PluginManager::IsPluginLoaded(const std::string& plugin_name)
	{
		const auto plugin = FindPlugin(plugin_name);
		return plugin && plugin->phase == Plugin::Phase::Ready;
	}

	void PluginManager::DetectPluginChangesTimerCallback()
	{
		if (!static_cast<ArkApi::Commands&>(*game_api->GetCommands()).IsGameThread())
			return;

		auto& pluginManager = Get();

		const time_t now = time(nullptr);
		if (now < pluginManager.next_reload_check_
			|| !pluginManager.enable_plugin_reload_)
		{
			return;
		}

		pluginManager.next_reload_check_ = now + pluginManager.reload_sleep_seconds_;

		try
		{
			pluginManager.DetectPluginChanges();
		}
		catch (const std::exception& error)
		{
			Log::GetLog()->warn("({}) {}", __FUNCTION__, error.what());
		}
	}

	void PluginManager::DetectPluginChanges()
	{
		namespace fs = std::filesystem;

		// Prevents saving world multiple times if multiple plugins are queued to be reloaded
		bool save_world = save_world_before_reload_;

		const std::string plugins_dir = GetPluginsDir();

		for (const auto& plugin : loaded_plugins_)
		{
			if (plugin->phase != Plugin::Phase::Ready || plugin->prevent_unloading)
				continue;
			const std::string& filename = plugin->name;
			const PluginFiles files(plugins_dir + "/" + filename + "/" + filename + ".dll");

			if (fs::exists(files.pending) || fs::exists(files.backup))
				continue;
			std::error_code ec;
			const auto size = fs::file_size(files.update, ec);
			const auto write_time = ec ? fs::file_time_type{} : fs::last_write_time(files.update, ec);
			if (ec)
			{
				reload_candidates_.erase(filename);
				continue;
			}

			// only reload a file that did not change since the last check and is not open elsewhere
			const auto candidate = reload_candidates_.find(filename);
			if (candidate == reload_candidates_.end() || candidate->second.size != size
				|| candidate->second.write_time != write_time)
			{
				reload_candidates_[filename] = {size, write_time};
				continue;
			}

			const HANDLE file = CreateFileW(files.update.c_str(), GENERIC_READ, 0, nullptr,
			                                OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
			if (file == INVALID_HANDLE_VALUE)
			{
				continue;
			}

			CloseHandle(file);

			reload_candidates_.erase(filename);

			if (std::any_of(pending_reloads_.begin(), pending_reloads_.end(),
			                [&filename](const PendingReload& r) { return r.name == filename; }))
			{
				continue;
			}

#ifndef ATLAS_GAME // not on ATLAS
			// Save the world in case the unload/load procedure causes crash
			if (save_world)
			{
				Log::GetLog()->info("Saving world before reloading plugins ...");
				ArkApi::GetApiUtils().GetShooterGameMode()->SaveWorld(true);
				Log::GetLog()->info("World saved.");

				save_world = false; // do not save again if multiple plugins are reloaded in this loop
			}
#endif

			pending_reloads_.push_back({filename});
		}
	}
} // namespace API