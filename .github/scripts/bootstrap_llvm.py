"""Supply the hash-pinned Windows LLVM tools for hosted BE CI.

Adapted from Playground ``tools/ci/bootstrap_llvm.py``: the same pinned
LLVM 22.1.7 release archive is downloaded and its SHA-256 verified before
any tool is used, and only the selected ``bin/`` tools are extracted.
Playground's shared tool-cache locking and verified-receipt reuse are
dropped because GitHub-hosted runners are single-use; the archive is
verified on every run. ``clang++.exe``/``clang.exe`` are extracted in
addition to Playground's three tools because BE's language-service tests
fall back to the plain ``clang++`` driver name when no MSVC include
directories are detectable.
"""

import hashlib
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tarfile
import tempfile
import urllib.request

VERSION = "22.1.7"
ARCHIVE = f"clang+llvm-{VERSION}-x86_64-pc-windows-msvc.tar.xz"
URL = f"https://github.com/llvm/llvm-project/releases/download/llvmorg-{VERSION}/{ARCHIVE}"
SHA256 = "3b568b5be1443d1a04c63261fa3a7aed16e126a8ed2196a1032aa8ed602144bd"
TOOLS = ("clang-cl.exe", "clang++.exe", "clang.exe", "clangd.exe", "lld-link.exe")


def sha256_file(path: Path) -> str:
    digest = hashlib.sha256()
    with path.open("rb") as stream:
        for chunk in iter(lambda: stream.read(1024 * 1024), b""):
            digest.update(chunk)
    return digest.hexdigest()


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


def _extract_selected_members(tar_path: Path, destination: Path, *, mode: str) -> None:
    with tarfile.open(tar_path, mode) as stream:
        members = stream.getmembers()
        for name in TOOLS:
            matches = [m for m in members if m.name.endswith("/bin/" + name)]
            if len(matches) != 1 or not (matches[0].isfile() or matches[0].islnk()):
                raise SystemExit(f"LLVM archive must contain exactly one bin/{name}")
            with stream.extractfile(matches[0]) as source, (destination / name).open("wb") as target:
                shutil.copyfileobj(source, target, 1024 * 1024)


def extract_tools(archive: Path, destination: Path, expected: str = SHA256, *,
                  seven_zip: str | None = None) -> None:
    """Verify the archive and copy only the selected tool files."""
    if sha256_file(archive) != expected:
        raise SystemExit("LLVM archive SHA-256 mismatch")
    destination.mkdir(parents=True, exist_ok=True)
    decompressor = find_seven_zip() if seven_zip is None else seven_zip
    if decompressor:
        # Native 7-Zip decompresses .tar.xz far faster than Python's single-threaded
        # lzma stream, and tarfile then resolves bin/ hardlinks in O(1) on the raw .tar.
        with tempfile.TemporaryDirectory(prefix="llvm-tar-", dir=archive.parent) as unpack:
            unpack_dir = Path(unpack)
            subprocess.run(
                [decompressor, "x", "-y", "-bb0", "-bd", "-mmt=4", f"-o{unpack_dir}", str(archive)],
                check=True,
            )
            tars = sorted(unpack_dir.glob("*.tar"))
            if len(tars) != 1:
                raise SystemExit(f"Expected one unpacked LLVM tar archive, found {len(tars)}")
            _extract_selected_members(tars[0], destination, mode="r:")
            return
    _extract_selected_members(archive, destination, mode="r:xz")


def main() -> None:
    temp_root = Path(os.environ.get("RUNNER_TEMP") or tempfile.gettempdir())
    root = temp_root / f"builder-engine-llvm-{VERSION}"
    binaries = root / "bin"
    if not all((binaries / name).is_file() for name in TOOLS):
        root.mkdir(parents=True, exist_ok=True)
        with tempfile.TemporaryDirectory(prefix="prepare-", dir=root) as temporary:
            work = Path(temporary)
            archive = work / ARCHIVE
            print(f"Downloading pinned LLVM {VERSION} ({URL})", flush=True)
            with urllib.request.urlopen(URL, timeout=120) as source, archive.open("wb") as target:
                shutil.copyfileobj(source, target, length=1024 * 1024)
            extract_tools(archive, work / "bin", SHA256)
            binaries.mkdir(parents=True, exist_ok=True)
            for name in TOOLS:
                shutil.copy2(work / "bin" / name, binaries / name)
    for name in TOOLS:
        result = subprocess.run([str(binaries / name), "--version"],
                                capture_output=True, text=True, timeout=60)
        first = (result.stdout or result.stderr).splitlines()[:1]
        print(f"{name}: {first[0] if first else 'no version output'}", flush=True)
        if result.returncode != 0:
            raise SystemExit(f"Pinned LLVM tool did not run: {binaries / name}")
    if os.environ.get("GITHUB_PATH"):
        with open(os.environ["GITHUB_PATH"], "a", encoding="utf-8") as stream:
            stream.write(str(binaries) + "\n")
    if os.environ.get("GITHUB_ENV"):
        with open(os.environ["GITHUB_ENV"], "a", encoding="utf-8") as stream:
            stream.write("BUILDER_ENGINE_LLVM_ROOT=" + str(root) + "\n")
    print(f"LLVM {VERSION} tools ready in {binaries}", flush=True)


if __name__ == "__main__":
    main()
