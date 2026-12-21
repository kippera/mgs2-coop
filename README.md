# METAL GEAR SOLID 2 COOP MOD

Experimental online co-op for **METAL GEAR SOLID 2: Sons of Liberty** in the **Master Collection
Vol.1 (Steam, PC)**. One player hosts (player 1), the other joins as **player 2**, a second
character in the same world. Both games run the same simulation in lockstep, so guards, bosses,
items and cutscenes play out identically on both PCs.

> **Test build.** Expect bugs, keep your saves backed up, and send both players' logs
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
   [Releases page](https://github.com/kippera/mgs2-coop/releases).
3. Copy the files into the game's `plugins` folder:
   - the player who **hosts**: everything from `host/plugins/`;
   - the player who **joins**: everything from `guest/plugins/`.

   The two `mgs2coop.asi` files are identical; only the config differs.
4. **Both players need the same release.** A different build is refused when joining
   ("DIFFERENT MOD BUILD").

## Network

The host's game listens on **UDP port 47011**.

- **Same network:** the guest joins the host's local IP (e.g. `192.168.x.x`).
- **Over the internet, with UPnP (automatic):** when the host picks HOST GAME, the mod asks the
  router to open UDP 47011 and shows the host's **public IP** on the co-op panel. Give that address
  to your friend. Only the host does this.
- **If UPnP fails** (the panel says so, or warns about CGNAT): forward UDP 47011 to the host's PC in
  the router, **or** both players use a VPN such as **Tailscale** or ZeroTier and the guest joins the
  host's VPN address (no port forwarding needed).
- Both players need the same game language/region and the same confirm-button setting.

## Playing

Both players start the game and wait on the main menu.

| Who | Steps |
|---|---|
| Host | Press **F8** (or **Select**) → MODE: **HOST** → **HOST GAME** |
| Guest | Press **F8** (or **Select**) → MODE: **JOIN** → type the host's IP → **JOIN GAME** (Steam Deck: Steam + X opens the keyboard) |
| Both | **NAME** row: Enter, type a name, Enter. It shows on your life bar and in chat |
| Guest | **P2 LOOK** row: pick one of 63 looks (soldiers, Snake, Solidus, Olga, Otacon, Fatman, Vamp, civilians...) or RANDOM |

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
| Edit IP, port or name | Type; **Backspace** deletes |
| Change player 2's look in game (player 2 only) | Hold **Select** + press **R1**, then d-pad and confirm |
| Change look by chat | `/LOOK` opens the list; `/LOOK sol` picks by label or name |
| Text chat | **T** (or the key shown when you first press it), **Enter** sends, **Esc** cancels. Up to 160 characters, wrapped over up to 4 lines, with a black outline. Works in cutscenes too; typing there skips nothing |
| Quick chat | Hold **R3** + d-pad: **up** FOLLOW ME, **right** OK, **down** WAIT, **left** HELP |
| Revive your partner | Stand next to them and **hold Triangle** (about 2.5 s) |
| Drop a ration or ammo for your partner | Open the item menu (rations) or the weapon menu (SOCOM, RGB6, AKS-74u, M4), highlight it and press **Triangle**; it drops when the menu closes (one ration, or up to a clip) |
| Stop a stuck "WAITING FOR..." screen | **F8** (keyboard) after 5 s, then rejoin |
| Rejoin after a drop / reload the host's save on both | **F8** or **L1 + R1 + Select** |
| Play a sound effect on both games | `/sound 53` (hex id) in chat |
| Test only (host): move both players to an area | `/warp w12b` in chat (unreliable) |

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
  with a quarter of their life. Guards and bosses leave a downed player alone; each hit taken while
  down costs 10 s. Both players down, or the timer running out, is the normal game over. Falls,
  drowning and scripted deaths still kill at once.
- **Players pass through each other;** running into your partner plays the game's own stumble.
- **Friendly kicks knock the partner down a short way** (about 1,000 units, away from the kicker)
  instead of launching them across the room, and a player who goes down from a bullet or another
  light hit falls with a short push instead of flying into a wall. The host's `ffknock` sets the
  length (default 128; `ffknock 0` falls in place).
- **63 player 2 looks**, changeable at any time in game. Pieces that belong to Snake's sneaking suit
  (the chest pouches, and on player 1's look the bandana) only show on Snake looks.
- **First-person arms that match the look:** aiming in first person, player 2 sees their own look's
  sleeves and hands holding the gun, sized to the look. Looks that have a proper first-person arm set
  in the game (Snake's on the Tanker, Raiden's on the Plant) keep the game's own arms.
- **Per-player screens:** each player has their own camera, radar, HUD, pickup texts and effects.
  Map pieces the stage shows or hides by where the player walks (the Deck-A Crew's Lounge floor
  when going down the stairs) follow each player's own position on their own screen. The Strut C
  restroom mirrors show player 2's own reflection on player 2's screen.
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
- **"OUT OF SYNC"**: send both players' `plugins/mgs2coop.log` (and any `ffdump_*.bin` /
  `mgs2coop_olga_e*.bin` files). "GAMEPLAY DIFFERS" means the two games really went apart;
  reloading the host's save on both (F8 from the co-op pause or after a drop) puts them back in
  step. A "GAMEPLAY OK" line is speech or sound only and can be played through.
- **No dialogue on Linux:** switch the game to GE-Proton or Proton-CachyOS (Steam → Properties →
  Compatibility).
- **Stuck on "WAITING FOR PLAYER 2 / THE HOST":** press F8 after 5 s to stop waiting; the other
  player can then rejoin.
- **Settings** (in `plugins/mgs2coop_net.txt`, one per line): `upnp 0` turns UPnP off;
  `revive 0` turns revive off; `bump 0` makes players block each other again; `ffknock 0` (host)
  makes a kicked or downed player fall in place; `fpvarms 0` (guest)
  goes back to the game's own first-person arms for every look; `fpvpredict 1` (guest) turns the
  first-person look prediction on (off by default); `rumble 0` makes this PC's controller rumble for
  both players' events again; `p2parts 0` (guest) shows the map pieces the stage switches by
  position (such as the Deck-A lounge floor) as player 1's walk left them again; `p2fpeye 0` (host)
  goes back to player 2's coolant, D.MIC and book aiming from the body (the coolant sprays from
  player 2's feet); `mirrorscreens 0` (guest) draws the Strut C restroom mirrors from player 1's
  view again; `desyncshow N` shows "GAMEPLAY DIFFERS" once it lasts N ticks (60 a second, default
  10); `desyncquiet N` shows a voice / audio / minor difference once it lasts N ticks (default 1800 =
  30 s, `0` never); `clockpin 0` (the host's setting counts for both) lets stage scripts read each
  PC's own play-time clock between areas again (with it on, the default, both PCs pick the same
  order for the Tanker hold's speech); `skipvote 0` (host) lets player 1 skip cutscenes alone again;
  `itemdrop 0` (host) turns the menu drops off; `revivebox 0` (host) stops a player in a cardboard box
  from reviving; `spawnfloor 0` (host) stops moving player 2 back up to player 1's floor when it
  spawns far below (the Strut A roof after the elevator); `mirrorbody 0` (guest) hides player 2's
  body in the mirrors in first person again; `p2conn 0` (guest) draws the rooms joined to player 2's
  room (Strut E parcel room, Strut F floors) as player 1's opened them again.

## Known gaps

- Alerts ("!" and the alert phase) are still driven by player 1.
- First-person look arms: Hostage (Woman 1) shows the game's arms (its own do not draw yet); up close
  some sleeves look blocky.
- Player 2's camera could stay on a short scripted shot (for example a Tanker locker's poster shot)
  until the area changed. A safeguard now switches it back; tell us if it still sticks.
- Some features are built but not yet tested by hand: player 2 on ladders and railings, player 2
  sliding down the poles in the Tanker's Hold No. 3, the elevators, the Shell 2 Core electrified
  floor for player 2. (Player 2 setting off Semtex beams is confirmed in play.)
- `/warp` is a test command and unreliable.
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

The `.asi` files are loaded from the game's `plugins/` folder by the Ultimate ASI Loader that
MGSHDFix installs.

Research notes live in coop-anything's `games/metal-gear-solid-2/`.
