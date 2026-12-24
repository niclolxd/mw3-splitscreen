#!/usr/bin/env bash
# MW3 split-screen for Linux (SteamOS, Steam Deck, Steam Machine and others): finds the game, installs the newest version of the mod
# from GitHub or removes it. Run it in a terminal, or double-click it in Desktop Mode.   Options: --install, --uninstall, --zip FILE
# It changes nothing but the mod's own files in the game folder. The launch option in Steam is yours to set; the text for it is shown.
set -u
REPO=niclolxd/mw3-splitscreen
APP=42680          # number of the game on Steam
EXE=iw5sp.exe
MOD=mw3ss
LIST=mw3ss-installed.txt
TITLE="MW3 split-screen"
OPTION="bash -c 'exec \"\${@/$EXE/$MOD.exe}\"' -- %command%"

gui=0
[ -t 0 ] || { [ -n "${DISPLAY:-}${WAYLAND_DISPLAY:-}" ] && command -v zenity >/dev/null && gui=1; }
say() { if [ $gui = 1 ]; then zenity --info --title "$TITLE" --width 520 --no-markup --text "$1" 2>/dev/null; else printf '\n%s\n' "$1"; fi; }
fail() { if [ $gui = 1 ]; then zenity --error --title "$TITLE" --width 480 --no-markup --text "$1" 2>/dev/null; else printf '\n%s\n' "$1" >&2; fi; exit 1; }

# ---- the game: every Steam there may be, every library in it (other drives, SD cards) ----
find_game() {
  local root lib dir
  for root in "$HOME/.local/share/Steam" "$HOME/.steam/steam" "$HOME/.steam/root" "$HOME/.var/app/com.valvesoftware.Steam/.local/share/Steam" "$HOME/snap/steam/common/.local/share/Steam"; do
    [ -d "$root/steamapps" ] || continue
    { printf '%s\n' "$root"; sed -n 's/^[[:space:]]*"path"[[:space:]]*"\(.*\)"[[:space:]]*$/\1/p' "$root/steamapps/libraryfolders.vdf" 2>/dev/null; } | while IFS= read -r lib; do
      [ -f "$lib/steamapps/appmanifest_$APP.acf" ] || continue
      dir=$(sed -n 's/^[[:space:]]*"installdir"[[:space:]]*"\(.*\)"[[:space:]]*$/\1/p' "$lib/steamapps/appmanifest_$APP.acf" | head -n 1)
      [ -n "$dir" ] && [ -f "$lib/steamapps/common/$dir/$EXE" ] && printf '%s\n' "$lib/steamapps/common/$dir"
    done
  done | head -n 1
}
is_64bit() {  # the mod is for the 64 bit game Steam has now
  local pe
  pe=$(od -An -tu4 -j60 -N4 "$1" 2>/dev/null | tr -d ' ')
  [ -n "$pe" ] && [ "$(od -An -tx2 -j$((pe + 4)) -N2 "$1" 2>/dev/null | tr -d ' ')" = 8664 ]
}
running() { pgrep -f "[/\\\\]($EXE|$MOD\\.exe)" >/dev/null 2>&1; }

action='' zip=''
while [ $# -gt 0 ]; do
  case $1 in
    --install) action=install ;;
    --uninstall) action=uninstall ;;
    --zip) shift; zip=${1:-} ;;
    *) fail "Unknown option: $1" ;;
  esac
  shift
done

game=$(find_game)
if [ -z "$game" ] && [ $gui = 1 ]; then
  game=$(zenity --file-selection --directory --title "The game was not found. Choose its folder, the one with $EXE" 2>/dev/null)
fi
[ -n "$game" ] && [ -f "$game/$EXE" ] || fail "Call of Duty: Modern Warfare 3 (2011) was not found. Install it with Steam and start it once."
is_64bit "$game/$EXE" || fail "This is another version of the game. The mod needs the 64 bit one from Steam: let Steam check the game's files (Properties, Installed Files), then try again."

have=0
[ -f "$game/$MOD.dll" ] || [ -f "$game/$LIST" ] && have=1
if [ -z "$action" ]; then
  if [ $gui = 1 ]; then
    if [ $have = 1 ]; then
      answer=$(zenity --question --title "$TITLE" --width 480 --no-markup --text "The mod is installed in
$game" --ok-label "Update" --extra-button "Uninstall" --cancel-label "Close" 2>/dev/null); code=$?
      if [ "$answer" = Uninstall ]; then action=uninstall; elif [ $code = 0 ]; then action=install; else exit 0; fi
    else
      zenity --question --title "$TITLE" --width 480 --no-markup --text "Install the mod into
$game ?" --ok-label "Install" --cancel-label "Close" 2>/dev/null || exit 0
      action=install
    fi
  else
    printf '\n%s\nGame: %s\n' "$TITLE" "$game"
    if [ $have = 1 ]; then printf '[1] Update   [2] Uninstall   [other] Close: '; else printf '[1] Install   [other] Close: '; fi
    read -r answer
    case $answer in 1) action=install ;; 2) [ $have = 1 ] && action=uninstall || exit 0 ;; *) exit 0 ;; esac
  fi
