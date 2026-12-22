# 04 — Spec Ops / Survival co-op session and how player 2 joins

Scope: iw5sp.exe (MW3 SP x64, Steam). Sources: `export/decomp_*.c`, `strings.txt`, raw exe bytes, and the PC zone
files (inflated in memory only, nothing written). Confidence tags: **[code]** = confirmed from decompiled code or
bytes, **[likely]**, **[guess]**.

## 1. How online co-op starts today (two PCs)

### Host: CL_StartLobbySessionAndListenServer = FUN_140082ac0 [code]
- Only runs if `clientUIActive[0].connectionState < 3` (`DAT_1406e2558`, the per-local-client UI struct, see §2.4).
- Runs `Cbuf_AddText(0, "forcenosplitscreencontrol CL_StartLobbySessionAndListenServer\n")` (FUN_14022f680 = Cbuf_AddText).
- Builds a netadr with `NetAdr_SetType(adr, 2)` (FUN_14023f330; type 2 = NA_LOOPBACK, same enum as IW4), IP bytes
  7f 00 00 01, **port 0**.
- Clears **two** co-op peer slots: loop `lVar8 = 2` over `DAT_140647a00`, stride 0x99c dwords = **0x2670 bytes**.
  Each slot is a `netchan_t` (Netchan_Setup = FUN_140249a50 stores sock at +4 and remoteAddress at +0x10), so the
  peer table is `netchan_t coopChan[2]` at **0x1406479f0** (slot 0) and **0x14064a060** (slot 1). A slot is
  "used" when `remoteAddress.type != 0` (0x140647a00 / 0x14064a070).
- `Netchan_Setup(sock 0, &coopChan[0] (0x1406479f0), loopbackAdr, ...)` with buffers 0x140648028/0x140649028:
  **the host's own player is client 0, talking to the in-process listen server over loopback.**
- Sets `DAT_1406446ac = 1` (the "co-op session active" flag used everywhere below), `DAT_14248ee58 = 1`,
  `solo_play 0`, then lobby/session calls (FUN_140086620, FUN_1401f02d0 = Steam/DW session create, likely).

### Guest: CL_CoOpRequestInvitation = FUN_140080100, CL_CoOpSendConnectRequest = FUN_14007fe50 [code]

- Both: check `FUN_1402eb8f0` (online/Steam sign-in check, else error FUN_1401f43e0), `connectionState < 3`, then
  execute `forcesplitscreencontrol <name>` followed immediately by `forcenosplitscreencontrol <name>`
  (FUN_14022ff60 = Cmd_ExecuteSingleCommand(localClientNum 0, controller 0, text)).
- Parse target address from the command argument: `NET_StringToAdr` = FUN_1402497b0 ("localhost" -> NA_LOOPBACK),
  or a Steam ID via FUN_1402f2070.
- SendConnectRequest: `DAT_1406446ac = 1`, `Netchan_Setup(sock 0, &coopChan[1] (0x14064a060), hostAdr, ...)`,
  sends OOB `"coopConnect" <protocol> <xuid> <name> <...>` (FUN_1402cb750). RequestInvitation sends
  `coopInviteRequest`.
- Transport: real UDP/Steam P2P (NET_SendPacket falls to Sys_SendPacket FUN_1402f1f10 for adr types 3/4/5/6;
  type 4 goes through FUN_14022acc0, Steam networking [likely]). Steam lobby: `steamlobbycreatefail`,
  `steamlobbyjoinfail`, `PLATFORM_STEAM_JOIN_FAIL` (FUN_140082d90).

### Host accepts: FUN_140264b90 (decomp_1.c 186980-187030) [code]
- Finds a free slot: loop over `coopChan[]` until `0x14064c6e0` (= 2 slots); copies the guest adr into the
  slot's remoteAddress, then `DAT_1404d1b60 = FUN_140005760()` and replies `coopAccept <slot> <numClients> ...`.
- Rejections: `coopReject COOP_FULL` / `COOP_WRONGSTATE` / `PLATFORM_COOP_REQUIRES_DLC_STEAM` (0x14042a8f0..).

### Guest receives coopAccept: FUN_140264160 [code]
- `Netchan_Setup(sock 0, &coopChan[1], adr=loopback 127.0.0.1 port 0, ...)` (decomp_1.c 186655, adr built with
  `NetAdr_SetType(&local_8e8,2)` + `0x100007f`) -> **guest's own player is also a loopback slot, port 0**.
- `Netchan_Setup(sock 4, &coopChan[0], hostAdr, ...)`; `DAT_1404d1b60 = numClients from packet`.

