"""Starts the Fusion rebuild of the Outdoor Light through the add-in FusionRemote (global skill "fusion").

Usage:  python tools/fusion_run.py                  builds OutdoorLightHousing.py
        python tools/fusion_run.py --params JSON    builds it with parameters
        python tools/fusion_run.py --health         and every other call of the skill client
Thin wrapper around ~/.claude/skills/fusion/scripts/fusion_run.py. Exit 0 only on success, else 1.
"""

import importlib.util
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
HOUSING = str(ROOT / "fusion" / "OutdoorLightHousing" / "OutdoorLightHousing.py")
SKILL_CLIENT = Path.home() / ".claude" / "skills" / "fusion" / "scripts" / "fusion_run.py"
OWN_MODES = ("--health", "--snap")   # need no script, every other option refers to the housing


def _load_client(path):
    saved = sys.dont_write_bytecode
    sys.dont_write_bytecode = True   # no __pycache__ in the skill folder
    try:
        spec = importlib.util.spec_from_file_location("fusion_skill_client", str(path))
        module = importlib.util.module_from_spec(spec)
        spec.loader.exec_module(module)
    finally:
        sys.dont_write_bytecode = saved
    return module


def main(argv=None):
    argv = sys.argv[1:] if argv is None else list(argv)
    if not SKILL_CLIENT.is_file():
        print("Skill fusion missing: %s not found." % SKILL_CLIENT)
        return 1
    client = _load_client(SKILL_CLIENT)
    if not argv or (argv[0].startswith("-") and not any(a.split("=", 1)[0] in OWN_MODES for a in argv)):
        argv = [HOUSING] + argv   # e.g. "--params JSON" builds the housing with parameters
    return client.main(argv)


if __name__ == "__main__":
    sys.exit(main())
