# 06 – Milestone 3 hook plan: second 3D view for player 2 (iw5sp.exe, MW3 SP x64)

Builds on 01/02/04 and FEASIBILITY.md. Sources: `export/decomp_*.c`, raw bytes of `bin/iw5sp.exe`. Confidence:
**[C]** = confirmed from code or bytes, **[L]** = likely (strong inference), **[G]** = guess. All addresses are VAs in the
unrelocated image (base 0x140000000). Signatures are for Windows x64 (`float` args in xmm by position).

## 0. Summary of the design
- The engine already contains **two working "draw another view in the same frame" paths**, and the plan copies them:
  - the console **second-local-client branch** of CG_DrawActiveFrame 0x140068ed0 (`param_1 != 0` blocks, decomp_0.c:63048-63054 and
    :63117-63123) **[C]**, and
  - the **extra camera** (script-driven picture-in-picture) 0x1400541f0, called from SCR_DrawScreenField at 0x1400837c9 right after
    an R_EndFrontEnd 0x1401d3360 call at 0x1400837bd **[C]**.
- Both reuse the scene entity lists that player 1's pass already built. They only redo the per-view parts: R_ClearScene (visibility),
  FX per view, the view-dependent entities, then a new view. So: **do not rebuild the scene and do not swap cg_t.** Copy player 1's
  finished refdef, then change rect, FOV, origin and axis to player 2's eye.
- R_AddViewInfo 0x1401d7480 **calls CG_Draw2D 0x140039f40 itself** (call at 0x1401d772f) **[C]**. So each view draws a HUD. Hook that
  one call site: pass 1 draws the stock HUD in the top-half placement, pass 2 draws our player 2 HUD in the bottom half.

