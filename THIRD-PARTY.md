# Third-party software in rimworld-nx.nro

The licence texts are in [licenses](licenses).

| What | Licence | Source |
|---|---|---|
| glibc 2.44, as separate, unchanged libraries (stripped) | LGPL 2.1 or later | [glibc-2.44.tar.xz](https://ftp.gnu.org/gnu/glibc/glibc-2.44.tar.xz), built by [Arch Linux](https://gitlab.archlinux.org/archlinux/packaging/packages/aarch64-linux-gnu-glibc), package 2.44-1 |
| libstdc++ and libgcc 16.2.0, as separate, unchanged libraries (stripped) | GPL 3 or later with the GCC Runtime Library Exception | [gcc-16.2.0.tar.xz](https://ftp.gnu.org/gnu/gcc/gcc-16.2.0/gcc-16.2.0.tar.xz), built by CachyOS from [Arch Linux's recipe](https://gitlab.archlinux.org/archlinux/packaging/packages/aarch64-linux-gnu-gcc), package 16.2.0-1.1 |
| Mesa 26.2.1 (NVK) for the Switch, with the changes of [nfsmw-nx](https://github.com/StevensND/nfsmw-nx) and two more | MIT | [danfromtico/mesa-switch](https://github.com/danfromtico/mesa-switch), commit 1a8c1a66d6f |
| Rust standard library, in NVK | MIT or Apache 2.0 | [rust-lang/rust](https://github.com/rust-lang/rust) |
| libnx | ISC | [switchbrew/libnx](https://github.com/switchbrew/libnx) |
| newlib | several BSD-like licences | [COPYING.NEWLIB](https://sourceware.org/newlib/COPYING.NEWLIB) |
| zlib | zlib | [madler/zlib](https://github.com/madler/zlib) |
| zstd | BSD 3-Clause | [facebook/zstd](https://github.com/facebook/zstd) |
| Expat | MIT | [libexpat/libexpat](https://github.com/libexpat/libexpat) |

To use other versions of the glibc and GCC libraries, change `tools/build.sh` and build the program again.
