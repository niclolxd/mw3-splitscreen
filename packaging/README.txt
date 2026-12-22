MW3 SPLIT-SCREEN (Spec Ops and Survival, 2 players on one screen)
==================================================================
For Call of Duty: Modern Warfare 3 (2011) on Steam, 64-bit single player / Special Ops (iw5sp.exe).
Early test version. Play OFFLINE: the 64-bit MW3 still has remote code execution bugs in Special Ops.

INSTALL
1. Copy mw3ss.exe, mw3ss.dll and iw-pad.dll into the game folder (next to iw5sp.exe).
   Steam: right-click the game > Manage > Browse local files.
2. Start the game with mw3ss.exe instead of the normal launcher.
   - Windows: double-click mw3ss.exe (Steam must be running).
   - Steam Machine / Steam Deck / Linux (Proton, not tested yet): set the launch option to
       bash -c 'exec "${@/iw5sp.exe/mw3ss.exe}"' -- %command%
     and in Steam Input use a gamepad layout for each controller.
   Starting iw5sp.exe directly runs the game without the mod.

PLAY
1. Connect two controllers. Player 1 uses the first Xbox-style one (IW-Pad), or mouse and keyboard if only one
   controller is connected; player 2 uses the other one. A PS5 or PS4 controller works for player 2 directly
   (USB or Bluetooth), even when Steam does not present it as an Xbox controller.
2. Open Special Ops in the main menu and choose SPLIT SCREEN (or press START on player 2's controller at any menu).
3. In the lobby player 1 picks Survival or a Spec Ops mission, the difficulty and, in missions with two roles, who plays
   which. The two cards at the bottom show both controllers.
4. Both players press ready. After a short countdown the mission starts: player 1 on the top half, player 2 on the
   bottom half. Firewall and Fire Mission, which need two players, work too.
5. When the mission ends you are back in the lobby.

PLAYER 2 CONTROLS
  Left stick  move              Right stick  look
  RT          fire              LT           aim down sights
  A           jump / stand up   B            crouch (hold: prone)
  X           tap: reload   hold: use, revive, pick up a weapon
  B           between Survival waves: ready up (also player 1 on a controller)
  Y           next weapon       LB / RB      tactical / frag grenade
  L3          sprint            R3           melee
  D-pad       equipment (claymores, air support, underbarrel)

KNOWN LIMITS
- Player 1's controller settings (sensitivity, invert, deadzone, aim assist): pause, Options, Look.
- START opens a pause menu for either player and pauses the game for both. Player 2's look settings are kept in
  mw3ss.cfg.
- Change the screen resolution in the main menu, not during a mission.
- A level that uses its own picture-in-picture camera has it turned off while split screen is on.

FILES
  mw3ss.exe    launcher: starts the game and loads the mod
  mw3ss.dll    the split-screen mod (writes mw3ss.log in the game folder)
  iw-pad.dll   IW-Pad, controller support for player 1 (see third-party/)
Uninstall: delete these three files.