## 1. Player 2's state (server side, client slot 1)
| What | Address / offset | Conf. | Evidence |
|---|---|---|---|
| g_entities[] | **0x140f57cf0**, stride **0x2a0**; ent 1 = 0x140f57f90 | C | ClientThink 0x14011f850: `&DAT_140f57cf0 + n*0x2a0` |
| gentity.client (gclient_t*) | ent+0x110 (ent 1: 0x140f580a0) | C | 0x14011f850 `(&DAT_140f57e00)[n*0x54]` |
| level.clients (gclient_t*) | qword at **0x141140c30**, sizeof(gclient_t) **0xb0d8** | C | ClientConnect-like 0x140121e10: memset(clients+n*0xb0d8, 0, 0xb0d8) |
| gclient.ps (playerState_t) | gclient+0, size **0xad54** | L | cg copies 0xad54 bytes into its ps (`FUN_14038ffd0(&DAT_14052a084, src, 0xad54)`); sess.connected at gclient+0xad54 (0x140121e10) |
| gclient.sess.cmd / oldcmd | +0xad58 / +0xad98 (usercmd 0x40 bytes) | C | 0x14011f850 copies +0xad58 -> +0xad98 |
| gentity.health | ent+0x16c (int) | L | G_Damage-like 0x14012c280 clamps it >= 0 and copies it into ps.stats[0] |
| gentity origin / angles | ent+0xec (vec3) / ent+0xf8 | L | player_die-like 0x14012d960 |
Same ps layout as the client copy cg.predictedPlayerState = **0x14052a084** (cg_t 0x140514580 + 0x15b04) **[C]**. ps offsets:
| Field | ps+ | Conf. | Evidence |
|---|---|---|---|
| pm_type (int; 7 = dead) | 0x04 | L | 0x14012d960 returns early if 7; CG_OffsetFirstPersonView 0x14006a640 special-cases 6/7 |
| pm_flags / otherFlags | 0x10 / 0x14 | L | CG tests at 0x14006af30 |
| origin[3] | **0x1c** | C | CG_CalcViewValues 0x14006af30: vieworg = ps.origin (0x14052a0a0) |
| clientNum | 0x104 | L | 0x140121e10 writes the slot number there |
| viewangles[3] | **0x10c** | C | refdefViewAngles 0x140539d60 = 0x14052a190; 0x14012d960 writes ps+0x10c |
| viewHeightCurrent (float) | **0x11c** | C | 0x14006a640: `vieworg.z (cg+0x208e8) += ps+0x11c` |
| stats[0] health / [1] dead yaw / [2] max health | 0x160 / 0x164 / 0x168 | L | 0x14012c280, 0x14012d960; 0x140121e10 sets +0x168 = sess.maxHealth (+0xadd8) |
| held weapons int[15] | 0x234 | C | BG loops `ps+0x234`, 15 entries (0x140030540, 0x1400189f0) |
| current weapon / offhand weapon / weapFlags | 0x330 / 0x324 / 0x334 | C | BG_GetViewmodelWeapon-like 0x140020f40: `(ps+0x334 & 2) ? ps+0x324 : ps+0x330` |
| ADS fraction (fWeaponPosFrac) | 0x338 | L | 0x14052a3bc tested against 0.0/1.0 and used for the zoom lerp in 0x140068ed0 |
| ammo not in clip [15] {ammoIdx, count} | 0x354 (stride 8) | L | 0x14001fb20 matches on ammo index from 0x14001f5a0 |
| ammo in clip [15] {clipIdx, count…} | 0x3cc (stride 0xc) | L | 0x14001fb20 matches on clip index from 0x14001f7e0 |
- **Eye** = ps.origin + (0,0,ps.viewHeightCurrent) **[C for the formula's parts]**. Bob, lean and recoil are not included. Lean can be
  added later.
- **Angles:** use ps.viewangles after the think. For zero lag, use the angles we put into player 2's usercmd this frame
  (viewangles = cmd.angles + delta_angles).
- **Smoothness:** the co-op server runs ClientThink when a usercmd arrives (04 §2.1, 0x1402688b0 -> 0x14011f850). If the DLL injects
  one usercmd per client frame, ps updates every frame and no interpolation is needed **[L]**. If it only updates at the server frame
  rate, we must interpolate the eye ourselves.
- **FOV/zoom:** the game still has **per-player FOV dvars**: `cg_fov` (dvar_t* at 0x14062ce60, "for client 0") and **`cg_fov1`**
  (0x14062ce68, "for client 1"), `cg_fovScale` 0x14062ce78, `cg_playerFovScale0/1` 0x14062ce88/0x14062ce90 (decomp_0.c:45946,
  196857) **[C]**. Value at dvar+0x10 **[C]** (IW-Pad dvarValue 0x10). ADS zoom: WeaponDef* = `((u64*)0x1404e8e60)[weapon & 0xff]`;
  CG lerps `(1-ads)*wd+0x8a8 + ads*wd+0x8ac` (0x140068ed0, decomp_0.c:63245) **[C code, L that these are hip/ADS FOV]**.
  P2 FOV = lerp(cg_fov1, adsFov, ps+0x338) × cg_fovScale × cg_playerFovScale1. Check this against P1's numbers at runtime.
- **HUD numbers:** health = ps.stats[0]/stats[2]; weapon = ps+0x330; clip/stock come from the two arrays above **[L]**. Check by
  comparing player 1's cg ps (0x14052a084) with the stock HUD.

## 2. Player 1's draw path and the refdef
SCR_DrawScreenField 0x140083700: `CG_DrawActiveFrame(0,0,0,drawType)` call at **0x140083793** (drawType = 1 if extracam on, else 3,
from 0x1400549b0 at 0x14008377f). After that: `if (extracam 0x1400549b0) { R_EndFrontEnd 0x1401d3360 (0x1400837bd);
CG_DrawExtraCam 0x1400541f0(0,2) (0x1400837c9); }`. The end of the frame is 0x1401d2cc0, which resets the view counters, then
0x1401d3360 (0x140083959) **[C]**.
CG_DrawActiveFrame 0x140068ed0, in order **[C]**: `vieworg = rd+0x4c`; `cg.curRefdef (0x14050bdf8) = &refdef`; **R_ClearScene(0)**
0x1401d6a00; FX begin 0x1400e07c0(0); R_SetupRefdef 0x1401d8a20(&rd); lc==0 only: FX update 0x1400e09c0. Then R_BeginFrontEnd
0x1401d3980 + 0x140193800(&0x140539d78), and the shared entities get added. Then **scene mark** 0x1401d7f30, the view-dependent
entities (0x1401d5ee0, 0x140054de0) and the view weapon 0x14006e990. CG_CalcViewValues 0x14006af30 copies the cg viewport into
the refdef rect (decomp_0.c:64145) and calls CG_CalcFov 0x140068a80 (call at 0x14006b83f). Then FX add for the view 0x1400e0c00,
0x1401d6ec0 and FX draw 0x1400e0d30(0). Finally CG_DrawActive 0x14003a4d0 (call at 0x140069c00) -> CL_RenderScene 0x140078f80
(saves the sound listener from rd+0x18/+0x24 if lc==0, then R_AllocViewInfo 0x1401d7780, 0x1401c5010(time), and
`R_RenderScene(lc, rd, viewIdx, 1.0f, drawType)`).
R_RenderScene 0x1401d83a0 builds a 0x4ef8-byte scene parms block. It builds view parms and the frustum from rd (0x1401d8ca0),
converts the rect to real pixels (`x*DAT_141888670/DAT_141888678`) and calls R_AddViewInfo 0x1401d7480 **[C]**.

**refdef_t, sizeof = 0x4f18** **[C]** (main 0x140534e48 ends where refdefViewAngles 0x140539d60 starts; the extracam refdef
0x140547f48 ends at the extracam flag 0x14054ce60):
| Off | Field | Conf. | Evidence |
|---|---|---|---|
| 0x00/04/08/0c | x, y, width, height (int, virtual screen pixels = vidConfig size) | C | R_RenderScene; 0x14006af30 copies cg viewport |
| 0x10 / 0x14 | tanHalfFovX / tanHalfFovY | C | CG_CalcFov 0x140068a80 -> 0x1402bbf30(fov, aspect, &rd+0x10, &rd+0x14) |
| 0x18 | vieworg[3] | C | listener copy in 0x140078f80; 0x140534e60 |
| 0x24 | viewaxis[3][3] (fwd, left, up) | C | CG builds it with AnglesToAxis 0x1402bd1d0(angles, rd+0x24); extracam writes [9..0x11] |
| 0x48 | zNear (<=0 -> 4.0) | C | 0x1401d8ca0 `param_1[0xe]`, default constant 4.0 at 0x1403e526c |
| 0x4c | vec3 "lighting/previous origin" (extracam = vieworg) | L | extracam sets rd[0x13..0x15] = rd[6..8]; 0x1401d8a20 copies it to 0x141c180c8 |
| 0x58 | time (ms) | C | 0x14006af30, 0x140069c20 |
| 0x5c | blur radius (float) | L | extracam: sqrt(blur² + extracamBlur²) |
| 0x60..0x16f | dof/film/glow parms (copied to scene parms by 0x1401d8ad0) | L | |
| 0x170..0x4eef | primary lights block (copied by extracam from the main refdef) | L | extracam copy loop |
| 0x4ef0 | scissor rect int[4]; **0x4f00** useScissor (byte) | C | R_RenderScene |
| 0x4f01/02/03, 0x4f0c | bytes (copied/cleared by extracam) | C | |
| **0x4f10** | localClientNum of the scene (0) | L | 0x1401d8ad0 -> scene parms[0], compared in R_AddViewInfo; 0x14006af30 sets 0x140539d58 = 0 |
| 0x4f14 | float scale for light entries (0x1401d83a0) | G | |
- **cg viewport** 0x14054de30: x, y, w, h (int), then aspect (float, 0x14054de40) and a scale (0x14054de44 = 1.0). Written **only** in
  CG_Init 0x140049ca0 (decomp_0.c:45472: x=0, w/h/aspect from 0x140078c90 = vidConfig 0x14064fe4c/0x14064fe50/0x14064fe6c; y is
  0 from a memset). The extracam saves and restores it (0x1400541f0). It is **not recomputed per frame** **[C]**.
- FOV math 0x1402bbf30 **[C]**: `tanY = tan(fov·π/360)·0.75; tanX = tanY · (de40·de44)`, i.e. Hor+ with a 4:3 base.

## 3. Recipe for the second view (same frame)
**Hook A** – replace the call at **0x140083793** (5-byte rel32 to our stub; same signature `void(int lc, int, int, int drawType)`):
```
p1_setup_top_half();                   // §4: viewport + flag for the CG_Draw2D/CG_CalcFov hooks
g_pass = 1; CG_DrawActiveFrame(0, a2, a3, drawType);  // stock P1 pass (view idx 0, stock HUD in top half)
if (p2_active) draw_p2_view(drawType); // below
g_pass = 0;
```
**draw_p2_view** (mirrors extracam 0x1400541f0 and the console lc!=0 branch; every call below exists there):
1. `memcpy(&rd2, (void*)0x140534e48, 0x4f18)` – inherits lights, fog, film and vision from P1's frame. Then set rd2 rect
   {0, H/2, W, H - H/2} (W,H = *(int*)0x14064fe4c / 0x14064fe50); tanX = tan(fov2·π/360)·0.75·(16/9); tanY = tanX·rectH/rectW;
   vieworg = eye; axis = AnglesToAxis 0x1402bd1d0(angles, rd2+0x24) **[C fn]**; rd2+0x4c = eye; rd2+0x4f00 = 0 (no scissor);
   rd2+0x4f10 = 0.
2. `R_EndFrontEnd 0x1401d3360()` – the extracam does this before its pass (0x1400837bd) **[C]**. (Option B below skips it.)
3. `*(void**)0x14050bdf8 = &rd2;` (cg current-refdef pointer, set by extracam too) **[C]**.
4. `R_ClearScene 0x1401d6a00(0)` – resets **per-view visibility only**: 7 vis byte arrays at 0x141c4c250 (set to 1 for the current
   scene-model count), sun/shadow flags 0x141c180f0/0x141c18154 and a few counters; stores lc in 0x141c55468 **[C]**. It does **not**
   clear the entity lists: those are cleared once per frame by R_ClearSceneFull 0x1401d6940 in CG_SetFrameTime 0x140068a30 **[C]**.
   **So R_ClearScene must be called (not skipped) for view 2. Entity lists are shared and reused.**
5. `FX_BeginView 0x1400e07c0(0)`, `R_SetupRefdef 0x1401d8a20(&rd2, 1.0f)` (2nd arg is a float scale; extracam passes 0x14054cec0,
   CL_RenderScene uses 1.0) **[L]**. Optionally `0x140069c20(0, &0x140546ae8, &rd2, time, 0, 1.0f)` does steps 4-5 plus vision setup
   0x14006cc00 like the extracam. Try the minimal version first, because rd2 already holds P1's vision data.
6. `R_BeginFrontEnd 0x1401d3980(); 0x140193800((void*)0x140539d78);` (same pair in both CG branches and the extracam) **[C]**.
7. View-dependent entities (exact order of the lc!=0 branch / extracam) **[C calls, L semantics]**:
   `0x1401d68e0(0x7ff); 0x1401d68e0(0x7fe);` remove P1-only scene ents by entity key (view weapon/arms) ·
   `0x1401d86e0();` truncate scene lists back to the mark 0x1401d7f30 set in pass 1 ·
   `0x140054d90();` remove the 2 player cent models (cg_entities 0x14054ea00, stride 0x1a8) ·
   `0x1401d5ee0(1, 0);` re-add staged entries (8 slots at index 0x200+), skipping those owned by client 1 ·
   `0x140054de0(lcP2, 0);` re-add player bodies except clientNum = 0x140049430(lcP2). 0x140049430 returns the co-op slot whose loopback
   port == lc, so it gives 1 only if slot 1 is a loopback slot with port 1. Otherwise call `0x140054de0(0, 1)` (all bodies) and then
   `0x1401d68e0(1)` to remove P2's own body (key = entnum 1). Result: P1's body is visible to P2 and P2's own body is hidden.
8. FX for this view: `0x1400e0c00(0, &rd2, (float*)(&rd2+0x10), 0x1401aa640(), *(u8*)0x140547920)`, then `0x1401d6ec0()`, then
   `0x1400e0d30(0)` **[C order]**.
9. Render, without CL_RenderScene (its lc==0 block would move the **sound listener** to P2):
   `int idx; R_AllocViewInfo 0x1401d7780(&idx);` (gives idx 1: the counter 0x141888608 is reset only at frame end 0x1401d2cc0) **[C]**
   `0x1401c5010(time); R_RenderScene 0x1401d83a0(0, &rd2, idx, 1.0f, drawType);` (do not store idx into 0x14054ddf0).
10. `*(void**)0x14050bdf8 = (void*)0x140534e48;` restore. SCR then continues with its own 0x1401d28f0, UI and the end of the frame.

**Per-view culling is automatic** inside R_RenderScene/R_AddViewInfo **[C structure, L semantics]**:
- view and projection matrices from rd2 (0x1401d8ca0); viewInfo[idx] (0x1401d8f70, 0x1401d9a10)
- per-view portal/cell bit sets `0x141c17b00 + viewIdx*0x80` (0x1401d6b20, 0x1401d5c10) and per-view history `0x1418880d8 + idx*0x118`
  (0x1401da600)
- sun shadow (worker cmd 0x15), static/world culling (cmd 0x11), draw-surf generation and entity culling against this view using the
  vis bytes R_ClearScene reset (cmd 0x12), scene entities (cmd 0x17, 0x1401d5b60)
- R_AddViewInfo **waits for all worker queues** at the end (0x1401ea450 -> 0x1401e9770), so view 1's workers have finished before
  view 2 changes the scene **[C]**.
**viewInfo capacity:** 4 per buffer (0x141bac700 + n*0x5300, stride 0x14c0) **[C, 02]**. Main views use indices 0..n-1; **extracam views
use 1..k** (0x1401d8350: `++0x14188860c`) **[C]**. So **P2's view (idx 1) collides with an extracam**. While split-screen is on,
disable the extracam: patch the call at 0x1400837b4 (`call 0x1400549b0`) to `31 C0 90 90 90` (xor eax,eax) **[C site]**.
**Option B (fallback):** the same steps without steps 2 and 6 (one frontend pass, 2 main views: MW2-console style). Pick it if
Option A's extra End/BeginFrontEnd shows a full-screen clear or costs too much time (BeginFrontEnd waits for the backend,
0x1401ea200(0x14024a2c0)).

