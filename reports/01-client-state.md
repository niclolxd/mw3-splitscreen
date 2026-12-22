# 01: Local client state and split-screen control logic (iw5sp.exe, MW3 SP x64)

Agent area: MAX_LOCAL_CLIENTS, the per-local-client global arrays, the `*splitscreencontrol` commands and their flag,
and the localClientNum/controller mapping helpers.
Sources: `export/decomp_*.c`, `export/functions.txt`, `export/strings.txt`, and raw bytes of `bin/iw5sp.exe`. I checked
the raw bytes with two small read-only scanners (in my scratchpad): RIP-relative xrefs and absolute pointers.
Confidence tags: **[confirmed]** = read from code or bytes; **[likely]** = strong inference; **[guess]**.

## TL;DR
- **MAX_LOCAL_CLIENTS = 1 in this build.** Functions still take a `localClientNum` argument and still compute
  `lc * stride` with the right console strides, but every per-local-client global array has room for **exactly one**
  slot. Unrelated globals start right where slot 1 would be. No loop anywhere steps through local clients by a client
  stride.
- The engine itself says so: `fx_profile` / `fx_mark_profile` ("specify which local client, with '1' being the first")
  are registered with **max = 1** (that is `MAX_LOCAL_CLIENTS` in IW source).
- The four commands `forcesplitscreencontrol`, `forcenosplitscreencontrol`, `incnosplitscreencontrol` and
  `decnosplitscreencontrol` are registered, but **all four handlers point to one empty `ret` function**. The
  "splitscreen controls enabled" flag they used to set (`0x140717484`) is **never written** anywhere in .text, so it is
  always 0.
- The mapping helpers are **constant stubs**: controller->localClient returns `lc=0, true`; isActive is `lc==0` / `lc<1`;
  ClientNum->controller returns 0 (ICF-folded `return 0`).
- Verdict: **(c) compiled for one local client**, with useful leftovers: the per-client indexing code and strides,
  and the console split-screen branches still compiled behind the dead flag.

## 1. MAX_LOCAL_CLIENTS and the per-local-client arrays

### 1.1 Direct evidence of the constant
- `0x1403fc1b0`/`0x1403fc210` strings; registration in decomp_0.c:122552-122558 [confirmed]:
  `Dvar_RegisterInt("fx_profile", 0, 0, 1, ...)` and `Dvar_RegisterInt("fx_mark_profile", 0, 0, 1, ...)`.
  `FUN_1402c46d0` is Dvar_RegisterInt(name, default, min, max, flags, desc) (checked against other calls, e.g.
  `bg_foliagesnd_slowinterval`, 1500, 0, INT_MAX). In IW source, max is `MAX_LOCAL_CLIENTS`, so **1** here.
  Console builds would show 4.

### 1.2 Per-local-client arrays: stride vs. room (all [confirmed] unless noted)
How I checked: for each `base + lc*stride` array I listed every global the exe references inside
`[base+stride, base+2*stride)`. If slot 1 is already used by other, directly addressed objects, the array has 1 slot.

