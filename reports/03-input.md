# 03 – Input, controllers and usercmds per local client (MW3 SP x64, iw5sp.exe)

Confidence tags: **[C]** confirmed from decompiled code, **[L]** likely (strong inference), **[G]** guess.
Function names are mine (IW4 names), matched by behaviour and by IW-Pad's table entry "MW3 SP x64".

## 0. Short answer
The input code still *indexes* by localClientNum with real strides almost everywhere, but **every per-client input
array is sized for exactly one client** (the next unrelated global starts right after element 0), the per-frame
driver and the event loop hardcode client 0, `CL_MouseMove` lost its localClientNum parameter, the UI has one shared
context, the controller<->client map is a `return 0` stub, and **all native gamepad code is gone** (no XInput /
DirectInput import, no gamepad key names, split-screen control commands bound to an empty function).
Interesting bonus: the SP co-op server loop still pulls usercmds from `cl[i]` for players i = 0..1 when not online,
i.e. the original "local client i = player i" split-screen plumbing survives on the receiving side (section 5).

## 1. Usercmd creation

| Function | Address | Notes |
|---|---|---|
| CL_CreateNewCommands | 0x14007d500 | Computes frame msec (`0x1406446c0`, capped 200), calls `CL_CreateCmd(&tmp, 0)` with **constant 0**, writes the result into `cl[0].cmds[++cmdNumber & 0x7f]` at **unscaled** addresses 0x1406e2750 / 0x1406e4750. No loop over local clients. [C] |
| CL_CreateCmd(usercmd*, int lc) | 0x14007e1e0 | Fully per-client: kbuttons `0x140644700 + lc*0x230`, cl viewangles `0x1406e2738 + lc*0xce5c`, snapFlags `0x1406e4774 + lc*0xce5c`, keyCatchers via `0x14007f110(lc, …)`. [C] |
| CL_KeyMove-ish / buttons | 0x14007c150 (lc, cmd), 0x14007d5f0 (lc, cmd) | 0x14007d5f0 builds button bits + forward/right (cmd+0x1c/0x1d) from kbuttons `lc*0x230` and cl `lc*0xce5c`. [C] |
| **CL_MouseMove(cmd, frametime)** | 0x14007d9f0 | **No lc parameter.** Reads/writes cl[0] globals directly (mouse 0x1406e26e0, viewangles 0x1406e2738/0x1406e273c, snapFlags 0x1406e4774, kbutton 0x1406447b0). Called from CL_CreateCmd at **0x14007e3c3** (IW-Pad's hook point). [C] |
| Remote-control move (Predator) | 0x14007de20 (lc, cmd) | Per-client strides 0x230 / 0xce5c; called at 0x14007e37c. [C] |
| Location-select input | 0x14007e4e0 (lc, cmd) | Mixed: lc strides for cl/keys, but cursor state in **unindexed** globals 0x14053b040..0x14053b050. [C] |
| CL_FinishMove-ish | 0x14007d260 (lc, cmd) | Copies cl[lc] fields into cmd. [C] |
| Cmd delivery (local server) | 0x14007e0d0 (lc) | Offline: drains `cl[lc].cmds` (0x1406e2750 + lc*0xce5c) to `0x140263750(lc, cmd)` (stores at 0x14252f46c + lc*16000). Online (`0x1406446ac != 0`): 0x14007bc90. [C] |

**Per-client input state (stride / base / is there room for client 1?)**

| Struct (IW4 name) | Base | Stride | What follows element 0 | Size |
|---|---|---|---|---|
| kbutton block (`playerKeys`/kbuttons) | 0x140644700 | 0x230 | PlayerKeyState at ~0x140644948 | **[1]** [L] |
| PlayerKeyState (chatField, overstrike 0x140644a5c, anyKeyDown 0x140644a60, keys[256]{down,repeats,bindIdx} 0x140644a64/0x140644a6c, locSelInputState 0x140645664) | ~0x140644948 | 0xd28 (0x34a ints) | console history field_t[32] at 0x140645670 (init loop 0x14007acb0), base+0xd28 lands exactly on it | **[1]** [L] |
| clientUIActive (keyCatchers at +0, connState at +8 = 0x1406e2558) | 0x1406e2550 | 0x190 (400) | cl[0] at 0x1406e26e0 = 0x1406e2550 + 0x190 exactly; dvars cl_showSend 0x1406e2548 / r_inGameVideo 0x1406e2540 just before | **[1]** [C] |
| clientActive_t `cl` (usingAds +0, mouse +4, viewangles +0x58/+0x5c, cmds[128]*0x40 +0x70, cmdNumber +0x2070, snapFlags +0x2094) | 0x1406e26e0 | 0xce5c | dvar "motd" pointer at 0x1406ef540 (= base+0xce5c+4) | **[1]** [C] |
| cmd_text (Cbuf) {data,max,len} | 0x141ef10d8 | 0x10 | 0x141ef10e8 counter, then buffer 0x141ef10f0; Cbuf_Init 0x14022fa70 initializes only element 0 | **[1]** [C] |
| Server->client queue (clientConnection-ish) | ~0x14064c6d4 | 0x3618 | next refs at 0x14064fce8 | **[1]** [L] |

Rough reference counts in the decomp (mentions, not instructions): kbutton block ~136, PlayerKeyState ~41,
clientUIActive ~138, cl ~338. Relocating these to N-sized arrays means patching every RIP-relative base in those
functions, not just changing a constant.

## 2. Native gamepad code and controller <-> client mapping

- **No gamepad API in the exe**: imports contain USER32 (ClipCursor, SetCursorPos) and WINMM, but no `xinput*`,
  `dinput8`, `XInputGetState`, `DirectInput8Create`, `joyGetPos*` or raw-input calls (byte search of
  bin/iw5sp.exe). [C]
- **No GPad_* / CL_GamepadMove / CL_GamepadButtonEvent**: no gamepad strings besides profile keys
  `gpadButtonsConfig` 0x1403f7658, `gpadSticksConfig` 0x1403f7670, `thumbstick_default` (0x14008c8b0
  `profile_setSticksConfig` just stores a profile value) and the dvar text "Multiplier for max angle speed for
  gamepad and keyboard" 0x1403f5730. CL_CreateCmd (0x14007e1e0) has no gamepad branch. [C]
- **Gamepad keynums exist only as numbers**: keys[] has 256 slots, so the console keynums 0x01..0x17
  (BUTTON_A..DPAD_RIGHT) are usable, but the key-name tables (0x1404c1220 localized / 0x1404c0c20) contain no
  BUTTON_*/DPAD_* names (strings absent from the binary). IW-Pad adds them itself. [C]
- **Split-screen control commands are dead**: `incnosplitscreencontrol`, `decnosplitscreencontrol`,
  `forcenosplitscreencontrol`, `forcesplitscreencontrol` are registered at 0x14008df50 with handler
  `_guard_check_icall` (an empty CFG stub), so they do nothing. Callers 0x14007... (CL_CoOpSendConnectRequest /
  CL_CoOpRequestInvitation strings at 0x1403f5328..) just Cbuf them. [C]
- **Controller map stubbed**: 0x14008df10 `(x, int* out) { *out = 0; return 1; }` (used ~19x, e.g. 0x14027c710,
  decomp_2 FUN at line 382: looks like `CL_GetControllerForLocalClient`) [L]; 0x14008df30 `lc == 0` and
  0x14008df40 `lc < 1` (MAX_LOCAL_CLIENTS = 1 folded; callers pass 0 or lc) [C for body, L for meaning].
  `CL_ControllerIndexFromClientNum` calls go to 0x140009eb0 `return 0` (~360 call sites, but this is an
  ICF-folded shared `return 0`, so naming is [L]); pattern e.g. 0x14003443x: `FUN_14008a3a0(FUN_140009eb0(lc))`.
- Script/UI functions `getsplitscreencontrollerclientnum`, `splitscreenactivegamepadcount`,
  `attachedcontrollercount` exist only as name strings (0x140432a90, 0x140432868, 0x140431570); no code reference
  found in the decomp by name. [L: table-driven or removed; other agents may resolve]

**IW-Pad (refs/IW-Pad/src/iw-pad.cpp, entry at line 479) – how it injects input on this build, all client 0:**
- XInput is loaded by the DLL (line 3070); `poll_pad()` (line 779) uses **the first connected slot only**.
- Sticks: hooks the call `0x14007e3c3` (CL_CreateCmd -> CL_MouseMove 0x14007d9f0); after the original runs it adds
  stick values to cmd+0x1c/0x1d (forward/right), camera bytes cmd+0x20/0x21, and writes look directly into
  **cl[0].viewangles 0x1406e2738 / 0x1406e273c** (line 2328-2372). Predator: hooks 0x14007e37c -> 0x14007de20
  (this one does take lc; IW-Pad passes it through).
- Buttons: `CL_KeyEvent(0, key, down, time)` = **0x14007eaf0 with client hardcoded 0** (line 1007), gamepad
  keynums 0x01..0x17 so `bind BUTTON_A …` works; `Cbuf_AddText(0, …)` 0x14022f680 (line 1013); sets keys[k].down
  directly at `0x140644a6c - 8 + k*0xC` (client 0, line 1017).
- Reads keyCatchers at 0x1406e2550 (client 0), frame msec 0x1406446c0, snapFlags 0x1406e4774/0x1406e477c,
  bind index table 0x140644a6c / command table 0x1404c1870, hint lookup CL_GetKeyBinding 0x14007e960.
- So IW-Pad proves the *mechanism* (key events + usercmd hook) but is single-player/single-client throughout.

## 3. Key bindings and menus per client

- **Bindings are stored per client** (data layout): `keys[k].binding` = int index into fixed command table
  0x1404c1870, at `0x140644a6c + lc*0xd28 + k*0xC` (CL_KeyEvent 0x14007eaf0, CL_GetKeyBinding 0x14007e960
  `piVar5 = &DAT_140644a6c + lc*0x34a`, Key_SetBinding 0x14007f330(lc, key, idx), Key_IsDown-ish 0x14007eab0). [C]
- **But the commands only touch client 0**: `bind` 0x14007ee00 -> `Key_SetBinding(0, …)`, `unbind` 0x14007f6e0 ->
  `Key_SetBinding(0, …)`; unbindall 0x14007f730 / bind_swap 0x14007f550 same family. No per-client config. [C]
- **CL_KeyEvent(lc, key, down)** 0x14007eaf0 is per-client (keys `lc*0xd28`, keyCatchers `lc*400`), dispatches to
  `CL_DispatchButton(lc, cmdIdx, key)` 0x14007c3a0 which writes kbuttons `lc*0x230` (+attack etc.) [C]. But the
  only caller is **Com_EventLoop 0x14023ccb0: `CL_KeyEvent(0, …)`, `CL_CharEvent(0, …)` 0x14007e8e0,
  `Cbuf_AddText(0, …)`**. [C]
- **Cbuf_AddText(lc, text)** 0x14022f680 indexes cmd_text by `lc*0x10` and parses a `p0 ` prefix only (console had
  p0..p3; the range check folded to `== '0'`). Only element 0 is initialized (0x14022fa70). Client 1's Cbuf is
  garbage -> cannot run per-client commands without relocation. [C]
- **UI is single-context**: `UI_KeyEvent(lc, key, down)` 0x14029baa0 ignores lc for menus and always uses the one
  UiContext at **0x142605050** (also IW-Pad's `uiContext`); its post-close loop is `do {…} while (i < 1)`
  (MAX_LOCAL_CLIENTS = 1 folded). [C] UI_SetActiveMenu callers pass 0, e.g. `0x140299a60(0,
  "so_character_select_splitscreen")` in the function at decomp_0 line ~82710 (only to close it). [C]

## 4. Other evidence of MAX_LOCAL_CLIENTS = 1 in this area
- 0x14008df40 `return lc < 1;`, 0x14008df30 `return lc == 0;` [C]
- UI_KeyEvent loop bound 1 (0x14029baa0). [C]
- Cbuf `p0` only (0x14022f680). [C]
- CL_GetPickupIcon-like 0x14007e430 takes lc but returns the fixed address 0x140644700/0x140644701 (lc dropped). [C]

## 5. Receiving side: SP co-op loop already maps local client i -> player i
`0x140120860` (server frame, SP co-op): `for (i = 0; i < 2; i++)` over two player slots (gentity stride 0x2a0 from
`*0x141140c38`, client array 0x140647a08 stride 0x2670). If offline (`0x1406446ac == 0`) and `i < *0x1404d1b60`
(player count) it calls **`0x14007e0d0(i)`**, which drains `cl[i].cmds` into `0x140263750(i, cmd)`. When online it
uses a per-slot client number instead. So with two players in an offline session, player 2's usercmds are taken
from `cl[1]` — today that reads past `cl[0]` into unrelated globals (0x1406ef53c+). [C for code, L for intent]
This is the split-screen data path; the producer side (CL_CreateNewCommands for lc 1) is what is missing.
(Note: `0x140263750` then calls `0x14011f850()` with no client argument — check in the server/game report.)

## 6. Verdict for input: **partly present**
Present: per-client code paths with real strides (CL_CreateCmd, CL_KeyEvent, CL_DispatchButton, key bindings,
keyCatchers, Cbuf, cmd delivery), and a server loop that already consumes `cl[i]` per player.
Missing: storage for a second client (all arrays [1]), the per-client frame loop, an lc-aware CL_MouseMove,
any controller code or controller->client routing, per-client UI context, per-client bind/config commands.

### What it would take to route controller 2 to local client 1
Minimum viable (recommended, avoids most relocation):
1. **Own XInput in the mod DLL** (as IW-Pad does), reading slot A for player 1 and slot B for player 2.
   Player 1 can keep IW-Pad's path (or keyboard/mouse) unchanged.
2. **Allocate storage for client 1** of the structs the cmd path touches: at least `cl` (0xce5c, needed because
   0x14007e0d0(1) reads `cl[1].cmds`/`cmdNumber` and CL_CreateCmd writes `cl[1].viewangles`), kbuttons (0x230),
   clientUIActive (0x190) and PlayerKeyState (0xd28) if CL_CreateCmd(1) / CL_KeyEvent(1) are reused.
   Since base+lc*stride is computed from fixed RIP-relative bases, either (a) relocate the arrays and patch every
   reference (~650 decomp mentions across the four structs; big but mechanical), or (b) **don't call the engine with
   lc=1 at all**: build player 2's usercmd in the DLL and write it straight into a private ring, then hook
   `0x14007e0d0` so that for lc 1 it drains that ring into `0x140263750(1, cmd)`. (b) needs no relocation of input
   structs and is far smaller.
3. **Per-frame producer**: hook CL_CreateNewCommands 0x14007d500 (or its caller at decomp_0 line 63045) to also
   produce a cmd for player 2 every client frame: buttons bitfield (cmd+4), angles (cmd+8..), forward/right
   (cmd+0x1c/0x1d), weapon, serverTime copied from player 1's cmd. Player-2 view angles must be kept by the mod
   (delta-angles / snapshot data for client 1 come from the server side; see other reports).
4. **Binding layer for pad 2**: simplest is a fixed button->usercmd-bit map in the DLL (jump, crouch, ADS, fire,
   reload/use, melee, frag/smoke, weapon switch, action slots), bypassing keys[]/Cbuf for player 2 because client
   1's Cbuf and bind tables do not exist. Commands that only exist as console commands (`weapnext`, `+actionslot`)
   would need equivalent cmd fields (weapon index / button bits) — needs mapping work. [G on exact bits]
5. **Menus**: one UiContext (0x142605050) means only one player can drive menus; keep menus on player 1 (or merge
   both pads into client 0 while a menu is open). Per-player HUD/menus are a rendering/UI question.
6. Ignore the stubbed map functions (0x14008df10, 0x140009eb0) unless profile/stat code for player 2 matters;
   patching `*out = lc` there is easy but touches ~360 folded call sites of a shared `return 0`, so **do not patch
   0x140009eb0 itself** (ICF-shared).

Effort for input alone: small-to-medium with option (b) (a few hooks + a DLL-side usercmd builder, IW-Pad code can be
reused for XInput, deadzones, aim assist); large with option (a). The hard part of split-screen is not input but
whether the game/server side and the renderer can host and draw a second local player (other reports).
