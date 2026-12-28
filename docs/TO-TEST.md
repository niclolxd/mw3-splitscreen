# What to look for next

For whoever works on this, person or AI. The aim: find faults before a player does, and fix each one everywhere at once.

## How to go about it

1. **Say which kind it is.** *Universal*: in the engine or a shared script; fix it there, once, for all missions. *Per game*: the three mods (World at War, MW2, MW3) are separate
   programs; a fault found in one is likely in the other two, so check them the same day. *One scene*: a mission's own script; only then fix the mission.
2. **Search instead of waiting.** Nearly every fault so far was one of these:
   - a script uses `level.player`, `get_players()[0]` or entity 0 (distance, looking at, touching, rumble, who is the target)
   - the engine does something for local client 0 only, or keeps ONE value for both halves (a timer, a list, a fade, a sound channel): the second half uses it up or overwrites it
   - the game believes the second player sits at another computer and waits for a message from there, or sends one there
   - something is worked out from player 1's camera (sound, fog, shadows, effects, level of detail)
3. **Test the players apart.** Player 1 stays at the start, player 2 goes far ahead alone; then the other way round. Side by side nearly everything looks right.
4. **Measure before and after** with a line in the log of a test build, and count. "Sounds right" is not a result.
5. Write down what was not tried, here and in the changelog. Take a line out only when it was seen in play.

## Known open in MW3

- [ ] Crosshair green over the other player: both players, near and far, and not through a wall. Player 1's crosshair and scopes in all three layouts and with another HUD SIZE
- [ ] Change the resolution in the options, then play for two: the pause menu of player 2 and the ammo in the usual font (`hud_font`). `vid_restart` in the mailbox ENDS the match
- [ ] Player 1's controller is our own code since 12-28 (`p1_buttons`, `hook_p1_mouse`, `hook_p1_remote`): with real pads of both kinds in missiles, drones and hacked turrets, behind mounted guns, in the armories, in the campaign and alone
- [ ] Player 1's prompts at the armories and in a dog attack, with a controller, on both kinds of pad
- [ ] `!render W H` in a test build imitates a lower render size: look at drones, scopes and cameras of both players with it
- [ ] `MW3SS_RENDER=1152x648` in the environment of a test build really draws at that size (after `vid_restart` in a match); look at every place of the halves with it, by eye: a count of black strips does not see a strip of the other picture
- [ ] The scripts of the missions themselves (`so_*.ff`) have not been searched for `level.player`; the 78 shared ones have, for distances only: all found are corrected (`shout_distance_here`). Not searched: looking
      directions, touching an area, rumble. The scripts are compiled, so text cannot be replaced as in MW2: correct the answer of the engine's function at that place instead
- [ ] Mission scripts first: rumble, shaking and rockets, which were player-1-only in MW2
- [ ] A dying soldier's last grenade beside player 2; answers and names of places called out near player 2 alone
- [ ] A long mission with much radio to its end (only the first minute of four was watched after the change)
- [ ] The Delta camp: the white square on the door in both halves; compare it with the plain game
- [ ] The corner with real items in every direction of the D-pad; controllers swapped; how strong rumble feels to two people
- [ ] Missions never played through for two: see the list in the changelog of the first version
- [ ] Steam Machine: this version

## The same list for every mission (tick per mission, players apart)

- [ ] Start, checkpoint, restart, both down, mission end, on to the next one: nothing left over (fog, messages, hints, sounds)
- [ ] Each player: every weapon kind, mounted guns, grenades, knife, picking up, swapping; bullet holes, shells, muzzle flash, sound of both
- [ ] Each player: hints and buttons of their own pad, objective markers, compass, stance, ammo, hit marks, damage arrows
- [ ] Enemies: shout, see, chase and shoot whichever player is near; areas that send enemies also react to player 2 alone
- [ ] Vehicles, companions, doors: do they wait for player 1 only?
- [ ] Rumble, shaking, slow motion, flash, blur, water, night vision: in the right half, and both when both are hit
- [ ] Radio and speech: every line once, none missing, the mission goes on after it
