"""Exercise platform integration without needing a Tk display or proprietary game files."""
import importlib.machinery
import importlib.util
import os
from pathlib import Path
import tempfile
import unittest
from unittest.mock import MagicMock, patch


class LauncherTest(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        self.addCleanup(self.tmp.cleanup)
        env = {'XDG_CONFIG_HOME': self.tmp.name + '/config', 'XDG_DATA_HOME': self.tmp.name + '/data',
               'XDG_CACHE_HOME': self.tmp.name + '/cache'}
        self.environment = patch.dict(os.environ, env)
        self.environment.start()
        self.addCleanup(self.environment.stop)
        tk = MagicMock()
        with patch.dict('sys.modules', {'tkinter': tk}):
            loader = importlib.machinery.SourceFileLoader('test_dojo_launcher', str(Path(__file__).resolve().parent.parent / 'launcher.pyw'))
            spec = importlib.util.spec_from_loader(loader.name, loader)
            self.module = importlib.util.module_from_spec(spec)
            loader.exec_module(self.module)

    @unittest.skipIf(os.name == 'nt', 'Linux only')
    def test_explicit_python_and_toolchain_for_linux_cmake(self):
        m = self.module
        m.BUILD_DIR = self.tmp.name + '/build'
        command = m.cmake_configure('Release', self.tmp.name + '/decomp', self.tmp.name + '/disc ü.bin')
        self.assertIn('-DDOJO_TOOLCHAIN=' + m.TOOLCHAIN, command)
        self.assertTrue(any(s.startswith('-DPython3_EXECUTABLE=') for s in command))
        self.assertIn('-DDOJO_DISC=' + self.tmp.name + '/disc ü.bin', command)
        self.assertIn('x86-linux-gnu.2.31', (Path(m.__file__).parent / 'CMakeLists.txt').read_text())

    def test_version_comparison(self):
        key = self.module.version_key
        self.assertGreater(key('0.1.13'), key('0.1.12'))
        self.assertLess(key('0.1.9'), key('0.1.12'))
        self.assertEqual(key('v0.1.12'), key('0.1.12'))

    def launcher(self):
        obj = self.module.Launcher.__new__(self.module.Launcher)
        obj.update_state = 'ready'
        obj.update_wanted = True
        obj.update = {'version': '0.1.13'}
        obj.busy = None
        obj.game_running = MagicMock(return_value=False)
        obj.root = MagicMock()
        obj.show_banner = MagicMock()
        return obj

    def test_install_is_deferred_during_build_and_game(self):
        for busy, running in [('build', False), (None, True)]:
            with self.subTest(busy=busy, running=running):
                obj = self.launcher()
                obj.busy = busy
                obj.game_running.return_value = running
                obj.maybe_install_update()
                obj.root.after.assert_not_called()
                with patch('subprocess.Popen') as spawn:
                    obj.install_update()
                    spawn.assert_not_called()

    def test_no_install_when_not_requested_or_not_ready(self):
        for state, wanted in [('downloading', True), ('ready', False), ('failed', True)]:
            obj = self.launcher()
            obj.update_state, obj.update_wanted = state, wanted
            obj.maybe_install_update()
            obj.root.after.assert_not_called()

    def test_windows_updater_script_unchanged(self):
        # Released launchers hand over to it: a change needs a real update tried on Windows.
        import hashlib
        self.assertEqual(hashlib.sha256(self.module.UPDATE_SCRIPT.encode()).hexdigest(),
                         '2b51068bf100d4a431614c6fcc136b28e91844b55d1ebb57c7a15a86fab3c908')

    def test_recomplauncher_names_a_program_and_a_finished_build_on_both_systems(self):
        import json
        manifest = json.loads((Path(self.module.__file__).parent / 'recomplauncher.json').read_text(encoding='utf-8'))
        for step in ('start', 'prepare'):
            program = manifest[step]['program']
            self.assertIn('Dojo.exe', program)
            linux = [name for name in program if not name.endswith('.exe')]
            self.assertTrue(linux[0].endswith('.AppImage'))
            self.assertEqual(linux[1:], ['Dojo.sh'])
        mark = '{install}/build/' + os.path.basename(self.module.built_mark())
        self.assertEqual(manifest['prepare']['done'], [mark])

    def test_prepare_marks_a_finished_build_only(self):
        m = self.module
        build = Path(self.tmp.name) / 'build'
        decomp = Path(self.tmp.name) / 'decomp'
        for path in ('src/main.c', 'include/substep.h'):
            (decomp / path).parent.mkdir(parents=True, exist_ok=True)
            (decomp / path).write_text('')
        build.mkdir()
        m.PATHS.build = build
        m.PATHS.appimage = None
        m.LAUNCHER_JSON = self.tmp.name + '/launcher.json'
        m.write_config(decomp=str(decomp))
        for code, marked in ((1, False), (0, True)):
            def spawn(command, **kwargs):
                (build / ('dojo' + m.EXE_SUFFIX)).write_bytes(b'game')
                return MagicMock(stdout=iter(['[1/2] step\n']), wait=MagicMock(return_value=code))
            with patch.object(m, 'headless_disc', return_value='disc.bin'), \
                    patch.object(m, 'toolchain_version', return_value='test'), \
                    patch.object(m.ACTIVITY, 'spawn', side_effect=spawn), \
                    patch.object(m.PATHS, 'select_build', return_value=build), patch('builtins.print'):
                self.assertEqual(m.prepare('disc.cue'), code)
            self.assertEqual((build / 'built.txt').is_file(), marked)

    def test_play_builds_again_after_an_update(self):
        m = self.module
        m.PATHS.appimage = None
        m.LAUNCHER_JSON = self.tmp.name + '/launcher.json'
        m.GAME_LOG = self.tmp.name + '/dojo.log'
        exe = Path(self.tmp.name) / 'dojo'
        exe.write_bytes(b'game')
        for built, prepared in (('0.0.1', 1), (m.DOJO_VERSION, 0)):
            m.write_config(built_version=built)
            with patch.object(m, 'headless_disc', return_value='disc.bin'), patch.object(m, 'select_build'), \
                    patch.object(m, 'EXE', str(exe)), patch.object(m, 'preflight'), \
                    patch.object(m, 'prepare', return_value=0) as prepare, \
                    patch.object(m.ACTIVITY, 'spawn',
                                 return_value=MagicMock(wait=MagicMock(return_value=0))) as spawn:
                self.assertEqual(m.play('disc.cue'), 0)
            self.assertEqual(prepare.call_count, prepared)
            self.assertEqual(spawn.call_count, 1)

    def test_works_without_tk_until_the_window_is_wanted(self):
        with patch.dict('sys.modules', {'tkinter': None}):
            loader = importlib.machinery.SourceFileLoader('dojo_without_tk', self.module.__file__)
            module = importlib.util.module_from_spec(importlib.util.spec_from_loader(loader.name, loader))
            loader.exec_module(module)
        with patch.object(module, 'headless_disc', return_value=None), \
                patch.object(module.sys, 'argv', ['launcher.pyw', '--play', 'x']):
            with self.assertRaises(SystemExit) as stop:
                module.main()
            self.assertEqual(stop.exception.code, 1)
        with patch.object(module.sys, 'argv', ['launcher.pyw']), self.assertRaises(SystemExit) as stop:
            module.main()
        self.assertIn('python3-tk', stop.exception.code)


if __name__ == '__main__':
    unittest.main()
