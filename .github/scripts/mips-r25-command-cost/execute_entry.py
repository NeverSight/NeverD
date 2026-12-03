"""Execute both patch modes from each independently installed native consumer."""

import itertools
import sys
from pathlib import Path

from measure import read, write
from stock_lld import digest

sys.path.insert(0, str(Path.cwd() / "scripts"))
import check_mips_elf_relink as relink
import check_mips_relink_float_archive as fixture

root = Path("artifacts")
outcomes = {}
for replica, experiment in itertools.product(
    ("linux-1", "linux-2"), ("isolate", "release")
):
    directory = root / ("entry-" + replica) / experiment
    evidence = read(directory / "measurement.json")
    assert evidence["commands"] == 6912 and evidence["warmups"] == 2304
    assert digest(directory / "timings.json") == evidence["raw"]
    assert digest(directory / "startup.json") == evidence["startup"]
    programs = {}
    for ref in sorted(directory.glob("*/*/*/*/*/hashes.json")):
        group = ref.parent
        name = group.relative_to(directory).as_posix()
        cohort, size, cell, tag, kind = name.split("/")
        assert cohort in ("retained", "matching") and size in ("small", "large")
        assert cell in evidence["matrix"] and kind in fixture.ENCODINGS
        abi, endian = tag.split("-")
        programs[name] = fixture.execute(
            relink.Profile(abi, endian == "le"), group, read(ref)
        )
    assert len(programs) == 288
    outcomes[replica + "/" + experiment] = programs
for experiment in ("isolate", "release"):
    assert outcomes["linux-1/" + experiment] == outcomes["linux-2/" + experiment]
write(root / "execution.json", outcomes)
