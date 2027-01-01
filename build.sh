#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-2.0-only
# The GPL programs of the Linux tablet, from the official sources and our changes:
#   out/Image (Linux)   out/busybox   out/lua   out/apk.real (apk-tools)   out/root.cpio (the root file system with them)
# build.sh [linux|busybox|lua|apk|image ...]   Without a word all of it, in this order. The others need the kernel's source.
# Needs clang, lld and llvm (23.1.7 gives the same bytes as in the world), gcc, make, bc, bison, flex, lua, patch, curl, git, bzip2.
set -euo pipefail
export LC_ALL=C # the order of files, and with it the bytes of a program, would depend on the language
cd "$(dirname "$0")"
top=$PWD out=$PWD/out jobs=${JOBS:-$(nproc)}
mkdir -p "$out"
[[ $# -gt 0 ]] || set -- linux busybox lua apk image

# The official tree at the commit this repository names, then our changes.
tree() {
    [[ -e upstream/$1/.git ]] || git submodule update --init --depth 1 "upstream/$1"
    [[ $(git -C "upstream/$1" rev-parse HEAD) == "$(git rev-parse "HEAD:upstream/$1")" ]] || { echo "upstream/$1 is not at the commit named here"; exit 1; }
    rm -rf "$out/src/$1"; mkdir -p "$out/src/$1"
    git -C "upstream/$1" archive HEAD | tar -x -C "$out/src/$1"
    [[ ! -f $1/changes.patch ]] || patch -d "$out/src/$1" -p1 --batch --forward --quiet <"$1/changes.patch"
    [[ ! -d $1/files ]] || cp -r "$1/files/." "$out/src/$1/"
}
# The C library, two libraries for apk, and Alpine's root file system. Its packages, refused when they changed.
sysroot() {
    local sum name url file
    while read -r sum name url; do
        file=$out/dl/$name/${url##*/}; mkdir -p "$out/dl/$name/x"
        [[ -f $file ]] || curl -fsS -o "$file" "$url"
        echo "$sum  $file" | sha256sum -c --quiet
        tar -C "$out/dl/$name/x" --warning=no-unknown-keyword -xf "$file"
    done <toolchain.txt
    mkdir -p "$out/sysroot/usr/lib"
    cp -r "$out"/dl/{musl-dev,linux-headers}/x/usr/include "$out/sysroot/usr/"
    cp "$out"/dl/musl-dev/x/usr/lib/*.{o,a} "$out/sysroot/usr/lib/"
    cp "$(find "$out/dl/compiler-rt/x" -name 'libclang_rt.builtins-riscv64.a')" "$out/sysroot/usr/lib/libbuiltins.a"
}
# refused CONFIG FRAGMENT: Kconfig drops a line it does not like without a word.
refused() {
    local line symbol
    grep -E '^(# )?CONFIG_' "$2" | while read -r line; do
        symbol=$(grep -oE 'CONFIG_[A-Z0-9_]+' <<<"$line" | head -1)
        if [[ $line == '#'* ]]; then ! grep -q "^$symbol=" "$1"; else grep -qxF "$line" "$1"; fi || { echo "refused: $line"; exit 1; }
    done
}

linux() {
    tree linux
    local build=$out/build/linux; mkdir -p "$build"
    local make=(make -s -C "$out/src/linux" O="$build" ARCH=riscv LLVM=1 KBUILD_BUILD_USER=lx KBUILD_BUILD_HOST=lx
                KBUILD_BUILD_TIMESTAMP=2026-12-31 KBUILD_BUILD_VERSION=1 -j"$jobs")
    "${make[@]}" tinyconfig
    "$out/src/linux/scripts/kconfig/merge_config.sh" -m -O "$build" "$build/.config" linux/{kernel,term,disk}.config >"$build/merge.log"
    "${make[@]}" olddefconfig
    refused "$build/.config" linux/term.config; refused "$build/.config" linux/disk.config
    "${make[@]}" Image
    cp "$build/arch/riscv/boot/Image" "$out/Image"
}

busybox() {
    tree busybox; [[ -d $out/sysroot ]] || sysroot
    # How wide a character is, BusyBox learns from the kernel.
    cp linux/files/drivers/tty/lx_width.h "$out/src/busybox/include/"
    cp "$out/src/linux/drivers/tty/vt/ucs_width_table.h_shipped" "$out/src/busybox/include/ucs_width_table.h"
    local build=$out/build/busybox line; mkdir -p "$build"
    export TZ=UTC SOURCE_DATE_EPOCH=1798761600
    local make=(make -s -C "$out/src/busybox" O="$build" ARCH=riscv CC="$top/cc.sh -ffp-contract=off" LD=ld.lld AR=llvm-ar NM=llvm-nm
                STRIP=llvm-strip OBJCOPY=llvm-objcopy OBJDUMP=llvm-objdump HOSTCC=gcc SKIP_STRIP=y -j"$jobs")
    "${make[@]}" defconfig >/dev/null
    grep -E '^(# )?CONFIG_' busybox/busybox.config | while read -r line; do
        sed -i -E "s@^(# )?$(grep -oE 'CONFIG_[A-Z0-9_]+' <<<"$line" | head -1)[ =].*@$line@" "$build/.config"
    done
    yes '' 2>/dev/null | "${make[@]}" oldconfig >/dev/null || true
    refused "$build/.config" busybox/busybox.config
    "${make[@]}" busybox_unstripped >"$build/make.log" 2>&1 || { tail -30 "$build/make.log"; exit 1; }
    llvm-strip -o "$out/busybox" "$build/busybox_unstripped"
}

lua() {
    tree lua; [[ -d $out/sysroot ]] || sysroot
    local src=$out/src/lua file files=()
    # What makes the program lua: all of it but the parts for testing and for building everything as one file.
    for file in "$src"/*.c; do case ${file##*/} in ltests.c | onelua.c) ;; *) files+=("$file") ;; esac; done
    ./cc.sh -ffp-contract=off -ffunction-sections -Wall -Wno-unused-function -O2 -fno-builtin-floor -fno-builtin-ceil \
        -DLUA_USE_POSIX -include lua/lualine.h -I"$src" -Ilua -Ibusybox/files/include -Ilinux/files/drivers/tty \
        "-DLX_WIDTHS=\"$out/src/linux/drivers/tty/vt/ucs_width_table.h_shipped\"" "${files[@]}" lua/lualine.c -o "$out/lua"
    llvm-strip "$out/lua"
}

