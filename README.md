# METAL GEAR SOLID 2 COOP MOD

Experimental co-op mod for METAL GEAR SOLID 2 (Master Collection Vol.1, Steam, build with PE
timestamp 0x696EFC83). Work in progress; notes and findings live in coop-anything's
`games/metal-gear-solid-2/NOTES.md`.

## What is here
- `src/coop.cpp` -> `mgs2coop.asi`: the mod. Area/position logger, a second player (P2) spawned
  from player 1's chara options with the player globals swapped around it, a UDP link, lockstep
  (shared input, fixed per-tick clock, desync check), and diagnostics (`diag.shared`, traces).
  Configured by `plugins/mgs2coop_net.txt`; controlled through a coop-anything bridge server.
- `src/re_bridge.cpp` + `src/bot_io.cpp` -> `mgs2coop_re.asi`: read-only RE bridge (disassembly,
  xrefs, memory reads) plus bot input (raw-pad injection), screenshots and memory snapshots.
- `src/probe.cpp` -> `mgs2coop_probe.asi`: the first identity/decryption probe.
- `tools/`: Python clients and bots (`bot.py`, `goto_vr.py`, `goto_plant.py`, `p2.py`,
  `lockstep_test.py`, `plant_door_route.py`, trace comparison, RE helpers).

All addresses are for this one build; every hook checks the bytes it patches and refuses
otherwise.

## Build
Cross-compiled with MinGW-w64 (`cmake/mingw-w64-x86_64.cmake`); dependencies are expected at
pinned commits next to this folder (`../deps/safetyhook` v0.7.0, `../deps/zydis` v4.1.1) and the
coop-anything bridge headers at `../coop-anything/tools/bridge/include`.

    cmake -S . -B build -DCMAKE_TOOLCHAIN_FILE=cmake/mingw-w64-x86_64.cmake -G Ninja
    cmake --build build

The `.asi` files are loaded by Ultimate ASI Loader (as `wininet.dll`) from the game's `plugins/`.