So the session model is: a **2-entry peer table indexed by clientNum**; the slot(s) belonging to this machine use a
NA_LOOPBACK address whose **port field = localClientNum**; remote slots use a real address. This is exactly the
console split-screen model (a split-screen guest = a second loopback slot with port 1) — but see §2.3.

## 2. Server/game side: 2 player slots? Loopback: more than one local client?

### 2.1 Player count = 2 is supported [code]
- `FUN_140005760` (level/sv max clients getter): if `DAT_1406446ac == 0` return `DAT_1404d1b60` (initial value 1,
  .data 0x1404d1b60); else return `(slot0.adr.type != 0) + (slot1.adr.type != 0)`, i.e. 1 or 2.
- G_InitGame-like code (decomp_0.c 196430, "g_main.cpp" line 0x7a7): `DAT_1404d1b60 = 1; if (coop)
  DAT_1404d1b60 = DAT_14248ee58;`
- Server-side client array: **`DAT_14252b638`, stride 16000 bytes (0x3e80), 2 entries**. Co-op packet handler
  FUN_1402688b0 rejects `clientNum > 1` ("Invalid co-op packet - references invalid clientNum %i", 0x14042b258);
  per-client state `>= 4` = active; usercmd replay per clientNum then `FUN_14011f850(clientNum)` (ClientThink-like
  [likely]). Same bound in the stats handler around decomp_1.c 187494 (`if (1 < clientNum) return`).
- Many game-side checks use the pattern `coop ? coopChan[i].adr.type != 0 : i < DAT_1404d1b60`
  (decomp_0.c 21245, 30731, 37496, 41685, 45403...).
=> The SP game/server side was built for 2 players. Spec Ops player 2 already exists as clientNum 1 (online guest).

### 2.2 Host maps slots to LOCAL clients via adr.port [code]
At the end of FUN_1402688b0 (LAB_140268afb, decomp_1.c ~189972):
```
for clientNum in 0..1:
   isLocal = coop ? coopChan[clientNum].remoteAddress.type == 2 /*loopback*/ : clientNum < maxclients;
   if (isLocal) FUN_14007bd30(coop ? coopChan[clientNum].remoteAddress.port : clientNum, ...);
```
`0x140647a08` = remoteAddress+8 = port. So "slot is loopback -> port is the localClientNum to feed" is built in.
This is the cleanest hook for split-screen: make slot 1 a loopback slot with port 1.

### 2.3 Loopback is hard-wired for ONE local client [code]
`NET_SendPacket` = **FUN_140249670**:
```
if (adr.type != 2) return Sys_SendPacket(...);
if (sock < 1) {                   // only NS_CLIENT1 (0) is treated as "client -> server"
    serverQueue[ DAT_141fed614 & 0x3f ]  (base 0x141f6d410, 64 x 0x2008)  ; stores sock
} else {                          // server -> client, queue chosen by adr.port (= localClientNum)
    clientQueue[adr.port]         (base 0x141fed620, stride 0x18068 = 12 x 0x2008 + 8; idx at +0x18060/+0x18064)
}
```
`NET_GetLoopPacket` = **FUN_140249320** / thunk 0x140249310: `sock == 4` -> server queue; else
`clientQueue[sock]`. So the netsrc enum still has NS_SERVER = 4 (console layout NS_CLIENT1..4 = 0..3), unlike
IW4 PC (NS_SERVER = 1).
- **Array size is 1**: clientQueue[0] spans 0x141fed620..0x142005688; the very next globals 0x142005694,
  0x142005698, 0x1420056a0, 0x1420056b0 belong to Sys_InitMainThread-style CPU/thread setup (FUN_140249fd0,
  FUN_14024a040: GetProcessAffinityMask, DuplicateHandle). A packet to port 1 would overwrite those.
- **sock check is `< 1`**: a packet sent from NS_CLIENT2 (sock 1) over loopback would be put in a client queue,
  not the server queue. Must become `sock < 4` (or `!= 4`).
- Only 3 functions touch these queues (0x140249670, 0x140249320, 0x140249310) -> relocating clientQueue to a new
  2-entry allocation and fixing the compare is small and contained.

### 2.4 Local-client loops are compiled with bound 1 [code]
- `DAT_1406e2558` = clientUIActive[].connectionState, stride 100 dwords (0x190). FUN_140278d50 loops
  `do { FUN_14008df40(i) ... piVar += 100; } while (i < 1);` — real stride, constant bound 1.
- `FUN_14008df40(lc) { return lc < 1; }` (0x14008df40, bytes `83 f9 01 0f 9c c0 c3`) = "is valid/active local
  client" folded to MAX_LOCAL_CLIENTS = 1; 12 callers. `FUN_14008df30(lc) { return lc == 0; }` (first local client).
