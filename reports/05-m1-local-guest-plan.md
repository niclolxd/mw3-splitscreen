# 05 — Milestone 1 hook plan: player 2 as a local co-op guest with injected usercmds

Build: iw5sp.exe Steam x64 (base 0x140000000; address = base + RVA). Source: export/decomp_*.c plus raw .text bytes
(file offset = VA - 0x140001000 + 0x400). Tags: **[C]** confirmed from code/bytes, **[L]** likely, **[G]** guess.
Builds on 03/04; names are mine.

## 0. The key finding: SP co-op is lockstep, not client/server snapshots
This changes several questions in the brief, so it comes first.
- Both machines run the full game. The host collects every player's usercmds into one **frame packet** per server frame
  and runs it on itself. It also sends that packet to the remote guest, who replays it. There are **no snapshots and no
  gamestate**, so nothing for player 2 has to be acked except a "frame ack" (§4) **[C]**.
  - Frame ring: 20 entries (`% 0x14`) at 0x1424a2e90, stride 0x30: +0 frame id (= level.time, FUN_140135410 returns
    0x141140c88), +4 serverId 0x14252b5c4, +8 msg_t. Data buffers at 0x14248ee80 + i*0x1000. The current index is the
    int at 0x1424a2e80. FUN_140267d70 starts a frame **[C]**.
  - Host per-frame order, inside G_RunFrame FUN_140137bd0 (case 3, decomp_0 197452):
    `FUN_140120860()` (pulls local input) then `FUN_140120480()` (co-op frame). For the host (0x14247add3 = 1),
    FUN_140120480 does: FUN_140267d70 (new frame) -> FUN_14023e690 (polls packets, including loopback sock 4) ->
    FUN_140268650 (SV_PacketEvent) -> FUN_140266f90 (adds each client's cmds to the frame) -> FUN_140266e90
    (FUN_140267970 sends the frame to remote slots, then FUN_1402688b0 runs the frame) **[C]**.
  - FUN_1402688b0(serverId, frameTime) **runs** a frame packet; it does not receive network packets. Record types:
    1 = FUN_140269890 (connect data), 2 = client reliable command, 3 = select client, 4 = usercmds for clientNum
    (reliable seq + list of cmd indices), 5 = end **[C]**.
- What this means: a slot that the host treats as **remote** costs nothing on the host's client side. The host's
  cgame already draws a remote co-op partner from shared server state, and no data has to flow toward that slot.

## 1. Starting a Spec Ops mission as co-op host
### 1.1 Today's path [C]
- Console commands (registered in CL_Init-like FUN_140080db0, decomp_0 77574-77584): `startPrivateListen` -> FUN_1400800c0 ->
  `Dvar_SetBool(coop_matching_type_search 0x1406479e8, 0)` then **FUN_140082ac0(0, 1)**.
  `startPrivateListenNoMenuChange` -> FUN_1400800e0 (same, second arg 0); `coopOnTwoPlayerMatching*` -> 0x140082320/
  0x140082350; `stopPrivateListen` -> FUN_140265ee0 (clears 0x1406446ac, 0x14247add3, dvar coop).
- FUN_140082ac0(int controller, bool openMenu) = CL_StartLobbySessionAndListenServer:
  1. Only runs if clientUIActive[0].connState (0x1406e2558) < 3. Then **FUN_1402eb8f0 = online/sign-in check**; if
     that fails it calls FUN_1401f43e0 (error popup) and returns.
  2. `*(int*)0x14064a028 = 0; *(DWORD*)0x1406479e4 = timeGetTime()` (0x1406479e4 = shared random seed, used by
     SV_SpawnServer 0x14026b220 when coop).
  3. NetAdr_SetType(&coopChan[i].adr, 0) for i = 0, 1 (FUN_14023f330(netadr*, type); types 0 and 2 also store a
     local id at +0x14).
  4. `0x14248ee58 = 1` (co-op player count), `0x14247add3 = 1` (I am host).
  5. Netchan_Setup **FUN_140249a50**(sock 0, &coopChan[0] 0x1406479f0, &loopbackAdr{type 2, 127.0.0.1, port 0},
     qport 0, out 0x140648028, 0x1000, in 0x140649028, 0x1000). That is 8 args: rcx, rdx, r8, r9, then the stack.
     The adr is passed by pointer and copied, 0x18 bytes, to chan+0x10.
  6. `0x1406446ac = 1` (co-op active), `Dvar_SetBoolByName("solo_play", 0)` (FUN_1402c5300).
  7. Steam/DemonWare: FUN_140088410 (party create, party object at 0x1406f5e80), FUN_140086620 (lobby member add),
     FUN_1401f02d0 (session create), FUN_14029f3f0(0, 0xb) (lobby menu).
- Launch: the `coopLaunch` command (0x1400800b0: `if (0x14247add3) FUN_1400877d0()`) only sets 0x1406f5e77 = 1.
  Party code FUN_140086a00 later calls **FUN_140265a50(0)** = co-op map launch, if the party is ready.
- FUN_140265a50(int lc) [C]: `clientUIActive[lc].connState = 3`; FUN_140265dc0 (resets frame sync: 0x1424a2e8a = 1
  "waiting for load", cl_paused 1, load state of both slots = 0); sets per-slot dvars `*(dvar**)0x14252b608/610` from
  party data (FUN_1400873d0) only for party members (FUN_140087780); sets the coop_* lag dvars from bandwidth
  0x1406f5d44; FUN_140088350; **`Cbuf_AddText(0, "map <coop_mapName>\n")`** (dvar 0x14248ee68, default
  `so_nyse_manhattan`). `map`/`spmap`/`devmap` all go to FUN_140263460 -> SV_SpawnServer **FUN_14026b220**.

### 1.2 Who sets the co-op flag and the player count [C]
- `0x1406446ac` (co-op active): set to 1 by FUN_140082ac0 (host) and FUN_14007fe50 (`connect`, guest). Cleared by
  FUN_140265ee0 (stopPrivateListen), FUN_140265200 and FUN_140265370 (co-op leave/cleanup).
- Player count: level.maxclients is **always 2** (`0x141140c80 = 2`, G_InitGame FUN_140135420; gclients at
  0x14114cad0, stride 0xb0d8; gentities at 0x140f57cf0, stride 0x2a0, gentity+0x110 = gclient*).
  "Active players" `0x1404d1b60` = 1 offline, and **= 0x14248ee58 in co-op** (G_InitGame, decomp_0 196430).
  FUN_140005760 returns the number of used co-op slots.
- `0x14248ee58` is set to 1 by the host start, to 2 by host accept FUN_140264b90 (`= FUN_140005760()`), and from the
  `coopAccept` packet on a guest (FUN_140263f00).
- **SV_SpawnServer check** (0x14026b220): in co-op, `(coopChan[i].adr.type != 0) != (i < 0x14248ee58)` for i = 0, 1
  gives Com_Error "COOP_CLIENTDROP". So slot 1 must be used **and** 0x14248ee58 must be 2 **before** `map`.

### 1.3 Recipe for our DLL: offline co-op host, no Steam [L as a whole, each step C]
Run this on the main thread, e.g. from a console command the DLL registers with Cmd_AddCommand **FUN_14022fb70**(name,
fn, static cmd_function_s[0x18]):
```
if (*(int*)0x1406e2558 >= 3) refuse;                  // same guard as the original
*(int*)0x14064a028 = 0; *(DWORD*)0x1406479e4 = timeGetTime();
NetAdr_SetType((void*)0x140647a00, 0); NetAdr_SetType((void*)0x14064a070, 0);   // FUN_14023f330
netadr lb{};  NetAdr_SetType(&lb, 2); lb.ip = {127,0,0,1}; lb.port = 0;       // +4 ip[4], +8 u16 port
Netchan_Setup(0, 0x1406479f0, &lb, 0, 0x140648028, 0x1000, 0x140649028, 0x1000);
netadr fake{}; fake.type = 1; fake.ip = {0xde,0xad,0xbe,0xef}; fake.port = 0x5353;   // §2.1
Netchan_Setup(4, 0x14064a060, &fake, 0, 0x14064a698, 0x1000, 0x14064b698, 0x1000); // same buffers host-accept uses
*(int*)0x14248ee58 = 2;  *(char*)0x14247add3 = 1;  *(char*)0x1406446ac = 1;
Dvar_SetBoolByName("solo_play", 0);                     // FUN_1402c5300
Dvar_SetBool(*(void**)0x14247add8, 1);                  // FUN_1402c52b0, dvar "coop" (name bytes at 0x14042af84)
Dvar_SetStringByName("coop_mapName", "so_xxx");         // FUN_1402c5e60
Dvar_SetBoolByName("specialops", 1); (+ "so_survival" 1 for Survival maps)   // dvars 0x14252b618 / 0x14252b620
FUN_140265a50(0);                                       // co-op launch -> "map so_xxx"
```
- Skipped on purpose: FUN_1402eb8f0 (sign-in), FUN_140088410/FUN_140086620/FUN_1401f02d0 (party/lobby/session), and
  `0x14247add0` (stays 0; host accept sets it while the guest handshake is pending).
- Do not leave `0x1404d1b60` at its old value: G_InitGame overwrites it with 0x14248ee58 [C].
- Step 0 of M1 [G for the exact strings]: log Cbuf_AddText 0x14022f680 while the normal solo Spec Ops menu starts a
  mission. Copy the dvars it sets (`setGameMode so`, `specialops 1`, difficulty, `specops_map_*`) into the recipe.
  Per-player difficulty dvars are `*(dvar**)0x14252b608/0x14252b610` (names not resolved).

## 2. Occupying co-op slot 1
### 2.1 Recommendation: Option A with a **non-loopback** address of type 1 [C reasoning, L overall]
- **Option B (run the coopConnect/coopAccept handshake locally) is not possible**: the guest side (FUN_140264160)
  rewrites the same globals the host uses (coopChan[0]/[1], 0x1404d1b60, 0x14248ee58). One process cannot be host
  and guest at once [C].
- **Loopback with port 1 is unsafe**: every "type == 2" slot is treated as local client `port`:
  - FUN_14007bd30 writes `0x14064c6d8 + port*0x3618` (past the 1-entry clc array).
  - FUN_14007bc90 reads clientUIActive[port].
  - cgame loops call per-lc code with lc = port (decomp_0 41685, 45395, 55991, 63007).
  - SV_SpawnServer calls FUN_140299a50(port).
  - SV_AddServerCommand FUN_14026b810 queues server commands only for loopback slots. Nobody acks them, so after 128
    you get Com_Error "Server command overflow".
- **Type 1 ("bad") remote slot**: it counts as used (`type != 0`) and as remote (`type != 2`). NET_SendPacket
  0x140249670 returns 0 for `type < 2` before any socket or Steam code, so no packet can leave the PC [C].
  FUN_140249270 compares type-1 addresses as equal; no incoming packet ever matches.
- Fallback if type 1 breaks something unseen: type 4/5 with a NET_SendPacket filter (§4.1).

### 2.2 How slot 1 reaches "active": it is automatic at map spawn [C]
No connecting phase exists on the SP server. In SV_SpawnServer -> FUN_14026a7e0 -> **FUN_14026a810**:
1. G_InitGame FUN_140135420 sets 0x1404d1b60 = 0x14248ee58 = 2.
2. **SV_InitClients FUN_140263790**: memsets svs.clients (0x14252b638, 2 x 16000). For every used slot: client+0x3e78
   = &gentity[i], FUN_14026acc0(client), **state(+0) = 4**. If `specialops` is set and the slot is loopback:
   client+0x3e31 = 0x7f. If `i < 0x14248ee58`: **client+0x1610 = 4**, name `"player %i"` at +0x1a1c.
3. For every client with state == 4: **FUN_1402636e0** -> ClientConnect **FUN_140121e10(clientNum)** (clears gclient,
   gclient+0xad54 = 1, name from FUN_1400871a0 = party name or ""), lastUsercmd.serverTime (+0x3e34) = level.time,
   gentity pointer.
4. **G_SpawnPlayers FUN_1401358c0**: for every used slot, **FUN_140121dd0(i)** = gclient+0xad54 = 2 then ClientBegin/
   Spawn FUN_140121f70(&gentity[i]).
So if slot 1 is filled before `map`, player 2 connects and spawns with the map. No handshake, gamestate or acks are
needed for spawning.

### 2.3 Slot-1 fields (all [C] unless marked)
| What | Address | Value we need |
|---|---|---|
| coopChan[1].remoteAddress.type | 0x14064a070 | 1 (anything but 0 and 2) |
| coopChan[1] ack frame id | 0x14064c6a0 (+0x2640) | see §4.2 |
| coopChan[1] load state | 0x14064c6a4 (+0x2644) | 2 (= "coopLoaded"/statsAck received) |
| coopChan[1] load time | 0x14064c6a8 (+0x2648) | Sys_Milliseconds (FUN_1402f2210) |
| svs.clients[1] base | 0x14252f4b8 | state +0 = 4 (set by SV_InitClients) |
| svs.clients[1] connection state | 0x142530ac8 (+0x1610) | 4 (3 = do ClientConnect on next cmd, 1 = zombie) |
| svs.clients[1] last client-cmd seq | 0x142530ad0 (+0x1618) | leave alone |
| svs.clients[1] lastPacketTime | 0x142530ee4 (+0x1a2c) | only ever written, never read [L] |
| svs.clients[1] loaded marker | 0x1425332e9 (+0x3e31) | 0x7f |
| svs.clients[1] lastUsercmd (0x40) | 0x1425332ec (+0x3e34) | written by injection |
| gentity[1] / gclient[1] | 0x140f57f90 / 0x141157ba8 | gclient+0xad54 = 2 after spawn; +0xad58 cmd, +0xad98 oldcmd |
| players / numClients | 0x1404d1b60 / 0x14248ee58 | 2 / 2 |

## 3. Usercmd injection
### 3.1 usercmd_t, 0x40 bytes
From CL_CreateCmd 0x14007e1e0 (memsets 8 qwords), CL_FinishMove 0x14007d260, buttons 0x14007c150/0x14007d5f0, and
the 0x40-byte copies in 0x140263750 / 0x14026a760:
| Off | Type | Field | Conf |
|---|---|---|---|
| 0x00 | int | serverTime. The client writes `*(int*)0x14252b62c` | C |
| 0x04 | int | buttons: 1 attack, 4 melee?, 8 use?, 0x10 reload?, 0x20 usereload?, 0x100 prone and 0x200 crouch (from stance cl+0x1c), 0x400 gostand/jump?, 0x800 ADS toggle, 0x1000, 0x2000 holdbreath?, 0x4000 frag?, 0x8000 smoke?, 0x40000, 0x80000, 0x400000 (weapon alt flag), 0x1000000 (ADS) | bits C, names L/G |
| 0x08,0x0c,0x10 | int x3 | angles pitch/yaw/roll = ANGLE2SHORT & 0xffff (cl.viewangles 0x1406e2738/273c/2740) | C |
| 0x14 | int | weapon (cl+0x28, set from cg.weaponSelect 0x140539e9c by FUN_140079270) | C |
| 0x18 | int | offhand/alt weapon (cl+0x2c) | C (meaning L) |
| 0x1c / 0x1d | s8 | forwardmove / rightmove | C (IW-Pad + 0x14007d5f0) |
| 0x20 / 0x21 | s8 | camera movement bytes; 0x22/0x23 remoteControl angles (IW-Pad) | L |
| 0x24..0x37 | int x5 | copied from cl+0x34..0x44 (0x1406e2714..2724) | C (meaning unknown) |
| 0x38..0x3f | ? | not written by CL_FinishMove (zero) | C |

### 3.2 How the server uses usercmds [C]
- Offline: FUN_140120860 -> FUN_14007e0d0(i) drains cl[i].cmds -> **FUN_140263750(int clientNum /*ecx*/, usercmd*
  /*rdx*/)**. That copies the cmd to svs.clients[n]+0x3e34 and tail-jumps (ecx kept, bytes at 0x140263787) to
  **FUN_14011f850(clientNum)** = ClientThink. ClientThink: gclient->oldcmd = cmd;
  SV_GetUsercmd FUN_14026a760(n, &gclient->cmd at +0xad58); ClientThink_real FUN_14011f8e0(ent); FUN_140122a90(ent).
- Co-op: the per-client input ring is at `0x1424a3350 + n*0x408c`: +0 reliableSeq, +4 reliable cmd strings[128][0x40],
  +0x2004 last cmd index, +0x200c valid[128] (bytes), **+0x208c usercmds[128][0x40]** (= 0x1424a53dc; slot 1 at
  0x1424a9468). FUN_1402688b0 type 4 runs `ring[idx]` only if `ring[idx].serverTime >= ring[idx-1].serverTime` and
  `> client.lastUsercmd.serverTime`, then FUN_14011f850. If +0x1610 == 3 it first calls FUN_1402636e0.
- Pmove (FUN_140016620): does nothing if `cmd.serverTime < ps.commandTime` (gclient+0). Clamps to
  `commandTime + 1000`, steps at most 66 ms at a time. So serverTime must only grow.

### 3.3 Recipe (recommended: direct, the same path offline SP uses) [L]
Detour **FUN_140120860** (void, no args; prologue `48 89 5c 24 08 48 89 74 24 10 48 89 7c 24 18 41 56 48 83 ec 20`,
21 bytes, safe to relocate). Call the original, then, only in our local mode:
```
if (*(int*)0x14252f4b8 >= 4 && *(int*)0x142530ac8 == 4 && *(char*)(0x140f57f90+0xb4)) {
  usercmd c = buildFromPad2();                 // angles: our own pitch/yaw accumulator in cmd space (delta_angles
  c.serverTime = *(int*)0x14252b62c;           //  are applied by the server, so never reset it)
  if (c.serverTime <= *(int*)0x1425332ec) c.serverTime = *(int*)0x1425332ec + 1;   // must grow
  c.weapon = c.offhand = /* M1 hack: copy from player 1's last cmd */ *(int*)0x14252f480, *(int*)0x14252f484;
  ent0 = 0x140f57cf0; ent1 = 0x140f57f90;      // copy the original loop's flag dance: other players get bit 2
  if (*(char*)(ent0+0xb4)) *(u8*)(ent0+0xb2) |= 2;
  *(u8*)(ent1+0xb2) &= ~2;  FUN_140263750(1, &c);  *(u8*)(ent1+0xb2) |= 2;
  *(u8*)(ent0+0xb2) &= ~2;  *(u8*)(ent1+0xb2) &= ~2;
}
```
- One cmd per server frame (20 Hz, 50 ms) is enough. Pmove interpolates from commandTime to serverTime.
- The weapon field is a global weapon index. If it differs from ps.weapon the server starts a weapon change, so a
  zero or wrong value puts the gun away [L]. Copying player 1's value works while both have the same loadout (common in
  SO). Proper fix (M2): find the ps.weapon offset (gclient ps at +0; check FUN_140020390's ps arg / runtime diff).
- Player-2 client commands (menu responses, `notify`), if ever needed: `thunk_FUN_14012b2a0(clientNum, cmdString)` =
  ClientCommand, the call FUN_1402688b0 type 2 uses [C call, L name].
- Fallback recipe (frame-packet faithful, if the direct call misbehaves): hook between FUN_140267d70 and FUN_140266e90
  (FUN_14023e690 post-hook). Write the cmd to `0x1424a9468 + idx*0x40`, set `valid[idx]` (0x1424a93e8+idx) = 1, bump
  `0x1424a93e0`. Then append to frame msg `0x1424a2e98 + 0x30*[0x1424a2e80]`: WriteBits(4,3), WriteBits(1,1),
  WriteLong(reliableSeq), WriteByte(count), WriteByte(idx)... This copies the remote branch of FUN_140266f90
  (MSG_WriteBits FUN_1402480b0, WriteLong FUN_140248320, WriteByte FUN_140248230) [C layout, L recipe].

## 4. What must be blocked or faked
### 4.1 Outgoing traffic to slot 1 [C]
- FUN_140267970 (called at the start of FUN_140266e90 every host frame) sends the frame packet to each remote slot with
  state > 2: copies the netchan, then Netchan_Transmit FUN_140249ae0 -> NET_SendPacket. With type 1 it returns
  0 -> **FUN_140263900(client, "EXE_TRANSMITERROR") frees slot 1 -> next SV_Frame FUN_140266c20 sees < 2 slots ->
  "COOP_CLIENTDROP", mission ends.** Fix: in local mode make **FUN_140267970 return at once** (`c3` at 0x140267970;
  it does nothing for loopback slots anyway).
- Belt and braces: detour NET_SendPacket 0x140249670 (int sock, int len, void* data, netadr* adr) and return 1 for our
  magic type-1 address. OOB sends (`coopDis`, `coopLaunch`, stats via FUN_1402cb750/FUN_1402495b0) already fail
  harmlessly.
- Drop guard: detour **FUN_140263900**(client*, reason, flag). For slot 1 in local mode, log the reason and return.
  It is the only "drop remote client" path (EXE_TRANSMITERROR, EXE_LOSTRELIABLECOMMANDS, stats overflow).
- Snapshots / server reliable commands: none exist for a remote slot. SV_AddServerCommand skips non-loopback slots [C].

### 4.2 Lockstep stall and timeouts [C]
- **Stall**: at the end of each frame, FUN_140266e90 sets `0x1424a2e8b = FUN_140266ae0(coop_maxFramesClientCanBeBehind
  = 10)`. It counts frames since the remote slot's ack `0x14064c6a0`. The guest never acks, so the host pauses after
  10 frames (SV_Frame 0x14026b970: FUN_140265a20 -> no G_RunFrame). Fix: detour **FUN_140266ae0** to return false
  (`32 c0 c3`) in local mode. It only looks at remote slots. Alternative: before each call write
  `*(int*)0x14064c6a0 = *(int*)(0x1424a2e90 + 0x30 * *(int*)0x1424a2e80)`.
- **Load wait**: FUN_140265a50 -> FUN_140265dc0 sets 0x1424a2e8a = 1 and cl_paused = 1. FUN_140269d30 (via
  FUN_1402662b0 from SV_Frame, while level.time > 249) unpauses only when every used slot has load state +0x2644 == 2
  **and** client+0x3e31 == 0x7f. It waits up to `coop_maxServerLoadWaitTime` (90000 ms, 0x14114ae98), then
  FUN_1402652e0 -> "COOP_CLIENTDROP". Fix: pre-hook SV_Frame **0x14026b970** (it runs even while paused) and set
  slot-1 fields each frame: 0x14064c6a4 = 2, 0x14064c6a8 = Sys_Milliseconds(), 0x1425332e9 = 0x7f.
  SV_InitClients and FUN_140265dc0 zero them at every map load, so idempotent refresh is required.
- **Host timeout** `coop_hosttimeout` (10000 ms, 0x14114ae90): only checked in the stall branch of FUN_140269d30.
  It is gone once stalls are gone. Per-client lastPacketTime (+0x1a2c) has no reader [L].
- **Slot 0 (our own loopback slot)** reaches load state 2 through the local stats/statsAck path (FUN_140265bf0 sets 1,
  statsAck handler decomp_1 ~189600 sets 2) [L]. If the game sits paused after loading, also force 0x14064a034 = 2,
  0x14064a038 = now, 0x14252f469 = 0x7f in the same SV_Frame hook [G whether needed].

### 4.3 Steam / DemonWare
- Not calling FUN_140082ac0 skips the sign-in check, party create, lobby and session create [C]. The party object
  0x1406f5e80 then has no members (member flag at +0x68 + i*0x38), so FUN_140087780(i) is false. Party-driven code
  (difficulty dvars, names, FUN_1402652e0's member removal) skips itself [C]. Player 2's name is "" (FUN_1400871a0)
  until we fill party slot 1 (names at 0x1406f5e88 + i*0x3c) [L].
- No packet reaches Steam P2P: only adr type 4 goes to FUN_14022acc0 [C].
- Leaving: call FUN_140265ee0 (stopPrivateListen), clear slot 1 (NetAdr_SetType(0x14064a070, 0)), set 0x14248ee58 = 1,
  undo the byte patches. Otherwise the next solo map hits the COOP_CLIENTDROP check [C].

## 5. Hook list (M1)
| # | Address | Kind | Purpose |
|---|---|---|---|
| H1 | own console cmd via FUN_14022fb70 | new | §1.3 host start |
| H2 | 0x140120860 | detour (post) | inject player-2 usercmd via FUN_140263750(1, cmd) |
| H3 | 0x140267970 | patch `c3` (local mode) | no frame packets to slot 1 |
| H4 | 0x140266ae0 | patch `32 c0 c3` (local mode) | never stall waiting for slot 1 |
| H5 | 0x14026b970 | detour (pre) | refresh slot-1 load/ack fields every server frame |
| H6 | 0x140263900 | detour | refuse drops of slot 1, log reason |
| H7 | 0x140249670 | detour (optional) | return 1 for the magic type-1 adr |
| H8 | 0x14022f680 | detour (debug) | log Cbuf traffic (solo SO start strings, errors) |
None of these overlap IW-Pad's hooks (0x14007e3c3, 0x14007e37c, 0x14023d0e7/0x14023d453, ...). Test for M1: player 1
sees player 2 spawned, standing, and walking/turning from a scripted cmd pattern.

## 6. Risks and unknowns, ranked
1. **Scripts/menus expecting a real network guest** [G]: SO scripts check `coop`/player2 state and may wait for
   player 2's menu responses (character select, ready, EOG `player_2_ready`). Player 2 sends no menu
   responses unless we inject ClientCommand strings. Mitigation: H8 logging, then inject `mr ...` commands for client 1.
2. **Weapon field and player 2's view state** [L]: the wrong cmd.weapon causes weapon changes; ps offsets for
   weapon/viewangles are not mapped yet (needed in M2 anyway).
3. **Slot-0 load handshake without a party** [G]: if statsAck never reaches load state 2 for the host's own slot, the
   game stays paused. Forcing the fields (4.2) should cover it.
4. **Type-1 address in untraced code** [L]: ~90 functions read coopChan types (list in decomp, e.g. FUN_140049ca0,
   FUN_140068ed0, FUN_140079130). All checks seen compare `!= 0` / `== 2`, but string formatting or Steam helpers fed
   a type-1 adr (FUN_1402cbcc0 on drop) are unchecked.
5. **Per-frame ordering of the direct injection** [L]: player 2 thinks inside FUN_140120860, before player 1's cmds run
   in FUN_1402688b0. Harmless for a local game (no lockstep peer), but different from a real guest.
6. **Mission end / restart flows** (fast_restart via `coopRestart`, EOG stats FUN_140265730, `COOP_CLIENTDROP` checks
   on map change) [G]: must keep slot 1 and 0x14248ee58 = 2 across restarts. H5 re-applies fields after each load.
7. **Things I could not resolve**: the exact solo SO launch dvars (H8 will show them), the per-player difficulty dvar
   names (0x14252b608/610), button-bit names beyond those confirmed, and what FUN_140088410's party state feeds
   besides names.
