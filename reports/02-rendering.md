# 02 – Rendering and HUD for multiple views (iw5sp.exe, MW3 SP x64)

Source: Ghidra export (`export/decomp_*.c`, `functions.txt`, `strings.txt`) plus raw bytes of `bin/iw5sp.exe`
(file offset = VA - 0x140001000 + 0x400 for .text). Names in quotes are my IW4/IW5 identifications.
Confidence tags: **[confirmed]** = read from code/bytes, **[likely]** = strong match to IW4 logic, **[guess]**.

## 1. Frame draw path per local client

| Address | Identified as | Evidence |
|---|---|---|
| 0x140083700 | "SCR_DrawScreenField" | clientState switch (cases 0-7), UI refresh, ScrPlace mode set (0x14008d6d0 / 0x14008d8d0) |
| 0x140068ed0 | "CG_DrawActiveFrame(localClientNum, cubemapShot, cubemapSize, ...)" | only caller: `FUN_140068ed0(0,0,0,uVar4)` at 0x140083700 (decomp_0.c:79131) |
| 0x14003a4d0 | "CG_DrawActive" -> "CL_RenderScene" | passes the one refdef `&DAT_140534e48` |
| 0x140078f80 | "CL_RenderScene(localClientNum, refdef, ...)" | `if (localClientNum == 0)` saves listener axis, allocs a view index, calls 0x1401d83a0 |
| 0x1401d83a0 | "R_RenderScene(localClientNum, refdef, viewIdx, ...)" | builds 0x4ef8-byte scene parms, converts refdef rect to real pixels |
| 0x1401d7480 | "R_AddViewInfo / R_GenerateDrawSurfs(localClientNum, viewIdx, ...)" | writes viewInfo[viewIdx], stores localClientNum at +0x9e0 |
| 0x140039f40 | "CG_Draw2D(localClientNum, ...)" | cg_draw2D check (decomp_0.c:36710), draws HUD with global cg_t |

- **No loop over local clients.** SCR_DrawScreenField calls CG_DrawActiveFrame exactly once with a literal 0, and every
  neighbouring call is also a literal 0: `FUN_140068a00(0)`, `FUN_14029ba90(0)`, `FUN_1400549b0(0)`,
  `FUN_14007f110(0,0x10)` (key catcher), `FUN_14029d170(0)` (UI refresh), `FUN_14003aa70(0)`, `FUN_14029cfa0(0)`
  (0x140083700, decomp_0.c:79120-79180). **[confirmed]** In console IW4 this is `for (lcn...) if active -> CL_CGameRendering(lcn)`.
- **localClientNum survives as a parameter** down the chain: CG_DrawActiveFrame keeps `if (param_1 == 0)` blocks
  ("only the first local client does shared per-frame work", 0x140068ed0, decomp_0.c:62995 and :63030), CL_RenderScene
  keeps `if (localClientNum == 0)` (0x140078f80), R_RenderScene/R_AddViewInfo pass it on and store it in the view.
  So the function signatures were not specialised to 0, the compiler just sees a single constant caller. **[confirmed]**
- **But the client game state is a single global, not an array.** cg_t is at 0x140514580 (82 uses of `&DAT_140514580`,
  never indexed by `localClientNum * stride`); refdef is fixed at 0x140534e48 (`DAT_14050bdf8 = &DAT_140534e48`,
  0x140068ed0). Some callees inside CG_DrawActiveFrame receive a hard 0 instead of param_1, e.g.
  `FUN_1401d6a00(0)` ("R_ClearScene"), `FUN_1400e07c0(0)`, `FUN_1400e09c0(0,...)`, `FUN_1400e0c00(0,&refdef,...)`. **[confirmed]**
- Contrast: some per-client arrays with a real stride do exist (e.g. `&DAT_14062d000 + param_1*0x44e0`, 17 uses in
  decomp_0.c, 0x14005e630) but the next referenced global is 0x1406314f0, i.e. room for exactly **one** 0x44e0 element.
  **[confirmed for capacity; likely the per-client HUD/menu block]**

## 2. Viewport / screen placement

ScreenPlacement layout matches IW4 (scaleVirtualToReal, ..., realViewport..., subScreenLeft at +0x68), size **0x70**.

| Address | Identified as | Evidence |
|---|---|---|
| 0x14008da80 | "ScrPlace_SetupFloatViewport(scrPlace, x, y, w, h, realW, realH, applySafeArea)" | fills +0x18..+0x24 (x,y,w,h), uses safeArea dvars 0x1407172a0..b8 |
| 0x14008d700 | "ScrPlace_CalcSafeAreaOffsets" | clamps to safe area |
| 0x1407172c0 | scrPlaceFullUnsafe | set in 0x14008dd00 with safe area forced to 1.0 |
| 0x140717330 | scrPlaceFull | 0x14008dd00 |
| 0x1407173a0 | scrPlaceFull (alt / "unsafe-aspect") | 0x14008dd00 |
| 0x140717410 | **scrPlaceView[] – one element** | set only by 0x14008da30 |
| 0x14071747c | activeScreen mode (0..3) | setters 0x14008d6c0/6d0/6e0/8d0/8e0 |

