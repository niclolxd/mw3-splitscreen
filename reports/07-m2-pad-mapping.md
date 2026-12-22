# 07 — Milestone 2: XInput pad -> player 2 usercmd_t (iw5sp.exe Steam x64)

Tags: **[C]** confirmed from decompiled code, **[L]** likely, **[G]** guess. "cl" = clientActive_t[lc] base 0x1406e26e0
(stride 0xce5c), "kb" = kbutton block 0x140644700 (stride 0x230). The cg copy of player 1's playerState is at
0x14052a084, so cgame globals `0x14052axxx` give ps offsets as (addr - 0x14052a084). P2's ps = `*(u64*)0x141140c30 + 0xb0d8`.

## 0. Corrected usercmd_t layout (0x40)
| Off | Type | Field | Source in CL_FinishMove 0x14007d260 / builders | Conf |
|---|---|---|---|---|
| 0x00 | int | serverTime | `= *(int*)0x14252b62c` | C |
| 0x04 | u32 | buttons | 0x14007c150 + 0x14007d5f0, then `|= cl+0x54` (0x1406e2734, extra bits queued by cgame via 0x1400791d0) | C |
| 0x08/0x0c/0x10 | int | angles = ANGLE2SHORT(cl.viewangles) & 0xffff (`floor(a*182.04445+0.5)`, const 0x1403f42fc = 0x43360b61) | C |
| 0x14 | int | weapon (packed Weapon: low byte = index into WeaponDef table 0x1404e8e60, higher bits = variant) = cg.weaponSelect 0x140539e9c | C |
| 0x18 | int | offhand = cg.equippedOffHand 0x14053ac80 | C |
| 0x1c/0x1d | s8 | forwardmove / rightmove | C |
| 0x1e/0x1f | s8 | two more ClampChar axes written by 0x14007d5f0 (decomp garbled). Not read by Pmove as far as grep shows: send 0 | G |
| 0x20..0x23 | s8 | camera / remote-control bytes (IW-Pad) : send 0 | L |
| **0x24/0x28** | **float** | **gunPitch / gunYaw (degrees)**, = refdefViewAngles 0x140539d60/64 (plus weapon sway) via 0x140079230 from 0x14003a4d0 | C |
| 0x2c/0x30/0x34 | float | gun X/Y/Z offset (sway), 0 when no weapon (0x14006xxxx line ~66222) | C (meaning L) |
| 0x38..0x3f | | 0 (0x3e/0x3f only used by remote-missile path 0x14007e080) | C |

**Important (M1 bug):** the server's fire setup 0x14016be40 takes the shot direction from `gclient+0xae18/0xae1c`, which
ClientThink_real 0x14011f8e0 copies from cmd+0x24/+0x28 (gclient+0xad7c/0xad80), and adds cmd+0x2c..0x34 to the muzzle
origin. Only if `ps+0xac & 0x200000` (turret-type use) it uses ps.viewangles instead **[C]**. The M1 DLL sends zeros there, so
player 2's bullets fly toward world pitch 0 / yaw 0. **Fill +0x24/+0x28 with P2's real view angles** (section 4), offsets 0.
0x140159510 reads the same pair (another trace from the eye; not checked).

## 1. Command -> kbutton -> usercmd bit
Bind command table 0x1404c1870 (char*[0x51]) gives the command index; CL_DispatchButton 0x14007c3a0 switches on it
**[C]**. kbuttons are 0x14 bytes: down[2], downtime, msec, active (+0x10), wasPressed (+0x11). 0x14007c150 sets a bit if
`active || wasPressed`, then clears wasPressed (so a tap shorter than one frame still counts once) **[C]**.

