# PlatformIO pre-build script: defines GIT_VERSION from `git describe`.
import subprocess

Import("env")  # noqa: F821  (provided by PlatformIO/SCons)

try:
    version = subprocess.check_output(
        ["git", "describe", "--tags", "--always", "--dirty"],
        cwd=env.subst("$PROJECT_DIR"),  # noqa: F821
        text=True,
    ).strip()
except Exception:
    version = "unknown"

env.Append(CPPDEFINES=[("GIT_VERSION", env.StringifyMacro(version))])  # noqa: F821
