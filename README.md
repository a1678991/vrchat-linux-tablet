# The sources of the Linux tablet

A VRChat world has a tablet that runs Alpine Linux. The processor is a shader on the visitor's graphics card.
Everybody who enters the world downloads these programs in machine code. They are under the GNU General Public License,
version 2, and this repository says where their sources are.

| Program | Official source | Commit | |
|---|---|---|---|
| Linux 7.4 | https://git.kernel.org/pub/scm/linux/kernel/git/torvalds/linux.git | `87b69755cfd30f028f8f8822a7f1ea88036f7d88`, the tag v7.4 | changed, see `linux/` |
| BusyBox 1.38.0 | https://git.busybox.net/busybox | `fc71374dfccd46448c62947269a35f1420d7ee28` | changed, see `busybox/` |
| Lua 5.4.9 | https://github.com/lua/lua | `312b9efaa1061c2c4cad08554dbc1351c3270eef` | not changed. A line editor is added, see `lua/` |
| apk-tools 3.0.12 | https://gitlab.alpinelinux.org/alpine/apk-tools | `cb831268ec8b0dd3c38fad2bf870bee07399cb3f` | changed, see `apk-tools/` |
| musl 1.2.6, in BusyBox, Lua and apk-tools | https://git.musl-libc.org/git/musl | `9fa28ece75d8a2191de7c5bb53bed224c5947417` | not changed by us. Alpine's package 1.2.6-r9 adds the patches of https://gitlab.alpinelinux.org/alpine/aports, `main/musl`, commit `f38c79623bcab99467ca6e99bc76a85f6bdd0ba7` |
| compiler-rt 23.1.6, a few functions of it in the same three | https://github.com/llvm/llvm-project | `5b10d2d74929eae78912771222c9855af97496f4` | not changed by us. Alpine's package 23.1.6-r0, aports `main/llvm-runtimes`, commit `047087c54f219ce6fb0ec75fee080eb8fad42805` |
| mbedtls 3.6.8, in apk-tools | https://github.com/Mbed-TLS/mbedtls | `82e69999f91126589a28b70dd75b69fbcabe2711` | not changed by us. Alpine's package 3.6.8-r0, aports `community/mbedtls3`, commit `a8a2edb56fe007cf2be2304d18a038601ecfcab5` |
| zlib 1.4, in apk-tools | https://github.com/madler/zlib | `99623ef7097352da7993ba614161fd6a311e046e` | not changed by us. Alpine's package 1.4-r0, aports `main/zlib`, commit `b2950bb0ed4be3c96c018350a4d1848316bf211c` |

The first four commits are also the submodules in `upstream/`. `build.sh` takes the other four as Alpine's packages, and
`NOTICE` has their notices.

The rest of the file system is Alpine Linux 3.25.1 with its newer musl, programs that we did not build and did not change,
some of them under the GPL. `image/alpine.tsv` lists those packages. Its links lead to Alpine's recipe of exactly that version, which names
the official source and has Alpine's patches. Programs that somebody adds inside the world with `apk` come from a mirror,
which has such a list of its own beside them, `sources.tsv`. Its recipe and commit mean
`https://gitlab.alpinelinux.org/alpine/aports/-/tree/COMMIT/RECIPE`.

## What we changed

All changes were made between December 31, 2026 and January 2, 2027.

- **`linux/files/`** new files. `drivers/tty/lx_term.c` and `lx_xterm.h` are the terminal: it understands the language of
  xterm-256color and keeps its cells in memory, where the shader that draws the screen reads them. `lx_float.c` and
  `lx_float.h` finish the floating point instructions that the processor does not know. `lx_recompose.h` is the output of
  the kernel's own `gen_ucs_recompose_table.py --full`. `lx_width.h` says how wide a character is, for all the programs here.
  `lx_disk.c` shows files that the world downloads as disks, and `fs/erofs/lx_erofs.c` runs programs from them without a copy.
  `include/linux/lx_work.h` measures how much the machine has done, whatever the clock says. `Kconfig.lx` has the options.
