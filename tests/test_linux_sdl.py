from pathlib import Path
import sys
import tempfile
import unittest

# After the tests' own folder: tools/ has a test_linux_updates.py too.
sys.path.append(str(Path(__file__).resolve().parents[1] / 'tools'))
import linux_runtime


class SdlPatch(unittest.TestCase):
    def source(self, text):
        folder = tempfile.TemporaryDirectory()
        self.addCleanup(folder.cleanup)
        path = Path(folder.name) / linux_runtime.PEN_FILE
        path.parent.mkdir(parents=True)
        path.write_text(text, encoding='utf-8')
        return folder.name, path

    def test_pens_are_looked_for_only_with_xinput2(self):
        root, path = self.source('before\n' + linux_runtime.PEN_BEFORE + '    use(data);\n}\n')
        for _ in range(2):   # a second run changes nothing
            linux_runtime.patch_sdl(root)
            text = path.read_text(encoding='utf-8')
            self.assertEqual(text.count('X11_Xinput2IsInitialized()'), 1)
            self.assertLess(text.index('X11_Xinput2IsInitialized()'), text.index('_this->internal'))

    def test_another_sdl_stops_the_build(self):
        root, _ = self.source('void X11_InitPen(void) {}\n')
        with self.assertRaises(SystemExit):
            linux_runtime.patch_sdl(root)


if __name__ == '__main__':
    unittest.main()
