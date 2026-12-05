#include "HooksImpl.h"

#include "ApiUtils.h"
#include "../Commands.h"
#include "../Hooks.h"
#include "../Helpers.h"
#include "../PluginManager/PluginManager.h"
#include "../IBaseApi.h"
#include <../Private/Ark/Globals.h>

#include <Logger/Logger.h>

namespace ArkApi
{
	static_assert(sizeof(UWorld::InitializationValues) == 4);
	static_assert(sizeof(UWorld::InitializationValues) == 4);
	// Core prototypes verified against the Pre-Aquatica build 13834083 PDB.
	DECLARE_HOOK(UEngine_Init, void, UEngine*, IEngineLoop*);
	DECLARE_HOOK(UWorld_InitWorld, void, UWorld*, UWorld::InitializationValues);
	DECLARE_HOOK(UWorld_Tick, void, UWorld*, ELevelTick, float);
	DECLARE_HOOK(AShooterGameMode_InitGame, void, AShooterGameMode*, FString*, FString*, FString*);
	DECLARE_HOOK(AShooterPlayerController_ServerSendChatMessage_Impl, void, AShooterPlayerController*, FString*,
	EChatSendMode::Type);
	DECLARE_HOOK(APlayerController_ConsoleCommand, FString*, APlayerController*, FString*, FString*, bool);
	DECLARE_HOOK(AShooterPlayerController_ConsoleCommand, FString*, AShooterPlayerController*, FString*, FString*, bool);
	DECLARE_HOOK(RCONClientConnection_ProcessRCONPacket, void, RCONClientConnection*, RCONPacket*, UWorld*);
	DECLARE_HOOK(AGameState_DefaultTimer, void, AGameState*);
	DECLARE_HOOK(AShooterGameMode_BeginPlay, void, AShooterGameMode*);
	DECLARE_HOOK(URCONServer_Init, bool, URCONServer*, FString, int, UShooterCheatManager*);
	DECLARE_HOOK(APlayerController_ServerReceivedPlayerControllerAck_Implementation, void, APlayerController*);
	DECLARE_HOOK(AShooterPlayerController_Possess, void, AShooterPlayerController*, APawn*);
	DECLARE_HOOK(AShooterGameMode_Logout, void, AShooterGameMode*, AController*);

	bool InitHooks()
	{
		auto& hooks = static_cast<API::Hooks&>(*API::game_api->GetHooks());

		const auto module = API::GetModuleFromAddress(reinterpret_cast<const void*>(&InitHooks));
		bool installed;
		try
		{
			installed =
				hooks.SetHook("UEngine.Init", &Hook_UEngine_Init, &UEngine_Init_original) &&
				hooks.SetHook("UWorld.InitWorld", &Hook_UWorld_InitWorld, &UWorld_InitWorld_original) &&
				hooks.SetHook("UWorld.Tick", &Hook_UWorld_Tick, &UWorld_Tick_original) &&
				hooks.SetHook("AShooterGameMode.InitGame", &Hook_AShooterGameMode_InitGame,
					&AShooterGameMode_InitGame_original) &&
				hooks.SetHook("AShooterPlayerController.ServerSendChatMessage_Implementation",
					&Hook_AShooterPlayerController_ServerSendChatMessage_Impl,
					&AShooterPlayerController_ServerSendChatMessage_Impl_original) &&
				hooks.SetHook("APlayerController.ConsoleCommand", &Hook_APlayerController_ConsoleCommand,
					&APlayerController_ConsoleCommand_original) &&
				hooks.SetHook("AShooterPlayerController.ConsoleCommand", &Hook_AShooterPlayerController_ConsoleCommand,
					&AShooterPlayerController_ConsoleCommand_original) &&
				hooks.SetHook("RCONClientConnection.ProcessRCONPacket", &Hook_RCONClientConnection_ProcessRCONPacket,
					&RCONClientConnection_ProcessRCONPacket_original) &&
				hooks.SetHook("AGameState.DefaultTimer", &Hook_AGameState_DefaultTimer, &AGameState_DefaultTimer_original) &&
				hooks.SetHook("AShooterGameMode.BeginPlay", &Hook_AShooterGameMode_BeginPlay,
					&AShooterGameMode_BeginPlay_original) &&
				hooks.SetHook("URCONServer.Init", &Hook_URCONServer_Init, &URCONServer_Init_original) &&
				hooks.SetHook("APlayerController.ServerReceivedPlayerControllerAck_Implementation", &Hook_APlayerController_ServerReceivedPlayerControllerAck_Implementation,
					&APlayerController_ServerReceivedPlayerControllerAck_Implementation_original) &&
				hooks.SetHook("AShooterPlayerController.Possess", &Hook_AShooterPlayerController_Possess,
					&AShooterPlayerController_Possess_original) &&
				hooks.SetHook("AShooterGameMode.Logout", &Hook_AShooterGameMode_Logout, &AShooterGameMode_Logout_original);
		}
		catch (...)
		{
			hooks.RemoveModuleHooks(module);
			throw;
		}
		if (!installed)
		{
			hooks.RemoveModuleHooks(module);
			Log::GetLog()->critical("Plugin startup canceled after mandatory Ark API hook registration failed");
			return false;
		}

		Log::GetLog()->info("Initialized hooks\n");
		return true;
	}

