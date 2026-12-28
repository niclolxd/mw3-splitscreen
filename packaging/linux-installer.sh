#!/usr/bin/env bash
# MW3 split-screen for Linux (SteamOS, Steam Deck, Steam Machine and others). Everything is inside this file, nothing is downloaded.
# In a terminal:  bash mw3-splitscreen-linux-installer.sh     Options: --install, --uninstall, --game FOLDER, --start steam|icon|both
# In the game folder it changes nothing but the mod's own files. For Play in Steam it sets the game's launch option; what you had in there stays.
set -u
VERSION=@VERSION@
SUM=@SUM@          # SHA-256 of the archive at the end of this file
APP=42680          # number of the game on Steam
EXE=iw5sp.exe
MOD=mw3ss
LIST=mw3ss-installed.txt
TITLE="MW3 split-screen $VERSION"
NAME=MW3
ICON="$HOME/.local/share/applications/$MOD-splitscreen.desktop"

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
# ---- Steam's launch options: kept in localconfig.vdf, which Steam writes when it closes, so it has to be closed meanwhile ----
PLAY="bash -c 'exec \"\${@/$EXE/$MOD.exe}\"' -- "      # Play in Steam starts the mod
ONLY="bash -c 'case \" \$* \" in *\" -splitscreen \"*) exec \"\${@/$EXE/$MOD.exe}\";; esac; exec \"\$@\"' -- "      # only the icon does
OLD="bash -c 'exec \"\${@/$EXE/iw-pad.exe}\"' -- "      # IW-Pad starts the game itself, without us
steam_files() {  # the settings of every account here that knows the game; if none does, those used last
  local root f all='' newest=''
  for root in "$HOME/.local/share/Steam" "$HOME/.var/app/com.valvesoftware.Steam/.local/share/Steam" "$HOME/snap/steam/common/.local/share/Steam"; do
    for f in "$root"/userdata/*/config/localconfig.vdf; do
      [ -f "$f" ] || continue
      if vdf has "$f"; then all="$all$f"$'\n'; fi
      if [ -z "$newest" ] || [ "$f" -nt "$newest" ]; then newest=$f; fi
    done
  done
  if [ -n "$all" ]; then printf '%s' "$all"; elif [ -n "$newest" ]; then printf '%s\n' "$newest"; fi
}
vdf() {  # vdf has|get|set FILE [VALUE]: the launch options of the game (as they are written there); set writes the whole file to the output
  MODE=$1 VALUE=${3:-} APP=$APP awk '
    function here() { return d == 6 && path[1] == "userlocalconfigstore" && path[2] == "software" && path[3] == "valve" && path[4] == "steam" && path[5] == "apps" && path[6] == ENVIRON["APP"] }
    function put(tabs) { if (ENVIRON["VALUE"] != "") print tabs "\"LaunchOptions\"\t\t\"" ENVIRON["VALUE"] "\""; done = 1 }
    BEGIN { mode = ENVIRON["MODE"]; set = mode == "set" }
    { line = $0; sub(/\r$/, "", line); s = line; gsub(/^[ \t]+|[ \t]+$/, "", s) }
    s == "{" { path[++d] = key; if (here()) found = 1; if (set) print; next }
    s == "}" {
      if (here() && set && !done) put("\t\t\t\t\t\t")
      if (d == 5 && path[5] == "apps" && path[4] == "steam" && path[1] == "userlocalconfigstore" && set && !found && ENVIRON["VALUE"] != "") {
        print "\t\t\t\t\t\"" ENVIRON["APP"] "\""; print "\t\t\t\t\t{"; put("\t\t\t\t\t\t"); print "\t\t\t\t\t}" }
      d--; if (set) print; next }
    s ~ /^"[^"]*"$/ { key = tolower(substr(s, 2, length(s) - 2)); if (set) print; next }
    here() && tolower(s) ~ /^"launchoptions"[ \t]/ {
      if (mode == "get") { sub(/^"[^"]*"[ \t]*"/, "", s); sub(/"$/, "", s); print s }
      if (set && !done) put("\t\t\t\t\t\t")
      next }
    set { print }
    END { if (d != 0) exit 3; if (mode == "has") exit !found; if (set && !done && ENVIRON["VALUE"] != "") exit 4 }' "$2"
}
option() { vdf get "$1" | sed 's/\\\(.\)/\1/g'; }
without() {  # takes ours out of the launch options
  local v=$1 p
  for p in "$PLAY" "$ONLY" "$OLD"; do v=${v//"$p"/}; done
  [ "$v" = "%command%" ] || printf '%s' "$v"
}
with() {  # puts $1 before the game's command, whatever else stands there
  local v; v=$(without "$2")
  case $v in
    '') printf '%s' "$1%command%" ;;
    *%command%*) printf '%s' "${v%%%command%*}$1%command%${v#*%command%}" ;;
    *) printf '%s' "$1%command% $v" ;;
  esac
}
wanted() { case $2 in none) without "$1" ;; icon) with "$ONLY" "$1" ;; *) with "$PLAY" "$1" ;; esac; }
is_set() {  # is_set none|icon|steam: for every account?
  local f o
  while IFS= read -r f; do [ -n "$f" ] || return 1; o=$(option "$f"); [ "$o" = "$(wanted "$o" "$1")" ] || return 1; done <<< "$(steam_files)"
}
steam_on() { pgrep -x steam >/dev/null 2>&1; }
steam_unit() { systemctl --user is-active --quiet steam-launcher.service 2>/dev/null; }  # Game Mode of SteamOS
set_option() {  # set_option none|icon|steam: 0 when it is so afterwards
  local f o v bad=0 on=0 unit=0 i
  [ -n "$(steam_files)" ] || return 1
  is_set "$1" && return 0
  if steam_on; then
    on=1
    if ps -eo args | grep -q '[S]teamLaunch AppId='; then say "A game is running. Close it, then run this once more to set up Steam."; return 1; fi
    if [ $gui = 1 ]; then zenity --question --title "$TITLE" --width 480 --no-markup --text "Steam has to close for a moment to set how the game starts. Launch options you set yourself stay." --ok-label "Close Steam and set it" --cancel-label "Not now" 2>/dev/null || return 1
    elif [ -t 0 ]; then printf '\nSteam has to close for a moment to set how the game starts (launch options you set yourself stay). Close it now? [y/n] '; read -r o; case $o in y|Y) ;; *) return 1 ;; esac
    else return 1; fi
    if steam_unit; then unit=1; systemctl --user stop steam-launcher.service
    elif command -v steam >/dev/null; then steam -shutdown >/dev/null 2>&1
    else flatpak run com.valvesoftware.Steam -shutdown >/dev/null 2>&1; fi
    for i in $(seq 1 80); do steam_on || break; sleep .5; done
    steam_on && return 1
    sleep 1
  fi
  while IFS= read -r f; do
    o=$(option "$f"); v=$(wanted "$o" "$1"); [ "$v" = "$o" ] && continue
    v=${v//\\/\\\\}; v=${v//\"/\\\"}
    if cp -p -- "$f" "$f.bak-splitscreen" && cp -p -- "$f" "$f.new-splitscreen" && vdf set "$f" "$v" > "$f.new-splitscreen" && [ -s "$f.new-splitscreen" ]; then mv -f -- "$f.new-splitscreen" "$f"
    else rm -f -- "${f:?}.new-splitscreen"; bad=1; fi
  done <<< "$(steam_files)"
  if [ $unit = 1 ]; then systemctl --user start steam-launcher.service
  elif [ $on = 1 ]; then
    if command -v steam >/dev/null; then setsid steam >/dev/null 2>&1 & else setsid flatpak run com.valvesoftware.Steam >/dev/null 2>&1 & fi
  fi
  return $bad
}
# ---- an icon of its own, in the menu and on the desktop. It starts the game through Steam, too ----
desktop() { local d; d=$(xdg-user-dir DESKTOP 2>/dev/null); if [ -z "$d" ] || [ "${d%/}" = "$HOME" ]; then d=$HOME/Desktop; fi; printf '%s' "$d/$MOD-splitscreen.desktop"; }
make_icon() {
  local run=steam to
  command -v steam >/dev/null || run="flatpak run com.valvesoftware.Steam"
  mkdir -p "$(dirname "$ICON")"
  for to in "$ICON" "$(desktop)"; do
    [ -d "$(dirname "$to")" ] || continue
    printf '[Desktop Entry]\nType=Application\nName=%s Split-Screen\nComment=Two players on one screen\nExec=%s -applaunch %s -splitscreen\nIcon=steam_icon_%s\nTerminal=false\nCategories=Game;\n' "$NAME" "$run" "$APP" "$APP" > "$to" && chmod +x "$to"
  done
}
drop_icon() { local d; d=$(desktop); rm -f -- "${ICON:?}" "${d:?}"; }
ask_start() {  # how the mod is started; $1: as it is now
  local a
  if [ $gui = 1 ]; then
    a=$(zenity --list --radiolist --title "$TITLE" --width 620 --height 300 --text "How do you want to start the mod?" --column "" --column id --column "" --hide-column 2 --print-column 2 \
      "$([ "$1" = steam ] && echo TRUE || echo FALSE)" steam "Play in Steam starts the mod" "$([ "$1" = icon ] && echo TRUE || echo FALSE)" icon "Only an icon of its own (Play in Steam: the game without the mod)" \
      "$([ "$1" = both ] && echo TRUE || echo FALSE)" both "Both start the mod" 2>/dev/null) || exit 0
    start=${a:-$1}
  elif [ -t 0 ]; then
    printf '\nHow do you want to start the mod?\n[1] Play in Steam\n[2] Only an icon of its own, for Desktop Mode (Play in Steam: the game without the mod)\n[3] Both\n[Enter] %s: ' "$1"
    read -r a; case $a in 1) start=steam ;; 2) start=icon ;; 3) start=both ;; *) start=$1 ;; esac
  else start=$1; fi
}
running() { pgrep -f "[/\\\\]($EXE|$MOD\\.exe)" >/dev/null 2>&1; }

action='' start='' game=''
while [ $# -gt 0 ]; do
  case $1 in
    --install) action=install ;;
    --uninstall) action=uninstall ;;
    --game) shift; game=${1:-}; game=${game%/} ;;
    --start) shift; start=${1:-}; case $start in steam|icon|both) ;; *) fail "--start steam, icon or both" ;; esac ;;
    *) fail "Unknown option: $1" ;;
  esac
  shift
done

[ -n "$game" ] || game=$(find_game)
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
  drop_icon
  set_option none && { say "The mod is gone. Your settings ($MOD.cfg) stay, and Steam starts the game as before."; exit 0; }
  say "The mod is gone; your settings ($MOD.cfg) stay.

Now clear the launch option in Steam, or the game does not start any more:
$TITLE > Properties > General > Launch Options"
  exit 0
fi

if [ -z "$start" ]; then
  now=steam
  if [ $have = 1 ] && [ -f "$ICON" ]; then is_set steam && now=both || now=icon; fi
  ask_start $now
fi
tmp=$(mktemp -d) || fail "No room for temporary files."
trap 'rm -rf "${tmp:?}"' EXIT
sed '1,/^__ARCHIVE__$/d' "$0" | base64 -d > "$tmp/mod.tar.gz" 2>/dev/null
[ "$(sha256sum "$tmp/mod.tar.gz" | cut -d' ' -f1)" = "$SUM" ] || fail "This file is damaged. Download it again."
mkdir "$tmp/mod" && tar -xzf "$tmp/mod.tar.gz" -C "$tmp/mod" || fail "The file cannot be unpacked."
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

if [ $start = steam ]; then drop_icon; else make_icon; fi
if [ $start = icon ]; then set_option icon; ok=$?; OPTION="$ONLY%command%"; else set_option steam; ok=$?; OPTION="$PLAY%command%"; fi
case $start in
  steam) how="Press Play in Steam." ;;
  icon) how="Start it with \"$NAME Split-Screen\" on the desktop or in the menu. In Game Mode: add that icon to Steam (right-click it in Desktop Mode, Add to Steam)." ;;
  both) how="Press Play in Steam, or use \"$NAME Split-Screen\" on the desktop." ;;
esac
[ $ok = 0 ] || how="$how

But first one step by hand, as Steam could not be set up: in Steam open the game's Properties > General > Launch Options and put this there:

$OPTION"
text="The mod is installed. $how

Give every controller a gamepad layout in Steam Input. SPLIT SCREEN is in the Special Ops menu."
if [ $gui = 1 ] && [ $ok != 0 ]; then printf '%s\n' "$text" | zenity --text-info --title "$TITLE" --width 760 --height 380 2>/dev/null; else say "$text"; fi
exit 0
__ARCHIVE__