| Action (console default) | Command (idx) | kbutton (kb+) | buttons bit | Conf (bit / meaning) |
|---|---|---|---|---|
| Fire (RT) | +attack (1) | 0x118 | **0x1** | C / C |
| Sprint (L3) | +sprint (0x3d) | 0x1f4 | **0x2**, only if +back not held (0x14007d5f0) | C / C (PM_Sprint 0x140014a80) |
| Hold breath (L3 while scoped) | +holdbreath (0x31) | 0x12c | **0x2000** | C / C (0x14001a5a0 needs ps+0x338==1.0 i.e. fully ADS) |
| L3 console style | +breath_sprint (9) | 0x12c **and** 0x1f4 | **0x2000 + 0x2** | C |
| Melee (R3) | +melee (3), +melee_zoom (0x1b) | 0x168 | **0x4** | C / C |
| Use / activate | +activate (0x33) | 0x17c | **0x8** | C / L |
| Reload | +reload (0x35) | 0x190 | **0x10** | C / L |
| Use+reload (X, console) | +usereload (0xb) | 0x1a4 | **0x20** | C / L |
| Prone held | +prone (0x37) | 0x1b8 | **0x100** (+0x1000) | C |
| Crouch held | +movedown (0x25) | 0xdc | **0x200** (+0x1000) | C |
| Jump (A) | +gostand (0x19) | 0xc8 (jump) when stance==0; 0xf0 (stand) | **0x400** | C / C |
| ADS hold (LT) | +speed_throw (0xd) | 0xb4 (ADS) + 0x1e0 (throw) | **0x800** and **0x80000** | C / L (0x800 = ADS: 0x140014780) |
| ADS toggle | +toggleads_throw (0x3b), toggleads (0x4c), leaveads (0x4d) | flips cl+0 (usingAds toggle); 0x3b also holds 0x1e0 | 0x800 when `kb0xb4.active != cl+0`; **0x1000000** when toggle on and hold off | C / L |
| Frag (RB) | +frag (5) | 0x140 | **0x4000** | C / C (PM offhand 0x14001c240: class ps+0x328) |
| Tactical (LB) | +smoke (7) | 0x154 | **0x8000** | C / C (class ps+0x32c) |
| Night vision | +actionslot N with slot type 3 | — | **0x40000** via cl+0x54 | C (bit) / L (name) |
| Weapon alt mode (M203 etc.) | +actionslot N type 2 -> 0x140075950 | — | **0x400000** (= alt flag, cl+0x30) | C |
| Weapon switch (Y) | weapnext (0x42) / weapprev (0x46) | — | changes cmd.weapon (section 3) | C |
| Stance (B) | +stance (0x17) | stance state cl+0x1c | 0x200 / 0x100 (section 2) | C |
- Unused by any command here: kb+0x1cc -> 0x200 and kb+0x208 -> 0x40000 in 0x14007c150 (dead kbuttons) **[C]**.
- `0x1000` = "a hold-stance key (+prone/+movedown) is down" **[C bit, L meaning]**. Do not send it in the toggle scheme.
- `0x2` and `0x2000` are both set by +breath_sprint; the game sorts it out (hold breath only when fully ADS).
- ADS logic is only built when `cl+0x2094 (snapFlags) & 0x800 == 0` **[C]**; ignore for P2.
- **Use (revive, pick up/swap weapon, triggers):** the server latches `gclient+0xae08 = buttons`, oldbuttons +0xae0c,
  newly pressed +0xae10, latched +0xae14; it special-cases the mask **0x28** (use | usereload) with a "use held" flag
  gclient+0xaef0 (0x14011f8e0) **[C code, L meaning]**. So 0x8 or 0x20 both act as Use. Revive in Spec Ops is a held
  use trigger → **hold 0x20 (or 0x8) continuously** while the pad button is held. Weapon pickup = hold use (hint
  PLATFORM_PICKUPNEWWEAPON / SWAPWEAPONS bound to +activate) **[L]**. Console mapping: X -> 0x20 (reload when nothing usable).