- **`linux/changes.patch`** changes to files of the kernel. It calls the floating point code from the trap handler, lets the
  shell hear Ctrl+C, drops a Ctrl+Z that would stop a program before it has begun, hands a key at once to the program that waits for it, and seeds the random generator once. In EROFS it
  calls `lx_erofs.c`, and a directory's last name ends where the directory ends, whatever lies behind it in memory. A mount
  first waits for the download and then begins. Ctrl+C ends a program that waits until another one has opened the same disk.
  The clock follows the one on the wall on a slow machine, so the idle loop measures how long it slept, and the scheduler shares
  out work in place of time.
- **`linux/*.config`** the settings. They come on top of the kernel's own `tinyconfig`.
- **`busybox/changes.patch`** UTF-8 and wide characters in `vi`, how the shell hears Ctrl+C and survives it at any
  moment, for which every call of `malloc()` goes through `shell/ash.c`, how its line editor handles wide characters, and the
  visitor's time zone. Smaller changes are in `halt`, in `watch`, in `$RANDOM`, in how a key after
  Escape is read, in how `vi` moves and yanks, and in `less`: it takes `-T FILE`, which `man` gives it, and with `-F` it prints
  a short text and ends, as `git` wants it. `httpd` finds the first page of a folder also when it may run programs, `nc` says
  why it got no connection, `telnetd` starts a shell, because there is no login, and `wget` names `fetch`, a program of the world,
  for what is not on this machine. `busybox/files/include/zone.h` is new.
- **`apk-tools/changes.patch`** smaller tables and a smaller buffer, because the processor is slow, and no Ctrl+C ends an
  installation halfway. It asks the program that started it which file of the mirror a package comes from, and puts that
  number into the links it makes. Ours leaves OpenSSL, zstd and the network out, and takes mbedtls for the signatures. In the world it is
  `/sbin/apk.real`.
- **`lua/`** the line editor of `/usr/local/bin/lua`. It takes the width of a character from the kernel's table, so the GPL holds for
  the whole program `/usr/local/bin/lua`. Lua by itself is under the MIT license.
- **`image/`** how the programs are installed: `root.list` is the list of the root file system for the kernel's own
  `gen_init_cpio`, `init` the first process, `machine.dts` the description of the machine with the boot arguments. It keeps
  the kernel away from the memory where the terminal lies. `image/files` has the files of Alpine that we changed: its database
  of packages knows of our programs. The README in `image/etc/licenses` is the one in the world.

## Build

    git clone https://github.com/a1678991/vrchat-linux-tablet
    cd vrchat-linux-tablet
    ./build.sh

It needs clang, lld, llvm, gcc, make, bc, bison, flex, lua, patch, curl, git and bzip2, and 4.5 GB on the disk. It fetches
the four official sources (about 350 MB), a C library and Alpine's root file system, and writes `out/Image`, `out/busybox`,
`out/lua`, `out/apk.real` and the root file system `out/root.cpio`.
`SHA256SUMS` has the digests of the programs in the world. clang, lld and llvm 23.1.7 give exactly these bytes. Another
version gives a program that does the same.

The C library is musl 1.2.6 (MIT) as Alpine Linux packages it. Alpine removes old packages from its server. Any other musl
for riscv64 with static libraries does as well: put its `include` and `lib` in `out/sysroot/usr`, add the kernel's headers for
riscv (`make ARCH=riscv headers_install`, or a linux-headers package), and the builtins of compiler-rt as
`out/sysroot/usr/lib/libbuiltins.a`.

Some comments name files of our own build and tests that are not here.

## What is not here

In the world the four programs lie in a picture of the machine's memory, taken after the kernel has started with that root
file system. The program that takes the picture, our games, our own `apk`, `fetch` and our texts in the file system (they stand in
`root.list` behind a `#`), the shader, and the tablet are separate works and not under the GPL.

## License

Our changes and our files: Copyright (C) 2026-2027 a1678991. They are distributed in the hope that they will be useful, but
WITHOUT ANY WARRANTY, without even the implied warranty of merchantability or fitness for a particular purpose.

GPL-2.0-only, see `LICENSE`. That holds for our files too, also where a file does not say so itself. Linux adds its
syscall note for programs that run on it. Our games use `lua/screen.h` too. We hold the rights to it, and license it to others
under GPL-2.0-only.
