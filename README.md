# METAL GEAR SOLID 2 COOP MOD

Online co-op for **METAL GEAR SOLID 2: Sons of Liberty** in the **Master Collection
Vol.1 (Steam, PC)**. One player hosts (player 1), the other joins as **player 2**, a second
character in the same world. Both games run the same simulation in lockstep, so guards, bosses,
items and cutscenes play out identically on both PCs.

> **Stable release: v1.0.0.** Builds marked *Pre-release* on the Releases page are test builds with
> newer fixes that have had less play. Keep your saves backed up, and send both players' logs
> (`plugins/mgs2coop.log`) when something goes wrong.

- [Requirements](#requirements)
- [Install](#install)
- [Network](#network)
- [Playing](#playing)
- [Controls](#controls)
- [Features](#features)
- [Troubleshooting](#troubleshooting)
- [Known gaps](#known-gaps)
- [Building from source](#building-from-source)

## Requirements

- METAL GEAR SOLID 2 from the **Master Collection Vol.1 on Steam**, current version. The mod checks
  the game build and switches itself off if the game was updated and no longer matches.
- **[MGSHDFix](https://github.com/Lyall/MGSHDFix/releases) 5.0.4**: it brings the ASI loader the mod
  needs.
- **Both PCs must have the same game files.** Mods that change scripts, voices, cutscenes, stages
  or models (for example bugfix compilations or audio packs) make the two games play out
  differently. Texture-only mods are fine. The mod checks this when you connect (see
  [Troubleshooting](#troubleshooting)).
- **Linux / Steam Deck:** run the game with **GE-Proton** or **Proton-CachyOS**. Official Proton
  cannot play the game's voice files (WMA): dialogue is silent and co-op is more likely to go out
  of step. The mod warns "NO VOICE AUDIO: PROTON LACKS WMA" when it sees this.

## Install

1. Install MGSHDFix into the MGS2 game folder (the folder with `METAL GEAR SOLID2.exe`). It creates a
   `plugins` folder.
2. Download the latest release zip from the
   [Releases page](https://github.com/kippera/mgs2-coop/releases) (the newest one not marked
   *Pre-release* is the stable one).
3. Copy the files into the game's `plugins` folder:
   - the player who **hosts**: everything from `host/plugins/`;
   - the player who **joins**: everything from `guest/plugins/`.

   The two `mgs2coop.asi` files are identical; only the config differs.
4. **Both players need the same release.** A different build is refused when joining
   ("DIFFERENT MOD BUILD").

## Network

The host's game listens on **UDP port 47011**.

- **Join code:** the host's lobby shows a code like `K7QM-3XRA-9PLD`. It holds the host's address and
  port, so the guest needs nothing else. The page also shows the address itself, which works just as
  well.
- **Over the internet, with UPnP (automatic):** when the host picks HOST GAME, the mod asks the
  router to open UDP 47011, and the code is then for the host's **public IP**. Only the host does this.
- **Same network or VPN:** on the CODE line, left / right picks another of the host's addresses, and
  the line on the right says where that code works. A friend in the same house needs the one that says
  IN YOUR NETWORK.
- The code is not a password: whoever has it can work out the address. Send it to your friend only.
- **If UPnP fails** (the panel says so, or warns about CGNAT): forward UDP 47011 to the host's PC in
  the router and give your friend your public IP, **or** both players use a VPN such as **Tailscale**
  or ZeroTier and the guest joins with the code or address for that (no port forwarding needed).
- Both players need the same game language/region and the same confirm-button setting.

## Playing

Both players start the game and wait on the main menu.

| Who | Steps |
|---|---|
| Host | Pick **MULTIPLAYER** on the title menu (or press **F8** / **Select**) → **HOST GAME** → confirm on the **CODE** line copies it: send it to your friend |
| Guest | **MULTIPLAYER** → **JOIN GAME** → **PASTE CODE** (or **Ctrl + V**, or press Enter and type the code or the host's IP) → **CONNECT** (Steam Deck: Steam + X opens the keyboard) |
| Both | **NAME** row: Enter, type a name, Enter. It shows on your life bar and in chat |
| Guest | **P2 LOOK** row: pick one of 63 looks (soldiers, Snake, Solidus, Olga, Otacon, Fatman, Vamp, civilians...) or RANDOM |
| Host | **P1 LOOK** row: the same looks for player 1, or AREA DEFAULT (the game's own Snake / Raiden) |

When the host's panel shows **PLAYER 2 JOINED**, the host starts the game from the normal menu:

- **NEW GAME** or **LOAD GAME**: the guest's game follows by itself. Saving happens on the host only;
  the guest's own saves are never read or changed.
- **SPECIAL → BOSS SURVIVAL**: fight as Raiden or Snake; the guest follows into the same fight and
  gets each fight's weapons. Start a new lobby connection for each Boss Survival run.

The panel remembers mode, IP, port, name and look for next time (`plugins/mgs2coop_lobby.txt`).

## Controls

| Action | Keys |
|---|---|
| Open / close the co-op panel (main menu) | **F8** or **Select** |
| Move in the panel / lists | Arrows or d-pad (one step per press, hold to repeat) |
| Pick / back | Enter or confirm / Esc or cancel |
| Edit code, IP, port or name | Type (code and name: Enter first); **Backspace** deletes |
| Change player 2's look in game (player 2 only) | Hold **Select** + press **R1**, then d-pad and confirm |
| Change look by chat | `/LOOK` opens the list; `/LOOK sol` picks by label or name. Player 1 (host) uses this too: player 1's new look shows from the next area, CONTINUE or reload (`/LOOK area` goes back to the game's own) |
| Text chat | **T** (or the key shown when you first press it), **Enter** sends, **Esc** cancels. Up to 160 characters, wrapped over up to 4 lines, with a black outline. Works in cutscenes too; typing there skips nothing |
| Quick chat | Hold **R3** + d-pad: **up** FOLLOW ME, **right** OK, **down** WAIT, **left** HELP |
| Ping / need / countdown | Hold **R3** + **Square**: mark the guard or spot ahead (or under the crosshair) on both screens (keyboard: **G**); **Triangle**: tell your partner what you are low on; **Circle**: a shared 3, 2, 1, GO in the chat. Also `/PING`, `/NEED`, `/COUNT` |
| Session stats | `/STATS` in chat (again to hide), `/STATS ALL` for both screens |
| While you are down | You see your partner's screen; **R1** switches to your own view and back |
| Revive your partner | Stand next to them and **hold Triangle** (about 2.5 s) |
| Share supplies with your partner | Open the item menu (rations, bandages, medicine, pentazemin) or the weapon menu (ammo for any gun, grenades, claymores, C4, books), highlight it and press **Triangle**; it drops when the menu closes (the line under EQUIP says how much) |
| Stop a stuck "WAITING FOR..." screen | **F8** (keyboard) after 5 s, then rejoin |
| Rejoin after a drop / reload the host's save on both | **F8** or **L1 + R1 + Select** |
| Play a sound effect on both games | `/sound 53` (hex id) in chat |
| List the chat commands | `/help` in chat (shown on your screen only) |

## Features

- **Lockstep co-op:** both games run the same input every frame and constantly compare a
  fingerprint of the game state. If they ever drift, a short line at the top of both screens says
  how much: "OUT OF SYNC: GAMEPLAY DIFFERS (P1)" (or P2, GUARDS, BOSS, WORLD) when the game itself
  went apart, or a dim "VOICE / AUDIO OUT OF SYNC (GAMEPLAY OK)" / "MINOR DESYNC: RANDOM SEED
  (GAMEPLAY OK SO FAR)" when only speech, sound, script timers or the random seed differ (shown only
  if it lasts 30 s; short ones heal by themselves).
- **Player 2 everywhere player 1 can go:** doors (area exits wait for both players), lockers, boxes,
  ladders, railings, lifts, the Tanker's mash-Triangle hatches, story triggers and codec calls,
  pickups, weapons and items (each player has their own), quick equip, first-person aiming with mouse
  look for both. Player 2's coolant, D.MIC and book aim in first person like player 1's (the coolant
  sprays from the can, not from player 2's feet).
- **Enemies see both players:** guards, cameras, sensors and Cyphers go after whichever player is
  nearer. Hold-ups work on either player.
- **Bosses target both players:** Olga, Fatman, Harrier, Vamp, the RAYs and Solidus pick the nearer
  player when they start an attack, and never switch mid-attack.
- **Revive (Peace Walker style):** a player whose life hits 0 goes down instead of dying. The life
  bar shows a countdown ("DOWN 59.83", 60 s). The partner holds Triangle next to them to revive them
  with a quarter of their life, even from inside a cardboard box. Guards and bosses leave a downed player alone; each hit taken while
  down costs 10 s. Both players down, or the timer running out, is the normal game over. Falls,
  drowning and scripted deaths still kill at once.
- **Share supplies:** in the item menu (rations, bandages, medicine, pentazemin) or the weapon menu (ammo
  for every gun, grenades, chaff, stun grenades, claymores, C4, books, empty magazines), highlight it and
  press Triangle. Guns and gear need no sharing: when one of you finds them, both have them. The menu shows "△ - DROP 12" under EQUIP / WEAPON when the
  highlighted entry can be dropped. It drops when the menu closes: one ration, or a clip; with less than
  a clip left, half of what is left, rounded down. You can't take your own drop back until you have
  walked a step away.
- **Partner arrow:** an arrow with your partner's name and distance when they are out of view, far away or on
  another floor; amber while they are down.
- **Session stats:** a table for both players on MISSION FAILED, at the end of the session and with `/STATS`.
- **Elevators:** either player can press the call button and pick the floor in the Shell cores; the lift
  waits until both are in. Player 2 also falls through the loose panels of the Strut E-F bridge.
- **Players pass through each other;** running into your partner plays the game's own stumble.
- **Friendly kicks knock the partner down a short way** (about 1,000 units, away from the kicker)
  instead of launching them across the room, and a player who goes down from a bullet or another
  light hit falls with a short push instead of flying into a wall. The host's `ffknock` sets the
  length (default 128; `ffknock 0` falls in place).
- **63 looks for both players.** Player 2's changes at once, at any time in game; player 1's applies
  when player 1 is next built (a new area, CONTINUE, a reload) and only in story areas (not VR missions
  or Boss Survival). Hair, helmets and accessories (the ninja's helmet, Emma's hair and glasses,
  Solidus's eyepatch, the civilians' hair, the brown wig on the Tanker) come with the look. Pieces that
  belong to Snake's sneaking suit (the chest pouches, and the bandana) only show on Snake looks.
- **Both players in the cutscenes:** in the scenes the game draws itself, player 1 wears the look they
  picked, and player 2 is there too, a step behind, following player 1's moves a moment later. The
  pre-recorded videos are unchanged.
- **Looks in the codec and in the Plant's opening:** player 1's look shows in codec calls (soldiers and
  civilians too, with a still mouth). In the opening both players' looks wear the diving mask until Raiden
  takes his off.
- **First-person arms that match the look:** aiming in first person, player 2 sees their own look's
  sleeves and hands holding the gun, sized to the look. Looks that have a proper first-person arm set
  in the game (Snake's on the Tanker, Raiden's on the Plant) keep the game's own arms.
- **Per-player screens:** each player has their own camera, radar, HUD, pickup texts and effects, and
  their own first-person overlays (guard mask, diving goggles, scope, digital camera).
  Map pieces the stage shows or hides by where the player walks (the Deck-A Crew's Lounge floor
  when going down the stairs, the Strut E parcel room and Strut F floors) follow each player's own
  position on their own screen. The Strut C restroom mirrors show player 2's own reflection on player
  2's screen, in first person too.
- **Cutscene skips need both players:** a cutscene is skipped only when both players have pressed
  skip (Start or X). The first press shows "P1 WANTS TO SKIP (PRESS START)" on the other player's
  screen; when the second player presses, both games skip together. If the other player's game is
  gone (nothing heard from it for 5 seconds), player 1's skip goes through alone after 2 seconds.
- **Codec calls (experimental, off by default):** with `skipvote 3`, X or Circle from either player
  shows the next line on both games (at a Yes / No question it answers with player 1's cursor; the
  cancel button backs out); Triangle, Square and the D-pad stay player 1's. Lines can still be lost
  or skipped twice when both press at once, so the default `skipvote 1` leaves codec calls to player 1.
  `skipvote` (host's value): 1 cutscenes (default), 3 cutscenes and codec, 2 codec only, 0 off.
- **Chat** with names, quick chat with sounds.
- **Rumble per player:** a controller no longer vibrates for the other player's events. The Harrier's
  jet wash rumbles only on the PC of the player it hits; vibration that player 1's damage zones and
  zone traps (including scripted shakes they start) or player 1's own update start rumbles on player
  1's PC only. Player 2 still gets no damage-zone rumble of its own. Shared events (cutscenes,
  explosions, objects that rumble by themselves) still rumble on both. `rumble 0` brings back the old
  behaviour on that PC.
- **Low input lag:** player 2's input delay adapts to the connection (about 4 frames / 67 ms on a
  typical link).
- **First-person look prediction (player 2, off by default):** in first person, player 2's view,
  arms and gun turn with their input at once instead of waiting out the input delay. Only player 2's
  picture changes; the game itself still runs the input in step on both PCs. Turn it on with
  `fpvpredict 1` (see Troubleshooting → Settings).

## Troubleshooting

- **"GAME FILES DIFFER: ..."** on the panel: the two PCs have different gameplay files (scripts,
  voices, cutscenes, stages, models). Run Steam's **Verify integrity of game files** on both PCs and
  remove leftover mod files (a verify does not delete files a mod *added*). The log
  (`filecheck` lines) lists what differs. `filecheck 2` in the host's `mgs2coop_net.txt` refuses a
  mismatched player instead of warning.
- **"OUT OF SYNC"**: send both players' `plugins/mgs2coop.log`. "GAMEPLAY DIFFERS" means the two games really went apart;
  reloading the host's save on both (F8 from the co-op pause or after a drop) puts them back in
  step. A "GAMEPLAY OK" line is speech or sound only and can be played through.
- **No dialogue on Linux:** switch the game to GE-Proton or Proton-CachyOS (Steam → Properties →
  Compatibility).
- **Stuck on "WAITING FOR PLAYER 2 / THE HOST":** press F8 after 5 s to stop waiting; the other
  player can then rejoin.
- **Settings:** add a line to `plugins/mgs2coop_net.txt`, for example `revive 0`. "Host" settings are
  taken from the host for both games; "guest" settings change only player 2's own screen; the rest
  apply to the PC they are set on.

| Setting | Default | What it does |
|---|---|---|
| `upnp 0` | 1 | Don't ask the router to open UDP 47011 (only the host's matters) |
| `revive 0` (host) | 1 | No revive: a player at life 0 dies as in the normal game |
| `revivebox 0` (host) | 1 | A player in a cardboard box can't revive |
| `itemdrop 0` (host) | 1 | Nothing can be dropped from the menus |
| `quickacts 0` (host) | 1 | No ping, need and countdown buttons |
| `partnerarrow N` | 1 | Arrow to your partner: 0 off, 1 out of view, far or down, 2 always |
| `downview 0` | 1 | Your own view while you are down, not your partner's |
| `stats 0` | 1 | No session stats |
| `bump 0` (host) | 2 | Players block each other instead of passing through |
| `ffknock N` (host) | 128 | How far a kicked or downed player is pushed; `0` falls in place |
| `skipvote N` (host) | 1 | 1 cutscenes need both players, 3 cutscenes and codec, 2 codec only, 0 player 1 skips alone |
| `clockpin 0` (host) | 1 | Stage scripts read each PC's own play clock between areas (the Tanker hold's speech order can then differ) |
| `spawnfloor 0` (host) | 1 | Don't move player 2 up to player 1's floor when it spawns far below |
| `p2fpeye 0` (host) | 1 | Player 2's coolant, D.MIC and book aim from the body (the coolant sprays from the feet) |
| `rumble 0` | 1 | This PC's controller rumbles for both players' events again |
| `fpvarms 0` (guest) | 1 | The game's own first-person arms for every look |
| `fpvpredict 1` (guest) | 0 | First-person look prediction on |
| `p2parts 0` (guest) | 1 | Position-switched map pieces (Deck-A lounge floor) follow player 1's walk |
| `p2conn 0` (guest) | 1 | Rooms joined to player 2's room (Strut E parcel room, Strut F) follow player 1's doors |
| `mirrorscreens 0` (guest) | 1 | Strut C mirrors drawn from player 1's view |
| `mirrorbody 0` (guest) | 1 | Player 2's body hidden in the mirrors in first person |
| `chatoutline 0` | 1 | Chat lines without the black outline |
| `desyncshow N` | 10 | Ticks (60 a second) a gameplay difference lasts before "GAMEPLAY DIFFERS" shows |
| `desyncquiet N` | 1800 | Ticks a voice / audio / minor difference lasts before its dim line shows; `0` never |
| `filecheck 2` (host) | 1 | Refuse a player whose game files differ instead of warning |

## Known gaps

- Alerts ("!" and the alert phase) are still driven by player 1.
- First-person look arms: Hostage (Woman 1) shows the game's arms (its own do not draw yet); up close
  some sleeves look blocky.
- Player 2's camera could stay on a short scripted shot (for example a Tanker locker's poster shot)
  until the area changed. A safeguard now switches it back; tell us if it still sticks.
- Some features are built but not yet tested by hand: player 2 on ladders and railings, player 2
  sliding down the poles in the Tanker's Hold No. 3, the elevators, the Shell 2 Core electrified
  floor for player 2. (Player 2 setting off Semtex beams is confirmed in play.)
- The Tanker hold's Commandant rooms can slow both games down when one PC is slower: co-op runs at
  the slower PC's pace there.
- `clockpin` does not cover the first area after a NEW GAME: stage scripts there can still read each
  PC's own play-time clock. Loaded games and the time between later areas are covered.

## Building from source

The mod targets this one game build (PE timestamp `0x696EFC83`); every hook checks the bytes it
patches and refuses otherwise.

- `src/coop.cpp` → `mgs2coop.asi`: the mod.
- `src/re_bridge.cpp` + `src/bot_io.cpp` → `mgs2coop_re.asi`: a read-only reverse-engineering
  bridge and bot input, used for testing.
- `src/probe.cpp` → `mgs2coop_probe.asi`: the first identity probe.
- `tools/`: Python test clients and bots that drive two local copies of the game.

Cross-compiled with MinGW-w64 (`cmake/mingw-w64-x86_64.cmake`). Dependencies are expected at pinned
commits next to this folder (`../deps/safetyhook` v0.7.0, `../deps/zydis` v4.1.1) and the
[coop-anything](https://github.com/cranebeaker/coop-anything) bridge headers at
`../coop-anything/tools/bridge/include`.

    cmake -S . -B build -DCMAKE_TOOLCHAIN_FILE=cmake/mingw-w64-x86_64.cmake -DCMAKE_BUILD_TYPE=Release -G Ninja
    cmake --build build

Stable releases are built with `-DMGS2COOP_STABLE=ON`, which leaves out the test-only `/warp` chat
command.

The `.asi` files are loaded from the game's `plugins/` folder by the Ultimate ASI Loader that
MGSHDFix installs.

Research notes live in coop-anything's `games/metal-gear-solid-2/`.