- **New-press logic** lives server side (cmd vs oldcmd: e.g. frag/smoke `cmd & 0x4000 && !(oldcmd & 0x4000)`, 0x14001c240;
  0x40000 same, 0x1400168a0). The DLL sends one cmd per 50 ms server frame, so **latch short presses**: a bit pressed and
  released between two injections must still be sent in the next cmd (copy of kbutton wasPressed), and released in the one after.

## 2. Stance: client state, encoded each cmd [C]
cl+0x1c (0x1406e26fc) = requested stance 0 stand / 1 crouch / 2 prone; 0x14007d5f0 encodes it every cmd:
```
if (+prone held || +movedown held) { stance = 0; bits |= (+prone ? 0x100 : 0x200) | 0x1000; }
else { if (stance==1) bits |= 0x200; else if (stance==2) bits |= 0x100; }   // 0x100/0x200/0x1000 cleared otherwise
```
+stance press (0x14007c3a0 case 0x17): `pressed=1 (cl+0x18); prev=stance (cl+0x20); t0=time (cl+0x24); if (stance!=1) stance=1`.
Release (0x18): `if (pressed && prev==1) stance=0; pressed=0`. While held, 0x14007d5f0: `if (pressed && now-t0 >= 300)
{ stance = (prev==2) ? 0 : 2; pressed=0; }`. So console **B: tap = crouch/stand toggle, hold 300 ms = prone (or stand
from prone)**. Other commands: togglecrouch `stance = (stance!=1)`, toggleprone `stance = (stance==2)?0:2`, goprone 2,
gocrouch 1 (all ignored while a hold-stance key is down). +gostand (A): `if (stance==0) press jump kbutton (0x400) else
stance=0` (stand up, no jump) **[C]**; it also gives 0x400 when the snapshot ps has pm_type 2/3 or ps+0xac bit21 set and
bit25 clear (cl+0x208c / cl+0x2134, ladder/noclip-like) **[C code, L meaning]**.
Client resets of stance the DLL must copy for P2: **spawn** (`ps+0xc & 0x400` → stance=0, 0x140056ac0) and forced-stance
entity events 0xc/0xd/0xe → 0/1/2 (CG_EntityEvent 0x140042540 via 0x14007e040) **[C]**. Practical rule: stance=0 when
P2's `ps+0xc & 0x400`, and resync to the real stance from P2's ps.pm_flags (`ps+0xc` bit0 = prone, bit1 = crouch **[L]**,
see PM_Sprint 0x140014a80 `uVar2 & 3`) if they differ for >0.5 s (covers blocked prone and script-forced stance) **[G design]**.