- `scrPlaceView` capacity: 0x140717410 + 0x70 = 0x140717480, and 0x14071747c / 0x140717480 are already other globals
  (activeScreen + saved mode). **Array size = 1.** **[confirmed]**
- "ScrPlace_SetupViewport" 0x14008da30 takes **no localClientNum** and always sets view 0 to the full screen. Raw bytes
  (file 0x8ce30): `mov ecx,[0x14064fe50]` (height), `mov eax,[0x14064fe4c]` (width), x=y=0 (`xorps`), last arg 0,
  `lea rcx,[0x140717410]`. Width/height come from cls.vidConfig (0x14064fe4c/50, same values `FUN_140078c90` returns).
  **[confirmed]** There is no half-screen rect, no subScreenLeft offset, no 2/3/4-way layout table anywhere I could find.
- "ScrPlace_GetActivePlacement" 0x14008d8f0 has **no localClientNum argument** (IW4: `(int localClientNum)`), and for
  activeScreen 0/1 ("view" modes) returns `&scrPlaceFull` (0x140717330), not scrPlaceView. Only mode 2 returns
  0x1407173a0. So scrPlaceView[0] is written but **never read** – the "view" placement was folded into "full" because
  on PC the view always equals the full screen. ~170 HUD call sites use the no-arg getter (122 in decomp_0.c, 48 in
  decomp_2.c), plus "ScrPlace_GetFullPlacement" 0x14008d920. **[confirmed]**
- cg viewport ("CG_CalcVrect" result) at 0x14054de30 (x,y,w,h). Init in 0x140049ca0 (decomp_0.c:45463): it loops over
  the **2 Spec Ops player slots** (0x140647a00, stride 0x2670, bound 0x14064c6e0) but writes the same single global with
  x=0,y=0,w/h=full screen for each – the loop body was clearly once per-client, the storage is now singular.
  Copied into refdef at 0x14006af30 (decomp_0.c:64145). **[confirmed code; "loop was per-client" is likely]**
- `r_scaleViewport` (registered decomp_1.c:70452) and refdef->real conversion in R_RenderScene
  (`x*DAT_141888670/DAT_141888678`, 0x1401d83a0) mean the **renderer honours arbitrary sub-rect refdefs**. **[confirmed]**

## 3. Split-screen dvars – are the HUD code paths still there?

| Dvar | Registered at | dvar_t* slot | Reads of slot |
|---|---|---|---|
| waypointSplitscreenScale | 0x140045730 region (decomp_0.c:43235) | 0x1404f9cb8 | **none** (write only, Ghidra marks `_DAT_`) |
| friendlyNameFontSizeSplitscreen | decomp_0.c:46335 | 0x14062cee8 | **none** |
| coopNameFontSizeSplitscreen | decomp_0.c:46368 | 0x14062cf18 | **none** |
| con_gameMsgWindow%dSplitscreenScale (x4) | loop decomp_0.c:73813 | 0x140644688 + 8*i | **none** |
| splitscreen (bool, flag 0x2000) | decomp_2.c:77119 | 0x1427932e8 | **none** |

- The non-split siblings are read normally: friendlyNameFontSize 0x14062cee0 read in 0x14003b250 (friendly names),
  coopNameFontSize 0x14062cf10 read at decomp_0.c:37468, waypointDistScaleSmallest 0x1404f9cb0 read in 0x140045730
  (waypoint draw), con_gameMsgWindow0FadeOutTime 0x140644668 read in 0x14007ae70. None of these functions contain a
  `splitscreen ? ...Splitscreen : ...` select. **[confirmed]** (Searched every reference to each slot address and to
  the arrays 0x1406445xx-0x1406446xx.)
- So the condition that picked the split variant (on console: `CG_IsSplitscreen` / `cl_splitscreen` / local client
  count > 1) was **compiled out**: the branches folded to the full-screen value and only the dvar registrations remain.
