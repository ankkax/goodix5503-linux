#!/bin/bash
# One fprintd-verify per touch, with a desktop cue. Usage: fprintd_round.sh <attempts> <outfile>
n=${1:-10}; out=${2:-results.log}; : > "$out"
for i in $(seq "$n"); do
  notify-send -t 2500 -h string:x-canonical-private-synchronous:fpdsim 'Fingerprint test' "Touch now  ($i of $n)"; paplay /usr/share/sounds/freedesktop/stereo/message.oga 2>/dev/null &
  r=$(timeout 60 fprintd-verify 2>&1 | grep -E "Verify result|failed|rror" | tr '\n' ' ')
  printf "%2d  %s  %s\n" "$i" "$(date +%T)" "${r:-timeout/no result}" >> "$out"
  sleep 1.8
done
