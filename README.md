# MW3 Split-Screen (work in progress)

Goal: local 2-player split-screen Spec Ops for the PC version of Call of Duty: Modern Warfare 3 (2011),
64-bit Steam build (`iw5sp.exe`), for playing on a TV with two controllers (also on Steam Machine / SteamOS via Proton).

Status: Phase 1, feasibility study. Finding out whether the PC build still contains the console split-screen code
(several local players, per-player views, HUD and input) and how much has to be rebuilt.

This repository holds only original code, patches and notes. It contains no game files: you need your own copy
of Modern Warfare 3 on Steam.

Tools used: Ghidra 12.2 (`tools/ghidra-scripts/ExportAll.java` exports decompiled code for searching).
Reference: [IW-Pad](https://github.com/GalvarinoDev/IW-Pad) (controller support for this build).

## Contributions

This is a personal project and does not accept outside contributions (pull requests are not reviewed or merged).