- `FUN_140009eb0()` returns 0 = CL_ControllerIndexFromClientNum folded to 0 (used by FUN_14008bd20,
  FUN_1400879e0, CL_CoOpSendConnectRequest).
- `FUN_14008df10(x, *out) { *out = 0; return 1; }` (0x14008df10) — a controller/local-client lookup stub [likely].
- Profile/settings data is per local client with stride 0x717c (`&DAT_14070b913 + lc*0x717c`, FUN_14008bd20)
  but buffers like 0x140708e00 / 0x14070ff80 are single instances [likely; other agents cover CL arrays].

## 3. The forcesplitscreencontrol / forcenosplitscreencontrol strings (0x1403f5328..0x1403f5460) [code]
- They are console command lines with a "reason" argument (the caller's function name), executed via
  Cmd_ExecuteSingleCommand (FUN_14022ff60) / Cbuf_AddText (FUN_14022f680) at:
  CL_CoOpSendConnectRequest (decomp_0.c 76924-76925), CL_CoOpRequestInvitation (77006-77007),
  CL_StartLobbySessionAndListenServer (78518).
- Registration FUN_14008df50: `incnosplitscreencontrol`, `decnosplitscreencontrol`, `forcenosplitscreencontrol`,
  `forcesplitscreencontrol` -> cmd structs 0x140717490/4a8/4c0/4d8. **All four handlers point to 0x1400045f0**
  (`lea rdx,[rip+0xfff7668e]` at 0x14008df5b; bytes at 0x1400045f0 = `c2 00 00`, i.e. `ret 0`, the CFG
  `_guard_check_icall` no-op). **On PC these commands do nothing.**
- The state they would control: `DAT_140717484` = "split-screen controls enabled" and `DAT_140717488` = the
  "no-split-screen control" index (the one inc/dec would cycle). Both live in .bss (past raw .data) and are
  **never written** anywhere in the exe; only read:
  - 0x140088f10: refuses to save difficulty "when splitscreen controls are enabled" (string 0x1403f7910).
  - FUN_14008bd20 (0x14008bd20): `if (splitscreenControls) controller = ControllerIndexFromClientNum(lc)`, then
    `resetViewport`, `unbindall`, exec per-client binds `&DAT_14070b913 + lc*0x717c`.
  - decomp_0.c 84654, decomp_1.c 146521/160107/162312, FUN_140243960.
- Meaning [likely]: on console, "split-screen control" = each local client gets its own controller and its own
  bindings/profile; "no split-screen control" = one controller (index cycled by inc/dec) drives the game. The
  online co-op flows **always end in "no split-screen control"**: they run force-split then force-nosplit as a
  reset pair, i.e. online co-op = one local player. The flow that chose split-screen control alone (a local
  2-player "splitscreen" session start) has **no remaining exe code** — only the menus call
  `forcesplitscreencontrol` (see §4).

## 4. Menus and data in the PC zones [code]
Listing: `zone\english` (152 .ff) and `zone\dlc` (7 .ff). Raw `grep -c -a -i splitscreen` = **0 for every file**,
because PC fastfiles are zlib-compressed (header `IWffu100`, zlib stream `78 DA` at offset 0x15). I inflated a few
in memory (PowerShell DeflateStream, nothing written) and counted:

| file | inflated | "splitscreen" hits | notable names |
|---|---|---|---|
| ui.ff | 13.2 MB | 66 | `so_character_select_splitscreen` (+ `_0`, `_1` buttons), `popmenu_specialops_splitscreen_difficulty_p1/_p2` (+`_0.._2`), `popmenu_specialops_splitscreen_skip_difficulty`, `menu_gamesetup_splitscreen`, `popup_gamesetup_splitscreen`, `popup_summary_splitscreen`, `so_lb_splitscreen_inc`, uses of `forcesplitscreencontrol` (2), `forcenosplitscreencontrol` (6), `inc/decnosplitscreencontrol`, `set splitscreen 0`, `setdvar splitscreen 0` |
| patch.ff | 2.7 MB | 27 | same difficulty popups p1/p2, `menu_gamesetup_splitscreen`, `popup_gamesetup_splitscreen`, `forcesplitscreencontrol` |
| code_post_gfx.ff | 3.2 MB | 8 | `menu_gamesetup_splitscreen`, `popup_gamesetup_splitscreen`, `default_splitscreen.cfg`, `MENU_SPLITSCREEN_CAPS/_DESC`, `XBOXLIVE_SPLITSCREEN_SIGN_IN` |
| patch_specialops.ff | 1.1 MB | 3 | `"execondvarintvalue" "splitscreen" 1 "set player_2_ready no"` |
| common_specialops.ff | 10 MB | 3 | same `player_2_ready` logic, EOG `ui_*_player1/player2` |
| patch_survival.ff | 9.3 MB | 1 | `splitscreen` dvar name in script string table |

(Other .ff not inflated; MP / level zones are not expected to hold menus.)
- The `splitscreen` dvar is registered by the exe (FUN_1402ec450, decomp_2.c 77119, bool, flags 0x2000,
  default 0, pointer 0x1427932e8) but the exe never reads it [likely: no xrefs]; menus/GSC read it. The PC
  menus actively force it to 0 when starting Spec Ops (`"setGameMode" "so"; "setdvar" "specialops" 1;
  "setdvar" "splitscreen" 0`).
- The exe only names `so_character_select_splitscreen` to **close** it (FUN_1400879e0 = Menus_CloseByName list on
  co-op leave, 0x1400879e0).
- UI expression names exist in the exe string table (`splitscreenplayercount` 0x1404315a8,
  `issplitscreenonlinepossible`, `allsplitscreenprofilescansave`, `getplayerdatasplitscreen`, ...) with no code
  xrefs from the decomp (function table entries; implementations not checked — probably return 1 player / false).

## 5. Verdict: **partly present**
Present:
- Session/game layer for 2 players: 2-slot peer table (0x1406479f0, stride 0x2670), 2-slot server client array
  (0x14252b638, stride 16000), max-clients 1..2 (FUN_140005760), per-clientNum usercmd replay (FUN_1402688b0).
- Built-in rule "loopback slot -> localClientNum = adr.port" (FUN_1402688b0 tail), NS_SERVER = 4 netsrc layout.
- Split-screen menus, difficulty popups for p1/p2, `splitscreen` dvar, `player_2_ready` logic, script support in
  ui.ff / patch.ff / *_specialops.ff.
Missing / stubbed:
- No code path that starts a local split-screen session (only online host/guest flows).
- `forcesplitscreencontrol` & co. are `ret` stubs; the split-screen control flag 0x140717484 is never set.
- Loopback client queue array has 1 entry (0x141fed620) and NET_SendPacket routes only sock 0 to the server.
- Local-client helpers/loops constant-folded to 1 (0x14008df40, 0x14008df30, 0x140009eb0, loop in 0x140278d50).

## 6. What would have to change (session side only)
1. **Loopback**: allocate a 2-entry client queue (2 x 0x18068) and repoint 0x140249670 / 0x140249320 /
   0x140249310 to it; change `sock < 1` in 0x140249670 to `sock != 4`. Small, contained.
2. **Local split-screen session start** (new code, modelled on FUN_140082ac0): host listen session as today, then
   fill `coopChan[1]` with a loopback adr **port 1**, `Netchan_Setup(sock 1, &coopChan[1], ...)`, mark the slot
   used and set `DAT_1404d1b60 = 2` (FUN_140005760 then returns 2), skip Steam/DW lobby and the guest
   `coopConnect` handshake (or feed the handshake locally: send `coopConnect` from NS_CLIENT2 to `localhost`
   and let the existing accept path assign slot 1 — but the accept path copies the *sender* adr, whose port is
   the sender's localClientNum carried in the loopback packet's port field, so this may just work once (1) is done
   [guess]).
3. **Second local client**: a client frame for localClientNum 1 (CL_Frame / packet poll `NET_GetLoopPacket(1)`,
   usercmd generation from controller 2) — depends on whether CL arrays (clientActive, clc, cg, clientUIActive
   stride 0x190) have room for index 1 (other reports). If the CL side is size-1, an alternative is to
   **not** run a second client at all and inject controller-2 usercmds straight into server slot 1's usercmd
   buffer (`DAT_1424a3354`/`DAT_1424a53dc` per-client 0x408c stride, consumed in FUN_1402688b0) — a "fake remote
   guest" — plus a second view in the renderer [guess, but it avoids most CL work].
4. **Controls**: implement the 4 commands (handlers at 0x1400045f0 -> new code) setting 0x140717484 / 0x140717488,
   and un-fold FUN_140009eb0 / FUN_14008df40 so lc 1 maps to controller 1; menus already call these.
5. **Menus**: set dvar `splitscreen 1` and open `so_character_select_splitscreen` / difficulty p1/p2 popups (data
   already ships); patch the `setdvar splitscreen 0` in the Spec Ops start menu or override it after.