## 4. Player 1 in the top half (3D + HUD), minimal patches
1. **3D rect:** each frame before the 0x140083793 call write `*(int*)0x14054de30 = 0, de34 = 0, de38 = W, de3c = H/2`. CG_CalcViewValues
   copies it into the refdef **[C]**. Leave the aspect 0x14054de40 at 16:9. It is also used for widescreen HUD checks
   (decomp_0.c:46861, 52873) **[C]**.
2. **FOV:** hook the call at **0x14006b83f** (CG_CalcFov 0x140068a80). After the original, when split is on:
   `*(float*)0x140534e5c = *(float*)0x140534e58 * (H/2)/W` (horizontal FOV kept, vertical cut). Hor+ (aspect = W/(H/2)) would give
   about 119° horizontal at cg_fov 65, so do not use it.
3. **HUD:** hook the CG_Draw2D call at **0x1401d772f** (in R_AddViewInfo; signature `void CG_Draw2D(int lc, float* org, float* axis)`).
   For g_pass 1: save the 0x70-byte placements scrPlaceFull **0x140717330**, the alt placement **0x1407173a0** and scrPlaceFullUnsafe
   **0x1407172c0**. Overwrite each with a top-half placement built once per resolution by
   `ScrPlace_SetupFloatViewport 0x14008da80(&tmp, 0.f, 0.f, (float)W, (float)(H/2), W, H, 0)` (signature confirmed from
   0x14008dd00, which builds the full ones). Call the original, then restore. This covers ScrPlace_GetActivePlacement 0x14008d8f0
   (returns 0x140717330 or 0x1407173a0) **and** ScrPlace_GetFullPlacement 0x14008d920. There are no call-site patches (02 counted
   ~170 sites) **[C getters; L that the whole HUD goes through them]**. applyAspect = 0 keeps a 4:3 virtual 640×480 area centred in
   the half (proportional, half-size HUD). With 1 the HUD is squashed vertically (logic at 0x14008da80, constants 1.6 / 16:9 at
   0x1403f7ec4/8).
   For g_pass 2: do not call the original. Draw the P2 HUD (§5) with a bottom placement (0, H/2, W, H-H/2).