	// Hooks

	void Hook_UEngine_Init(UEngine* _this, IEngineLoop* InEngineLoop)
	{
		static_cast<API::Hooks&>(*API::game_api->GetHooks()).FinishBootstrap();
		static_cast<ArkApi::Commands&>(*API::game_api->GetCommands()).MarkGameThread();
		UEngine_Init_original(_this, InEngineLoop);

		Log::GetLog()->info("UGameEngine::Init was called");
		Log::GetLog()->info("Loading plugins..\n");

		try
		{
			API::PluginManager::Get().LoadAllPlugins();
		}
		catch (const std::exception& error)
		{
			Log::GetLog()->error("Failed to load plugins - {}", error.what());
		}

		API::game_api->RegisterCommands();
	}

	void Hook_UWorld_InitWorld(UWorld* world, UWorld::InitializationValues ivs)
	{
		Log::GetLog()->info("UWorld::InitWorld was called");

		static_cast<ApiUtils&>(*API::game_api->GetApiUtils()).SetWorld(world);

		UWorld_InitWorld_original(world, ivs);
	}

	void Hook_UWorld_Tick(UWorld* world, ELevelTick tick_type, float delta_seconds)
	{
		static Commands* command = static_cast<Commands*>(API::game_api->GetCommands().get());
		if (command)
		{
			command->CheckOnTickCallbacks(delta_seconds);
		}

		UWorld_Tick_original(world, tick_type, delta_seconds);
	}

	void Hook_AShooterGameMode_InitGame(AShooterGameMode* a_shooter_game_mode, FString* map_name, FString* options,
		FString* error_message)
	{
		static_cast<ApiUtils&>(*API::game_api->GetApiUtils()).SetShooterGameMode(a_shooter_game_mode);

		AShooterGameMode_InitGame_original(a_shooter_game_mode, map_name, options, error_message);
	}

	void Hook_AShooterPlayerController_ServerSendChatMessage_Impl(
		AShooterPlayerController* player_controller, FString* message, EChatSendMode::Type mode)
	{
		const long double last_chat_time = player_controller->LastChatMessageTimeField();
		const long double now_time = ArkApi::GetApiUtils().GetWorld()->TimeSecondsField();

		const auto spam_check = now_time - last_chat_time < 1.0;
		if (last_chat_time > 0 && spam_check)
		{
			return;
		}

		player_controller->LastChatMessageTimeField() = now_time;

		const auto command_executed = static_cast<ArkApi::Commands&>(*API::game_api->GetCommands()).
			CheckChatCommands(player_controller, message, mode);

		const auto prevent_default = static_cast<ArkApi::Commands&>(*API::game_api->GetCommands()).
			CheckOnChatMessageCallbacks(player_controller, message, mode, spam_check, command_executed);

		if (command_executed || prevent_default)
		{
			return;
		}

		AShooterPlayerController_ServerSendChatMessage_Impl_original(player_controller, message, mode);
	}

