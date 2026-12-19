#!/bin/sh
cd "$(dirname "$0")"
nohup python3 -B pipeline.py 1200 --extra --lengths --direct > pipeline.log 2>&1 &