4. **Do not patch** vidConfig 0x14064fe4c/0x14064fe50: menus, the cursor, the console and 0x14008dd00 read them. Menus/UI drawn by SCR
   after the CG pass stay full screen, which is what we want.

## 5. 2D drawing API for the P2 HUD (call only from the CG_Draw2D hook, while the frontend command list is open)
| Function | Address | Signature (x64) | Conf. |
|---|---|---|---|
| R_AddCmdDrawText | **0x1401d2520** | `void(const char* text, int maxChars, Font_s* font, float x, float y, float xScale, float yScale, float rotation, const float* rgba, int style)`, real pixels | C (bytes: passes cursorPos -1, cursorChar 0 to 0x1401d1790) |
| CL_DrawText | 0x140080840 | same without rotation (9 args) | C (bytes) |
| UI_DrawText (virtual 640×480) | **0x14029a2b0** | `void(const ScreenPlacement*, const char*, int maxChars, Font_s*, float x, float y, int hAlign, int vAlign, float scale, const float* rgba, int style)` | C |
| R_AddCmdDrawStretchPic | **0x1401d2090** | `void(float x,y,w,h, float s0,t0,s1,t1, const float* rgba, Material*)`, real pixels; NULL material -> default 0x141887b58 | C |
| CL_DrawStretchPicPhysical | 0x140078740 | same 10 args, with atlas fix 0x1401c4a60 | C |
| CL_DrawStretchPic (virtual) | **0x140078540** | `void(const ScreenPlacement*, float x,y,w,h, int hAlign, int vAlign, float s0,t0,s1,t1, const float* rgba, Material*)` | C |
| R_AddCmdDrawStretchPicRotateXY | 0x1401d2440 | stretch pic args + `float angle` before rgba | L |
| ScrPlace_ApplyRect | 0x14008d020 (thunk 0x14008cef0) | `void(const ScreenPlacement*, float* x, float* y, float* w, float* h, int hAlign, int vAlign)` | C |
| DB_FindXAssetHeader | **0x1400a5a20** | `void*(int type, const char* name, int allowDefault)`; IW-Pad uses (5,"white",0) | C |
| R_RegisterFont / Material_RegisterHandle | 0x1401b7cb0 (= DB_Find(0x18,…)) / 0x1401c4ba0(name, imageTrack) | | C |
- Asset types: **MATERIAL = 5** (IW-Pad), **FONT = 0x18** (0x1401b7cb0) **[C]**, LIGHT_DEF 0x16, MENU 0x1A, LOCALIZE 0x1B.
- Ready-made pointers: cls.whiteMaterial `*(Material**)0x14064fe88`, cgs white `*(Material**)0x14050be00`, cls.consoleFont
  `*(Font_s**)0x14064fe38`, small/big dev font `*(Font_s**)0x14050d770 / 0x14050d778` **[C]**. HUD fonts by name:
  "fonts/normalfont", "fonts/hudbigfont", "fonts/hudsmallfont", "fonts/objectivefont" (strings 0x1404336c0..0x140433720).
