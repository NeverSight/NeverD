#!/bin/sh
# Memory-summary value analysis over all programs in six shards (mode: default or strict).
cd "$(dirname "$0")/.."
tag=${1:-ms}
for i in 0 1 2 3 4 5; do
  nohup python3 -B relocated/ipcp_ms.py relocated/out7 ipcp-$tag-shard$i.json $(cat relocated/ms-shard$i.txt) > relocated/$tag-shard$i.log 2>&1 &
done
wait