- Waypoint/name code also uses global player position 0x140534e60 (refdef vieworg) with no client index (0x140045730).
- `fx_profile` / `fx_mark_profile` are registered with max **1** ("specify which local client, with '1' being the
  first", decomp_0.c:122552) – IW engines use MAX_LOCAL_CLIENTS as that bound, so **MAX_LOCAL_CLIENTS == 1**. **[likely]**
- Side note for the input agent: `incnosplitscreencontrol`, `decnosplitscreencontrol`, `forcenosplitscreencontrol`,
  `forcesplitscreencontrol` are registered with handler `_guard_check_icall` (decomp_0.c:87018-87021), i.e. the
  bodies are empty (folded into the CFG no-op). **[confirmed]**

## 4. Can the renderer take more than one view per frame?

- "R_AllocViewInfo" 0x1401d7780: `idx = viewInfoCount++` (0x141888608), mirrored into frontEndData+0x41a34. No bound
  check. **[confirmed]**
- viewInfo storage: `frontEndData+0x41a40 = &DAT_141bac700 + frame*0x5300` (decomp_1.c:90609); viewInfo stride 0x14c0;
  0x5300 / 0x14c0 = **4**, and 0x141bac700 + 2*0x5300 = 0x141bb6d00 is the next global → **GfxViewInfo viewInfo[4]
  per frontend buffer, 2 buffers**. Same as IW4 (where console split-screen used it). **[confirmed]**
- Backend loops `for (i < viewInfoCount)` over viewInfo (decomp_1.c:43020-43070 and 43600-43690), each view with its
  own viewport ints at +0x148..+0x174 (from refdef x/y/w/h). **[confirmed]**
- Per-view localClientNum is stored (viewInfo+0x9e0) and checked (`if (param_1 == *param_3)` in 0x1401d7480). **[confirmed]**
- Risk: scene submission is single-instance. "R_ClearScene" 0x1401d6a00 stores one localClientNum (0x141c55468) and
  clears one set of scene/visibility buffers (0x141c4c250, 7 x 0x400) that worker commands (0x1401e95b0 cmds 0x11/0x12/0x17)
  read asynchronously. Calling ClearScene + add ents + RenderScene twice per frame should work only if the second
  ClearScene happens after view 1's workers consumed the data (IW4 consoles did exactly this, so the sync is probably
  there, but unverified). Scene limits ("too many scene entities", MAX_SCENE_SURFS_SIZE(131072)) are per frame, so two
  views share the budget. **[likely]**
- Other reserved views: CL/R code also uses viewInfo for cubemap shots and the `+0x41a38` extra-view count, so a
  second player view must fit with those inside 4. **[likely]**

## Verdict for this area: **partly present**

- **Renderer back end: present.** Up to 4 views per frame, per-view viewport from refdef, per-view localClientNum,
  arbitrary sub-rect viewports. Two R_RenderScene calls with half-height refdefs should be drawable.
- **Client-game draw loop: missing.** One hard-coded CG_DrawActiveFrame(0); cg_t, refdef, cg viewport are single
  globals; several callees receive a literal 0.
- **Screen placement / HUD: missing.** scrPlaceView has 1 slot and is never read; GetActivePlacement has no client
  argument; no split layouts; every *Splitscreen dvar is registered but unread (branches compiled out).

### What would have to change (rendering/HUD side only)
1. **Second view per frame.** Hook SCR_DrawScreenField 0x140083700 to run CG_DrawActiveFrame twice. Because cg_t
   (0x140514580), refdef (0x140534e48) and viewport (0x14054de30) are singletons, the realistic approach is a **state
   swap**: keep a private copy of cg_t/refdef/etc. per player, memcpy it in before each pass and out after (size of cg_t
   still to be measured), and set viewport x/y/w/h to top/bottom half before CL_RenderScene. True re-indexing of
   hundreds of `&DAT_140514580` uses is not practical.
2. **Viewport.** Patch "CG_CalcVrect" source 0x14054de30 / refdef rect per pass (renderer already handles sub-rects);
   fix FOV/aspect for a 2:1 (or 16:4.5) half screen.
3. **HUD.** Replace ScrPlace_GetActivePlacement 0x14008d8f0 (mode 0/1) to return a per-pass placement built with
   ScrPlace_SetupFloatViewport 0x14008da80 for the half rect (that function already supports any x/y/w/h); set up two
   extra 0x70-byte placements in our own memory. Re-implement split-only tweaks (waypoint scale, name font size,
   game message scale) by hand, since their branches no longer exist.
4. **Once-per-frame work.** CG_DrawActiveFrame's `if (localClientNum == 0)` blocks and CL_RenderScene's listener update
   must run only on the first pass; the hard-0 calls (R_ClearScene, FX 0x1400e07c0/0x1400e09c0/0x1400e0c00) need
   checking for whether a second call per frame duplicates FX updates or wipes view 1's scene.
5. **Budget/perf.** Two scenes per frame roughly double CPU culling/draw-surf work; scene entity/drawsurf limits are
   shared.
Biggest unknowns: cg_t size/lifetime for the swap, whether FX/scene workers tolerate two ClearScene per frame,
and how the second player's snapshot/playerstate is produced (other agents' areas).