fi
running && fail "The game is running. Close it first."

if [ $action = uninstall ]; then
  files="$MOD.exe $MOD.dll"
  [ -f "$game/$LIST" ] && files=$(tr -cd 'A-Za-z0-9 ._\n-' < "$game/$LIST")
  for f in $files $MOD.log $MOD-readme.txt $MOD-iw-pad.txt $MOD-iw-pad-license.txt $LIST; do rm -f -- "$game/$f"; done
  say "The mod is gone; your settings ($MOD.cfg) stay.

Now clear the launch option in Steam, or the game does not start any more:
$TITLE > Properties > General > Launch Options"
  exit 0
fi

# ---- the newest version ----
tmp=$(mktemp -d) || fail "No room for temporary files."
trap 'rm -rf "$tmp"' EXIT
if [ -z "$zip" ]; then
  command -v curl >/dev/null || fail "curl is missing. Install it, or download the zip from github.com/$REPO/releases and use --zip FILE."
  curl -fsSL "https://api.github.com/repos/$REPO/releases?per_page=1" -o "$tmp/list" || fail "GitHub cannot be reached. Is there an internet connection?"
  url=$(grep -o "\"browser_download_url\": *\"https://github.com/$REPO/releases/download/[^\"]*\.zip\"" "$tmp/list" | head -n 1 | cut -d'"' -f4)
  [ -n "$url" ] || fail "No download was found on github.com/$REPO/releases."
  zip="$tmp/mod.zip"
  curl -fL --progress-bar "$url" -o "$zip" || fail "The download broke off. Try again."
  sum=$(tr ',{' '\n\n' < "$tmp/list" | grep -B40 -F "$url" | grep -o 'sha256:[0-9a-f]\{64\}' | tail -n 1)
  [ -z "$sum" ] || [ "sha256:$(sha256sum "$zip" | cut -d' ' -f1)" = "$sum" ] || fail "The download is damaged. Try again."
fi
mkdir "$tmp/mod"
if command -v unzip >/dev/null; then unzip -q -o "$zip" -d "$tmp/mod"; else python3 -I -m zipfile -e "$zip" "$tmp/mod"; fi || fail "The file cannot be unpacked."
[ -f "$tmp/mod/$MOD.exe" ] && [ -f "$tmp/mod/$MOD.dll" ] || fail "The file does not hold the mod."

put() { cp -- "$1" "$game/$2.new" && mv -f -- "$game/$2.new" "$game/$2" || { rm -f -- "$game/$2.new"; fail "$2 cannot be written into $game."; }; }
installed="$MOD.exe $MOD.dll"
put "$tmp/mod/$MOD.exe" "$MOD.exe"
put "$tmp/mod/$MOD.dll" "$MOD.dll"
# IW-Pad (controller of player 1) comes with it; one that was there before the mod stays
if [ ! -f "$game/iw-pad.dll" ] || grep -qs iw-pad.dll "$game/$LIST"; then
  put "$tmp/mod/iw-pad.dll" iw-pad.dll
  installed="$installed iw-pad.dll"
fi
put "$tmp/mod/third-party/IW-Pad.txt" "$MOD-iw-pad.txt"
put "$tmp/mod/third-party/IW-Pad-LICENSE.txt" "$MOD-iw-pad-license.txt"
[ -f "$tmp/mod/README.txt" ] && put "$tmp/mod/README.txt" "$MOD-readme.txt"
printf '%s' "$installed" > "$game/$LIST"

copied=''
if command -v wl-copy >/dev/null && [ -n "${WAYLAND_DISPLAY:-}" ]; then printf '%s' "$OPTION" | wl-copy 2>/dev/null && copied=' (it is copied: just paste it)'
elif command -v xclip >/dev/null && [ -n "${DISPLAY:-}" ]; then printf '%s' "$OPTION" | xclip -selection clipboard 2>/dev/null && copied=' (it is copied: just paste it)'; fi
text="The mod is installed. One step is left, only the first time:

In Steam open the game's Properties > General > Launch Options and put this there$copied:

$OPTION

Give every controller a gamepad layout in Steam Input. Then start the game as always: SPLIT SCREEN is in the Special Ops menu."
if [ $gui = 1 ]; then printf '%s\n' "$text" | zenity --text-info --title "$TITLE" --width 760 --height 380 2>/dev/null; else say "$text"; fi