- Alignment enums are probably the IW4 ones (H: 0 subleft, 1 left, 2 center, 3 right, 4 fullscreen; V: 1 top, 2 center, 3 bottom,
  4 fullscreen) **[G]**.
- IW-Pad's MW3 entry has `drawText = 0`, so it never draws text in this build. Its reusable entries are findAsset 0x1400a5a20,
  uiContext 0x142605050 and the safeArea dvar slots 0x1407172b0/b8 **[C, iw-pad.cpp:490-491]**.
- Minimal P2 HUD v1: crosshair (2 stretch pics at the bottom-half centre), a health bar (stats[0]/stats[2]), weapon name
  (WeaponCompleteDef 0x1404e86e0[idx]->name, as 0x140030660 reads `**(char**)`), clip/stock text, and a red damage flash when health
  drops.

## 6. Player 2's first-person weapon (rough assessment)
CG_AddViewWeapon 0x14006e990 builds its whole input from cg_t (ps 0x14052a084, bob/sway 0x140539dxx, anim state). It calls
0x14006e040(lc, …, ps*, …) -> 0x1401d62c0 (scene add with a key) **[C]**. The view-model DObj, its animation tree and the
weapon-state animations are single cg_t instances. Calling it with P2's ps would draw P2's gun with P1's animation and pose.
**Not practical for M3** (needs a second view-model DObj and anim state = a partial second cg). Options for later: (a) none (a
crosshair only, like a spectator cam), (b) a static world model of P2's weapon attached in front of the eye with R_AddDObjToScene
0x1401d5840 and our own bob, (c) the full second cg_t swap. Recommend (a) for M3 and (b) for M4.

