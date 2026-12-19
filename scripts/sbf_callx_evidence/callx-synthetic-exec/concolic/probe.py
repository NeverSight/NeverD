"""Replay one realized fixture's trace through the concolic tracker and report
how well the memory model agrees with the trace."""
import json, sys, time
from pathlib import Path
sys.path.insert(0, str(Path(__file__).resolve().parent))
import sbfsym
name, fixture, regs = sys.argv[1], Path(sys.argv[2]), Path(sys.argv[3])
fx = json.loads(fixture.read_text())
R = sbfsym.load_trace(regs)
t0 = time.time()
c = sbfsym.Concolic(name, fx, R, fx['program_id'], symbolic=len(sys.argv) < 5).run()
print(dict(steps=c.steps, total=len(R), ended=c.ended, heals=c.heals, heal_after_unmodeled=c.heal_after_unmodeled,
           unmodeled=[u for _, u in c.unmodeled][:6], branches=len(c.branches), pins=len(c.pins),
           seconds=round(time.time() - t0, 2), symbolic_inputs=len(c.vars)))
