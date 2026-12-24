#!/bin/sh
# test-run.sh "MAILBOX COMMANDS" [SHOT_NAME] [WAIT_S]: (re)starts MW3 with the mod on this PC, starts a local co-op
# Spec Ops mission, sends the given mailbox commands, waits, takes a screenshot and reports whether the game is alive.
# Dev tool, needs "sh build.sh test": set M to the game folder; screenshots go to $SHOTS (default build/shots).
M=${M:?set M to your MW3 game folder}
SHOTS=${SHOTS:-build/shots}
CMDS=$1; NAME=${2:-shot}; WAIT=${3:-8}; MAP=${MAP:-so_ied_berlin}
cd "$(dirname "$0")/.."
powershell -NoProfile -Command "\$p=Get-Process iw5sp -ErrorAction SilentlyContinue; if(\$p){\$p.CloseMainWindow()|Out-Null; for(\$i=0;\$i -lt 20 -and -not \$p.HasExited;\$i++){Start-Sleep 1;\$p.Refresh()}}" >/dev/null
mkdir -p "$SHOTS"; cp "${DLL:-build/test/mw3ss.dll}" "$M/mw3ss.dll"
# __iw5sp exists while the game runs; left behind by a crash it makes the next start ask about safe mode
rm -f "$M/__iw5sp"
(cd "$M" && ./mw3ss.exe &)
sleep 32
printf '!start %s\n' "$MAP" > "$M/mw3ss_cmd.txt"
sleep 38
printf '%b\n' "$CMDS" > "$M/mw3ss_cmd.txt"
sleep "$WAIT"
powershell -NoProfile -Command "Add-Type -AssemblyName System.Drawing; \$b=New-Object System.Drawing.Bitmap 1920,1080; [System.Drawing.Graphics]::FromImage(\$b).CopyFromScreen(0,0,0,0,\$b.Size); \$s=New-Object System.Drawing.Bitmap 960,540; [System.Drawing.Graphics]::FromImage(\$s).DrawImage(\$b,0,0,960,540); \$s.Save('$(cygpath -w "$SHOTS")\\$NAME.png')"
tail -4 "$M/mw3ss.log"
tasklist | grep -qi iw5sp && echo "GAME ALIVE" || echo "GAME DEAD"
