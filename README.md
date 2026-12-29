# MW3 Split-Screen

Local 2-player split-screen Spec Ops and Survival for the PC version of Call of Duty: Modern Warfare 3 (2011),
64-bit Steam build (`iw5sp.exe`), for playing on a TV with two controllers (also meant for Steam Machine / SteamOS
via Proton).

**Status: early test version.** See [CHANGELOG.md](CHANGELOG.md). Working on PC:
- SPLIT SCREEN in the game's own Special Ops menu: map, difficulty, roles, both controllers and "ready" for both players;
  also for the missions that need two players
- two halves, one above the other, side by side or set off against each other as on the consoles (player 2 is drawn through the game's own
  picture-in-picture camera)
- player 2 plays with a controller (move, look, fire, aim, stance, weapons, grenades, sprint, melee, use/revive)
- player 2 HUD: the game's own minimap, crosshair and script messages; both players: weapon and ammo, grenades, equipment
- button pictures as on the consoles (inside the mod; pictures of your own in `<game>\glyphs\xbox` or `<game>\glyphs\ps3` are used instead when they are there)
- aim assist for controllers with the rules and numbers of the console version, for both players, without its swing onto an enemy when taking aim; it can be switched off
- all Special Ops missions and Survival maps can be chosen from the start
- both players count as level 50 in split screen, without changing the saved rank
- Survival: player 2 has their own cash, wave, challenges and wave summary, can ready up (B / Circle) and use the
  armories (the shop opens in their half while player 1 plays on)
- player 2 has first-person hands and gun with the game's own sway, bob, landing dip and reload sounds, pickup prompts, and a pause menu (START) with look sensitivity, invert look,
  aim assist, field of view, restart and quit; either player's menu pauses the game for both

Also runs on SteamOS through Proton (tried with Survival).

Play offline: the 64-bit MW3 still has remote code execution bugs in Special Ops.

## Install

On Linux (SteamOS, Steam Deck, Steam Machine): download `mw3-splitscreen-linux-installer` from the [releases](https://github.com/niclolxd/mw3-splitscreen/releases) and run it in a terminal,
`bash mw3-splitscreen-linux-installer-VERSION.sh`. Everything is inside the file.

Download `mw3-splitscreen-setup` from the [latest release](https://github.com/niclolxd/mw3-splitscreen/releases) and run it: it finds the
game through Steam, installs everything and lets you choose: start with Play in Steam, with an icon of its own, or both. Windows may warn that it does not know the program (it is
not signed). There is also a zip to copy by hand.

## How it works

- `src/launcher.cpp` (`mw3ss.exe`): starts `iw5sp.exe` and loads `mw3ss.dll`.
- `src/mw3ss.cpp` (`mw3ss.dll`): hooks the game. Player 2 is the second client of the game's own Spec Ops co-op
  mode, hosted locally with no network; its input is built from a controller each server frame.
- `FEASIBILITY.md` and `reports/` hold the reverse-engineering notes for each milestone.
- `src/setup.cpp`: the setup program.
- Build: `sh build.sh` (llvm-mingw), with test commands: `sh build.sh test`. Package: `sh tools/package.sh VERSION`.

This repository holds only original code, patches and notes. It contains no game files: you need your own copy
of Modern Warfare 3 on Steam.

The mod stands on its own feet: [docs/PRINCIPLES.md](docs/PRINCIPLES.md).

## Bug reports

Please use the form under [Issues](https://github.com/niclolxd/mw3-splitscreen/issues/new/choose) and add the file `mw3ss.log` from the game folder.

## Contributions

This is a personal project and does not accept outside contributions (pull requests are not reviewed or merged).
