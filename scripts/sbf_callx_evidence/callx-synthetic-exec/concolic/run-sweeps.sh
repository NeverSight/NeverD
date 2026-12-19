#!/bin/sh
# After the instruction-data sweep (vs1) finishes, run the account-data sweep (as1).
cd "$(dirname "$0")"
while pgrep -f "valsweep.py vs1" > /dev/null; do sleep 30; done
AS_JOBS=3 python3 -B acctsweep.py as1 12 > as1.log 2>&1
