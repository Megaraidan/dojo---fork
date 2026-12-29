# Third-party software in this release

Dojo's own code is in the folders beside this file. The `toolchain` folder holds the open-source tools Dojo is
built with, unmodified except that parts the build doesn't use were left out. Each keeps its licence:

| Folder | Software | Licence |
|---|---|---|
| `toolchain/llvm-mingw` | llvm-mingw (LLVM, Clang, LLD, mingw-w64) | Apache 2.0 with LLVM exceptions; mingw-w64's licences (see `LICENSE.TXT`) |
| `toolchain/cmake` | CMake | BSD 3-clause (`doc/cmake-3.31/Copyright.txt`) |
| `toolchain/ninja` | Ninja | Apache 2.0 (`COPYING`) |
| `toolchain/python` | Python (embeddable) | PSF licence (`LICENSE.txt`) |
| `toolchain/deps/SDL3` | SDL 3 | zlib (`LICENSE.txt`) |
| `toolchain/deps/Vulkan-Headers` | Vulkan headers | Apache 2.0 / MIT (`LICENSE.md`) |
| `toolchain/deps/glslang` | glslang | BSD and others (`LICENSE.txt`) |
| `src/dr_mp3.h` | dr_mp3 (the jukebox's MP3 decoding) | Public domain / MIT-0 |
| `src/stb_vorbis.h` | stb_vorbis (the jukebox's Ogg Vorbis decoding) | Public domain / MIT |
| `src/faad2` | FAAD2 (the jukebox's AAC decoding for `.m4a`) | LGPLv2 (`src/faad2/COPYING`) |

`Dojo.exe` is the launcher packaged with PyInstaller, which includes Python and Tcl/Tk (PSF and BSD-style
licences) and a 64-bit SDL 3 (zlib), which it reads gamepads with.

`decomp` is the decompiled source of Bushido Blade with Dojo's changes (github.com/tisquantum/bushido, branch
`dojo`, a fork of github.com/virtualonno/bushido). It isn't covered by Dojo's MIT licence.

Bushido Blade is a trademark of its owners. No game data is included; you need your own copy of the game.
