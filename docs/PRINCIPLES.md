# Principles

**The mod must keep working when something we do not control goes away.** This holds for other mods, web pages, download servers and Steam.

1. No parts of other projects. What we need, we write ourselves.
2. Where one is still in use, it is inside our release, in the exact version we tested. Never "the newest", never fetched during the setup.
   If its licence does not allow that, we do without it.
3. The Windows setup and the zip hold everything and need no internet connection.
4. The mod does not talk to any server. It needs nothing from Steam beyond what the game itself asks for, and the setup also takes a game folder
   chosen by hand.
5. Whatever is needed to build the mod is kept as a copy: this source, the notes and the compiler.
6. The game's own files stay recoverable: uninstalling puts everything back.
7. The button pictures the mod draws in hints and menus are our own drawings (assets/glyphs, put into the mod by tools/make-glyphs.sh); nothing taken from the games or the consoles ships.

What we cannot promise: the game is sold with Steam's copy protection. The mod does not remove it, so the game itself has to be able to start.

## In use now

IW-Pad v0.1.3 (controller of player 1) is the one part that is not ours. It lies in the release itself, the exact version we tested, checked by SHA-256 when the release is built. It is to be replaced by our own code.