| Array (IW name, my naming confidence) | Base | Stride | What sits where slot 1 would be | Slots |
|---|---|---|---|---|
| clientUIActive_t (keyCatchers at +0, connectionState int at +8; `[lc*100]` ints) [likely name] | 0x1406e2550 | 0x190 | 0x1406e26e0 = the clientActive base | **1** |
| clientActive_t (viewangles 0x1406e2738/273c per IW-Pad; snap/serverTime fields; uses at decomp_0.c:72407-74666) [likely name] | 0x1406e26e0 | 0xce5c | 0x1406ef53c+: other globals, e.g. dvar ptr `requirestats` 0x1406ef570 | **1** |
| clientConnection_t (`FUN_140078cb0` returns `&DAT_14064e6dc + lc*0x3618`; reliable cmd buffer at +0x3418) [likely name] | ~0x14064c6d0 | 0x3618 | 0x14064fce8+: other globals | **1** |
| kbutton block (`FUN_14007c150`, `lc*0x230`, +yaw/pitch/attack buttons) [likely] | ~0x1406446f0 | 0x230 | 0x14064493c+: playerKeys | **1** |
| PlayerKeyState / bindings (`FUN_14007eaf0` = Key_SetBinding, IW-Pad keyBindStr 0x140644a6c, `lc*0xd28`) | ~0x14064493c | 0xd28 | 0x140645670: a separate 0x20 x 0x118 array (init loop in `FUN_14007acb0`) | **1** |
| per-lc UI/input state, keys `[lc*0x6020 + k*0x2005]` (decomp_1.c:160573-160742) [name unsure] | 0x141f07980 (null check `lc*0x6020 != -0x141f07980`) | 0x6020 | 0x141f0d9a0+: many globals (0x141f0dac0 table, 0x141f0ecc8) | **1** |
| small per-lc flags `lc*0x14` (0x141f0ecc8) and `lc*0xf8` (0x141f0ece0) | 0x141f0ecc8 / 0x141f0ece0 | 0x14 / 0xf8 | next array starts right after | **1** |
| renderer per-lc block A (`FUN_1400de990`) [role guess: view/scene] | 0x140de0d80 | 0x4e0 | 0x140de1280 = block B | **1** |
| renderer per-lc block B (`FUN_1400de9b0`; init `FUN_1400de9f0` memsets 0x113280) | 0x140de1280 | 0x113280 | 0x140ef4500 = block C, exactly base+stride | **1** |
| renderer per-lc block C (`FUN_1400de9d0`) | 0x140ef4500 | 0x39a80 | 0x140f2df80+: other globals | **1** |
| gamer profile / settings, working copy (`FUN_14008a5b0`, `lc*0x717c`) | 0x140708e00 | 0x717c | 0x14070ff80 = saved copy of the same profile (memcpy dst) | **1** |
| per-controller live/session ints (`DAT_1425cd4dc/1425d3bd8/1425d3bdc + ctrl*4`, decomp_2.c:381, decomp_1.c:203726) | 0x1425d3bd8 etc. | 4 | 0x1425d3bd8 and 0x1425d3bdc are neighbouring `int[1]` arrays | **1** (MAX_GPAD/controllers also 1) |

Note: a large stride with code still computing `lc*stride` while the next object follows directly is exactly what you
get when the console source is compiled with `MAX_LOCAL_CLIENTS 1`. The indexing stays and the storage shrinks.
- Loops: there is **no** `+= 0xce5c / 0x3618 / 0x717c / 0x6020 / 0xd28 / 0x230 / 0x190 / 0x113280 / 0x39a80 / 0x4e0`
  stepping anywhere in the decomp (grep). The console `for (lc = 0; lc < MAX_LOCAL_CLIENTS; lc++)` loops became single
  straight-line bodies. [confirmed by absence]
- Many call sites pass a literal 0 for localClientNum, e.g. `FUN_140009eb0(0)` 37 times,
  `FUN_140009ea0(0)`/`FUN_140243960(0)` in decomp_2.c:76735-76747, `FUN_14008df40(0)` at decomp_0.c:53803/72568/77849.
  [confirmed]
- Other strides that look per-client but are not local clients: `0x14d70` at 0x141d33780 is iterated `< 5` / from 3
  (decomp_1.c:135590), so it is a world/system table, not lc. [confirmed]

## 2. The split-screen control commands

Registration: `FUN_14008df50` @ 0x14008df50 [confirmed from bytes]:
```
Cmd_AddCommand("incnosplitscreencontrol",   0x1400045f0, &cmd_140717490);
Cmd_AddCommand("decnosplitscreencontrol",   0x1400045f0, &cmd_1407174a8);
Cmd_AddCommand("forcenosplitscreencontrol", 0x1400045f0, &cmd_1407174c0);
Cmd_AddCommand("forcesplitscreencontrol",   0x1400045f0, &cmd_1407174d8);
```
- I decoded the handler pointer by hand from the `lea rdx,[rip-0x89972]` at 0x14008df5b and the next three leas:
  all four give **0x1400045f0**, whose bytes are `C2 00 00` = `ret 0`. It is the shared empty function that Ghidra
  labels `_guard_check_icall` (351 references, so this is identical-code folding of every empty void function).
  **The four commands do nothing on PC.** [confirmed]
