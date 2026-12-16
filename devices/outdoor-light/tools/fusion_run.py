"""Startet den Fusion-Neubau der BalkonLampe über das Add-in FusionRemote (globaler Skill "fusion").

Aufruf:  python tools/fusion_run.py                  baut BalkonLampeGehaeuse.py
         python tools/fusion_run.py --params JSON    baut es mit Parametern
         python tools/fusion_run.py --health         und alle anderen Aufrufe des Skill-Clients
Dünner Wrapper um ~/.claude/skills/fusion/scripts/fusion_run.py. Exit 0 nur bei Erfolg, sonst 1.
"""

import importlib.util
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
GEHAEUSE = str(ROOT / "fusion" / "BalkonLampeGehaeuse" / "BalkonLampeGehaeuse.py")
SKILL_CLIENT = Path.home() / ".claude" / "skills" / "fusion" / "scripts" / "fusion_run.py"
OWN_MODES = ("--health", "--snap")   # brauchen kein Skript, alle anderen Optionen beziehen sich aufs Gehäuse


def _load_client(path):
    saved = sys.dont_write_bytecode
    sys.dont_write_bytecode = True   # kein __pycache__ im Skill-Ordner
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
        print("Skill fusion fehlt: %s nicht gefunden." % SKILL_CLIENT)
        return 1
    client = _load_client(SKILL_CLIENT)
    if not argv or (argv[0].startswith("-") and not any(a.split("=", 1)[0] in OWN_MODES for a in argv)):
        argv = [GEHAEUSE] + argv   # z. B. "--params JSON" baut das Gehäuse mit Parametern
    return client.main(argv)


if __name__ == "__main__":
    sys.exit(main())
