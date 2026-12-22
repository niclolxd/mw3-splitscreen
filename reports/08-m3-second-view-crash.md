# 08 – Why player 2's main view crashes the render thread, and a recipe that should work

Sources: `export/decomp_*.c`, raw bytes of `bin/iw5sp.exe`, `src/mw3ss.cpp` (draw_p2_view / hook_draw_active_frame /
hook_viewport_grab). **[C]** = confirmed from code or bytes, **[L]** = likely, **[G]** = guess. All VAs are unrelocated.

## 0. Short answer
- The engine's rule is **one 3D view per frontend pass (frontend buffer)**. Each R_AddViewInfo hands its buffer to the
  render thread. The backend draws the 3D scene only for the "current" view of that buffer. The extracam (script
  picture-in-picture) follows this rule with a second pass. Our mode 2 breaks it, and mode 3 breaks three smaller rules
  (drawType flags, the command list terminator, the skinning reset). §1-§2.
- **Recommended fix: render player 2 *as the extracam* (CG_DrawExtraCam 0x1400541f0), unmodified, with our camera and a
  bottom-half rect.** On PC the extracam is **not** render-to-texture. It is a PiP drawn straight into the frame at a
  screen rect, and player 1's post-processing skips that rect. That is exactly split screen. Recipe in §4.
- The free device grab skip (0x1401d89a6) only hid a deadlock caused by the missing R_EndFrontEnd. With the recipe it
  must be removed. §3.

