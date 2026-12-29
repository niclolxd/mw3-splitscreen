# Changes

## v0.6.2 (2026-12-28)

- Starting to aim no longer swings the view onto an enemy, with any gun, for both players: it felt like a jerk. Turning slower near an enemy, following one who moves past and the turn of the knife stay. Not tried in the game yet

## v0.6.1 (2026-12-28)

- Side by side, player 1's crosshair was only half as large as player 2's, and its gap did not show where the bullets go. It also changed with HUD SIZE, in every layout. Same gun, same crosshair now (seen in pictures, side by side)
- The crosshair turns green over the other player, for both, as far as the gun reaches. The game itself does that for its own soldiers only. Not seen in play yet
- After a change of the video settings the pause menu of player 2 and the ammo came in another, smaller font until the game was started again. Not tried yet
- Player 2 with a real controller (DualSense) in Survival, four waves: moving, aiming with the aim assist, buying, changing guns, pausing and changing the layout

## v0.6.0 (2026-12-28)

- **All Special Ops missions and Survival maps can be chosen from the start.** Their groups opened with the rank (up to 24); now none needs one. Rank, stars and best times stay as they are
- **Turning with the stick and the aim assist follow the rules and numbers of the console game**, for both players (`src/aim.h`): the stick's curve, slower turning while an enemy is near the crosshair and in the gun's range,
  the view following an enemy who moves past, swinging onto the nearest one when starting to aim, and the turn and the step of the knife (player 2 had neither; player 1's is the game's own).
  Measured in Survival with simulated controllers. AIM ASSIST in either pause menu still switches it off (tried for player 2). Not tried: with a real controller, behind a mounted gun, with a riot shield, two guns at once
- **SPLIT-SCREEN in player 1's pause menu**: classic, left and right or top and bottom, who has which side, and the size of the HUD, seen at once. It stands where LOWER DIFFICULTY is, which cannot be used in a match for two; playing alone the menu is unchanged
- Classic view: the ammo of the lower half stood far from its corner, near the middle of the picture. It is in the corner now, as in the other layouts
- The picture of the Predator missile at the D-pad was a sheet with all its frames at once; it is the turning missile now
- Shortcuts of the menus that only had a key have buttons now, and the hints show them: Friends (Y), Filter (X), pages (LB, RB), top and bottom of the leaderboards (LT, RT). Seen with a simulated controller; every menu that could be opened was walked through with it, and each row was reached
- **Player 1's controller is the mod's own code now; IW-Pad is no longer needed or included.** The setup removes the copy it once installed (one you installed yourself stays, but is not loaded any more).
  Turning and walking were measured before and after and are the same; the look settings are taken over from the game's config. PlayStation controllers work for player 1 as well.
  Settings of player 1 stand at the bottom of the pause menu, when playing alone too. Playing alone shows the PC version's own HUD again, without the console style one IW-Pad made
- When player 1's controller dropped out in the pause menu, that counted as all buttons at once and changed the settings
- "Back ESC" in the game's menus shows the B (Circle) button when a controller is used
- Not tried: player 1 with a real controller on the new code (tried with a simulated one: menus, lobby, pause, moving, aiming, shooting, grenades, knife, reviving), a PlayStation controller for player 1, steering missiles and drones, mounted guns, the armories, the campaign and playing alone
- When the game draws at a lower size than the screen has (as on a Steam Machine), the two halves were cut in the wrong place: a strip of one player's picture (seen best with the thermal cameras of the AC-130) stood in the other half, and the strip now and then flashed black.
  Put right for player 2, for player 1 in the right or lower half, and for the wiping before each picture. Tried on Windows at 1152 x 648 shown at 1280 x 720, in the AC-130 and the security camera mission, with either player at the camera; in 388 pictures no black strip, before 2 in 144
- Player 1's prompts showed codes such as "iwpad09" where a button belongs (dog attack, armories). The buttons are there now (seen in the AC-130 mission with the settings IW-Pad had left behind; the dog attack and the armories themselves not yet).
  Crouch, prone, previous weapon, scores and pause have their buttons too
- Player 1's half can be changed in player 2's pause menu as well (rows SCREEN LAYOUT and PLAYER 1 POSITION)
- The setup asks how the game shall start with the mod: with Play in Steam (it sets the launch option itself, launch options of your own stay), with an icon of its own, or both; run again it changes that, and uninstalling takes it back.
  On Linux everything is inside the installer now, nothing is downloaded. Not tried: closing Steam from the setup on Windows, and starting the game from the new icon on Linux