- Their callers still exist: `Cmd_ExecuteSingleCommand(0,0,"forcesplitscreencontrol CL_CoOpSendConnectRequest")`,
  then `"forcenosplitscreencontrol ..."` right after it (decomp_0.c:76924-76925, also :77006-77007). They also send
  `Cbuf_AddText(0,"forcenosplitscreencontrol CL_StartLobbySessionAndListenServer\n")` (decomp_0.c:78518).
  The argument is the console "reason" string used for ref counting. The force/forceno pairs show that console co-op
  turned split-screen controls on/off around online co-op connect. [confirmed calls; purpose likely]

### The flag: `0x140717484` = "splitscreen controls enabled" (console name probably `cl_splitscreenControls` / similar) [likely name]
Companion `0x140717488` = primary/active controller index [likely]. Both are BSS globals next to a small state machine
(0x14071747c/0x140717480, three 0x70-byte structs at 0x140717330/3a0/410).
- **Writes: none.** I scanned all .text RIP-relative refs to 0x140717484/0x140717488. Every hit is a `cmp [rip],0`,
  `cmp [rip],reg` or `mov reg,[rip]`. The hits that seem to touch them by stores (0x14008d6e8, 0x14008d8e2/8e8) are
  false positives of the scanner: they really address 0x140717480/0x14071747c. So the flag is always 0 and the
  controller index is always 0. [confirmed]
