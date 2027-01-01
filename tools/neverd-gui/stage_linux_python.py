"""Stage only CPython's standard library for the embedded Linux plugin host."""

from pathlib import Path
import shutil
import sys
import sysconfig


def extension_suffix(target_arch: str | None = None) -> str:
    ext_suffix = sysconfig.get_config_var("EXT_SUFFIX") or ".so"
    if not target_arch:
        return ext_suffix
    norm = {"amd64": "x86_64", "arm64": "aarch64"}.get(
        target_arch.lower(), target_arch.lower()
    )
    host_multiarch = sysconfig.get_config_var("MULTIARCH") or ""
    if host_multiarch and host_multiarch in ext_suffix:
        target_multiarch = host_multiarch.replace(
            host_multiarch.split("-", 1)[0], norm, 1
        )
        return ext_suffix.replace(host_multiarch, target_multiarch, 1)
    return ext_suffix


def stage(
    version: str,
    prefix: Path,
    resource_dir: str,
    target_arch: str | None = None,
) -> None:
    if version != sysconfig.get_python_version():
        raise SystemExit(f"Packaging requires the engine's Python {version}: {sys.executable}")
    source = Path(sysconfig.get_path("stdlib"))
    extensions = Path(sysconfig.get_config_var("DESTSHARED"))
    ext_suffix = extension_suffix(target_arch)
    target = prefix / resource_dir / "python/lib" / f"python{version}"
    native = target / "lib-dynload"
    native.mkdir(parents=True, exist_ok=True)
    # Do not distribute site-packages, local startup hooks or build paths.
    modules = sys.stdlib_module_names - {"tkinter", "_tkinter", "idlelib", "ensurepip", "turtledemo"}
    for name in sorted(modules):
        module = source / f"{name}.py"
        if module.is_file():
            shutil.copy2(module, target)
        package = source / name
        if (package / "__init__.py").is_file():
            for path in package.rglob("*.py"):
                relative = path.relative_to(source)
                if not {"test", "tests"}.intersection(relative.parts):
                    (target / relative.parent).mkdir(parents=True, exist_ok=True)
                    shutil.copy2(path, target / relative)
    for path in extensions.glob("*.so"):
        if path.name.endswith(ext_suffix) and path.name.partition(".")[0] in modules:
            shutil.copy2(path, native)
    notices = prefix / "share/neverd/licenses/CPython"
    notices.mkdir(parents=True, exist_ok=True)
    shutil.copy2(source / "LICENSE.txt", notices)


if __name__ == "__main__":
    stage(
        sys.argv[1],
        Path(sys.argv[2]),
        sys.argv[3],
        sys.argv[4] if len(sys.argv) > 4 else None,
    )
