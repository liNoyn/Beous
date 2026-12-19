# Beous Convert (in development)

An experimental command-line tool that converts BREC1 recordings (Bedrock protocol 2225) directly to Flashback replays for Java 26.3 (protocol 777, data version 5023). It builds with the Rust standard library alone. Running it needs no Java, Python, ViaProxy, ViaBedrock or network connection.

## Usage

With a packaged build, run `.\beous-convert.exe recording.brec replay.zip` in the extracted folder. To build from source, run these in this folder:

```powershell
cargo build --locked --release --offline
.\target\release\beous-convert.exe inspect recording.brec
.\target\release\beous-convert.exe convert recording.brec replay.zip
```

Give a new file name for the output: existing files are never overwritten. A recording that is cut off, contains a GAP or has no END is an error. Recordings can contain player names, UUIDs and what players did, so take care when you share the output.

An output that does not end in `.zip` is taken as a folder, and the file is named after the recording's title (with ` (2)` added if that name is taken). For a proxy recording in which the player changed servers, give a folder: each connection becomes a replay of its own, such as `<recording>/1-hub.zip` and `<recording>/2-s1.zip`.

## Handling conversion requests from a server

The first argument is the folder Beous or the proxy records into, the second is the folder for the ZIP files. This example uses `records` and `replays` in the current folder; change them to match your setup.

```powershell
.\beous-convert.exe watch .\records .\replays
```

Stop a recording and run `/beous convert` in game (`/replay convert` on the proxy). Only requested recordings are converted; nothing is converted automatically. While it runs, it looks for new requests every 2 seconds and names the output as described above. Asking again for a recording that has not changed returns the same replay without converting it again; to convert it again, delete the output file first. `/beous list` shows the progress. Stop it with Ctrl+C once it is idle. To handle only the requests that exist at startup and then exit, use `requests` instead of `watch`.

It works on the .brec files in the recordings folder. Recordings in `chunks/<camera>/` go to the same place in the output folder. Use local folders you trust. Results are written to `.convert/results/<request id>.json` and the current state to `.convert/status.json`, and requests that have been handled are deleted. The result for each recording is kept in `autoconvert-state.json` in the output folder. The formats are those of autoconvert.py in kurumin-server/BrecConverter, so bots and admin panels can read them unchanged. If a conversion fails, check the error in the terminal, fix the cause and request it again. Recordings are never deleted.

## Load

Conversion uses one CPU thread. Measured with 0.3.0 on Windows, on a machine with 12 hardware threads:

| Length | Size | Terrain sections | Time | Peak memory |
|---|---|---|---|---|
| 40 min | 80 MB | 8,064 | 1.4 s | 47 MB |
| 6 h | 112 MB | 4,181 | 3.2 s | 34 MB |
| 6 h | 133 MB | 10,263 | 6.7 s | 74 MB |
| 2 min 50 s | 107 MB | 49,430 | 7.8 s | 85 MB |

The amount of terrain matters more than the length. There is no live conversion: a recording is converted after it has been stopped.

## Implementation and limits

