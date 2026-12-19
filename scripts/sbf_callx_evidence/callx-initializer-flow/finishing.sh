set -eu
cd "$(dirname "$0")"
if [ -f scope.json ]; then exit 1; fi
while [ "$(find frontier-screen -name '*.json' 2>/dev/null|wc -l|tr -d ' ')" != 66 ]; do
    if grep -q "Traceback" frontier.log || ( test -f frontier-screen.log && grep -q Traceback frontier-screen.log );then exit 1;fi
    sleep 8
done
python3 -Bu joint.py > joint.log 2>&1 || { tail -19 joint.log; exit 1; }
tail -4 joint.log
