#!/bin/sh
cd "$(dirname "$0")"
for i in 0 1 2; do
  nohup python3 -B repair.py guided16 $(cat repair-lane$i.txt | tr "\n" " ") > repair16-lane$i.log 2>&1 &
done