## 1. How a frame is submitted (the parts that matter)
| Step | Code | Conf. |
|---|---|---|
| R_BeginFrontEnd picks frontend buffer `0x141896c00 + n*0x18ad80` (n toggles at 0x141896b90), snapshots main-view count `+0x41a34 = 0x141888608` and extracam count `+0x41a38 = 0x14188860c`, viewInfo base `+0x41a40 = 0x141bac700 + b94*0x5300` (per **frame**, b94 toggles only in frame end 0x1401d2cc0), clears `+0x41a7c`/`+0x41a80` | 0x1401d3980 | C |
| R_AllocViewInfo: idx = count++; `+0x41a34 = count`, **`+0x41a30 = idx` (the buffer's "current view")** | 0x1401d7780 | C |
| Extracam alloc: `++0x14188860c`; `+0x41a38`, **`+0x41a30` = that index**; viewInfo[idx]+0x160 = refdef rect | 0x1401d8350 | C |
| Frame end resets **both** counters with one qword write (`48 c7 05 … 0x141888608`) | 0x1401d2d29 | C |
| R_AddViewInfo -> worker job 0x12 (FUN_1401d6ed0). Its stage 1 calls **FUN_1401d32a0(sceneParms+0xb4 = drawType)** at 0x1401d72f6. This sets `+0x41a68 = drawType` and, when threaded, **kicks this buffer to the render thread** (FUN_14024aa90 0x14024aa90) | 0x1401d7480 -> 0x1401d6ed0 | C |
| R_RenderScene stores drawType at scene parms +0xb4 (`*(lVar7+0xb4)=param_5`) and starts the view's command list `viewInfo[0x41a30]+0x330 = cmd write pos` (FUN_1401d2b70 at 0x1401d83e9) | 0x1401d83a0 | C |
| Render thread, per kicked buffer: FUN_14018a240. drawType bit 1 = begin frame (BeginScene, 0x14019a750, 0x1401a0cd0). Then **thunk 0x14018e0d0(viewInfo[+0x41a30])** = shadow, depth, lit and decal draw lists of **that one view** into RT 2, which sets `view+0xa10` (2 or 4, the scene RT post-fx samples). Then **waits** FUN_1401ea200(FUN_14018a0f0) until `+0x41a7c` (set by R_EndFrontEnd 0x1401d3360) or `+0x41a80`. drawType bit 2 = end frame: FUN_14018e720 (post-fx of every view, each view's command list), the UI list `+0x41a48`, EndScene, present | 0x14018a240, 0x14018e0d0, 0x14018a0f0 | C |
| FUN_14018e720: extracams 1..k post-fx with FUN_1401939f0(v,0). Then main views 0..count-1: with no extracam FUN_1401939f0(v,1), with extracams **FUN_140194130 = post-fx of the main view split around the extracam rects** | 0x14018e720, 0x140194130 | C |
| Command lists are per **frame** (`frontend+0x41a28 = 0x141bb6d00 + b94*0x18`). Each view's list runs from view+0x330 to the next 0x40000 terminator, which **SCR writes with FUN_1401d28f0 after each view (0x1400837ad, 0x1400837ce)** | 0x1401d28f0, 0x14018def0 -> 0x140189940 | C |
| Backend draw state for a view takes its frontend pointer from `view+0x9c0` (cmd state +0x1480 = copy of view+0x340.. +0x680). R_AddViewInfo sets it to the current buffer (0x1401d9130 `param_1[0x138] = DAT_141896b80`). FUN_14018e720 overwrites it for all views with the last buffer | 0x1401e0e80, 0x1401d9130 | C |
| Per-entity model/skin data is allocated **inside the current frontend buffer** (`DAT_141896b80+0x42a00`, FUN_1401a8e20 returns an offset). Scene DObjs are skinned once per buffer, guarded by entry+0x28 | 0x1401a8e20, 0x1401c8d00 | C |

Stock SCR (0x140083700) with an extracam: CG_DrawActiveFrame(…, **drawType 1**) -> FUN_1401d28f0 -> **R_EndFrontEnd** ->
CG_DrawExtraCam(0, **2**) -> FUN_1401d28f0 -> UI. That is two buffers, two kicks, begin flag on the first and end flag on
the last **[C]**.

## 2. Root causes
### 2.1 First freeze (device grab in 0x1401d3950 from 0x1401d89a6)
Player 1's job 0x12 kicked buffer A. The render thread draws view 0's 3D, then parks in FUN_14018a0f0 until buffer A's
`+0x41a7c`, which only R_EndFrontEnd sets. Without an R_EndFrontEnd before player 2's R_AddViewInfo, player 2's
FUN_1401d8910 -> FUN_1401d3950 -> FUN_140249f80 waits for event 0x142005968. The render thread signals that event only
from its main loop (FUN_14024a650 at 0x14018a69a). **Deadlock** **[C mechanism, L that this is what you hit]**.
The extracam does the same grab safely because it runs after R_EndFrontEnd **[C order]**.

**What the skipped grab protects:** FUN_1401c69b0 rewrites viewport cache entry `0x14188c1f0 + n*0x40`. It stores the
rect floats (+0..+0xc), and **Lock (DISCARD/NOOVERWRITE, vtable +0x58) / Unlock (+0x60) of a D3D9 vertex buffer** at
entry+0x28 to rebuild a 4-vertex full-view quad (+0x10 = 6, +0x20 = 0x80) **[C]**. There are 4 entries, made in
R_InitDynamicMesh 0x1401d2e00 **[C]**. The entry is published as `viewInfo+0x338`. The backend reads it in FUN_14018dd80
(quad for the float-Z / depth pass) **[C reader, L purpose]**. Skipping the grab means the main thread touches the D3D9
device while the render thread uses it. The device is not multithreaded, which is why the grab exists **[L]**. It only
happens when a view's rect changes (the first frame of a slot), so it is a rare race, not the per-frame crash. Still:
**not safe. Remove the hook. The grab is fine once player 2 runs after an R_EndFrontEnd** (in both §4 and §5).

### 2.2 Mode 2 (one frontend pass, two main views) – structurally impossible
- Player 2's R_AddViewInfo runs job 0x12 again, so the **same buffer is kicked twice** (0x1401d72f6 -> 0x14024aa90). The
  render thread runs FUN_14018a240 on it twice. The second run starts after the main thread has gone on to the next frame
  and is reusing the per-frame command list and viewInfo half **[C kick path, L consequence]**.
- 0x14018e0d0 draws the 3D only for `+0x41a30` as read at kick time, so one of the two views never gets its 3D or
  `+0xa10` in that run. FUN_1401939f0 then does `*(PTR_DAT_14040ec18+0x1390) = DAT_141bb6e00[view.a10*4]` and the post-fx
  quad binds that image. A stale or garbage RT index gives the **garbage image pointer in FUN_1401dff70 (SetTexture,
  vtable 0x208) under 0x1401939f0 -> 0x14018bbc0**, which matches your stack **[C code path, L exact trigger]**.
- Verdict: mode 2 cannot be fixed with small patches. Drop it **[L]**.

### 2.3 Mode 3 (extra End/BeginFrontEnd) – three missing pieces
1. **drawType 3 on both passes** (SCR gave 3 because our 0x1400837b4 patch says "no extracam"). Pass A is then treated as
   the end of the frame: post-fx, view command lists, present after pass A. Pass B begins a second frame (BeginScene,
   0x1401a0cd0) and presents again **[C flag tests in 0x14018a240]**. Stock uses 1 for pass A and 2 for the last pass.
2. **No FUN_1401d28f0 between the views.** View 0's list (view0+0x330) has no terminator. Pass A's backend runs it with
   FUN_140189940 while the main thread is still appending player 2's commands, so it reads half-written commands. That
   explains **"bad command list" at 0x140189968** **[C missing call, L that this caused the crash]**.
3. **No skin reset for buffer B (entity steps off).** Entities skinned in pass A keep entry+0x28 = 1. Their surface data
   offsets point into buffer A, but view 1's backend reads buffer B (`view+0x9c0`). FUN_1401b4260 (0x1401b4260) reads
   `buffer+0x42a00+key*4` -> +0x20 = NULL -> **FUN_1401b4fa0 `mov rdx,[rdx+0x10]` at 0x1401b4fb6 with rdx=0 (the read of
   addr 0x10)**. Bytes: `48 8b 52 10` **[C instruction, L cause]**. FUN_1401d86e0 is what fixes this: for every scene DObj
   below the mark it zeroes +0x28 and +0x48 and re-runs 0x1401ab7b0, so they get skinned again into the new buffer
   **[C]**. The extracam always calls it right after R_BeginFrontEnd.
4. Extra problem even when 1-3 are fixed: a **main** view in pass B goes down the main branch of 0x14018e0d0 (view+0x9dc
   == 0): set RT 2, then **Clear(flags 7, no rect)** (0x1401de320 -> device vtable +0x158). In D3D9, SetRenderTarget
   resets the viewport to the whole RT, so this clears **all** of RT 2, including player 1's half, before player 1's
   post-fx (which runs at the end of pass B) **[C flags and rect, L outcome]**. The extracam branch (view+0x9dc == 1,
   set in 0x1401d7f70) uses FUN_14018e010 = **Clear(flags 2 = Z only, rect = the PiP rect)** **[C]**. This is why the PiP
   path is the right one.

### 2.4 Entity steps crash (NULL DObj in FUN_1401c8d00)
Scene DObj array: 0x141c22fb8, stride 0x90, count 0x141c22fac (max 0x200), staging slots 0x200+, key map
`*(u16*)(0x141c554b0)[key]` **[C]**. FUN_1401d68e0(key) **zeroes the entry in place and does not shrink the count**
**[C]**. That is fine for 0x7ff/0x7fe and the player bodies: they sit above the mark, so FUN_1401d86e0 truncates them away.
Our **last step `0x1401d68e0(1)` runs after 0x140054de0(0,1) re-added player 2's body**. That leaves a zeroed entry
inside [0, count). The skinning job takes it: FUN_1401c8d00 reads entry+0x78 (DObj*) = NULL, then FUN_1402f88b0 reads
NULL+0xa8 **[C fields: +0x78 = 0x141c23030 cleared by 0x1401d68e0; L that this was your crash, and it matches exactly]**.
Also: the extracam calls `0x1401d5ee0(x, 1)` (re-add all staged), not `(1, 0)`.
**Safe subset = the extracam's list, in its order:** 0x1401d68e0(0x7ff), 0x1401d68e0(0x7fe), **0x1401d86e0**,
0x140054d90, 0x1401d5ee0(lc,1), 0x140054de0(lc,1), then 0x1401da600(0). To hide player 2's own body, **do not** call
0x1401d68e0 afterwards. Instead clear bit 0 of cent 1's "present" byte **0x14054ed34** (= 0x14054eb8c + 1*0x1a8; the same
flag that 0x140054d90 and 0x140054de0 test) around the 0x140054de0 call, then restore it **[C flag, L effect]**.

## 3. Where the "render target" is picked (Q2a)
- FUN_1401d2af0 is **not** a render target. It hands out a 0x150-byte view-parms slot in the frontend buffer
  (`+0x1100 + n*0x150`, counter +0x419e8). DAT_141884de0 is the **r_lockPvs** dvar. When it is set, culling uses the
  frozen parms at 0x141c55510 **[C]**.
- The RT table is 0x141bb6e00, stride 0x20 (+0 image, +8 surface, +0x18/+0x1c size): 1 = back buffer (0x141bb6e28 from
  GetBackBuffer), 2 = R_RENDERTARGET_SCENE, 4 = R_RENDERTARGET_RESOLVED_SCENE, 5 = FLOAT_Z, … (0x1401d4040,
  0x1401d44f0) **[C]**. `view+0x9d0 = 2` is set for every 3D view, extracam included (0x1401d9a10) **[C]**. The **extracam
  has no image of its own**. Its 3D goes into RT 2 inside its rect, then post-fx to the frame at its rect, and the main
  view's post-fx skips that rect (FUN_140194130) **[C]**. So (b), "draw the extracam image as a stretch pic", does not
  apply. (a) gives the bottom-half view directly.

## 4. Recipe (recommended): player 2 = the extracam / PiP
The pipeline is stock and already covers everything §2 lists: drawType 1/2, R_EndFrontEnd, the command-list
terminators (SCR), FUN_1401d86e0, index accounting (main count stays 1, extracam idx 1), viewport cache entry lc+1 (from
0x1401d7f70 `FUN_1401d8910(param_1 + 1, …)`), Z-only clear in its rect, post-fx exclusion. It also calls neither
CG_Draw2D nor the sound listener nor 0x1402506a0 **[C, all from 0x1400541f0 / 0x1401d81e0 / 0x1401d7f70]**.

**Remove:** draw_p2_view, the 0x1401d89a6 grab hook, and the `g_noExtraCam` patch at 0x1400837b4.

**Each frame, in hook_draw_active_frame, before calling the original:**
```
vp(0x14054de30) = {0, 0, W, H/2}                       // player 1 top half (as now; the extracam saves and restores de30..de40)
u8  0x14054ce60 = 1   // extracam on -> SCR runs EndFrontEnd + CG_DrawExtraCam(0,2) + FUN_1401d28f0 after us
u8  0x14054ce61 = 1   // custom camera, uses refdef 0x140547f48 (0 would reuse and overwrite player 1's refdef)
u8  0x14054ce62 = 0;  int 0x14054ced8 = 0x7ff         // no blend, no entity -> use the fixed origin/axis below
vec3 0x14054ce6c = eye
vec3 0x14054ce84 = axis[0] (forward); vec3 0x14054ce78 = -axis[1] (RIGHT, the code negates it into left);
vec3 0x14054ce90 = axis[2] (up)     // axis from AnglesToAxis 0x1402bd1d0
float 0x14054ceb8 = *(float*)(0x140534e48+0x48) (zNear; <=0 gives 4.0); 0x14054cebc = 0 (extra blur);
float 0x14054cec0 = 1.0 (scale for R_SetupRefdef/0x1401d81e0); DOF 0x14054cea0..ceb4 = 0
orig(lc, a2, a3, 1);   // drawType 1 = what SCR passes when an extracam is on (0x14008377f)
```
(The script setters 0x140054c30..0x140054d80 write these same globals. Init defaults are in 0x140053df0 **[C]**.)

**Three call-site patches inside 0x1400541f0 (E8 rel32, verified):**
1. **0x14005437e** `call 0x140054a00` (computes the cg viewport from the script PiP rect 0x14054ddd8..dde4) -> wrapper:
   call the original, then if split: `de30 = 0, de34 = Hp/2, de38 = Wp, de3c = Hp - Hp/2`. Units = the ones 0x140054a00
   outputs, i.e. vidConfig 0x14064fe44/0x14064fe48 (it scales from 0x14064fe4c/50 to those) **[C]**. The rect goes
   unscaled into scene parms 0x148.. (0x1401d81e0) and viewInfo+0x160 (0x1401d8350). So if 0x141888670 (render width) !=
   0x14064fe44, use the render size **[L]**.
2. **0x1400546a6** `call 0x1402bbf30` (args: xmm0 = fov 0x14054ce9c, xmm1 = aspect 0x14054de40, r8 = &rd+0x10,
   r9 = &rd+0x14; bytes at 0x14005468e) -> wrapper(fov, aspect, tx, ty): `*tx = *(float*)0x140534e58` (player 1's tanX);
   `*ty = *tx * h / w` **[C args]**.
3. **0x140054835** `call 0x140054de0` (re-add player bodies, lc, 1) -> wrapper: `b = *(u8*)0x14054ed34;
   *(u8*)0x14054ed34 = b & ~1; orig(lc, 1); *(u8*)0x14054ed34 = b;` (hides player 2's own body) **[L]**.

**What you get:** player 1 in the top half (post-fx with param 0; the rects do not overlap, so FUN_140194130 falls through
to FUN_1401939f0(v,0)). Player 2 in the bottom half with the same horizontal FOV. Player 1's body is visible to player 2.
Player 1's view weapon and arms are removed (0x7ff/0x7fe). The first frame does one stock device grab for cache entry 1
(safe: after R_EndFrontEnd) **[L]**.
**Known limits:** no player 2 view weapon and no player 2 HUD from the engine (draw it in SCR's 2D phase, M4).
Vision/film for the extracam comes from 0x14054cee0 via 0x14006c680 (call 0x14005478e). If player 2's colours look off,
copy player 1's 0xe38-byte vision block 0x140546ae8 into 0x14054cee0 just before that call (sizes inferred from neighbour
globals 0x140547920 / 0x14054dd18) **[G]**. Levels whose scripts use PiP will fight over these globals, so save them in
set_split and restore them after. The savegame archive (0x140053ea0) stores them too **[L]**.

## 5. Fallback: fixed mode 3 (only if §4 is unusable)
Order: `orig(lc,a2,a3,1)`; **FUN_1401d28f0()**; R_EndFrontEnd 0x1401d3360; cg refdef ptr; R_ClearScene(0); FX begin;
R_SetupRefdef; R_BeginFrontEnd + 0x140193800(0x140539d78); the extracam entity list from §2.4 (with **0x1401d86e0**, without
the trailing 0x1401d68e0(1)); FX add/0x1401d6ec0/FX draw; R_AllocViewInfo; **0x1401da600(0) after the alloc** (it works on
`+0x41a30`); 0x1401c5010(time); `R_RenderScene(0,&rd2,idx,1.0f,**2**)`; keep the grab (no 0x1401d89a6 hook); hook
0x1402506a0 for pass 2. **This still hits §2.3-4** (the main-view Clear(7) wipes player 1's half of RT 2). You would also
have to set view+0x9dc = 1 for view 1, which turns it into an extracam anyway **[L]**. Not recommended.

## 6. Other paths (Q2c)
- The console branch of CG_DrawActiveFrame (calls at 0x140069210/0x140069258/0x140069261) does the same entity steps for
  `lc != 0`. It needs a second cg_t, and on PC that array has 1 slot (earlier reports) **[C calls, L unusable]**.
- The backend main-view loop handles N views (0x14018e720), but only one per buffer gets its 3D. No other multi-view path
  was found **[L]**.

## 7. Checklist for the next build
1. Delete hook_viewport_grab and its 0x1401d89a6 patch. Delete draw_p2_view. Stop patching 0x1400837b4.
2. Add the per-frame extracam globals and pass drawType 1 to the original (§4).
3. Add the 3 call-site wrappers at 0x14005437e / 0x1400546a6 / 0x140054835.
4. Test with the debug camera first (p2_eye fallback), then the real player 2 eye. Watch for: top half intact, no double
   present/flicker, player 2's body hidden, no crash after the 1st frame.
