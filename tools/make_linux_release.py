#!/usr/bin/env python3
"""Package the complete x86_64 program twice: as an AppImage, and as a tarball of the same files.

No disc or generated game assets are accepted. RecompLauncher's list of games names the tarball for Linux, so it
has to be as complete as the AppImage: the player's system may have no Python, or an older glibc."""
import argparse
import io
import json
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tarfile

from fetch_toolchain import APPIMAGETOOL, APPIMAGE_RUNTIME, APPIMAGE_RUNTIME_LICENSE, LINUX_APPIMAGE_VERSION, download, sha256
from make_linux_icon import make_icon
from release_licenses import collect_cmake_notices, collect_linux_notices
from make_release import HERE, DIST, add_decomp, repository_files, version


# The tarball's program, and the one recomplauncher.json names for it. The launcher that starts it can be an AppImage
# itself, whose APPDIR and APPIMAGE aren't Dojo's.
START = b"""#!/bin/sh
# Opens Dojo's launcher, or does what recomplauncher.json asks of it (--prepare, --play).
set -eu
APPDIR=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
export APPDIR
unset APPIMAGE ARGV0 OWD
exec "$APPDIR/AppRun" "$@"
"""


def make_tarball(appdir, archive, prefix, epoch):
    """The AppDir as a tarball with Dojo.sh to start it, its links and permissions kept, owned by nobody."""
    def clean(info):
        info.uid = info.gid = 0
        info.uname = info.gname = ''
        info.mtime = epoch
        return info

    with tarfile.open(archive, 'w:gz', compresslevel=9) as out:
        start = clean(tarfile.TarInfo(prefix + 'Dojo.sh'))
        start.mode, start.size = 0o755, len(START)
        out.addfile(start, io.BytesIO(START))
        for path in sorted(appdir.rglob('*')):
            out.add(path, prefix + path.relative_to(appdir).as_posix(), recursive=False, filter=clean)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--toolchain', type=Path, default=Path(HERE) / 'toolchain-appimage')
    parser.add_argument('--appdir-only', action='store_true')
    args = parser.parse_args()
    root, dist = Path(HERE), Path(DIST)
    toolchain = args.toolchain.resolve()
    if (toolchain / 'TOOLCHAIN_VERSION').read_text().strip() != LINUX_APPIMAGE_VERSION:
        raise SystemExit('First run tools/fetch_toolchain.py --appimage toolchain-appimage')
    dist.mkdir(exist_ok=True)
    appdir = dist / 'Dojo.AppDir'
    if appdir.exists():
        shutil.rmtree(appdir)
    resources = appdir / 'usr/share/dojo'
    resources.mkdir(parents=True)
    # Explicit allowlist excludes saves, user images, generated code, CI and local test artifacts.
    allowed = {'launcher.pyw', 'dojo_paths.py', 'dojo_update.py', 'dojo_runtime.py',
               'CMakeLists.txt', 'linux.ld', 'LICENSE', 'README.md'}
    for rel in repository_files():
        p = Path(rel)
        if rel in allowed or p.parts[0] in ('src', 'sdk', 'shaders', 'tools', 'docs'):
            dest = resources / p
            dest.parent.mkdir(parents=True, exist_ok=True)
            shutil.copy2(root / p, dest)
    shutil.copytree(toolchain, resources / 'toolchain', symlinks=True,
                    ignore=shutil.ignore_patterns('_downloads', '__pycache__', '_sdl-*'))
    collect_cmake_notices(toolchain, resources / 'third_party/cmake', dist / '_downloads/licenses')
    collect_linux_notices(resources / 'third_party', dist / '_downloads/licenses')
    add_decomp(str(resources / 'decomp'))
    make_icon(root, appdir)
    shutil.copy2(appdir / 'dojo.png', resources / 'dojo.png')
    shutil.copy2(appdir / 'dojo.bmp', resources / 'dojo.bmp')
    (appdir / '.DirIcon').symlink_to('dojo.png')
    for name in ('AppRun', 'dojo.desktop'):
        shutil.copy2(root / 'packaging/linux' / name, appdir / name)
    # RecompLauncher reads it from the AppImage's top folder, then runs the unpacked AppRun.
    shutil.copy2(root / 'recomplauncher.json', appdir / 'recomplauncher.json')
    (appdir / 'AppRun').chmod(0o755)
    icons = appdir / 'usr/share/icons/hicolor/256x256/apps'
    icons.mkdir(parents=True)
    shutil.copy2(appdir / 'dojo.png', icons / 'dojo.png')
    desktop = appdir / 'usr/share/applications'
    desktop.mkdir(parents=True)
    shutil.copy2(appdir / 'dojo.desktop', desktop / 'dojo.desktop')
    zig = resources / 'toolchain/zig/zig'
    subprocess.run([str(zig), 'cc', '-target', 'x86-linux-gnu.2.31', '-mcpu=pentium4',
                    str(root / 'packaging/linux/probe.c'), '-ldl', '-o', str(resources / 'toolchain/probe-i686')], check=True)
    license_path = resources / 'APPIMAGE_RUNTIME_LICENSE.txt'
    download(APPIMAGE_RUNTIME_LICENSE[0], str(license_path), APPIMAGE_RUNTIME_LICENSE[1])
    (resources / 'THIRD_PARTY.md').write_text('''# Linux bundled software

Dojo: MIT (LICENSE). Zig: MIT and LLVM exceptions (toolchain/zig/LICENSE and lib).
CMake: BSD (third_party/cmake/Copyright.txt). Ninja: Apache 2.0 (toolchain/ninja/COPYING).
GNU C++ and GCC support libraries: GPL with the GCC Runtime Library Exception (toolchain/runtime64/licenses).
SDL 3.2.10, with one correction (tools/linux_runtime.py, patch_sdl): zlib (toolchain/deps/SDL3/*/LICENSE.txt).
Vulkan headers: Apache 2.0 / MIT (toolchain/deps/Vulkan-Headers/LICENSE.md).
glslang: BSD and other licenses (toolchain/deps/glslang/LICENSE.txt).
dr_mp3, stb_vorbis, stb_truetype: public domain / MIT (src/dr_mp3.h, src/stb_*.h).
Press Start 2P, DotGothic16: SIL Open Font License (src/fonts/*-OFL.txt).
Python, Tcl/Tk and their dependencies: publisher license catalog and notices in third_party/python;
Python itself also retains toolchain/python/lib/python3.12/LICENSE.txt.
AppImage runtime: MIT (APPIMAGE_RUNTIME_LICENSE.txt); its static dependencies have notice texts in third_party/appimage and third_party/python/LICENSE.zstd.txt.
The pinned decompilation has its own licensing; it is not covered by Dojo's MIT license.
No disc images or extracted game assets are distributed.
''')
    epoch = int(os.environ.get('SOURCE_DATE_EPOCH', '0'))
    for path in sorted(appdir.rglob('*'), reverse=True):
        os.utime(path, (epoch, epoch), follow_symlinks=False)
    os.utime(appdir, (epoch, epoch))
    # Validate before creating an artifact; these tests need neither game assets nor a display.
    subprocess.run([sys.executable, str(root / 'tools/validate_linux_release.py'), str(appdir)], check=True)
    os.utime(resources / 'RUNTIME_DEPENDENCIES.json', (epoch, epoch))
    os.utime(resources, (epoch, epoch))
    env = dict(os.environ, ARCH='x86_64', SOURCE_DATE_EPOCH=os.environ.get('SOURCE_DATE_EPOCH', '0'))
    if args.appdir_only:
        return
    tarball = dist / ('Dojo-%s-linux.tar.gz' % version())
    make_tarball(appdir, tarball, 'Dojo-%s/' % version(), epoch)
    print(tarball)
    downloads = dist / '_downloads'
    downloads.mkdir(exist_ok=True)
    appimagetool = downloads / 'appimagetool-x86_64.AppImage'
    download(APPIMAGETOOL[0], str(appimagetool), APPIMAGETOOL[1])
    appimagetool.chmod(0o755)
    runtime = downloads / 'runtime-x86_64'
    download(APPIMAGE_RUNTIME[0], str(runtime), APPIMAGE_RUNTIME[1])
    artifact = dist / ('Dojo-%s-linux-x86_64.AppImage' % version())
    env['APPIMAGE_EXTRACT_AND_RUN'] = '1'  # CI packaging does not require /dev/fuse.
    subprocess.run([str(appimagetool), '--runtime-file', str(runtime), '--no-appstream', str(appdir), str(artifact)], env=env, check=True)
    artifact.chmod(0o755)
    metadata = {'version': version(), 'linux': {'x86_64': {'format': 'appimage', 'toolchain': LINUX_APPIMAGE_VERSION,
                'url': 'https://github.com/tisquantum/dojo/releases/download/v%s/%s' % (version(), artifact.name),
                'sha256': sha256(str(artifact)), 'size': artifact.stat().st_size}}}
    (dist / 'dojo-linux.json').write_text(json.dumps(metadata, indent=2) + '\n')
    (dist / (artifact.name + '.sha256')).write_text(sha256(str(artifact)) + '  ' + artifact.name + '\n')
    print(artifact)


if __name__ == '__main__':
    main()