- Enemies beside player 2 alone were silent: the game lets soldiers shout only near player 1. Now it is the nearer of the two players that counts (tried in Survival: before, none of 26 shouts came from
  farther than 1500 units from player 1; now enemies 33 units from player 2 and 2080 from player 1 shout). The same for a dying soldier's last grenade, which is not dropped right beside a player (not tried in play)
- The voice on the radio could fall silent for good after a line: about half of the lines never told the mission that they were over. All do now (seen in four missions; a mission that had fallen silent was only seen in MW2, whose code is the same)
- Buttons have the size they have on the consoles (taken from the fonts of MW2 on the PS3, the same engine). The round Xbox buttons are as large as the PlayStation ones
- The corner with the ammo is laid out as in a video of the console: the D-pad on the right, always there, the ammo on a line to its left, the grenades below it
- The arrow of the mouse is above our lobby, no longer below it; texts stand in the middle of the highlighted line
- Not tried: the new corner with real items on every direction (seen with stand-ins); the larger Xbox buttons in a picture of this game (seen in MW2, the code is the same)
- Button pictures: after about three of them on the screen everything drawn later was missing, texts too (each was made of hundreds of small rectangles, and the game's list of things
  to draw was full). Each is one picture now
- The D-pad cross at the ammo is that of each player's own pad
- The D-pad no longer shines through the pause menu
- The simple drawn buttons of older versions are gone; if a picture cannot be read, the name of the button stands there
- Tried with a test program: all 27 buttons in four sizes, an Xbox pad and a PlayStation pad for either player

## v0.5.1 (2026-12-25)

- **The buttons in hints, menus and labels are pictures, as on the consoles**: the mod carries a picture of every button, in an Xbox set and a
  PlayStation set, and draws the one that belongs to the controller in that player's hands (DualSense or DualShock 4: cross, circle, square, triangle,
  L1..R3; Xbox pads and the Steam Controller: A, B, X, Y, LB..RT). With two different pads each half follows its own.
- A picture of your own is used instead when it lies in `<game>\glyphs\xbox\...` or `<game>\glyphs\ps3\...` (same file names, PNG). None is needed:
  the mod works without that folder.
- The D-pad of the equipment cluster (bottom right of each half) is the console's own cross now, not a plain square.
- Player 2's button in a hint sat far to the right, in the middle of the other half: the half's left edge was counted twice. Fixed.

Not tried:
- A real PlayStation pad: the pictures were checked on screen with the Steam Controller (Xbox set) and the DualSense was seen in the lobby, but the
  hints were only measured in pictures of the test build
- The lit arm of the D-pad (the direction pressed) is not drawn; the cross is plain
- Xbox pads borrow the PlayStation cross for the D-pad: one picture serves both


## v0.5.0 (2026-12-25)

- **Classic layout**, as on the consoles: two pictures set off against each other, the map of each player in the black corner beside their picture. In the lobby under PLAYER 1'S HALF:
  CLASSIC, TOP or CLASSIC, BOTTOM. Sizes and places were measured in a video of the console version; the rest of the HUD is as in the other layouts
- The number of the wave and of the enemies stand at the top there, where the map was
- There the directions (N, NE, E ..) stand outside the map: above it for the upper picture, below it for the lower one
- Tried with a test program on all 18 maps; nobody has played with it yet

## v0.4.1 (2026-12-25)

- Swapping the controllers in the lobby (Y): pressed by player 2, it swapped them and at once back again. Now both players can do it.

## v0.4.0 (2026-12-24)

- Side by side: in the lobby you choose where player 1's half is: top (as before), bottom, left or right. The choice is remembered.
- Controllers rumble: shots, wounds, going down, explosions nearby. On or off for each player in the pause menu. (PlayStation controllers
  read without Steam only by cable.)
  How strong it feels has not been tried by two players yet, nor has the swapping of controllers below: please report what is off.
- The end screen shows kills, headshots, accuracy, revives and times down of both players.
- The two controllers can trade places in the lobby (Y).
- The size of the HUD can be set in the pause menu, and player 1 finds look speed, aim assist and inverted look there, too.
- The health bars are gone, as in the game itself: the red picture tells it.
- An installer for Linux (SteamOS, Steam Deck, Steam Machine).

## v0.3.7 (2026-12-23)

