# Phase 1 verdict: split-screen Spec Ops in MW3 PC (iw5sp.exe, Steam x64)

Four parallel analyses of the decompiled exe (reports in `reports/`). Addresses are for the Steam x64 build
(sha256 a97d2bbc7e495e4c..., image base 0x140000000).

## Short answer
**Doable, but not by "switching split-screen back on".** The PC client was compiled for exactly one local player
(MAX_LOCAL_CLIENTS = 1), so a real second local client would mean rebuilding most of the client. But the parts
that matter most for Spec Ops survived, so there is a much cheaper route: run player 2 as a **local co-op guest
that has no client of its own**, feed its moves from controller 2 straight into the server, and draw its view as a
second camera.

## What survived (the good news)
- **Game/server side is 2-player.** Spec Ops co-op is built in: a 2-slot co-op peer table (0x1406479f0, stride
  0x2670), a 2-slot server client array (0x14252b638, stride 0x3e80), max-clients 1..2 (0x140005760), and the
  co-op server frame (0x140120860 / 0x1402688b0) takes usercmds and runs ClientThink for each player slot.
- **Built-in rule for local players:** a co-op slot with a loopback address is fed from local client `adr.port`.
- **Renderer draws several views per frame:** view count without bound check (0x1401d7780), room for 4 views per
  frame (stride 0x14c0), each with its own viewport and localClientNum.
- **Input code still indexes by player** with real strides (usercmd creation 0x14007e1e0, key events 0x14007eaf0).
- **The split-screen menus ship with the PC game data:** `so_character_select_splitscreen`, difficulty popups for
  player 1 and 2, `menu_gamesetup_splitscreen`, `player_2_ready` script logic (ui.ff, patch.ff, *_specialops.ff).

## What is missing
- Every per-local-client array has exactly 1 slot (client state, UI, key state, profile, renderer blocks).
- One hard-coded draw of player 0 per frame (0x140083700); cg_t, refdef, viewport and screen placement are single.
- Controller-to-player mapping and "is local client valid" helpers are constant stubs (0x14008df10/30/40).
- The 4 split-screen commands share an empty handler (0x1400045f0); the split-screen flag (0x140717484) is never set.
- Loopback networking has one client queue (0x141fed620) and only routes socket 0 to the server (0x140249670).
- No native gamepad code (the mod brings its own for both players).

## Plan (Phase 2)
Mod = a DLL of our own with its own launcher; nothing else is needed.
1. **Player 2 in the game:** start a Spec Ops mission as a local co-op host and occupy co-op slot 1 with a
   local "guest" whose usercmds the DLL injects directly into the server's per-client usercmd buffer
   (no second client, no network). Snapshots for slot 1 are dropped (no client reads them).
   Test: player 1 sees player 2 standing in the level.
2. **Controller 2 drives player 2:** read XInput slot 2 in the DLL, build usercmds (buttons, move, view angles).
3. **Split screen:** after the normal frame, render a second view from player 2's eye (server-side player state)
   with half-screen viewports for both players; fix FOV/aspect.
4. **Player 2 HUD:** health/damage, ammo, crosshair, hit markers drawn by the DLL; later the weapon view model.
5. **Menus:** use the shipped split-screen menus (character select, difficulty p1/p2) or a simple mod menu.

Biggest risks: player 2's first-person weapon model and effects tied to the single client (cg_t); scripts or
code that expect a real network guest; the renderer's single scene state when drawing two views.

Estimated size: a few milestones of focused work, each testable on its own. Step 1 decides the rest.
