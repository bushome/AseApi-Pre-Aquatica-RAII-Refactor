# AseApi Pre-Aquatica fmt/spdlog test

This test branch builds on the [Pre-Aquatica maintenance fork](https://github.com/bushome/AseApi). It targets the Windows x64 ARK: Survival Evolved dedicated server on Steam's `preaquatica` branch, build `13834083`. Use the matching `ShooterGameServer.exe` and `ShooterGameServer.pdb`. The PDB used to verify the SDK declarations has GUID `FA575DE9-C456-42EC-B8E2-CFADB91AC9C9`, age `1`.

The equivalent test for Aquatica is in [AseApiAquaticaFMTSPLOG](https://github.com/bushome/AseApiAquaticaFMTSPLOG).

## What's included

- Pre-Aquatica SDK corrections for native layouts and overloads.
- Cached symbol lookups and fixes for plugin unload, hooks, timers, and HTTP request callbacks.
- Background console logging, extra crash diagnostics, and pinned vcpkg dependencies.

The API reports version `3.56` and uses fmt `12.2.1` and spdlog `1.17.0`. The logging ABI uses `GetLogSinksV2`. Rebuild plugins against this SDK and its matching `ArkApi.lib`, with `/utf-8` enabled in MSVC. See the [logging dependency notes](version/Core/Public/Logger/README.md).

## Build

Open [`version.sln`](version.sln) in Visual Studio 2026 with MSVC `v145` and vcpkg manifest support. Build **Ark | x64**. The project resolves dependencies through the `x64-windows-static-md` triplet.

The solution writes `version.dll`, `version.pdb`, and `ArkApi.lib` to `x64/Ark/`. It also copies `ArkApi.lib` to `out_lib/` for plugin builds. Build the API before compiling plugins against these headers so the import library matches the SDK.

## Install on a Pre-Aquatica test server

1. Stop the dedicated server.
2. Place the built `version.dll` in `ShooterGame/Binaries/Win64/` alongside the matching server executable and PDB. The API also loads `msdia140.dll` from this folder. Visual Studio provides it under `DIA SDK/bin/amd64/`.
3. Keep your existing `config.json` when upgrading. For a fresh install, use the included [`config.json`](config.json).
4. Start the server and check the API startup log and plugin load messages.

Crash diagnostics append exception details, active plugin callbacks, and registered plugin detours found on the stack to `ShooterGame/Binaries/Win64/logs/AseApiCrashContext.log`. Set `"CrashDiagnostics": false` under `settings` to disable the extra report. Set `"AsyncConsoleLog": false` there to restore synchronous console output.

## Verification

An x64 scratch build linked successfully. The matching Pre-Aquatica PDB resolved all 14 core hook targets. Export comparison found one change from the maintenance build, with the switch to `GetLogSinksV2`. The standalone crash diagnostics tests passed. Pre-Aquatica server startup and in-game plugin testing with the new SDK are pending.

Run the standalone crash diagnostics tests from x64 Developer PowerShell with `./tests/Run-CrashDiagnostics.ps1`.
