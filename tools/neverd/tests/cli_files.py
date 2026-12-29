"""The files of the command line under test."""

import shutil


def copy_cli(cli, target):
    """Copy the command line to target, with the program it becomes for most
    commands where that is one of its own (neverd-cli, on Linux)."""
    shutil.copy2(cli, target)
    whole = cli.with_name("neverd-cli")
    if whole.is_file():
        shutil.copy2(whole, target.with_name(whole.name))
