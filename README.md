<p align="center">
  <picture>
    <source media="(prefers-color-scheme: dark)" srcset="assets/wordmark-dark.png">
    <img src="assets/wordmark-light.png" width="280" alt="Beous for LeviLamina">
  </picture>
</p>

<p align="left">
  <a href="README.ja.md">日本語</a> &nbsp;·&nbsp; <a href="README.zh-CN.md">简体中文</a>
</p>

**Version 0.2.0** · **Author: Noyn** · **Windows x64** · **Bedrock Dedicated Server 1.26.60**

A [LeviLamina](https://github.com/LiteLDev/LeviLamina) server mod that records replays inside a Bedrock Dedicated Server (BDS).

Beous puts invisible **virtual cameras** into the server. A camera logs in like a real client on a connection that never touches the network, so BDS sends it everything it can see, and Beous records exactly that traffic. No proxy and no client mod are needed, and real players never see the cameras. Record a whole area for days (a build timelapse, an event) or follow one player.

The name is Bedrock + Eous, the Bangboo of Zenless Zone Zero that goes into the Hollows on a Proxy's behalf.

> [!IMPORTANT]
> Beous records in [BREC1 format](#recordings). The standalone [Beous Convert preview](beous-convert/README.md) converts completed Bedrock 2225 recordings to Flashback for Java 26.3. Run `beous-convert input.brec replay.zip` or start `beous-convert watch records replays` to handle `/beous convert` requests. Keep your originals.

## Table of Contents

1. [Requirements](#requirements)
2. [Installation](#installation)
3. [Getting Started](#getting-started)
4. [Commands](#commands)
5. [Configuration](#configuration)
6. [Recordings](#recordings)
7. [How It Works](#how-it-works)
8. [Performance](#performance)
9. [Troubleshooting](#troubleshooting)
10. [Building](#building)
11. [Acknowledgments](#acknowledgments)
12. [License](#license)

## Requirements

| Item | Supported Version |
|---|---|
| Server | Bedrock Dedicated Server 1.26.60.x (protocol 2225), Windows |
| LeviLamina | 26.60 (server version) |
| Clients | No client mod needed |

The camera's login follows the Bedrock protocol, so a Minecraft update may need a Beous update. When BDS refuses a camera, the log says so.

## Installation

With [lip](https://lip.levimc.org), in the server folder:

```powershell
lip install github.com/liNoyn/Beous
```

Or by hand:

1. Download `Beous-x.y.z.zip` from [Releases](../../releases).
2. Extract the zip to get the `Beous` folder.
3. Put that folder into the server's `mods` folder as-is.

```
mods/
└─ Beous/
   ├─ Beous.dll
   └─ manifest.json
```

## Getting Started

1. Start the server once. `mods/Beous/config.json` is created; set `server` to a name for this server.
2. Record an area from the console or as an OP:

```
/beous grid town -150 -250 350 250
/beous title town "Station redevelopment"
```

3. Stop when you are done:

```
/beous stop town
```

The recording is in `mods/Beous/records/`. `view-distance` in `server.properties` does not need to change: cameras get the view distance they need on their own.

## Commands

For OPs and the console; for every player when `everyoneCanUse` is on. The answers are in English, or in Japanese with `language` set to `"ja"`.

| Command | What it does |
|---|---|
| `/beous grid <name> <x1> <z1> <x2> <z2> [cell]` | Records the area between two block corners with one camera per cell. The area is cut into equal cells no wider than `[cell]` chunks (2 to 48); left out, the split is chosen automatically |
| `/beous cam <name> <x> <y> <z> [radius]` | Records a square of (2 × radius + 1) chunks from one camera (radius 8 by default, 64 at most: 129×129 chunks) |
| `/beous player <player>` | Records that player from their next join, following them; saved when they leave |
| `/beous stop <name\|player\|all>` | Stops and saves |
| `/beous list` | Recordings, cameras and converter status |
| `/beous title <name> <title>` | Sets a title. Quote it if it has spaces |
| `/beous mark <name> <text>` | Marks this moment in the recording, and in `markers.jsonl` beside the recordings (time, place, file, part) |
| `/beous status` | Tick times and what Beous adds to them, memory waiting to be written, free space, the last trouble and the next try, schedules |
| `/beous storage` | What the recordings take, and which ones are over `keepDays` or `maxRecordingsGiB` |
| `/beous convert [name]` | Asks a converter to convert the newest part |

Names are letters, digits and `_`, up to 8 characters. `grid` and `cam` record in the caller's dimension (the overworld from the console).

## Configuration

`mods/Beous/config.json`:

```json
{"server": "s1", "dir": "records", "rotateMinutes": 0, "maxFileMiB": 0, "maxQueueMiB": 0, "maxTotalQueueMiB": 1024, "minFreeMiB": 2048, "maxCameras": 16}
```

| Key | Meaning |
|---|---|
| `server` | Server name, used in file names |
| `dir` | Where recordings go, relative to the mod folder |
| `rotateMinutes` | Split interval in minutes (0: never) |
| `maxFileMiB` | Size limit per file (0: none); the file is split at 90% of it. A large area gets a higher limit on its own, since each part starts with the whole terrain |
| `maxQueueMiB` | Memory for packets waiting to be written, per file (0: none). When full, the file ends and a new part starts |
| `maxTotalQueueMiB` | Memory for packets waiting to be written, for all recordings together (default 1024, 0: none). It counts the packets themselves, the one being written included; the server needs a little more. One recording can hold 7/8 of it at most, so a file whose disk is too slow ends before the others are affected |
| `minFreeMiB` | Free disk space below which all recordings stop |
| `maxCameras` | Maximum number of cameras across all recordings |
| `everyoneCanUse` | Let every player use `/beous` (default false) |
| `language` | What `/beous` answers in: `"en"` or `"ja"` (default `"en"`). The log is always English |
| `recover` | At startup, make a usable copy of recordings that a crash cut off (default true) |
| `recordChat` | Record chat, `/say`, `/tell` and join messages that the camera or player sees (default false) |
| `compress` | Pack finished recordings with Zstandard, as `<recording>.brec.zst` (default false), see [Recordings](#recordings) |
| `keepDays`, `maxRecordingsGiB` | Recordings older than this, or the oldest ones above this total, are reported (0: off) |
| `autoDelete` | Delete the reported recordings (default false). Never one from the last 24 hours, one that is open or has no end, or one with a file `<recording>.brec.keep` beside it |
| `schedules` | Recordings that start and stop by themselves, see below |
| `squareMargin` | Chunks loaded around a camera's square so its border chunks are finished (default 6; less leaves the edge unsent) |
| `radiusExtra` | View distance a camera asks for beyond half its square's side (default 1) |
| `innerMargin` | Margin on the sides of a `grid` camera that face another camera (default: `squareMargin`) |

### Schedules

```json
"schedules": [
  {"name": "night", "kind": "cam", "position": [120, 80, -340], "radius": 12, "days": ["fri", "sat"], "start": "22:00", "stop": "02:00"},
  {"name": "town", "kind": "grid", "area": [-150, -250, 350, 250], "start": "18:00", "stop": "23:00", "stopWhenEmptyMinutes": 10}
]
```

Times are the server's local time. `stop` before `start` means the next day, and `days` (all, if left out) are the days a recording starts on. `dimension` is 0, 1 (Nether) or 2 (End). With `stopWhenEmptyMinutes`, recording stops after that long without players and starts again when one joins. A scheduled recording that you stop by hand stays off for that day, until the server restarts.

## Recordings

- Files: `mods/Beous/records/<name>-<server>-<time>-p<part>.brec`, follow recordings `<player>-<server>-<time>.brec`.
- **BREC1** holds the packets BDS sent (packet header and body, unchanged) and the recorded player's own input, each with a timestamp.
- By default a `grid` or `cam` session is one file from start to stop. Set `rotateMinutes`, `maxFileMiB` or `maxQueueMiB` to split or cap it. Each part is a complete recording from game start.
- Running `grid` and `cam` recordings resume after a server restart or crash, as the next part.
- Records are handed to Windows at least once a second while the disk keeps up. A crash loses what was still waiting: usually less than a second, more when the disk is behind (`/beous status` shows how much), and a power failure can take more. At the next start, a file without a valid end is copied up to its last whole record as `<file>-recovered.brec`; the original is not changed. What lies behind a damaged record is not recovered. This needs free disk space for the copy, and is done once per file.
- Record times hold 49.7 days. After 45 days, `grid` and `cam` start a new part by themselves; a follow recording ends after 46 days.
- Files are flushed at least once a second, so a converter can follow a recording while it grows.
- With `compress`, a recording that has ended is packed into `<recording>.brec.zst`, usually to about a tenth to a fifth of its size. The packed file is unpacked and compared with the original before the original is deleted. Recordings without a valid end, in use, waiting for `/beous convert` or marked with `.brec.keep` are left alone. `zstd -d` gives back the `.brec`. **Beous Convert does not read `.brec.zst` yet:** unpack it first.
- `/beous convert` writes a request file, `<records>/.convert/requests/<ms>-<hex>.json`, for a converter watching the records folder.

### What a Recording Contains

A recording holds what the server sent to the camera or the followed player: the names, UUIDs, skins, positions and equipment of players in view, the player list, and, with `recordChat`, chat. A follow recording also holds that player's inventory and input. `markers.jsonl` and the log hold the names of those who used commands. Beous does not tell players that they are recorded; if they should know, announce it, and say what is recorded and for how long it is kept.

## How It Works

- **Virtual cameras** log in the way a real client does (signed login, resource packs, spawn, chunk requests, an input every tick). They are spectators, hidden from real players (no model, no player list entry, no join message), and do not count toward `max-players`. Only BDS's `list` command shows them.
- **Square windows.** A camera loads and receives exactly a rectangle of chunks instead of BDS's circle. Real players keep their own view.
- **Grid.** The area is cut into equal cells, one camera each, and everything is merged into one file without duplicates. If a camera other than the first is kicked, it rejoins the same file.
- **Entities** far from every camera are taken from what BDS broadcasts and sends to real players nearby.

## Performance

The area around a camera runs as it would around a real player: chunks stay loaded, and mobs and crops tick within `tick-distance`. Server load grows with the number of cameras and the size of their squares.

Measured on a local BDS:

| Case | Result |
|---|---|
| `cam`, 51×51 chunks | All chunks in 10 s, BDS memory +540 MB |
| `cam`, 129×129 chunks | All 16,641 chunks in about 80 s, BDS memory 0.5 → 2.2 GB, lowest TPS 19.4 |
| `grid`, 64×64 chunks, 4 cameras | All chunks in 20 to 26 s, lowest TPS 19.1 |

## Troubleshooting

| Symptom | What to check |
|---|---|
| A camera does not join | The log says why BDS refused it. After a Minecraft update, update Beous too |
| Chunks are missing from the recording | The log warns two minutes into each part. Do not lower `squareMargin` |
| "too small" in `/beous list` | BDS granted a smaller view distance than asked. Use smaller cells |
| "NOT saved completely" | Writing to the disk failed. The file may be damaged at the end; check the drive and its free space. `grid` and `cam` try again after 10 s, then less and less often (5 min at most); a follow recording stops until the player joins again |
| "cut short" | A limit was reached (`maxQueueMiB`, `maxTotalQueueMiB`, `maxFileMiB`, 46 days) or the disk ran low. The file is whole up to that point |
| "still being written" | The recording has stopped, but the disk has not caught up yet. The log says when the file is saved |
| A setting has no effect | The log names every `config.json` value it could not use and what it used instead |
| Recordings stopped on their own | Free disk space fell below `minFreeMiB` |
| Something else | `logs/latest.log` has entries from `Beous`. Attach them when reporting a bug |

Not yet tested: `grid` in the Nether and the End, and recordings that run for weeks.

## Building

Requirements: [xmake](https://xmake.io/), LLVM (`clang-cl`), Visual Studio 2022 Build Tools (MSVC)

```powershell
xmake repo -u
xmake f -p windows -a x64 -m release --target_type=server -y
xmake -y
```

`Beous.dll` and `manifest.json` are output to `bin/Beous/`. See [CONTRIBUTING.md](CONTRIBUTING.md).

What needs no server is tested by:

```powershell
xmake build beous-tests
xmake run beous-tests
```

## Acknowledgments

- [LeviLamina](https://github.com/LiteLDev/LeviLamina) by LiteLDev: the mod loader, hooks and BDS headers.
- [nlohmann/json](https://github.com/nlohmann/json) by Niels Lohmann (MIT): configuration, sessions and the login payload.
- [bedboo](https://github.com/LiteLDev/bedboo) by LiteLDev: the naming and the layout of this repository.

## License

Source code is licensed under **LGPL-3.0-only** ([LICENSE](LICENSE), [COPYING](COPYING)).

Minecraft is a trademark of Mojang Synergies AB; Beous is not affiliated with Mojang or Microsoft.

Beous.dll contains [Zstandard](https://github.com/facebook/zstd) (BSD license, Copyright (c) Meta Platforms, Inc. and affiliates).
