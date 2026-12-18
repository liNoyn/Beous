# Contributing to Beous

Questions and bug reports go to [GitHub issues](../../issues); pull requests are welcome.
By contributing, you agree that your contributions are licensed under the project's license (LGPL-3.0-only).

## Setup

Windows, [xmake](https://xmake.io) and clang-cl (LLVM) with the MSVC build tools:

```sh
xmake repo -u
xmake f -p windows -a x64 -m release -y --target_type=server
xmake
```

The mod is written to `bin/Beous/`. CI ([Build](.github/workflows/build.yml)) runs the same build on every push and
pull request and uploads `bin/Beous/` as an artifact.

What needs no server (the recording format, limits, failing disks, recovery, schedules, storage limits) is tested by
`xmake build beous-tests` and `xmake run beous-tests`. CI runs it too, and packages nothing when it fails. A fix there
comes with a test that fails without it.

Test on a local BDS with the LeviLamina version in `xmake.lua`. A change in behaviour comes with a description of
how it was checked in the pull request (what was recorded, what was converted or inspected).

## Layout

| Folder | What is in it |
|---|---|
| `src/mod/` | The mod itself: `BeousMod.h` (its state), enabling and the tick (`Beous.cpp`), every hook into BDS (`Hooks.cpp`) |
| `src/camera/` | Virtual cameras: their login, chunk windows, hiding them from players, and `/beous grid` and `cam` sessions |
| `src/recording/` | Recording files, packets, connections, the live area, and several cameras feeding one recording |
| `src/storage/` | `sessions.json`, and the limits on what recordings may take |
| `src/config/` | `config.json` |
| `src/commands/` | `/beous` |
| `tests/` | `beous-tests`: what can be tested without a server |

## Rules

- **Record what BDS sends.** A recording holds the packets BDS sent to the camera, unchanged. Do not rewrite them
  in the mod; fixes for the replay belong in the converter.
- **Cameras stay invisible.** Anything a virtual camera adds to what real players receive (spawn, movement, player
  list rows, chat messages, player counts) is a bug.
- **Document it.** A new command, config key or behaviour gets an entry in `README.md`, `README.ja.md` and `README.zh-CN.md`.
- **Attribution.** Code adapted from another project keeps a header naming its source and license.

## Updating to a new Minecraft version

1. Bump `levilamina` in `xmake.lua` to the version for the new BDS.
2. Check the virtual camera's login (`src/camera/VirtualClient.cpp`): protocol number, login payload, resource pack
   responses. When BDS refuses a camera, its log shows the reason.
3. Check the hooks in `src/mod/Hooks.cpp` still resolve (the server fails to load the mod otherwise).
4. Check the packet ids and fields Beous reads (`src/recording/Packets.h` and `Packets.cpp`).
5. Update the supported version in the three READMEs, `lip.toml` and `xmake.lua`.