- While player 1 changes the field of view, the pause menu goes away for a moment and both halves show what it looks like.
- Player 2, next to a downed partner: a tap reloads, holding revives. A tap at a shop still opens it. Where a text says "Hold", player 2
  has to hold now, too.
- Player 2 has the same gun after reviving as before.
- Behind a mounted gun player 2 now gets the shaking, the red damage arcs and the full sound of their own gun.
- When player 1 is hurt or dazed, the sound is no longer muffled for player 2 as well. A Predator missile speeding up shakes only the
  view of the one who steers it.
- Two PlayStation controllers without Steam are possible: one for each player. (Tried with made-up controllers only.)
- Two controllers could be taken for one when both players pressed the same buttons at times; player 2's was then dead. Controllers that
  go off, even both at once, come back to the same player.
- Menus with a controller only: a controller switched off in the options can be switched on again (hold START), A always works on the end
  screen, player 2 can go on there when player 1's controller is gone, and rows of the key settings no longer lose their keys.
- Quick shots with a pistol count for player 1, too, when the trigger is not let go fully.
- Subtitles, long ammo counts and the picture of a gun on the ground no longer cover other things.
- An error of the game in the middle of a shop could have saved level 50, or player 2's data, as player 1's. Never seen; everything is put back first now.
- Setup: an IW-Pad that was there before the mod stays. The mod no longer reads a file with test commands. The launcher says so when the game
  is already running, and answers the "optimal settings" question, which no controller could.

## v0.3.6 (2026-12-23)

- Each player has their own field of view (65 to 90): a new row in player 2's pause menu, and one at the bottom of player 1's (LT and
  RT, or the arrow keys left and right). Scopes, mounted guns and missiles keep the view the game gives them.

## v0.3.5 (2026-12-23)

- The rows of the split-screen lobby (difficulty, role, ready) can be clicked with the mouse.
- Closed a gap of a few milliseconds while the mod loads into the running game, in which the game could crash at the start.

## v0.3.4 (2026-12-23)

- With the mod installed, a single controller works everywhere again when you are not playing split screen: in the menus, in
  solo play and in the campaign. A PlayStation controller could be dead there, and so could the one left on after a split-screen round.
- With only one controller you can also leave the split-screen lobby again with B.
- When player 1 plays with keyboard and mouse, player 2's controller no longer moves both soldiers.
- A controller that switches itself off while the game is paused is noticed afterwards: the game waits until it is back.
- PlayStation controllers over Bluetooth: DualShock 4 should work now, and a DualSense in its simple mode should no longer hold
  D-pad up. (Not tried with real controllers yet.)
- AC-130 with player 1 as the gunner: switching the enhanced imaging took the colours out of player 2's picture.
- Survival: restarting while player 2 is in a shop no longer leaves player 2 stuck in it.
- Changing an option during a mission no longer saves the wider subtitles for solo play.
- The lobby panel should fit on 4:3 screens.
- Hit and Run: player 2's picture was jerky during the helicopter ride, and on the submarine it did not rock with the waves as
  player 1's does.
- "Press X to pick up" could show for player 1 with a controller while the hint faded out; it is "Hold X".
- Player 2's minimap moves smoothly. Its middle, and with it everything on the map, jumped 20 times a second.

## v0.3.3 (2026-12-23)

- Player 2 now sees the texts a mission types out letter by letter, such as the countdown "Help arriving in" of Little Bros.
  They were missing in every mission. (For player 2 they fade in.)
- Scopes with a second zoom (Barrett): clicking R3 zooms now, for both players. With a controller it did nothing.
- More hints show player 2's own button instead of a key of player 1.

## v0.3.2 (2026-12-22)

- **Fixed a rare crash when a match is restarted** (seen in Survival).
- Player 1: the button for the night vision goggles always works. The game itself missed most presses at high frame rates.
- Night vision: lamps no longer turn into white blobs that hide half the picture (both players).
- Player 2 on mounted guns and hacked turrets (Firewall): follows the stick at once again (slow since v0.3.0), aiming zooms
  in as for player 1, and nothing pulls the view aside any more.
- Player 2 behind a mounted gun or turret: the picture no longer slides on after looking up or down.
- Player 2 looking through a sniper scope no longer turns player 1's half black, and keeps the minimap.
- Player 2 as the AC-130 gunner: the thermal picture is dark with bright targets, as for player 1, and has its film grain. The left stick really zooms now. The instructions (zoom, weapons, enhanced imaging)
  are shown to player 2, too, with the buttons of their controller, Xbox or PlayStation.
