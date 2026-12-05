# AseApi Pre-Aquatica fmt/spdlog test

This test branch builds on the [Pre-Aquatica maintenance fork](https://github.com/bushome/AseApi). It targets the Windows x64 ARK: Survival Evolved dedicated server on Steam's `preaquatica` branch, build `13834083`. Use the matching `ShooterGameServer.exe` and `ShooterGameServer.pdb`. Startup requires this executable build and checks its PDB GUID and age before installing hooks or using a cache. Both files must report GUID `FA575DE9-C456-42EC-B8E2-CFADB91AC9C9`, age `1`.

The equivalent test for Aquatica is in [AseApiAquaticaFMTSPLOG](https://github.com/bushome/AseApiAquaticaFMTSPLOG).

## What's included

- Pre-Aquatica SDK corrections for native layouts and overloads.
- Cached symbol lookups and fixes for plugin unload, hooks, timers, and HTTP request callbacks.
- Background console logging, extra crash diagnostics, and pinned vcpkg dependencies.

The API reports version `3.56` and uses fmt `12.2.1` and spdlog `1.17.0`. The logging ABI uses `GetLogSinksV2`. Rebuild plugins against this SDK and its matching `ArkApi.lib`, with `/utf-8` enabled in MSVC. See the [logging dependency notes](version/Core/Public/Logger/README.md).

## SDK compatibility

- Rebuild plugins that use the corrected hit, overlap, spawn-point, mission, attack, zone or event arrays. The Pre-Aquatica PDB reports a 136-byte `FHitResult`, a 152-byte `FOverlapInfo`, and a 304-byte `FDinoAttackInfo`. Array stride and the positions of their fields are specific to this build.
- `FDamageEvent` is an engine-owned polymorphic view. The SDK disables the by-value wrappers `BPAdjustDamage`, `BPAdjustImpulseFromDamage`, `PlayDyingGeneric`, and `PlayHitEffectGeneric` pending verification of native copy construction and vtable behavior. Existing pointer-based APIs still accept engine-owned damage events.
- Rebuild plugins that use the corrected session filters or all-flags masks. Pre-Aquatica uses Lost Island `4`, Fjordur `5` and Crystal Isles `6`. This build uses `TREESAPTAPS = 17` and `EPrimalEquipmentType::MAX = 11`.
- `APrimalBuff`'s `bDeactivateAfterAddingXPField()`, `bBPOverrideCharacterNewFallVelocityField()`, and `bForceOverrideCharacterNewFallVelocityField()` return assignable bitfield proxies. Call sites that bind to `bool&` or take a field address need to switch to reading or assigning the proxy.
- Pass a `UClass*` to `UVictoryCore::GetClassString`. The deprecated object overload returns an empty string for a non-class object. Use `HasNativeSymbol` before invoking an accessor whose field key is unavailable on this build.

## Plugin lifecycle

Place `<name>.dll` in `ArkApi/Plugins/<name>/`. Optional `PluginInfo.json` fields include `FullName`, `Description`, `Version`, `MinApiVersion`, `ApiAbiGeneration`, `Dependencies`, and `PreventUnloading`. Use `"ApiAbiGeneration": 2` to check the V2 logging ABI before mapping a DLL. A plugin that omits the field still depends on Windows import resolution.

Export `Plugin_Init` and `Plugin_Unload` for game-thread lifecycle work. Keep DLL entry-point work short and move thread waits and hook installation to `Plugin_Init`. A failed initialization leaves the plugin unavailable to dependents. `UnloadPluginOnInitFailure` can request cleanup. A failed teardown leaves the DLL mapped and requires a restart. Stop plugin-owned workers and revoke any external callbacks before returning from `Plugin_Unload`.

Register an original-function slot in the detour's DLL. `DECLARE_HOOK` supplies one. A copied original relay continues to call the native target after its hook is removed. With automatic reload enabled, publish the replacement as `<name>.dll.ArkApi`. The API stages the update and preserves the previous DLL through successful initialization. Recovery runs after the replacement unmaps or on restart. Leave any `.ArkApi.pending` and `.ArkApi.bak` files in place until recovery finishes.

## Build

Open [`version.sln`](version.sln) in Visual Studio 2026 with MSVC `v145` and vcpkg manifest support. Build **Ark | x64**. The project resolves dependencies through the `x64-windows-static-md` triplet.

The solution writes `version.dll`, `version.pdb`, and `ArkApi.lib` to `x64/Ark/`. It also copies `ArkApi.lib` to `out_lib/` for plugin builds. Build the API before compiling plugins against these headers so the import library matches the SDK.

Plugins can check `ASEAPI_PRE_AQUATICA_STEAM_BUILD_ID` and `ASEAPI_PLUGIN_ABI_GENERATION` in `API/BuildIdentity.h`. Define `ASEAPI_EXPECTED_STEAM_BUILD_ID=13834083` or set the API project's `AseApiExpectedSteamBuildId` MSBuild property to assert the target. To check the linked DLL and import library against the V2 baseline, run `./packaging/Verify-AseApiExports.ps1 -Dll ./x64/Ark/version.dll -ImportLibrary ./x64/Ark/ArkApi.lib`.

## Install on a Pre-Aquatica test server

1. Stop the dedicated server.
2. Place the built `version.dll` in `ShooterGame/Binaries/Win64/` alongside the matching server executable and PDB. The API also loads `msdia140.dll` from this folder. Visual Studio provides it under `DIA SDK/bin/amd64/`.
3. Keep your existing `config.json` when upgrading. For a fresh install, use the included [`config.json`](config.json).
4. Start the server and check the API startup log and plugin load messages.

Crash diagnostics append exception details, active plugin callbacks, and registered plugin detours found on the stack to `ShooterGame/Binaries/Win64/logs/AseApiCrashContext.log`. Set `"CrashDiagnostics": false` under `settings` to disable the extra report. Set `"AsyncConsoleLog": false` there to restore synchronous console output.

## Verification

The Pre-Aquatica executable and PDB matched offline and resolved all 14 mandatory hook targets. Targeted MSVC probes matched 82 member positions across 11 corrected types against DIA records. The full refactor build and an in-server plugin smoke test are pending.

Run the standalone crash diagnostics tests from x64 Developer PowerShell with `./tests/Run-CrashDiagnostics.ps1`.