## 7. Risks and unknowns (ranked)
1. **Extracam / viewInfo index clash** (§3): any level that uses an extracam puts it at viewInfo[1]. Mitigation: disable the extracam
   while split is on (patch 0x1400837b4); in-world monitors freeze. **[C cause]**
2. **Option A full-screen clear or sync stall:** unverified whether the backend clears the whole framebuffer at the start of the
   second frontend pass. The extracam pass renders to a texture, so it does not prove it. Fall back to Option B. **[G]**
3. **Post-effects and temporal effects:** DOF, motion blur, glow, film grain, vision sets and sun shadows may assume one view or reuse
   per-local-client state. The FX system is per lc (0x1400de990 blocks, 1 slot) and shared by both views. Per-view history is indexed by
   view (0x1418880d8) **[C]**, which helps. Test with r_dof/r_blur and glow off if artefacts show.
4. **Calls with lc 0 done twice per frame:** R_AddViewInfo calls 0x1402506a0(lc) when lc == scene lc, and that function advances a time
   accumulator (0x14201cda0 += …) **[C]**. A second call may double its speed. Hook 0x1402506a0 to skip it in pass 2. FX begin
   0x1400e07c0 and 0x1400e0890 also run twice, but the extracam already does the same **[L safe]**.
5. **Scene limits:** 0x200 scene DObjs, 8 staging slots, 0x58-stride models (0x1401d5840 error paths) are per frame and shared. Only
   per-view re-adds grow them. Two views also roughly double frontend CPU (culling and worker cmds) **[C limits]**.