- BREC1 is read record by record, and Java sections are built from the block layers of LevelChunk and SubChunk. `inspect` counts the cells that are actually used; the number of unknown palette entries reported by `convert` includes unused entries.
- Handles UpdateBlock, UpdateSubChunkBlocks and dimension changes; players, mobs, vehicles, paintings and item frames appearing, moving and disappearing; and, when following a player, the position in PlayerAuthInput. Movement input is the client's prediction.
- Blocks missing from the table, such as custom blocks, are treated as air in the initial terrain, and updates to them are skipped. Initial waterlogging and updates to the second layer are partly supported. Bed colours, chest halves, skull rotation, shulker box facing, flower pot contents and banner colours are partly restored from LevelChunk, SubChunk and BlockEntityData. Sign text, banner patterns, persistent palettes and terrain that needs the client cache are not supported. Missing terrain can show as air, and there is a warning when a requested section never arrived.
- Biomes are converted by majority in cells of 4×4×4, with a default for each dimension when unknown. Sky and block light are estimated per chunk, so they can differ with shape and at chunk borders.
- Equipment and dropped items keep their type and count. Enchantments, durability, skins, full inventories, chat and resource packs are not supported. Arm swings, sneaking, damage, block cracks, chest lids, weather and sound effects are converted. Only some particles are, such as explosions. Sounds from the playsound command and details such as baby mobs and sheep colours are not reproduced.
- Playback time is in steps of 50 ms. A follow recording waits for the spawn notice and the first terrain. For a fixed camera placed after the start, everything up to `fixed_ready` goes into the initial state, and the time from `fixed_paused` to `fixed_resumed` is left out. The time of day is converted from SyncWorldClocks. The replay is normally split at the next packet after every hour or every 256 MiB of uncompressed timeline data, with a snapshot of terrain and entities for seeking. The environment variable `BEOUS_SEEK_SECONDS` sets the interval as a positive whole number of seconds.
- The terrain cache holds 1024 chunks by default; change it with `BEOUS_CACHE_CHUNKS`. Older terrain and snapshots go to temporary files, so long conversions need enough free disk space.
- Output is compressed with fixed-Huffman DEFLATE. ZIP64 is supported for file offsets and counts, but each segment, snapshot included, must stay below 2 GiB uncompressed. Recordings that move over a large area need larger snapshots and more memory during playback.
- For 14 real recordings with 27 segments, the actions were read with [Flashback 0.43.6's ReplayReader](https://github.com/Moulberry/Flashback/tree/bf046b763ddf466bdc1b6d9c6cc7ba06e527f3e2), and the packets were separately decoded with Java 26.3. Keep the original recordings.
- 0.2.5 was also played in game with Java 26.3 and Flashback 0.50.0, checking vines, doors, thunderstorms, item frames, boats, tropical fish, shulker box lids and sounds. Paintings were checked with packets made for the test, not with a real recording.

## Checks during development

```powershell
cargo test --locked --offline
cargo clippy --all-targets -- -D warnings
cargo fmt --check
```

Optionally, with JDK 25 and the official Java 26.3 server, the output can be read back with the game's own decoder. Run this in an empty working folder. The server does not need to be started.

```powershell
jar xf server.jar META-INF/libraries META-INF/versions
$cp = (Get-ChildItem META-INF -Recurse -Filter *.jar).FullName -join ';'
java -cp $cp <path to the converter>/tools/CheckPackets.java replay.zip
```

### Comparing with the kurumin-server version

The development tool `tools/compare.py` uses the Python readers of [kurumin-server/BrecConverter](https://github.com/kurumin-server/BrecConverter/tree/86aa16076f8b83cac15a58fdefae8dff074978dc). Convert the same .brec with both, to ZIP files with the same name, and then run the command below. You need your own copy of that repository; normal conversion does not use it.

```powershell
python -X utf8 tools/compare.py <path to BrecConverter> <Beous output folder> <ZIP to compare with> [more ZIP files ...]
```

The result is one line of JSON per file. It compares the last block states at each chunk position, the number of entities of each type left at the end (`active`), the distance between camera positions at the end of each tick (rounded to 4 decimal places) and the number of ticks. Later seek snapshots are left out to avoid counting things twice. It does not judge lighting, sound, camera angles, the paths of all entities or what the game draws.

### Regression test for shulker boxes, chests and redstone

```powershell
python -X utf8 tools/check_connections.py .\target\release\beous-convert.exe blockStates.json <path to BrecConverter>
```

It writes BREC1 test files to a temporary folder and reads the converted ZIP files with the comparison reader. It covers the 17 shulker boxes in 6 directions; normal, trapped and copper chests in 4 directions; chunk borders; single chests; breaking and oxidising one half; shulker boxes in water; all 1,296 redstone states; power turning on and off; and the state after seeking.

Shulker box facing and chest pairs are also kept through updates. Facing and pairing that arrive before the block is placed are held for up to 2 ticks. Inventory contents are not included.

## Changes

0.2.3:

- Copper chests (8 kinds) are told apart as single, left or right. A pair stays joined while only one half has oxidised or been waxed further.
- Shulker boxes placed in water during the recording keep their facing.
- The type and position of every block that Java draws as a block entity (signs, banners, skulls, decorated pots, ender chests, bells and so on) are written to the chunks. Contents such as sign text and banner patterns are not.
- Redstone wire without any connection gets its connections from the surrounding blocks by Java's rules, because BDS can send the last wire placed in that state. Wire with connections is used as recorded.

0.2.4:

- All 23,960 block states of Bedrock 2225 have a Java state. 6,365 of them used to become air, such as poplar wood, wool and concrete slabs, hanging signs, partly grown beetroot, pitcher plants and torchflowers, and some bamboo and tripwire. Education Edition blocks that Java does not have are replaced with ones that look similar.
- Item frames and glow item frames are written as entities, with their item and its rotation. Map pictures are not shown.
- Paintings, boats and rafts (all kinds), tropical fish, thrown tridents, fishing bobbers, experience bottles, wind charges, evoker fangs and more are written. A fishing bobber is only shown when the player who cast it is in the recording.
- Falling sand and gravel use the right block. The height of boats, minecarts, falling blocks, TNT and dropped items, and the direction of boats, are corrected.
- Differences in item names are covered, and beds and banners keep their colour. Snow blocks, cobblestone stairs and nether bricks no longer become other items.
- Added copper golem statue poses, default note block states and the Dappled Forest biome.

0.2.5:

- About 470 sound effects instead of 22. Doors, buttons, fence gates and the like sound like their material, note blocks use their instrument and pitch, and mobs have their own voices. Sounds that Java does not have are not played.
- Rain and thunderstorms, cracks while digging, the lids of chests, ender chests and shulker boxes, the red flash and sound of damage, deaths and explosion smoke are reproduced.
- The two halves of a door agree. Before, the upper half could stay closed after the door opened, or face another way.
- Kelp, cave vines, weeping vines and twisting vines are drawn with separate stems and tips.
- The sides of grass blocks, podzol and mycelium under snow are white.

0.3.0:

- Proxy recordings in which the player changed servers are split into one replay per connection. Packets that arrive late during the change go to the connection they came from. If only some connections fail, the others are kept. Connections that ended before the game started are left out.
- Recordings in `chunks/<camera>/` can be converted by request.
- Requested replays are named after the recording's title instead of the recording's file name and request ID. Until a file is complete it has a hidden name.
- A recording that was not saved to its end is answered with `incomplete` instead of as a failure.

## Where the tables come from, and how to regenerate them

- blockStates.json for Bedrock 1.26.60 and blocksB2J.json for 1.26.30 from [PrismarineJS/minecraft-data](https://github.com/PrismarineJS/minecraft-data/tree/0472b895985a7be903a86dfd8ce814c1edb8d8d2). The latter is the version that dataPaths.json refers to for 1.26.60. The licence is in [NOTICE](NOTICE).
- They are checked against [Beous's earlier table of Java block states](https://github.com/liNoyn/Beous/blob/d4fe9782586bde0b9fabae1bbe4c536a89ce352c/converter/tools/data/java_blockstates_26_3.tsv.gz), and differences in names and states are corrected. The script checks the SHA-256 of the 3 input files.
- With Python 3.11 or later, `python tools/mappings.py blockStates.json blocksB2J.json java_blockstates_26_3.tsv.gz` regenerates data/blocks.bin, data/fluid.bin, data/variants.txt, data/redstone.bin, data/frames.txt and data/item_names.txt. States missing from the tables above and the rules for item names are in tools/repairs.py.
- Entity and item IDs come from the 26.3 registries. With the class path above, run `java -cp $cp tools/DumpEntities.java data/entities.txt data/items.txt`.
- With the same class path, `java -cp $cp tools/DumpSounds.java data` updates the light data of each block, the tables of sound effects and sound IDs, and the table of blocks that open and close, data/moving.txt. data/sound_events.txt, which maps the Bedrock sounds, is made with `python tools/sound_events.py`.
- With the same class path, `java -cp $cp tools/DumpBlockEntities.java data` updates the table of block entity types, data/block_entities.bin.
- Biome IDs are matched between [biome_id_map.json from BedrockData](https://github.com/pmmp/BedrockData/blob/bdb44a48fb6beffb6e9f6864f06d2232eb62b6a3/biome_id_map.json) and the Java registry printed by `java -cp $cp tools/CheckPackets.java --biomes` with the class path above. The list of paintings, data/paintings.txt, is written by the same tool with `--paintings data/paintings.txt`.
