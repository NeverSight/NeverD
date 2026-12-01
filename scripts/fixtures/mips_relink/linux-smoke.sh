#!/bin/sh
# Run the classic R2 relink fixtures through the target Linux kernel's execve.
set -eu

if [ "$#" -ne 3 ]; then
    printf 'Usage: %s PRODUCTS {o32|n32|n64} {be|le}\n' "$0" >&2
    exit 2
fi
case "$2" in o32|n32|n64) ;; *) exit 2 ;; esac
case "$3" in be|le) ;; *) exit 2 ;; esac
cd -- "$1"
target="$2-$3"
passed=0
failed=0

check_exit() {
    expected=$1
    shift
    status=0
    "$@" || status=$?
    if [ "$status" -eq "$expected" ]; then
        passed=$((passed + 1))
    else
        printf '%s (NEVERD_RELINK_INPUT=%s) exited %d, expected %d\n' \
            "$*" "${NEVERD_RELINK_INPUT-unset}" "$status" "$expected" >&2
        failed=$((failed + 1))
    fi
}

unset NEVERD_RELINK_INPUT
check_exit 25 "./$target/original.elf"
check_exit 161 "./$target/section-grown.elf"
for first in section inplace; do
    check_exit 37 "./$target/$first.elf"
    for second in section inplace; do
        check_exit 49 "./$target/after-$first-$second.elf"
    done
done

for mode in original section inplace; do
    expected_value=73
    if [ "$mode" = original ]; then
        expected_value=41
    fi
    for shape in callback-table large-segments init-arrays pic-hard pic-soft \
                 small-data tls tls-ie tls-bss tls-bss-ie relocation-bounds branch-slots; do
        check_exit "$expected_value" "./$shape-classic-r2-$target/$mode.elf"
    done
    entry="./entry-stack-classic-r2-$target/$mode.elf"
    export NEVERD_RELINK_INPUT=A
    check_exit "$expected_value" "$entry" C
    check_exit "$((expected_value + 5))" "$entry" H
    check_exit 121 "$entry"
    check_exit 122 "$entry" Z
    export NEVERD_RELINK_INPUT=B
    check_exit "$((expected_value + 2))" "$entry" C
    check_exit "$((expected_value + 7))" "$entry" H
    unset NEVERD_RELINK_INPUT
    check_exit 123 "$entry" C
done

printf '%s: %d passed, %d failed\n' "$target" "$passed" "$failed"
[ "$failed" -eq 0 ]
