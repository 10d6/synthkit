#!/usr/bin/env bash
# Random playing through the example synths (tools/stress.py): every note must
# stop. Needs a build in build/.
#
#   tools/ci/random-playing.sh [1|2]     one half, or both without an argument
#
# In halves so the sanitizer build, much slower than release, can play them
# side by side in CI. Passages play in parallel, one per CPU. Failing passages are saved in stuck/.
set -euo pipefail
part="${1:-all}"
case "$part" in 1|2|all) ;; *) echo "usage: $0 [1|2]"; exit 2 ;; esac
basic=build/examples/basic/basic_render
stress() { python3 tools/stress.py "$@" --out stuck; }

if [ "$part" != 2 ]; then
  stress $basic 60 delay.mix=0
  stress $basic 60 --mode overlap delay.mix=0
  stress $basic 40 --multi examples/basic/multis/bass-and-pad.json delay.mix=0
  stress $basic 40 --mode overlap --multi examples/basic/multis/pluck-and-pad-by-velocity.json delay.mix=0
  # Echo: its notes end too (the tail is long enough for the last repeats).
  stress $basic 40 --mode overlap delay.mix=0 sk.echo=6 sk.echoRepeats=4 sk.echoDry=1 sk.echoClimb=1 sk.interval=2 --tail 6
  stress $basic 40 --multi examples/basic/tests/multis/pluck-echo-a-fifth-up.json --tail 6
fi
if [ "$part" != 1 ]; then
  stress $basic 40 --mode overlap delay.mix=0 sk.transpose=9
  stress $basic 40 --mode overlap --patch seq-dorian-riff delay.mix=0 arp.on=0 sk.scaleLock=1 sk.counter=2
  stress $basic 40 --multi examples/basic/multis/pluck-counterpoint.json delay.mix=0 --tail 4
  stress $basic 40 delay.mix=0 osc1.wave=4 rotary.on=1 rotary.speed=1 chorus.on=1 chorus.mode=1
  stress $basic 40 --mode overlap delay.mix=0 osc1.wave=3 fm.amount=0.8
  stress $basic 30 --multi examples/basic/tests/multis/organ-chorale.json delay.mix=0 --tail 8
  stress build/examples/reed/reed_render 30
fi