6. **HUD coverage:** some HUD pieces may build their own placement or read vidConfig directly, so they would stay full screen.
   Full-screen overlays inside CG_Draw2D (damage, flash, scope) will move to the top half (wanted) **[L]**.
7. **P2 HUD data offsets** (ammo arrays, ADS FOV fields) are [L]. Check at runtime against P1's ps.
8. **Server ps freshness:** smooth only if usercmds are injected per client frame (§1). Otherwise interpolate.
9. **rd2 copy of P1 lights/fog:** fine in the same area. P2 in a different lighting zone (primary lights are chosen per view origin by
   CG) may light wrongly. Fix later with 0x14006cc00 / 0x140069c20 in step 5.
10. Thread safety: all calls run on the main thread inside SCR_DrawScreenField, like the stock code; the server is not running at
    that moment **[L]**.

## 8. Implementation order (each step testable)
1. Patch the viewport to the top half + FOV fix (§4.1-4.2): P1 renders in the top half and the bottom stays black.
2. HUD placement swap (§4.3): the stock HUD sits in the top half.
3. P2 view as a fixed debug camera (a copy of P1's eye + an offset), steps 1-10 with Option A, then B. Check that no P1 view weapon
   shows in it.
4. Feed the real P2 eye and angles from gclient 1 (§1). Disable the extracam.
5. P2 HUD via the §5 API.
Hooks needed: 3 call-site patches (0x140083793, 0x14006b83f, 0x1401d772f), 1 byte patch (0x1400837b4), optionally an entry hook
on 0x1402506a0. Everything else is plain calls into existing functions.
