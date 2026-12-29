import os
from pathlib import Path
import subprocess
import sys
import tarfile
import tempfile
import unittest

sys.path.append(str(Path(__file__).resolve().parent.parent / 'tools'))   # last: both folders have a test_linux_updates
from make_linux_release import make_tarball


@unittest.skipIf(os.name == 'nt', 'Linux package')
class TarballTests(unittest.TestCase):
    def test_starts_its_own_program_whatever_appimage_started_it(self):
        with tempfile.TemporaryDirectory(prefix='dojo tarball ü ') as tmp:
            root = Path(tmp)
            appdir = root / 'Dojo.AppDir'
            (appdir / 'usr').mkdir(parents=True)
            (appdir / 'AppRun').write_text('#!/bin/sh\necho "$APPDIR|${APPIMAGE-none}|$*"\n')
            (appdir / 'AppRun').chmod(0o755)
            (appdir / 'usr/data').write_text('x')
            (appdir / 'usr/link').symlink_to('data')
            make_tarball(appdir, root / 'dojo.tar.gz', 'Dojo-1/', 0)
            with tarfile.open(root / 'dojo.tar.gz') as archive:
                self.assertTrue(all(m.uid == 0 and not m.uname for m in archive))
                archive.extractall(root / 'out')
            home = root / 'out/Dojo-1'
            self.assertTrue((home / 'usr/link').is_symlink())
            said = subprocess.run([str(home / 'Dojo.sh'), '--play', 'a disc.cue'], capture_output=True, text=True,
                                  check=True, env=dict(os.environ, APPDIR='/other', APPIMAGE='/other.AppImage'))
            self.assertEqual(said.stdout.strip(), '%s|none|--play a disc.cue' % home)


if __name__ == '__main__':
    unittest.main()