	FString* Hook_APlayerController_ConsoleCommand(APlayerController* a_player_controller, FString* result,
		FString* cmd, bool write_to_log)
	{
		static_cast<Commands&>(*API::game_api->GetCommands()).CheckConsoleCommands(
			a_player_controller, cmd, write_to_log);

		return APlayerController_ConsoleCommand_original(a_player_controller, result, cmd, write_to_log);
	}

	FString* Hook_AShooterPlayerController_ConsoleCommand(AShooterPlayerController* _this, FString* result, FString* Command, bool bWriteToLog)
	{
		if (HideCommand)
			return ((APlayerController*)_this)->ConsoleCommand(result, Command, false);
		else
			return AShooterPlayerController_ConsoleCommand_original(_this, result, Command, bWriteToLog);
	}

	void Hook_RCONClientConnection_ProcessRCONPacket(RCONClientConnection* _this, RCONPacket* packet,
		UWorld* in_world)
	{
		if (_this->IsAuthenticatedField())
		{
			static_cast<Commands&>(*API::game_api->GetCommands()).CheckRconCommands(_this, packet, in_world);
		}

		RCONClientConnection_ProcessRCONPacket_original(_this, packet, in_world);
	}

	void Hook_AGameState_DefaultTimer(AGameState* _this)
	{
		static Commands* command = static_cast<Commands*>(API::game_api->GetCommands().get());
		if (command)
		{
			command->CheckOnTimerCallbacks();
		}

		API::PluginManager::DetectPluginChangesTimerCallback(); // We call this here to avoid UnknownModule crashes

		if (GetLogFlushLevel() > spdlog::level::info)
		{
			for (const auto& sink : GetLogSinksV2())
			{
				sink->flush();
			}
		}

		AGameState_DefaultTimer_original(_this);
	}

	void Hook_AShooterGameMode_BeginPlay(AShooterGameMode* _AShooterGameMode)
	{
		AShooterGameMode_BeginPlay_original(_AShooterGameMode);

		static_cast<ApiUtils&>(*API::game_api->GetApiUtils()).SetStatus(ServerStatus::Ready);
	}

	bool Hook_URCONServer_Init(URCONServer* _this, FString Password, int InPort, UShooterCheatManager* SCheatManager)
	{
		static_cast<ApiUtils&>(*API::game_api->GetApiUtils()).SetCheatManager(SCheatManager);

		return URCONServer_Init_original(_this, Password, InPort, SCheatManager);
	}

	void Hook_APlayerController_ServerReceivedPlayerControllerAck_Implementation(APlayerController* _this)
	{
		APlayerController_ServerReceivedPlayerControllerAck_Implementation_original(_this);

		if (_this)
		{
			AShooterPlayerController* ASPC = static_cast<AShooterPlayerController*>(_this);
			static_cast<ApiUtils&>(*API::game_api->GetApiUtils()).SetPlayerController(ASPC);
		}
	}

	void  Hook_AShooterPlayerController_Possess(AShooterPlayerController* _this, APawn* inPawn)
	{
		static_cast<ApiUtils&>(*API::game_api->GetApiUtils()).SetPlayerController(_this);

		AShooterPlayerController_Possess_original(_this, inPawn);
	}

	void  Hook_AShooterGameMode_Logout(AShooterGameMode* _this, AController* Exiting)
	{
		AShooterPlayerController* Exiting_SPC = static_cast<AShooterPlayerController*>(Exiting);
		static_cast<ApiUtils&>(*API::game_api->GetApiUtils()).RemovePlayerController(Exiting_SPC);

		AShooterGameMode_Logout_original(_this, Exiting);
	}
} // namespace ArkApi