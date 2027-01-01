# METAL GEAR SOLID 2: SYNCHRONY

*Tandem Espionage Action.* Two players. One simulation.

**Synchrony** is an online co-op mod for **METAL GEAR SOLID 2: Sons of Liberty** in the **Master Collection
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
- [Versus](#versus)
- [Controls](#controls)
- [Features](#features)
- [Troubleshooting](#troubleshooting)
- [Known gaps](#known-gaps)
- [Building from source](#building-from-source)

## Requirements

- METAL GEAR SOLID 2 from the **Master Collection Vol.1 on Steam**, current version. The mod checks
  the game build and switches itself off if the game was updated and no longer matches.
- **An ASI loader**, the small file that makes the game load mods. Either one of these brings it:
  - **[MGSHDFix](https://github.com/Lyall/MGSHDFix/releases) 5.0.4** (recommended): also fixes and improves the
    game itself. Synchrony has been played the most with it.
  - **[Ultimate ASI Loader](https://github.com/ThirteenAG/Ultimate-ASI-Loader/releases)**: the loader alone.

  **Both players have to make the same choice.** MGSHDFix changes the game itself too, and with it on one PC only
  the two games go out of step, so the mod refuses to connect then. With MGSHDFix, use the same version and leave
  its fixes set the same on both PCs.
- **Both PCs must have the same game files.** Mods that change scripts, voices, cutscenes, stages
  or models (for example bugfix compilations or audio packs) make the two games play out
  differently. Texture-only mods are fine. The mod checks this when you connect (see
  [Troubleshooting](#troubleshooting)).
- **Linux / Steam Deck:** run the game with **GE-Proton** or **Proton-CachyOS**. Official Proton
  cannot play the game's voice files (WMA): dialogue is silent and co-op is more likely to go out
  of step. The mod warns "NO VOICE AUDIO: PROTON LACKS WMA" when it sees this.

## Install

The game folder is the one with `METAL GEAR SOLID2.exe` (Steam: right-click the game → Manage → Browse local files).

**1. Get the ASI loader, one way or the other**

- **With MGSHDFix:** unpack [MGSHDFix](https://github.com/Lyall/MGSHDFix/releases) 5.0.4 into the game folder. It
  brings the loader and a `plugins` folder.
- **Without MGSHDFix:** download
  [wininet-x64.zip](https://github.com/ThirteenAG/Ultimate-ASI-Loader/releases/download/x64-latest/wininet-x64.zip)
  from [Ultimate ASI Loader](https://github.com/ThirteenAG/Ultimate-ASI-Loader/releases), put its `wininet.dll` into the
  game folder, and make a folder named `plugins` there.

**2. Add Synchrony**

- Download the latest zip from the [Releases page](https://github.com/kippera/mgs2-coop/releases) (the newest one not
  marked *Pre-release* is the stable one).
- Copy `plugins/mgs2coop.asi` from it into the game's `plugins` folder. It is the same file for both players, and
  either of you can host.

**3. Linux and Steam Deck only**

- Set the game's launch options in Steam to `WINEDLLOVERRIDES="wininet,winhttp=n,b" %command%`, or the loader is ignored.

**Both players need the same release** of Synchrony. A different build is refused when joining ("DIFFERENT MOD
BUILD"). To update, replace the file; a `mgs2coop_net.txt` you already have can stay.

## Network

The host's game listens on **UDP port 47011**.

- **Steam invite:** if you are friends on Steam, the host picks **INVITE FRIEND** in the lobby. Accepting the
  invite joins the game by itself. The Steam overlay has to be on for the host. The two games still connect
  directly to each other, so the port notes below apply here too.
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
- **If the port is open but your friend gets no answer:** Windows Firewall on the host's PC is probably blocking
  the game. In the Start menu, search for **Allow an app through Windows Firewall** and tick Private and Public for
  METAL GEAR SOLID 2. The lobby says so when Windows blocks it. Other antivirus programs can do the same. Or let
  the other player host.
- A code marked **ONLY IN YOUR HOME** does not work over the internet: the router did not open the port.
- Both players need the same game language/region and the same confirm-button setting.

## Playing

Both players start the game and wait on the main menu.

| Who | Steps |
|---|---|
| Host | Pick **MULTIPLAYER** on the title menu (or press **F8** / **Select**) → **HOST GAME** → **INVITE FRIEND** for a Steam friend, or confirm on the **CODE** line to copy the code and send it |
| Guest | Accept the Steam invite, or **MULTIPLAYER** → **JOIN GAME** → **PASTE CODE** (or **Ctrl + V**, or press Enter and type the code or the host's IP) → **CONNECT** (Steam Deck: Steam + X opens the keyboard) |
| Both | **CHAT** row: talk while you are in the lobby (or press **T** on any line) |
| Both | **NAME** row: Enter, type a name, Enter. It shows on your life bar and in chat |
| Guest | **P2 LOOK** row: pick one of 63 looks (soldiers, Snake, Solidus, Olga, Otacon, Fatman, Vamp, civilians...) or RANDOM |
| Host | **P1 LOOK** row: the same looks for player 1, or AREA DEFAULT (the game's own Snake / Raiden) |

When player 2 has joined, the host starts from the lobby:

- **NEW GAME** or **LOAD GAME**: the guest's game follows by itself. Saving happens on the host only;
  the guest's own saves are never read or changed.
- **BOSS SURVIVAL**: fight as Raiden or Snake; the guest follows into the same fight and gets each
  fight's weapons.
- **VERSUS**: see [below](#versus).

To play another save, the host types `/LOBBY` in chat: both of you go back to the lobby, still connected.

The panel remembers mode, IP, port, name and look for next time (`plugins/mgs2coop_lobby.txt`).

## Versus

Play against each other instead. In the lobby the host picks:

- **Arena:** 11 of them, from the VR rooms, the Tanker, the Big Shell, Arsenal Gear and Federal Hall.
- **Weapon:** SOCOM, M4, AKS-74U, USP, M9, CQC only, or the HF blade (Arsenal Gear and Federal Hall).
- **First to** 3, 5, 10 or 15.

Hold **Start** to leave a match. Afterwards you are both back in the lobby.

## Controls

| Action | Keys |
|---|---|
| Open / close the co-op panel (main menu) | **F8** or **Select** |
| See the added controls in game | **MULTIPLAYER > CONTROLS** on the title: every control the mod adds, shown on a controller |
| Move in the panel / lists | Arrows or d-pad (one step per press, hold to repeat) |
| Pick / back | Enter or confirm / Esc or cancel |
| Edit code, IP, port or name | Type (code and name: Enter first); **Backspace** deletes |
| Change player 2's look in game (player 2 only) | Hold **Select** + press **R1**, then d-pad and confirm |
| Change look by chat | `/LOOK` opens the list; `/LOOK sol` picks by label or name. Player 1 (host) uses this too: player 1's new look shows from the next area, CONTINUE or reload (`/LOOK area` goes back to the game's own) |
| Text chat | **T** (or the key shown when you first press it), **Enter** sends, **Esc** cancels. Up to 160 characters, wrapped over up to 4 lines, with a black outline. Works in cutscenes too; typing there skips nothing |
| Comms menu | Press **R3** in, then the d-pad: **up** pings, **right** ORDERS (follow me, go ahead, wait, countdown), **down** REPLY (OK, thanks, no, sorry), **left** NEED (help, ammo, cover me, ration) |
| Ping / need / countdown | A ping marks the guard or spot ahead (or under the crosshair) on both screens (keyboard: **G**); the countdown is a shared 3, 2, 1, GO in the chat. Also `/PING`, `/NEED`, `/COUNT` |
| Back to the lobby, still connected (host) | `/LOBBY` in chat |
| Session stats | `/STATS` in chat (again to hide), `/STATS ALL` for both screens |
| While you are down | You see your partner's screen; **R1** switches to your own view and back |
| Revive your partner | Stand next to them and **hold Triangle** (about 2.5 s) |
| Share supplies with your partner | Open the item menu (rations, bandages, medicine, pentazemin) or the weapon menu (ammo for any gun, grenades, claymores, C4, books), highlight it and press **Triangle**; it drops when the menu closes (the line under EQUIP says how much) |
| Shake hands / hug | Face each other with empty hands: one presses **Triangle**, the other answers with **Triangle**. Both **hold Triangle** while your hands are joined to hug |
| Stop a stuck "WAITING FOR..." screen | **F8** (keyboard) after 5 s, then rejoin |
| Rejoin after a drop / reload the host's save on both | **F8** or **L1 + R1 + Select** |
| Leave the session | **Hold F8** or **L1 + R1 + Select** for two seconds |
| Back to the title screen after a session has ended | **Hold F8** or **L1 + R1 + Select** for two seconds |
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
- **Bosses target both players:** Olga, Fatman, Harrier, Vamp and Solidus pick the nearer
  player when they start an attack, and never switch mid-attack. The RAYs take turns: one attack at
  the nearest player, the next at the furthest.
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
  takes his off, in its codec calls too.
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
- **"MGSHDFIX IS ON ONE PC ONLY"**: install MGSHDFix on both PCs, or on neither (see [Requirements](#requirements)).
- **"OUT OF SYNC"**: send both players' `plugins/mgs2coop.log`. "GAMEPLAY DIFFERS" means the two games really went apart;
  reloading the host's save on both (F8 from the co-op pause or after a drop) puts them back in
  step. A "GAMEPLAY OK" line is speech or sound only and can be played through.
- **No dialogue on Linux:** switch the game to GE-Proton or Proton-CachyOS (Steam → Properties →
  Compatibility).
- **Stuck on "WAITING FOR PLAYER 2 / THE HOST":** press F8 after 5 s to stop waiting; the other
  player can then rejoin.
- **Settings:** add a line to `plugins/mgs2coop_net.txt` (a plain text file; make it if it isn't there), for
  example `revive 0`. "Host" settings are
  taken from the host for both games; "guest" settings change only player 2's own screen; the rest
  apply to the PC they are set on.

| Setting | Default | What it does |
|---|---|---|
| `updatecheck 1` | 0 | Look for a newer release: the MULTIPLAYER page then asks GitHub's public release list once, when it is first opened |
| `testbridge 1` | 0 | For development: opens a connection for test tools, reachable from this PC only |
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
| `hdfixcheck 0` (host) | 1 | Let a player join even if only one of you has MGSHDFix (the games will go out of step) |
| `filecheck 2` (host) | 1 | Refuse a player whose game files differ instead of warning |

## Known gaps

- Alerts ("!" and the alert phase) are still driven by player 1.
- First-person look arms: Hostage (Woman 1) shows the game's arms (its own do not draw yet); up close
  some sleeves look blocky.
- Player 2's camera could stay on a short scripted shot (for example a Tanker locker's poster shot)
  until the area changed. A safeguard now switches it back; tell us if it still sticks.
- The whole story has been played through in co-op, but out-of-the-way spots have had less play. If
  something is off for player 2 somewhere, please report it.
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
command and keeps the connection for the test tools closed (`testbridge 1` opens it).

The `.asi` files are loaded from the game's `plugins/` folder by the Ultimate ASI Loader (MGSHDFix brings it
too).

Research notes live in coop-anything's `games/metal-gear-solid-2/`.
