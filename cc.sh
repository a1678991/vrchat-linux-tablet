#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-2.0-only
# clang as a riscv64 musl compiler for static programs, on the sysroot that build.sh lays out.
set -euo pipefail
root=$(cd "$(dirname "$0")" && pwd)/out/sysroot
lib=$root/usr/lib
common=(--target=riscv64-linux-musl --sysroot="$root" -march=rv64gc -mabi=lp64d -mno-relax
        -isystem "$root/usr/include" -Wno-unused-command-line-argument -fno-pie)
for a in "$@"; do
    case $a in -c | -S | -E | -M | -MM | --version | -v | -print-* | -dump*) exec clang "${common[@]}" "$@" ;; esac
done
exec clang "${common[@]}" -fuse-ld=lld -nostdlib -static -no-pie -Wl,-z,max-page-size=4096 -Wl,--gc-sections \
    "$lib/crt1.o" "$lib/crti.o" "$@" -L"$lib" -lc -lbuiltins "$lib/crtn.o"
