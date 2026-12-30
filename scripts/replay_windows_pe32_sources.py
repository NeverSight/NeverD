#!/usr/bin/env python3
"""Retain the original PE32 replay entry point. The default is still x86."""
if __package__:
    from . import replay_windows_pe_sources as replay
else:
    import replay_windows_pe_sources as replay

BANNERS = replay.BANNERS
SIDES = replay.SIDES
cases = replay.cases
check_outcome = replay.check_outcome
compare = replay.compare
digests = replay.digests
main = replay.main


if __name__ == "__main__":
    raise SystemExit(main())
