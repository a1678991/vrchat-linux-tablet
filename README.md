# The sources of the Linux tablet

A VRChat world has a tablet that runs a real Linux shell. The processor is a shader on the visitor's graphics card.
Everybody who enters the world downloads these programs in machine code. They are under the GNU General Public License,
version 2, and this repository says where their sources are.

| Program | Official source | Commit | |
|---|---|---|---|
| Linux 6.18.71 | https://git.kernel.org/pub/scm/linux/kernel/git/stable/linux.git | `68322516d3972657bbf338e17fd1dcad276aa2ad` | changed, see `linux/` |
| BusyBox 1.38.0 | https://git.busybox.net/busybox | `fc71374dfccd46448c62947269a35f1420d7ee28` | changed, see `busybox/` |
| Lua 5.4.9 | https://github.com/lua/lua | `312b9efaa1061c2c4cad08554dbc1351c3270eef` | not changed. A line editor is added, see `lua/` |

The three commits are also the submodules in `upstream/`.

## What we changed

All changes were made on December 31, 2026 and January 1, 2027.

- **`linux/files/`** new files. `drivers/tty/lx_term.c` and `lx_xterm.h` are the terminal: it understands the language of
  xterm-256color and keeps its cells in memory, where the shader that draws the screen reads them. `lx_float.c` and
  `lx_float.h` finish the floating point instructions that the processor does not know. `lx_recompose.h` is the output of
  the kernel's own `gen_ucs_recompose_table.py --full`.
- **`linux/changes.patch`** changes to files of the kernel. Most of it belongs to earlier experiments that the settings in
  `linux/*.config` leave out (`LX_CON`, `LX_WIDE`, `LX_PORT`, `LX_BLOCK`, `HVC_LX`). It is here because the kernel in the
  world was built from a tree that has it.
- **`busybox/changes.patch`** UTF-8 and wide characters in `vi`, how the shell hears Ctrl+C, how its line editor handles
  wide characters, and the visitor's time zone. `busybox/files/include/zone.h` is new.
- **`lua/`** the line editor of `/bin/lua`. It takes the width of a character from the kernel's table, so the GPL holds for
  the whole program `/bin/lua`. Lua by itself is under the MIT license.

## Build

    git clone https://github.com/a1678991/vrchat-linux-tablet
    cd vrchat-linux-tablet
    ./build.sh

It fetches the three official sources (about 300 MB) and a C library, and writes `out/Image`, `out/busybox` and `out/lua`.
`SHA256SUMS` has the digests of the programs in the world. clang, lld and llvm 23.1.7 give exactly these bytes. Another
version gives a program that does the same.

The C library is musl 1.2.6 (MIT) as Alpine Linux packages it. Alpine removes old packages from its server. Any other musl
for riscv64 with static libraries does as well: put it in `out/sysroot/usr`, with a `libbuiltins.a` from compiler-rt.

## What is not here

In the world the three programs lie in a picture of the machine's memory, taken after the kernel has started with a small
root file system. Our games in that file system, the shader, and the tablet are separate works and not under the GPL.

## License

GPL-2.0-only, see `LICENSE`. That holds for our files too, also where a file does not say so itself. Linux adds its
syscall note for programs that run on it.
