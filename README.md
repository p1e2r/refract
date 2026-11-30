# Refract

Refract is a clean-room, open-source (MIT) C++20 engine reimplementation that plays Portal 2 maps. It contains **no Valve code and no Valve assets**. You must own Portal 2 on Steam and provide the game files yourself; Refract imports them at runtime and never bundles or redistributes them.

## Using it

1. Find your install: Steam > Portal 2 > Manage > Browse local files (works on macOS and Windows installs).
2. Either zip the whole `Portal 2` folder, or just remember where the folder is.
3. Launch Refract, click **Import**, and pick the zip (or the folder).
4. Pick a map and press **Play**.

Import notes:
- Zips of 10-15 GB (zip64) are fine. Refract finds the install root inside the zip automatically and ignores `__MACOSX/` junk.
- Only game content (`portal2`, `portal2_dlc*`, `update`, `platform`) is extracted. Executables and libraries (`.exe`, `.dll`, `.dylib`, `.so`, `.app`, `bin/`) are never copied.
- Zip imports are copied to Refract's data folder, so make sure you have enough free disk space. Pointing at a folder uses it in place with no copy.

## Controls

| Key | Action |
| --- | --- |
| W A S D | Move |
| Mouse | Look |
| Space | Jump |
| Ctrl | Crouch |
| Left mouse | Blue portal |
| Right mouse | Orange portal |
| E | Use (M3) |
| Q | Ping: puts a marker where you are looking, visible to your co-op partner |
| Esc | Menu |
| F1 | Toggle noclip |
| F2 | Debug overlay |
| F3 | Copy `setpos …;setang …` for the real game's console (for side-by-side comparisons) |
| F6 / F9 | Quick save / quick load |
| ` (backtick) | Console: `setpos`, `setpos_exact`, `setang`, `getpos`, `map`, `noclip`, `save`, `load`, `script <squirrel code>`, `script_execute <file>` |

## Requirements

- **GPU:** Vulkan 1.1 (Windows/Linux driver; on macOS the bundled MoltenVK, macOS 11+, Apple Silicon or Intel). If Vulkan is not available Refract falls back to **OpenGL 4.1** automatically (or force it with `--renderer gl`).
- **Linux runtime:** the Vulkan loader (`libvulkan1`) plus your GPU's Vulkan driver (Mesa `mesa-vulkan-drivers`, NVIDIA, ...).
- **Windows runtime:** `vulkan-1.dll`, installed with any current GPU driver.

## Building

Dependencies (SDL3, miniz, Dear ImGui, Jolt, Squirrel, Vulkan-Headers, volk, VulkanMemoryAllocator and glslang) are fetched automatically by CMake. No Vulkan SDK is needed: shaders (GLSL 450 in `src/render/shaders/`) are compiled to SPIR-V at build time by the fetched glslang and embedded in the binary, and the Vulkan library is loaded at runtime. Requires CMake 3.24+ and a C++20 compiler.

- **Linux:** install X11/GL dev packages first, e.g. on Debian/Ubuntu:
  `sudo apt install build-essential cmake ninja-build libgl1-mesa-dev libx11-dev libxext-dev libxrandr-dev libxcursor-dev libxi-dev libxss-dev libwayland-dev libxkbcommon-dev libegl1-mesa-dev libpulse-dev libasound2-dev`
  then `./build.sh`
- **macOS:** install Xcode command line tools and CMake, then `./build.sh`. This builds `build/Refract.app` (high-DPI). For Vulkan, MoltenVK is copied into the app: either `brew install molten-vk` (found automatically) or download `MoltenVK-macos.tar` from the [MoltenVK releases](https://github.com/KhronosGroup/MoltenVK/releases) and pass `-DREFRACT_MOLTENVK=/path/to/libMoltenVK.dylib`. Optionally add `-DREFRACT_VULKAN_LOADER=/path/to/libvulkan.1.dylib` to bundle the Vulkan loader too (needed for validation layers). For a universal app add `-DCMAKE_OSX_ARCHITECTURES="arm64;x86_64"`.
- **Windows:** install Visual Studio (MSVC) and CMake, then run `build.bat`

Or manually: `cmake -B build -DCMAKE_BUILD_TYPE=Release && cmake --build build --config Release`.
Binaries are also built by CI for each push (see Actions artifacts: Linux binary, Windows `.exe`, universal macOS `Refract.app` with MoltenVK) and attached to tagged releases.

macOS app layout: `Refract.app/Contents/Frameworks/libMoltenVK.dylib` (+ optional `libvulkan.1.dylib`) and `Contents/Resources/vulkan/icd.d/MoltenVK_icd.json`. At startup Refract points SDL at the bundled loader (or straight at MoltenVK) and sets `VK_ICD_FILENAMES`/`VK_DRIVER_FILES` to the bundled ICD unless you already set them. The same files placed next to a plain `refract` binary work too.

## Command line

- `--import <zip-or-folder>` — import game files without the UI
- `--root <install-root>` — use an install folder directly for this run
- `--map <name>` — skip the launcher and load a map, e.g. `--map sp_a1_intro1`
- `--renderer vulkan|gl` — pick the renderer (default `vulkan`, with automatic OpenGL fallback); the `REFRACT_RENDERER` environment variable does the same
- `--vk-validate` — enable the Khronos validation layer when installed (errors are logged and counted)
- `--size <w> <h>` — initial window size
- `--host [port]` / `--connect <addr[:port]>` — co-op: host on UDP `port` (default 27100) once a map is loaded, or join a host (see [Co-op](#co-op)); `--relay <host[:port]> --code <code>` meets through a relay instead
- `--norender` — skip drawing (scripted/CI runs; the simulation, audio logic and networking run normally)
- `--netsim <latency_ms>,<jitter_ms>,<loss_pct>` — simulate a bad network on everything this instance receives (per direction, so the round trip is twice the latency)
- `--script <file>` — run a scripted test (`map`, `pos`, `ang`, `wait`, `fwd`, `shoot blue|orange`, `shot file.png`, `print`, `quit`)

## Sound

Refract plays the sounds from your own install: WAV (PCM, Microsoft/IMA ADPCM, loop points) and MP3, soundscripts (`scripts/game_sounds_manifest.txt`), soundscapes, `ambient_generic` and 3D positional sound. Volumes (master / music / voice / effects) are in Settings. Gameplay events (buttons, doors, cubes, portals, portal gun, landing) are mapped to soundscript names in one table (`src/audio/default_sounds.cpp`); to change one without rebuilding, put lines like `floor_button_down Some.SoundName,Other.Name` in `default_sounds.txt` in the data folder. `REFRACT_NO_AUDIO=1` disables the output device, `REFRACT_AUDIO_LOG=1` logs every sound that starts.

## Map scripts (VScript)

Map scripts run on an embedded Squirrel 3.2 VM, loaded from `scripts/vscripts/` in your own install: `mapspawn.nut` and (if present) `maps/<map>.nut` at map load, entity `vscripts` / `thinkfunction` keys, `logic_script` (`EntityGroup` from `Group00`..`Group15`), and the `RunScriptFile` / `RunScriptCode` / `CallScriptFunction` inputs. The script API (`printl`, `EntFire`, `Entities.FindByName`, entity handle methods, `Vector`, ...) is a clean-room reimplementation from the publicly documented names (`src/script/`). Script errors are logged with file:line and never stop the game. Console: `script <code>`, `script_execute <file>`; test scripts: `vscript <code>`.

## Model animation

`.mdl` sequences, animation descs (inline and external `.ani` blocks, sections, RLE tracks, raw/packed rotations and positions), blend grids with pose parameters, delta sequences and `$includemodel` animations are decoded in `src/formats/mdl_anim.*` and skinned on the GPU (up to 3 weights per vertex, 128 bones; static props keep the unskinned fast path). Chamber doors play `open`/`close`, floor buttons `down`/`up` (or a sequence whose label contains the word), `prop_dynamic` honours `DefaultAnim`, `body` and the `SetAnimation` / `SetDefaultAnimation` / `SetBodyGroup` inputs. Test script command: `prop <model> x y z pitch yaw roll [seq=<name|index>] [cycle=0..1] [body=N] [pp=<pose param>] [skin=N]`.

## Gels and turrets

Maps with `paintinmap 1` in worldspawn (or `REFRACT_PAINT=1`) get paint maps: a paint atlas that parallels the lightmap atlas holds repulsion (blue), propulsion (orange) and conversion (white) gel; cleansing gel and water wash it off. `info_paint_sprayer` (`paint_type`, `blobs_per_second`, `min_speed`/`max_speed`, `blob_spread_radius`/`blob_spread_angle`, `maxblobcount`, inputs `Start`/`Stop`/`StartPaint`/`StopPaint`/`ChangePaintType`) emits blobs that fall, fly through linked portals, splat on walls, floors and cubes, and are cleansed by water volumes and fizzlers. Repulsion bounces the player off floors and walls (crouch to stay put), propulsion gives low friction and a high top speed, conversion makes any drawn surface (even `%noportal` ones) take a portal. Cubes get per-body friction and restitution from the gel they touch. The gel look is a glossy layer drawn over the painted faces (`src/render/paint.*`); the game's own noise texture is used when one of the names in `PaintLookTable` (`src/render/paint.cpp`) exists in your files. Tuning numbers: `PaintTuning` in `src/game/paint/paint.h`.

`npc_portal_turret_floor` turrets (`src/game/turrets`) scan, deploy and shoot when the player is inside their forward cone with line of sight (bullets hurt through `Game::damagePlayer`, health is shared with the laser damage; at 0 the player respawns at the map start). A turret that is knocked over stops firing, fires `OnTipped`, then shuts down (`OnDeath`). Turrets can be carried (`OnPhysGunPickup`) and are dissolved by fizzlers. Test script commands: `gel stats|resetstats|splat <type> x y z nx ny nz [r]|query ...|sprayer <name> start|stop|turret <name> [tip]|vel x y z|hurt n|clear`. Test map: `tools/make_test_gels.py FIXTUREDIR` (`rf_test_gels`).

## Co-op

Two players, one chamber: one of you hosts, the other joins. **Refract talks to Refract only** (it has nothing to do with Steam or the real game's networking), and **both players need their own copy of the game files** - nothing is sent but game state, never assets.

- **Host:** load a map, then open the menu's **CO-OP** panel and press Host (or console `host [port]`, or start with `--host 27100`). Forward UDP 27100 on your router, or use a relay (below).
- **Join:** menu **CO-OP** panel, or console `connect <address[:port]>`, or `--connect 203.0.113.7:27100`. The client loads the same map from **its own** files. Before loading, both sides hash their own `maps/<name>.bsp`; if the files differ you get a clear message ("Map mismatch: your maps/... is not the host's file ... Both players need the same Portal 2 files") and the host keeps waiting.
- `disconnect` leaves a session. `net_status` prints connection stats, `ping` (or **Q**) drops a marker, `net_predict 0|1` turns client prediction off or on (to see what lag looks like without it), `net_sim <latency_ms> <jitter_ms> <loss_pct>` simulates a bad link.
- A small line in the corner of the HUD shows connection state and round-trip time.
- Each player has their own portal pair (4 portals in the world). Defaults are blue/orange for the host and purple/green for the partner. If your game files define co-op portal colours they are not read automatically; put `slot r g b` lines (slot 0-3, components 0-1) in `coop_colors.txt` in the data folder to change them.
- The partner is drawn with the co-op robot models from your own files (`models/player/ballbot`, `eggbot`) when they can be loaded, otherwise as a coloured capsule. Spawns come from the map's `info_coop_spawn` entities (player 1 / 2), else beside the single-player start.

**How it works.** The host runs the game and is authoritative (listen server); the client runs the same map locally for rendering and prediction. Transport is ENet (UDP) with two channels: *reliable* (handshake, map load, portal shots and results, pings, kick reasons) and *unreliable sequenced* (inputs and snapshots). The client sends one input command per 120 Hz tick (buttons + quantised view angles, sequence numbers, several redundant recent commands in every packet). The host replies with 60 Hz snapshots of both players, the four portals, dynamic objects, doors/buttons and gun pickups, **delta-compressed against the last snapshot the client acknowledged** (about 40 bytes per snapshot while walking around; a full one is sent when the baseline is too old). Both sides use the same movement code: the client **predicts** its own movement immediately and, when a snapshot arrives, re-applies its unacknowledged commands on the authoritative state; any difference is smoothed away over ~80 ms (a snap only when it is more than 48 units). The partner and objects are **interpolated** about 100 ms behind. Portal shots are shown immediately (provisional) and sent to the host, which validates them (position and line of sight) and replies with the real portal; a refused shot is rolled back. An object you carry follows your own view for you.

**Relay (optional, for players who cannot forward a port).** `tools/refract-relay` is a tiny standalone relay that pairs a host and a client by a short code and forwards their packets untouched (no game logic, no accounts). Run it on any machine with a public UDP port:

```
docker build -t refract-relay tools/refract-relay && docker run -d --restart unless-stopped -p 27101:27101/udp refract-relay
```

(or build it without Docker: `cmake -S tools/refract-relay -B build-relay && cmake --build build-relay`, then `refract-relay --port 27101`). Host with `host_relay relay.example.org:27101 SHORTCODE` (or `--host --relay relay.example.org --code SHORTCODE`), join with `connect_relay relay.example.org:27101 SHORTCODE` (or `--relay relay.example.org --code SHORTCODE`), or use the relay fields of the CO-OP panel.

**Testing it.** `tests/test_net.cpp` (codecs, snapshot deltas under loss, map hash, ENet loopback and the latency/loss simulator) runs with `ctest`. `tests/net/run_net_tests.py <refract> [--relay <refract-relay>]` starts a host and a client headless on the synthetic test install and checks that both sides agree (positions, portals, a cube carried by the client and dropped on the button opens the door on both sides, a refused portal shot is rolled back, a different map file is refused) with `--netsim 75,10,5` (75 ms +-10 ms each way, 5% loss each way) on both ends. Script commands for such tests: `host`, `connect`, `netwait connected|failed|disconnected [ms]`, `netsync <tag> [ms]`, `netprint`, `netstat`, `netsim`, `netpredict`, `rpos`, `hold <keys> <ticks>`, `canfire`, `ping`.

## Checking your game files

`refract --check` (or **Check game files** in the launcher) loads every map and everything it references through all of Refract's parsers without rendering, and writes a summary of anything that failed to `refract.log` in the data folder (**Open data folder** in the launcher). If you hit problems, that log is the most useful thing to send. `refract --check sp_a1_intro1,sp_a2_laser_intro` checks just those maps.

## Sharing a test pack

To help debug a specific map without sending a whole install, export just the files it uses from your own install:

```
refract --export-pack pack.zip sp_a1_intro1,sp_a2_laser_intro
```

The pack contains the maps plus the materials, textures, models, sounds, particles and UI data they reference. Keep it private: it is your copy of the game's files. Add `--no-ui` / `--no-sounds` to make it smaller, or `--root "<Portal 2 folder>"` to read from a folder instead of the imported data.

## Testing without the game

`tools/make_test_install.py OUTDIR` builds a tiny **synthetic** install (original procedural textures, a test chamber BSP, VPKs) and a zip of it, so the importer, parsers, renderer and portals can be tested in CI without any Valve files. Unit tests: `cmake -B build -DREFRACT_TESTS=ON && cmake --build build && ctest --test-dir build`.

## Status / roadmap

- **M1 - World rendering and movement** (BSP v21, lightmaps, displacements, VMT/VTF materials; movement and collision): *in progress — this release*
- **M2 - Portals** (placement, recursive rendering, teleport with momentum): *in progress — this release*
- **M3 - Props and interaction:** static props (MDL/VVD/VTX), entity I/O (triggers, buttons, doors, cubes), physics
- **M4 - Audio and scripting:** sound and soundscripts, VScript (Squirrel), choreographed scenes/dialog, particles
- **M5 - Co-op:** listen-server co-op over ENet with client prediction, delta snapshots, validated portal shots and an optional relay (see [Co-op](#co-op))

What works now: zip/folder import, VPK + loose + BSP-pakfile filesystem, BSP v21 world geometry with HDR lightmaps, displacements with blend textures, brush entities, VMT (incl. Patch) / VTF (DXT1/3/5 + uncompressed) materials, translucency, Source-style movement (accel, friction, air control, step-up, crouch), brush collision, portal placement with fitting + no-portal surfaces, recursive stencil portal rendering, teleporting with momentum (flings).

Not yet: props/models (so doors, buttons, cubes and many details are missing), overlays/decals, skybox, entity logic, sound, VScript, water shader, PVS culling.

## Disclaimer

Refract is not affiliated with or endorsed by Valve. Portal is a trademark of Valve Corporation. All game content belongs to its respective owners.

## License

MIT, see [LICENSE](LICENSE).
