#!/bin/sh
# Round c4: mainnet and explorer seeds, steering toward dispatch-free sites
# and the slots that dispatch-only sites need (--roots). Run after c3.
X=$(cd "$(dirname "$0")/.." && pwd)
cd "$X/concolic"
nohup python3 -B round.py "$X/concolic/c4" 1200 3 --extra --lengths --direct --roots > c4.log 2>&1 &
