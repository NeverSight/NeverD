"""Finish the macOS desktop install using each application's private frameworks."""

import json
import os
from pathlib import Path
import sys
import tempfile

from check_release_paths import check_release_paths
from package_macos import (SYSTEM_PREFIXES, audit_bundle, copy_runtime_notices, dependencies,
                           macho, repair_dependencies, resolve_embedded, run, sign_bundle,
                           validate_and_prune_sql_drivers)


def deploy(prefix: Path, qt: Path) -> list[Path]:
    entitlement = Path(__file__).resolve().parents[2] / "resources/macos/neverd-hypervisor.entitlements"
    origins = set()
    installed = []
    for product, commands in (("NeverD", ("neverd", "neverd-worker", "neverd-mcp", "neverd-plugin-host")),
                              ("NeverD Harness", ("neverd-harness", "neverd-harness-python", "neverd-harness-tui"))):
        app = prefix / (product + ".app")
        if not app.is_dir():
            continue
        extras = [prefix / "bin" / name for name in commands if os.path.lexists(prefix / "bin" / name)]
        installed.extend([app, *extras])
        for path in extras:
            if not macho(path):
                raise RuntimeError(f"Expected a native executable at {path}")
        validate_and_prune_sql_drivers(app)
        repair_dependencies(app, qt, origins, extras)
        report = audit_bundle(app)
        for path in extras:
            for dependency in dependencies(path):
                if not dependency.startswith(SYSTEM_PREFIXES) and not resolve_embedded(dependency, path, app):
                    raise RuntimeError(f"Unresolved dependency in {path.name}: {dependency}")
            flags = ["--entitlements", entitlement] if path.name in ("neverd", "neverd-worker", "neverd-mcp") else []
            run("codesign", "--force", "--sign", "-", *flags, path)
        (app / "Contents/Resources/dependency-audit.json").write_text(json.dumps(report, indent=2) + "\n")
        sign_bundle(app, entitlement if product == "NeverD" else None)
    licenses = prefix / "share/neverd/licenses"
    licenses.mkdir(parents=True, exist_ok=True)
    copy_runtime_notices(licenses, origins, prefix)
    return installed + [licenses.parent, prefix / "share/neverd-harness-gui", prefix / "share/neverd-harness"]


if __name__ == "__main__":
    requested = Path(sys.argv[1])
    prefix = requested.resolve(strict=True)
    installed = deploy(prefix, Path(sys.argv[2]))
    roots = sys.argv[3:]
    if prefix.is_relative_to(Path(tempfile.gettempdir()).resolve()):
        roots.append(requested)
    check_release_paths(prefix, roots, installed)
