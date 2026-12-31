"""The source mods (launcher.pyw, mods/): each applies to the pinned source, and turning them off puts it all back."""
import importlib.machinery
import importlib.util
import os
import shutil
import sys
import tempfile
import unittest
from pathlib import Path
from unittest import mock

ROOT = Path(__file__).resolve().parents[1]
sys.path.append(str(ROOT))
loader = importlib.machinery.SourceFileLoader("dojo_launcher_mods", str(ROOT / "launcher.pyw"))
launcher = importlib.util.module_from_spec(importlib.util.spec_from_loader(loader.name, loader))
with mock.patch.dict("sys.modules", {"tkinter": mock.MagicMock()}):
    loader.exec_module(launcher)


class ModsTest(unittest.TestCase):
    def setUp(self):
        self.decomp = tempfile.mkdtemp()
        self.addCleanup(shutil.rmtree, self.decomp)
        for folder in ("src", "include"):
            shutil.copytree(os.path.join(launcher.VANILLA_DIR, folder), os.path.join(self.decomp, folder))
        (Path(self.decomp) / launcher.DECOMP_STAMP).write_text(launcher.DECOMP_COMMIT)
        self.config = {}
        for name, value in (("read_config", lambda: dict(self.config)),
                            ("write_config", lambda **changes: self.config.update(changes))):
            patch = mock.patch.object(launcher, name, value)
            patch.start()
            self.addCleanup(patch.stop)

    def source(self):
        return {str(p.relative_to(self.decomp)): p.read_bytes().replace(b"\r\n", b"\n")
                for p in Path(self.decomp).rglob("*.[ch]")}

    def test_none_is_on_by_default(self):
        self.assertEqual(launcher.enabled_mods(), [])

    def test_each_and_all_apply_and_come_off(self):
        clean = self.source()
        names = [name for name, _ in launcher.list_mods()]
        self.assertTrue(names)
        for enabled in [[name] for name in names] + [names]:
            self.config["enabled_mods"] = enabled
            self.assertTrue(launcher.apply_mods_to_decomp(self.decomp), enabled)
            self.assertNotEqual(self.source(), clean, enabled)
            self.config["enabled_mods"] = []
            self.assertTrue(launcher.apply_mods_to_decomp(self.decomp))
            self.assertEqual(self.source(), clean, enabled)

    def test_source_of_the_players_own_is_left_alone(self):
        (Path(self.decomp) / launcher.DECOMP_STAMP).unlink()
        (Path(self.decomp) / "src" / "cd.c").write_text("their work")
        self.config["enabled_mods"] = ["Faster Loading"]
        self.assertFalse(launcher.apply_mods_to_decomp(self.decomp))
        self.assertEqual((Path(self.decomp) / "src" / "cd.c").read_text(), "their work")


if __name__ == "__main__":
    unittest.main()
