"""Tests für BalkonLampeGehaeuse.run/build und den Wrapper tools/fusion_run.py – ohne Fusion.

Aufruf:  python -m unittest discover -s tools -p "test_*.py" -v
Add-in und Client werden im Skill "fusion" getestet (~/.claude/skills/fusion/tests).
"""

import importlib.util
import sys
import types
import unittest
from pathlib import Path
from unittest import mock

ROOT = Path(__file__).resolve().parent.parent
SCRIPT = ROOT / "fusion" / "BalkonLampeGehaeuse" / "BalkonLampeGehaeuse.py"
WRAPPER = ROOT / "tools" / "fusion_run.py"
STUB_NAMES = ("adsk", "adsk.core", "adsk.fusion")

gehaeuse = wrapper = None
_saved_modules = {}


def _make_adsk_stub():
    core = mock.MagicMock(name="adsk.core")
    fusion = mock.MagicMock(name="adsk.fusion")
    adsk = types.ModuleType("adsk")
    adsk.core, adsk.fusion = core, fusion
    return {"adsk": adsk, "adsk.core": core, "adsk.fusion": fusion}


def _load(name, path):
    saved = sys.dont_write_bytecode
    sys.dont_write_bytecode = True
    try:
        spec = importlib.util.spec_from_file_location(name, str(path))
        module = importlib.util.module_from_spec(spec)
        spec.loader.exec_module(module)
    finally:
        sys.dont_write_bytecode = saved
    return module


def setUpModule():
    global gehaeuse, wrapper
    for name in STUB_NAMES:
        _saved_modules[name] = sys.modules.get(name)
    sys.modules.update(_make_adsk_stub())
    gehaeuse = _load("test_BalkonLampeGehaeuse", SCRIPT)
    wrapper = _load("test_fusion_run_wrapper", WRAPPER)


def tearDownModule():
    for name, module in _saved_modules.items():
        if module is None:
            sys.modules.pop(name, None)
        else:
            sys.modules[name] = module


def _fresh_app():
    """Neues Application-Mock für jeden Test; gibt (app, ui) zurück."""
    app = mock.MagicMock(name="app")
    sys.modules["adsk.core"].Application.get.return_value = app
    return app, app.userInterface


# ---------------------------------------------------------------- run() / build()
BUILD_PARTS = ("new_component", "build_housing", "build_bezel", "build_diffuser", "build_plate",
               "build_matrix", "build_psu", "build_bar")


class GehaeuseRunTest(unittest.TestCase):
    def setUp(self):
        self.app, self.ui = _fresh_app()
        self.patches = [mock.patch.object(gehaeuse, n) for n in BUILD_PARTS]
        self.mocks = {n: p.start() for n, p in zip(BUILD_PARTS, self.patches)}
        self.export = mock.patch.object(gehaeuse, "export", return_value="\nExport: X").start()
        self.export_plate = mock.patch.object(gehaeuse, "export_plate", return_value="\nPlatte").start()

    def tearDown(self):
        mock.patch.stopall()

    def test_run_ok_shows_message(self):
        gehaeuse.run(None)
        self.ui.messageBox.assert_called_once_with("BalkonLampe-Gehäuse (8×32) fertig.\nExport: X\nPlatte")

    def test_run_export_error_still_ok(self):
        self.export.side_effect = RuntimeError("Platte voll")
        ok, msg = gehaeuse.build()
        self.assertTrue(ok)
        self.assertTrue(msg.startswith("BalkonLampe-Gehäuse (8×32) fertig.\nExport fehlgeschlagen:\nTraceback"))
        self.assertIn("RuntimeError: Platte voll", msg)
        self.ui.messageBox.assert_not_called()

    def test_run_error_shows_traceback(self):
        self.mocks["build_housing"].side_effect = ValueError("kaputt")
        gehaeuse.run(None)
        self.ui.messageBox.assert_called_once()
        text = self.ui.messageBox.call_args[0][0]
        self.assertTrue(text.startswith("Fehler:\nTraceback"))
        self.assertIn("ValueError: kaputt", text)

    def test_build_never_shows_messagebox(self):
        self.assertEqual(gehaeuse.build(), (True, "BalkonLampe-Gehäuse (8×32) fertig.\nExport: X\nPlatte"))
        self.mocks["new_component"].side_effect = ValueError("x")
        ok, msg = gehaeuse.build()
        self.assertFalse(ok)
        self.assertTrue(msg.startswith("Fehler:\n"))
        self.ui.messageBox.assert_not_called()


# ---------------------------------------------------------------- tools/fusion_run.py (Wrapper)
class WrapperTest(unittest.TestCase):
    def test_default_builds_gehaeuse(self):
        client = mock.MagicMock()
        client.main.return_value = 0
        with mock.patch.object(wrapper, "_load_client", return_value=client):
            self.assertEqual(wrapper.main([]), 0)
        client.main.assert_called_once_with([str(SCRIPT)])

    def test_arguments_passed_through(self):
        client = mock.MagicMock()
        client.main.return_value = 1
        with mock.patch.object(wrapper, "_load_client", return_value=client):
            self.assertEqual(wrapper.main(["--health"]), 1)
        client.main.assert_called_once_with(["--health"])

    def test_options_without_script_build_gehaeuse(self):
        cases = [
            (["--params", '{"wand": 3}'], [str(SCRIPT), "--params", '{"wand": 3}']),
            (["--params={}"], [str(SCRIPT), "--params={}"]),
            (["--snap", "x.png"], ["--snap", "x.png"]),
            (["--snap=x.png", "--view", "top"], ["--snap=x.png", "--view", "top"]),
            (["--view", "top", "--snap", "x.png"], ["--view", "top", "--snap", "x.png"]),
            (["anderes.py", "--params", "{}"], ["anderes.py", "--params", "{}"]),
        ]
        for argv, expected in cases:
            client = mock.MagicMock()
            client.main.return_value = 0
            with mock.patch.object(wrapper, "_load_client", return_value=client):
                self.assertEqual(wrapper.main(argv), 0)
            client.main.assert_called_once_with(expected)

    def test_skill_missing(self):
        with mock.patch.object(wrapper, "SKILL_CLIENT", ROOT / "gibt" / "es" / "nicht.py"), \
                mock.patch("builtins.print") as out:
            self.assertEqual(wrapper.main([]), 1)
        self.assertIn("Skill fusion fehlt", out.call_args[0][0])


if __name__ == "__main__":
    unittest.main()
