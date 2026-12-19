set -eu
cd "$(dirname "$0")"
test -f run-candidate/audit.json
test -f candidate-previous/index.json
test -f scope.json
python3 -Bu current_ledger.py candidate >ledger.log 2>&1 || { tail -18 ledger.log;exit 1; }
tail -2 ledger.log
python3 -B assertions.py
python3 -B pull_request.py
python3 -B report_prepare.py
python3 -B recovery_note.py
