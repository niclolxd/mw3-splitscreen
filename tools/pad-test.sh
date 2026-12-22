#!/bin/sh
# pad-test.sh: drives player 2 with the mailbox fake pad through a fixed sequence (run after tools/test-run.sh).
# !fakepad <buttons hex> <lx> <ly> <rx> <ry> <lt> <rt> [hold ms]
M=${M:?set M to your MW3 game folder}
send() { printf '%s\n' "$1" > "$M/mw3ss_cmd.txt"; sleep "$2"; }
send '!fakepad 8000 0 0 0 0 0 0 100' 3      # Y: take a weapon
send '!fakepad 0 0 0 0 0 0 255 1500' 3     # fire 1.5 s
send '!fakepad 0 0 0 0 0 255 0 1500' 3     # aim 1.5 s
send '!fakepad 2000 0 0 0 0 0 0 100' 3     # tap B: crouch
send '!fakepad 2000 0 0 0 0 0 0 100' 3     # tap B: stand
send '!fakepad 2000 0 0 0 0 0 0 600' 3     # hold B: prone
send '!fakepad 1000 0 0 0 0 0 0 100' 3     # A: stand up
send '!fakepad 1000 0 0 0 0 0 0 100' 3     # A: jump
send '!fakepad 40 0 32767 0 0 0 0 2500' 3  # L3 + forward: sprint
send '!fakepad 8000 0 0 0 0 0 0 100' 3     # Y: next weapon
send '!fakepad off' 1
