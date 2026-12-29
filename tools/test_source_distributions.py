#!/usr/bin/env python3
"""Smoke-test the checkout's GUI with the packaged Python/Tk, and the Linux tarball with only what it brings."""
import argparse
import os
from pathlib import Path
import shutil
import subprocess
import tarfile
import tempfile


def smoke(source, runtime, root):
    env = dict(os.environ, RECOMPLAUNCHER='1', DOJO_SERVER='127.0.0.1:7777',
               XDG_CONFIG_HOME=str(root / 'config'), XDG_DATA_HOME=str(root / 'data'),
               XDG_CACHE_HOME=str(root / 'cache'))
    for key in ('APPIMAGE', 'APPDIR', 'LD_LIBRARY_PATH', 'LD_PRELOAD', 'PYTHONHOME', 'PYTHONPATH'):
        env.pop(key, None)
    code = '''import runpy,sys,tkinter as tk
from pathlib import Path
source=Path(sys.argv[1]);sys.path.insert(0,str(source))
module=runpy.run_path(str(source/'launcher.pyw'),run_name='distribution_smoke')
assert Path(module['PORT_DIR']) == source
assert Path(module['BUILD_DIR']) == source/'build'
assert Path(module['INI']) != source/'build/dojo.ini'
root=tk.Tk(className='dojo');module['Launcher'](root)
root.after(300,root.destroy);root.mainloop()
'''
    subprocess.run([str(runtime), '-I', '-c', code, str(source)], env=env, cwd=root, check=True, timeout=60)


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument('--runtime', type=Path, required=True)
    p.add_argument('--tarball', type=Path, required=True)
    args = p.parse_args()
    with tempfile.TemporaryDirectory(prefix='dojo source smoke ü ') as tmp:
        root = Path(tmp)
        unpacked = root / 'tarball'
        unpacked.mkdir()
        with tarfile.open(args.tarball) as archive:
            archive.extractall(unpacked, filter='data')
        source = next(unpacked.iterdir())
        assert not (source / 'Dojo.exe').exists()
        assert (source / 'recomplauncher.json').is_file()
        profile = root / 'checkout'
        profile.mkdir()
        smoke(Path(__file__).resolve().parent.parent, args.runtime.resolve(), profile)
        print('PASS: checkout GUI opens with XDG data and its existing local build layout')
        # As RecompLauncher starts it when it's an AppImage itself.
        env = dict(os.environ, RECOMPLAUNCHER='1', APPDIR='/nonexistent', APPIMAGE='/nonexistent/Other.AppImage',
                   HOME=str(root / 'home'))
        start = str(source / 'Dojo.sh')
        subprocess.run([start, '--self-test-gui'], env=env, cwd=source, check=True, timeout=120)
        # No Python of the system's: only the shell and dirname AppRun is found with.
        tools = root / 'bin'
        tools.mkdir()
        (tools / 'dirname').symlink_to(shutil.which('dirname'))
        subprocess.run([start, '--self-test'], env=dict(env, PATH=str(tools)), cwd=source, check=True, timeout=120)
        assert not (root / 'home').exists()
        print('PASS: tarball opens with its own Python and tools, and writes nothing in the home folder')


if __name__ == '__main__':
    main()
