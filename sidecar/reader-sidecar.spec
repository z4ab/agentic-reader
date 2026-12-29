# PyInstaller spec for the sidecar. Build it with scripts/build_binary.py.
import importlib.util
import sys
from pathlib import Path

SIDECAR = Path(SPECPATH)
CLI = "claude.exe" if sys.platform == "win32" else "claude"
SDK = Path(importlib.util.find_spec("claude_agent_sdk").origin).parent

a = Analysis(
    [str(SIDECAR / "reader_sidecar" / "__main__.py")],
    pathex=[str(SIDECAR)],
    # Unused optional imports of the SDK's dependencies, collected only because
    # the build and dev extras install them.
    excludes=["setuptools", "yaml"],
)

# Added after Analysis, as DATA, so the CLI is copied byte for byte. PyInstaller
# would reclassify it as a binary in `datas` or `binaries`, scan its libraries,
# and on macOS replace its signature. COLLECT keeps the executable bit of DATA.
a.datas.append((f"claude_agent_sdk/_bundled/{CLI}", str(SDK / "_bundled" / CLI), "DATA"))

exe = EXE(
    PYZ(a.pure),
    a.scripts,
    exclude_binaries=True,
    name="reader-sidecar",
    # The app talks to the sidecar over stdio, which a windowed build lacks on Windows.
    console=True,
    upx=False,
)

COLLECT(exe, a.binaries, a.datas, name="reader-sidecar", upx=False)