## 3. Weapon switching
**Server rule [C]** (PM weapon change 0x14001bc40, ps = gclient+0): a change starts when `cmd.weapon != ps+0x330` or
`((cmd.buttons >> 22) ^ (ps+0x334 >> 15)) & 1`, and only to a weapon the player has (0x140027f80). If neither cmd.weapon
nor the current weapon is held, the gun is lowered to "none". **Keep current weapon:** `cmd.weapon = ps+0x330`,
`buttons bit 0x400000 = (ps+0x334 >> 15) & 1`.
**Offhand [C]** (0x14001c240): `if (has(cmd.offhand)) ps+0x324 = cmd.offhand;` Frag/smoke pick the grenade by class
(ps+0x328 / ps+0x32c via 0x140025480), so `cmd.offhand = P2 ps+0x324` ("keep") is enough; 0 is also harmless.
**playerState inventory (P2 ps = gclient+0)**:
| ps+ | Field | Conf |
|---|---|---|
| 0x234 | int heldWeapons[15] (packed Weapon, 0 = empty) (0x14000d820 HasWeapon, 0x1400189f0) | C |
| 0x270 + i*0xc | per-slot state (12 B); byte +2 = remembered alt-mode flag (0x1400189f0 returns it, 0x140074570 passes it) | C (byte +2 meaning L) |
| 0x20c | weaponstate | C |
| 0x324 / 0x328 / 0x32c | offhand weapon / primary offhand class / secondary offhand class | C |
| 0x330 / 0x334 | current weapon / weapon flags (bit15 0x8000 = alt mode) | C |
| 0x4dc / 0x4ec | actionSlotType[4] (1 weapon, 2 altmode, 3 nightvision) / actionSlotParam[4] (cg 0x14052a560/570, 0x14006dee0) | C |
WeaponDef = `((u64*)0x1404e8e60)[w & 0xff]`: +0x60 inventoryType (0 primary, 4 = alt/exclusive group), +0x68 offhandClass **[C]**.
**weapnext/weapprev** = 0x1400706d0(lc, 1/0) → CG_CycleWeapon 0x140074570(lc, dir, 0, 0) → CG_SelectWeapon 0x140072c60 **[C]**.
DLL version for P2 (all reads from P2's ps):
```
blocked if ps+4 >= 6 (dead) || ps+0xc & 0xc08 || ps+0x334 & 0x880 || ps+0x10 & 2 || ps+0xac & 0x201800
           || now - lastSwitch < cg_weaponCycleDelay (dvar* 0x14062cd40, +0x10)            // 0x1400706d0
cur = sel (our own selected weapon, init = ps+0x330); type = (def(cur)+0x60 == 4) ? 4 : 0;
i = index of cur in ps+0x234 (or 0); repeat 15: i = (i + (next ? 1 : 14)) % 15;
   w = held[i]; if ((w & 0xff) && def(w)+0x60 == type) { sel = w; alt = state[i].byte2 && 0x1400271d0(w); break; }
```
(The game's extra branch: if the current weapon's type is neither 0 nor 4, it first returns to cg.lastPrimary
0x140539eac.) Then send `cmd.weapon = sel`, bit 0x400000 = alt. When `ps+0x330` changes on its own (pickup, script
`switchtoweapon`, ammo out), set `sel = ps+0x330` and `alt = ps+0x334>>15 & 1` — i.e. track the server when we have not
requested anything in the last ~1 s **[G design]**. Alt-mode toggle (actionslot type 2, 0x140075950): if the current
weapon has an alt mode, flip `alt`; else switch to the first held weapon that has alt mode with alt=1.
Action slots (D-pad) for P2: type 1 → `sel = ps+0x4ec+slot*4` if held; type 2 → alt toggle; type 3 → pulse 0x40000.

## 4. View angles [C]
PM_UpdateViewAngles 0x140014dc0 → 0x140015130: for each axis
`view[i] = AngleNormalize(SHORT2ANGLE(cmd.angles[i]) + ps.delta_angles[i])`, **delta_angles = float[3] at ps+0x60**,
viewangles at ps+0x10c. Pitch is clamped to [-player_view_pitch_up, +player_view_pitch_down] (dvar* 0x1404e7fe8 /
0x1404e7ff0, default up = 85.0 (0x1403e8e64), down likely 85); on clamp the game **rewrites delta_angles[0] =
clamped - SHORT2ANGLE(cmd)**, so overshoot is absorbed (no dead zone when reversing). Same delta-absorbing clamps exist
for turrets/vehicles (ps+0xac & 0x1800 branch). No clamp when pm_type 1/7 with ps+0x14 bit0. Frozen path
(`ps+0xc & 0x80000`): view = SHORT2ANGLE(cmd)+delta unclamped.
**Spawn / teleport / setplayerangles**: SetClientViewAngle 0x140122e80 (called from ClientSpawn-like 0x140121f70, and from
0x140128a50 / 0x140138f10, likely teleport / script setplayerangles) and the load-game loop 0x140143e40 → 0x140122c10 recompute
`delta = desiredAngles - SHORT2ANGLE(gclient+0xad58 cmd.angles)` using the **last cmd received** (ClientSpawn first
calls SV_GetUsercmd 0x14026a760 to refresh it) **[C]**. So the DLL just keeps continuous accumulators; whatever value
they hold, the player spawns facing the spawn angles. Rules:
1. Accumulators are in cmd space: `accYaw += yawRate*dt; accPitch += pitchRate*dt` (degrees), send
   `ANGLE2SHORT(acc) & 0xffff`, roll 0. Never reset/jump them (a jump = a snap by the same amount).
2. Init (or re-init after DLL/hook restart) from the last cmd the server has: `acc[i] = SHORT2ANGLE(*(int*)(gclient1+0xad60+4*i))`
   (or 0 before P2's first cmd; gclient cmd starts zeroed). Zero snap in both cases.
3. To keep the pitch accumulator from drifting past the clamp, clamp in view space before sending:
   `v = norm180(accPitch + ps.delta[0]); v = clamp(v, -up, down); accPitch = v - ps.delta[0]`.
4. gunPitch/gunYaw (cmd+0x24/+0x28) = `norm180(acc + ps.delta)` with the same pitch clamp; offsets +0x2c..0x34 = 0.
5. Inverted Y / sensitivity: purely DLL side. Optional aim assist: IW-Pad code.

## 5. Movement [C]
0x14007d5f0: `forward = ClampChar(127*frac(+forward) - 127*frac(+back))`, `right = ClampChar(127*frac(+moveright) -
127*frac(+moveleft))` (consts 0x1403e9e34 = 127.0, 0x1403e8ecc = -127.0; ClampChar 0x1402b8140) → range **-127..127**
(send stick*127 after deadzone, `rightmove` positive = right, `forwardmove` positive = forward; invert XInput Y sign
as needed: XInput +Y is up = forward).
**Sprint** (PM_Sprint 0x140014a80): start needs `buttons & 2`, **forwardmove >= 106 (0x6a)**, none of buttons
`0xcc35` (attack, melee, reload, usereload, jump, ADS, frag, smoke), ps not prone/crouch (`ps+0xc & 3`), not
`ps+0xc & 0x801c`, sprint meter available. It keeps running after bit 2 is released; it stops when forward < 106, on any
of `0xcf35` (adds 0x100/0x200), or on a **new** press of bit 2 while sprinting (toggle off). So L3 click = sprint is
correct; do not hold bit 2 while already sprinting if you want "click again to stop" to work.

## 6. Recommended P2 pad map (console MW3 defaults, IW-Pad kDefaultBinds)
| Pad | Behaviour in DLL |
|---|---|
| Left stick | forward/right ±127 (deadzone 0.24, radial) |
| Right stick | yaw/pitch rate into accumulators |
| RT | 0x1 while held (threshold 30/255) |
| LT | 0x800 \| 0x80000 while held (ADS hold) |
| A | stance==0 ? 0x400 : stance=0 |
| B | +stance logic of section 2 (tap crouch, hold 300 ms prone) |
| X | 0x20 while held (reload tap / use hold / revive) |
| Y | weapnext (section 3) |
| LB / RB | 0x8000 / 0x4000 while held (latched) |
| L3 | 0x2 \| 0x2000 while held (+breath_sprint) |
| R3 | 0x4 (latched) |
| D-pad | action slots 1..4 from P2 ps+0x4dc/0x4ec |
| Start/Back | leave to player 1 / menus (single UI context, report 03) |
Per-frame build: `bits = held | latched; latched = 0; stance bits; cmd.weapon/alt/offhand per §3; angles+gun per §4;
forward/right per §5; serverTime as in mw3ss.cpp`. Don't send 0x400 and 0x800 in the same cmd as sprint start (blocked).

## 7. Open points
- 0x1e/0x1f bytes and 0x1000000 server meaning (0x14001be60 adds weapon event 0x17 on it) not fully decoded [G/L].
- 0x80000 with LT: server uses it in 0x14001b070 (fire path with weapon flag 0x200) and as "throw" for grenade-type
  weapons [L]; harmless to send with ADS as the console does.
- Down-pitch default (dvar init 0x1404e7ff0) not read; check at runtime.
