MW3 SPLIT-SCREEN (Spec Ops and Survival, 2 players on one screen)
==================================================================
For Call of Duty: Modern Warfare 3 (2011) on Steam, 64-bit single player / Special Ops (iw5sp.exe).
Early test version. Play OFFLINE: the 64-bit MW3 still has remote code execution bugs in Special Ops.

INSTALL
1. Easiest: run mw3-splitscreen-setup.exe. It finds the game, installs everything and can uninstall it again.
   By hand (zip): copy mw3ss.exe, mw3ss.dll and iw-pad.dll into the game folder (next to iw5sp.exe).
   Steam: right-click the game > Manage > Browse local files.
2. Start the game with mw3ss.exe instead of the normal launcher.
   - Windows: the desktop shortcut, or double-click mw3ss.exe (Steam must be running).
   - Steam Machine / Steam Deck / Linux: get mw3-splitscreen-linux-installer.sh from the releases on GitHub, right-click it in
     Desktop Mode, make it executable under Properties > Permissions, and run it (or: bash mw3-splitscreen-linux-installer.sh).
     It finds the game, installs the mod and shows the launch option to set in Steam:
       bash -c 'exec "${@/iw5sp.exe/mw3ss.exe}"' -- %command%
     and in Steam Input use a gamepad layout for each controller.
   Starting iw5sp.exe directly runs the game without the mod.

PLAY
1. Connect two controllers. Player 1 uses the first Xbox-style one (IW-Pad), or mouse and keyboard if only one
   controller is connected; player 2 uses the other one. A PS5 or PS4 controller works for player 2 directly
   (USB or Bluetooth), even when Steam does not present it as an Xbox controller.
2. In the main menu open Special Ops and choose SPLIT SCREEN, under SOLO PLAY. (It takes the place of STORE.)
3. Choose Survival or Missions, then a map. Both players are shown under its picture. Missions also have a difficulty
   and, some of them, two roles to share out.
4. Both players press ready. After a short countdown the mission starts. "Player 1's half" is where
   player 1 plays: top, bottom, left, right or classic (as on the consoles). Y (Triangle) swaps the two controllers. Firewall and Fire Mission, which need two players, work too.
5. When the mission ends you are back at the list.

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
- START opens a pause menu for either player and pauses the game for both. Look settings, field of view, rumble and the size of
  the HUD are set there and kept.
- Change the screen resolution in the main menu, not during a mission.
- A level that uses its own picture-in-picture camera has it turned off while split screen is on.

FILES
  mw3ss.exe    launcher: starts the game and loads the mod
  mw3ss.dll    the split-screen mod (writes mw3ss.log in the game folder)
  iw-pad.dll   IW-Pad, controller support for player 1 (licence and source: see the IW-Pad files)
  mw3ss.cfg    settings
Uninstall: run the setup again and choose Uninstall, or delete these files, mw3ss.log and noship_create_steam_appid.txt.
If you set the launch option in Steam, clear it, too: the game does not start with it any more.