- Player 2's objective texts are typed letter by letter in the corner, as player 1's.
- Player 2: steadying a scope with L3 is smooth (it moved 20 times a second).
- Player 2 turns as player 1 does: a light push on the stick is gentler, and aiming is slower.
- Player 2: the film grain of cameras moves (it was a still grey veil); the turret turns as slowly while aiming as player 1's.

## v0.3.1 (2026-12-22)

**Fixed (new in v0.3.0):** after a menu or at the start of a mission, player 1's gun left its second mode by itself (hybrid
sight, grenade launcher).

**Player 2 now also has:** night vision (Firewall: D-pad down), ringing in the ears after a flashbang, shell casings, the
flash of the left gun with two guns, and the soft glow around bright lights.

- "Reload" names the key when player 1 plays with the keyboard. Playing alone, prompts show the button, too.
- Split screen is only started with SPLIT SCREEN in the Special Ops menu; START no longer switches it on.

## v0.3.0 (2026-12-22)

**For both players:** subtitles once, at the bottom of the screen; the D-pad sits beside the ammo, clear of long gun
names; prompts name the one button or key in use.

**Player 2 now also has:** fog, snow and other effects meant for one player, the openings of missions (drawing the gun),
the look of a badly hurt player, markers of objectives with the distance, objective texts, a crosshair that turns red over
enemies, turning slowed by zoomed sights, the shaking of the Predator missile. Both players can be dazed or flashed at once.

**Fixed:** hybrid sights changed by themselves; things a mission hides from player 2 were drawn; the lobby set only one of
three difficulty settings; START while loading could turn split screen off; settings of Survival stayed on in the next
mission; when a controller drops out the game waits, nobody is left in a menu they cannot close, and each player keeps
their own controller.

The game also waits when player 1's controller drops out. After a restart player 2's view no longer spins, and the dive into
a Survival map is steady. Choosing "Resume" with A no longer makes player 1 jump.
Playing alone, the ammo and the D-pad are back at the ring in the corner.

All sixteen Spec Ops missions have been started in split screen, not played to the end.

## v0.2.1 (2026-12-22)

- Predator missile of player 2: the camera stays in front of the missile (it slid into it at lower frame rates), has the
  same zoom as for player 1, and no longer jumps to the ground at launch. The drone circles evenly and its own plane does
  not come into view. Player 1 no longer sees player 2's target boxes.
- Player 2 walks smoothly: the position is now even on every frame (it stopped and jumped several times a second, most
  visible at 60 fps).
- A match no longer ends with "server is not available" when the game cannot reach its online service.
- The question about "safe mode", which a controller cannot answer, no longer comes up.
- Runs on SteamOS through Proton (Survival tried, 1440p at 60 fps).
- The log says why a match ended.

## v0.2.0 (2026-12-22)

**Setup program.** One file that finds the game, installs the mod and controller support, and can uninstall them.

**Split screen is part of the game's menus.** SPLIT SCREEN stands under SOLO PLAY in Special Ops (in STORE's place) and
opens the game's own lists of maps and missions. Under the picture: both players, their controllers, difficulty, roles,
"ready" for both, and a countdown. Firewall and Fire Mission, which need two players, can be played. After a mission you
are back at the list.

**Player 2 has what player 1 has:**
- weapons: two guns at once, grenade launchers and hybrid sights, scopes, riot shield (hits and cracks), rocket and knife
  models, reload hint, red number when the clip is low, reliable switching
- the Predator missile: drone view, steering, target boxes, crosshair, thermal picture with motion trails; air support and
  bought squads on the D-pad
- mission seats: AC-130 gunner, security cameras with guns, helicopter, bomb suit with its visor
- flashbangs and stun grenades: white-out, frozen picture, drifting view, trails; crosshair and markers hidden meanwhile
- own armories (both players can shop at once), own hints, sounds, screen shake, blood and pickup pictures
- smooth turning at any frame rate

**Both players:** button pictures for Xbox and PlayStation controllers, shops open with one press, ready up with B /
Circle, larger minimaps, P1/P2 tags, aim assist, no mouse arrow in the menus while using a controller.

**Fixed:** static noise in gunfights in split screen, menu buttons also moving the player, aim assist aiming above downed
enemies.

**Known:** a claymore in player 2's hands is not drawn; Chaos and DLC maps are not tested; eight of the sixteen
missions have only been started, the other eight not been tried yet; not tried on Steam Machine / Proton.

## v0.1.0

First test version.
