"""Supply the hash-pinned Qt 6.12.0 Core (qtbase) kit for hosted BE CI.

BE's headless preset only requires Qt6::Core. Downloading the official
SHA-256-pinned qtbase archive directly avoids installing aqtinstall from git
and skips unrelated Qt modules (QML, docs, tools, translations) on every run.
"""

import argparse
import hashlib
import os
from pathlib import Path
import platform
import shutil
import subprocess
import tempfile
import urllib.request

QT_VERSION = "6.12.0"
QT_BUILD = "6.12.0-0-202609280346"
QT_BASE_URL = "https://download.qt.io/online/qtsdkrepository"

# system -> ((url, filename, subdir, sha256), ...)
ARCHIVES = {
    "Windows": (
        (
            f"{QT_BASE_URL}/windows_x86/desktop/qt6_6120/qt6_6120_msvc2022_64/"
            f"qt.qt6.6120.win64_msvc2022_64/"
            f"{QT_BUILD}qtbase-Windows-Windows_11_24H2-MSVC2022-Windows-Windows_11_24H2-X86_64.7z",
            "qtbase-windows.7z",
            ".",
            "219d1b86def3be418e31d704572bc4acc91b2ec373c65595c9fb12b42bf098dc",
        ),
    ),
    "Linux": (
        (
            f"{QT_BASE_URL}/linux_x64/desktop/qt6_6120/qt6_6120/"
            f"qt.qt6.6120.linux_gcc_64/"
            f"{QT_BUILD}qtbase-Linux-RHEL_9_6-GCC-Linux-RHEL_9_6-X86_64.7z",
            "qtbase-linux.7z",
            ".",
            "943023b929d0c08eafe7341700b5ed7601284410b7afd6093f950be291d1d7cd",
        ),
        (
            f"{QT_BASE_URL}/linux_x64/desktop/qt6_6120/qt6_6120/"
            f"qt.qt6.6120.linux_gcc_64/"
            f"{QT_BUILD}icu-linux-Rhel8.6-x86_64.7z",
            "icu-linux.7z",
            "lib",
            "1fdbcd67b1760f3a3f031c64637a9f19992aed2f35aa615e12a468f8c655d4da",
        ),
    ),
    "Darwin": (
        (
            f"{QT_BASE_URL}/mac_x64/desktop/qt6_6120/qt6_6120/"
            f"qt.qt6.6120.clang_64/"
            f"{QT_BUILD}qtbase-MacOS-MacOS_26-Clang-MacOS-MacOS_26-X86_64-ARM64.7z",
            "qtbase-macos.7z",
            ".",
            "1e0df66ed17ae97997971ff481983c5c0b7497a52ef52f699725701401fd80ee",
        ),
    ),
}

REQUIRED_FILES = {
    "Windows": (
        "bin/Qt6Core.dll",
        "lib/cmake/Qt6/Qt6Config.cmake",
        "lib/cmake/Qt6Core/Qt6CoreConfig.cmake",
    ),
    "Linux": (
        "lib/libQt6Core.so.6.12.0",
        "lib/libicudata.so.73",
        "lib/cmake/Qt6/Qt6Config.cmake",
        "lib/cmake/Qt6Core/Qt6CoreConfig.cmake",
    ),
    "Darwin": (
        "lib/QtCore.framework/QtCore",
        "lib/cmake/Qt6/Qt6Config.cmake",
        "lib/cmake/Qt6Core/Qt6CoreConfig.cmake",
    ),
}


def sha256_file(path: Path) -> str:
    with path.open("rb") as stream:
        return hashlib.file_digest(stream, "sha256").hexdigest()


def find_seven_zip() -> str | None:
    found = shutil.which("7z")
    if found:
        return found
    program_files = os.environ.get("ProgramFiles")
    if program_files:
        candidate = Path(program_files) / "7-Zip" / "7z.exe"
        if candidate.is_file():
            return str(candidate)
    return None


def extract_archive(archive: Path, destination: Path, *, system: str, runner=None) -> None:
    """Extract a verified Qt .7z archive while preserving POSIX symlinks."""
    execute = subprocess.run if runner is None else runner
    destination.mkdir(parents=True, exist_ok=True)
    if system == "Windows":
        seven_zip = find_seven_zip()
        if seven_zip:
            execute(
                [seven_zip, "x", "-y", "-bb0", "-bd", "-mmt=4", f"-o{destination}", str(archive)],
                check=True,
            )
            return
    # On Linux/macOS (and Windows fallback), cmake -E tar preserves library and
    # framework symlinks that 7-Zip 26 rejects as chained links.
    execute(["cmake", "-E", "tar", "xf", str(archive)], cwd=destination, check=True)


def install_qt(root: Path, *, system: str | None = None, opener=None, runner=None) -> Path:
    host = platform.system() if system is None else system
    entries = ARCHIVES.get(host)
    if entries is None:
        raise SystemExit(f"Unsupported host platform for pinned Qt {QT_VERSION}: {host!r}")
    required = REQUIRED_FILES[host]
    if all((root / entry).is_file() for entry in required):
        return root

    fetch = urllib.request.urlopen if opener is None else opener
    root.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(prefix="qt-dl-", dir=root) as temp:
        downloads = Path(temp)
        for url, filename, subdir, expected_sha256 in entries:
            local = downloads / filename
            print(f"Downloading pinned Qt {QT_VERSION} archive: {filename}", flush=True)
            with fetch(url, timeout=120) as response, local.open("wb") as output:
                shutil.copyfileobj(response, output, 1024 * 1024)
            digest = sha256_file(local)
            if digest != expected_sha256:
                raise SystemExit(f"Qt archive SHA-256 mismatch for {filename}: {digest}")
            destination = root if subdir == "." else root / subdir
            extract_archive(local, destination, system=host, runner=runner)

    missing = [entry for entry in required if not (root / entry).is_file()]
    if missing:
        raise SystemExit(f"Missing pinned Qt {QT_VERSION} files after extraction: {missing}")
    return root


def main(argv: list[str] | None = None) -> None:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--output-dir", type=Path, help="destination root for the Qt kit")
    args = parser.parse_args(argv)
    host = platform.system()
    temp_root = Path(os.environ.get("RUNNER_TEMP") or tempfile.gettempdir())
    root = args.output_dir if args.output_dir is not None else temp_root / f"builder-engine-qt-{QT_VERSION}"
    qt = install_qt(root, system=host)

    if output_file := os.environ.get("GITHUB_OUTPUT"):
        with open(output_file, "a", encoding="utf-8") as stream:
            stream.write(f"qt-root-dir={qt}\n")
    if host == "Linux" and (env_file := os.environ.get("GITHUB_ENV")):
        lib_dir = str(qt / "lib")
        existing = os.environ.get("LD_LIBRARY_PATH", "")
        combined = os.pathsep.join(part for part in (lib_dir, existing) if part)
        with open(env_file, "a", encoding="utf-8") as stream:
            stream.write(f"LD_LIBRARY_PATH={combined}\n")
    print(f"Pinned Qt {QT_VERSION} Core kit ready in {qt}", flush=True)


if __name__ == "__main__":
    main()