apk() {
    tree apk-tools; [[ -d $out/sysroot ]] || sysroot
    local src=$out/src/apk-tools obj=$out/build/apk-tools dl=$out/dl inc file; mkdir -p "$obj"
    LUA_PATH="$src/src/?.lua;;" command lua "$src/src/genhelp.lua" "$src"/doc/*.scd >"$obj/help.h" # the texts of apk --help
    inc=(-I"$obj" -I"$src/src" -I"$src/portability" -I"$dl"/{zlib-dev,mbedtls3-dev}/x/usr/include -I"$dl/mbedtls3-dev/x/usr/include/mbedtls3")
    for file in "$src"/src/./*.c; do
        case ${file##*/} in apk-static.c | crypto_openssl.c | io_url_libfetch.c | io_zstd.c | template.c) continue ;; esac
        ./cc.sh -ffp-contract=off -ffunction-sections -fdata-sections -O2 -std=gnu11 -w -D_GNU_SOURCE -D_FILE_OFFSET_BITS=64 \
            "-ffile-prefix-map=$src/=" '-DAPK_VERSION="3.0.12"' "${inc[@]}" -c "$file" -o "$obj/${file##*/}.o"
    done
    ./cc.sh -ffp-contract=off -ffunction-sections -fdata-sections "$obj"/*.o "$dl/zlib-static/x/usr/lib/libz.a" \
        "$dl/mbedtls3-static/x/usr/lib/"lib{mbedtls,mbedx509,mbedcrypto,everest,p256m}.a -o "$out/apk.real"
    llvm-strip "$out/apk.real"
}

image() {
    [[ -d $out/sysroot ]] || sysroot
    [[ -x $out/gen_init_cpio ]] || gcc -O2 -w -o "$out/gen_init_cpio" "$out/src/linux/scripts/gen_init_cpio.c"
    "$out/gen_init_cpio" -t 1798761600 image/root.list >"$out/root.cpio"
}

for part in "$@"; do "$part"; done
cd "$out"
for part in "$@"; do
    [[ $part != image ]] || continue
    name=${part/linux/Image}; name=${name/apk/apk.real}
    if grep " $name\$" "$top/SHA256SUMS" | sha256sum -c --status; then echo "$name: the same bytes as in the world"
    else echo "$name: built, but not the same bytes as in the world. Another compiler version does that, or the sources are not those of the world"; fi
done
