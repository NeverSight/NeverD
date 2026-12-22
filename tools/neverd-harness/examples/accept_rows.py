"""Example for ndh run --check-script: read the candidate, never the destination."""

from pathlib import Path
import sys


def main():
    if len(sys.argv) != 2:
        print("Usage: accept_rows.py CANDIDATE", file=sys.stderr)
        return 2
    try:
        rows = Path(sys.argv[1]).read_text(encoding="utf-8").splitlines()
    except (OSError, UnicodeError) as error:
        print(f"Cannot read UTF-8: {error}", file=sys.stderr)
        return 1
    if len(rows) != 2 or rows[0] != "id,code":
        print("Expected the header id,code and one data row.", file=sys.stderr)
        return 1
    if rows[1] != "42,017":
        print(
            f"Row 2: expected 42,017, got {rows[1][:80]!r}. Keep the leading zero.",
            file=sys.stderr,
        )
        return 1
    print("Row 42 accepted.")
    return 0


if __name__ == "__main__":
    sys.exit(main())