- Readers of 0x140717484 (the code that would run differently if the flag were 1):
  - `0x140088f39` in `FUN_140088f10`: blocks saving difficulty to the profile ("Difficulty values cannot be saved to player profiles when splitscreen controls are enabled.").
  - `0x14008a6b7` in `FUN_14008a5b0` (profile load for a controller): `if (!flag && ctrl != primaryCtrl) FUN_14008bd20()`.
  - `0x14008bd31` in `FUN_14008bd20` (exec a profile's binds): `lc = flag ? FUN_140009eb0(ctrl) : 0;` then
    `resetViewport`, `unbindall`, the profile's bind config, `ui_updateMousePitch` executed **for that lc**.
    This is the console path that gives each split-screen client its own binds.
  - `0x14022c2e5` in `FUN_14022c2d0` (xblive presence): `if (loggedin && (!flag || FUN_14008df40(0)))`.
  - `0x140240338` in `FUN_140240230`: re-exec config for the primary controller only when `!flag && primary != 1`.
  - `0x140243192` in an unnamed stub between 0x14024318b and 0x1402431b0: `if (!flag && requirestats) FUN_1402f2580(0)`.
  - `0x140243962` in `FUN_140243960`: `return flag || requirestats`.
- Readers of 0x140717488 (primary controller): 0x14008a6c0, 0x14008bd31, 0x140158646 (`FUN_140158640`, gamertag/name
  of primary controller), 0x14022c2e5, 0x140240341, 0x14026b2c1 (`FUN_14026b220`), 0x14028d901 (`FUN_14028d800`,
  case 8).
- The `splitscreen` dvar is registered (`Dvar_RegisterBool("splitscreen",0,0x2000)` decomp_2.c:77119; store at 0x1402ec5d0
  into 0x1427932e8). **No code reads that pointer** (only the store). Menus or scripts may still read it by name. [confirmed for code]
- UI expression names `splitscreenplayercount`, `splitscreenactivegamepadcount`, `getsplitscreencontrollerclientnum`,
  `issplitscreenonlinepossible`, etc. sit in a name table starting at 0x1404d21d0 (indices 361, 362, 566, 588...). I did
  not trace their implementations (no direct xref to the table found). Agent for UI/menus should check them; I expect
  constant answers (count 1). [guess]

## 3. Mapping helpers (all constant stubs) [confirmed bytes]
| Address | Bytes | Behaviour | Likely IW name |
|---|---|---|---|
| 0x14008df10 | `c7 02 00 00 00 00 b0 01 c3` | `*outLc = 0; return true;` (callers: decomp_2.c:382-1107, decomp_1.c:203726, as `(ctrl, &lc)`) | CL_GetLocalClientNumForController-style |
| 0x14008df30 | `85 c9 0f 94 c0 c3` | `return lc == 0;` | CL_IsLocalClientActive / IsPrimaryLocalClient [likely] |
| 0x14008df40 | `83 f9 01 0f 9c c0 c3` | `return lc < 1;` (= `lc < MAX_LOCAL_CLIENTS` or `< activeCount`, folded to 1) | CL_IsLocalClientInUse-style [likely] |
| 0x140009eb0 | `33 c0 c3` | `return 0;` (370 refs, ICF-folded, so several functions share it) | among them CL_ControllerIndexFromClientNum / LocalClientNumFromController (used as `lc = f(ctrl)` in FUN_14008bd20 and `ctrl = f(lc)` before per-controller arrays) |
| 0x140009ea0 | `32 c0 c3` | `return false;` (53 refs, ICF-folded) | includes per-lc boolean queries (e.g. decomp_0.c:33656, decomp_1.c:160757) [guess for which] |
| 0x14008a5a0 | `b0 01 c3` | `return true;` (147 refs, folded) | too ambiguous to name |
| 0x1400045f0 | `c2 00 00` | empty | the 4 split-screen command handlers (plus every other empty void) |

I found no real loop that counts active local clients (no `CL_GetLocalClientActiveCount` with a loop). The count is
folded into the `lc < 1` / `lc == 0` stubs above. Because of identical-code folding you **cannot patch** 0x140009eb0,
0x140009ea0 or 0x14008a5a0 in place: they serve unrelated functions too. Each relevant call site would have to be
redirected. 0x14008df10/30/40 look unique (distinct bytes), but each of them could still be shared with other trivially
identical functions. [likely]

## 4. Verdict for this area: (c) compiled for one local client, with leftover scaffolding

What is still there:
- Most client-side functions still take `localClientNum` and index with the console strides (0x190, 0xce5c, 0x3618,
  0x230, 0xd28, 0x6020, 0x717c, the renderer 0x4e0/0x113280/0x39a80).
- The console split-screen branches (per-lc bind exec, profile handling, presence) are still compiled, gated on
  0x140717484.
- The command names and the UI expression names still exist.

What is gone:
- Storage: every array holds exactly 1 slot, and other globals sit directly behind it.
- The loops over local clients (now single bodies).
- The command handlers (empty).
- The mapping/count helpers (constants).
- Per-controller arrays sized 1.

What split-screen would need (my area only):
1. **Relocate every per-local-client array** to new memory with 2 slots: allocate in a DLL, then patch every
   RIP-relative `lea/mov` of each base (and of the field addresses Ghidra shows as `DAT_base+off`) to point there.
   The stride math already works, so only the base references move. That is hundreds of patch sites per array. It
   can be done with a scanner like the one I used, but it is a big and error-prone job: the client/cg/renderer arrays
   alone mean thousands of sites, and the cg_t arrays (not covered here) are likely the worst.
2. **Restore the loops** that console code runs per local client (CL frame, snapshot parse, cgame draw per viewport,
   input per controller). They were straight-lined with lc=0 and have to be rewritten as hooks that call the body for
   lc=0 and lc=1.
3. **Re-implement the helpers** as real functions (lc<->controller maps, active count, isActive), redirecting each call
   site, because the folded stubs are shared.
4. Implement the four commands (ref-counted flag at 0x140717484) or just set the flag. Note: setting 0x140717484=1 by
   itself only switches the few gated branches listed in section 2 (binds per lc, profile save rules). It does **not**
   create a second client.
Overall, from this area's evidence there is no switch to turn on. A second local client would have to be added
almost from scratch on top of the leftover indexing code. Expect this part alone to be a large reverse-engineering
project.
