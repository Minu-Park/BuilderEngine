"""Offline checks for BE headless Qt/LLVM bootstrap scripts and parallel CTest config."""

import hashlib
import importlib.util
import io
from pathlib import Path
import tarfile
import tempfile
import unittest
from unittest.mock import patch

import bootstrap_llvm as llvm
import bootstrap_qt as qt
import pinned_download

HERE = Path(__file__).resolve().parent
SPEC = importlib.util.spec_from_file_location("check_headless", HERE / "check-headless.py")
headless = importlib.util.module_from_spec(SPEC)
SPEC.loader.exec_module(headless)


class FakeResponse(io.BytesIO):
    def __enter__(self):
        return self

    def __exit__(self, *args):
        self.close()


class BootstrapQtTests(unittest.TestCase):
    def test_all_platforms_have_pinned_official_sha256_archives(self):
        self.assertEqual(set(qt.ARCHIVES), {"Windows", "Linux", "Darwin"})
        self.assertEqual(set(qt.REQUIRED_FILES), {"Windows", "Linux", "Darwin"})
        for host, entries in qt.ARCHIVES.items():
            self.assertTrue(entries, host)
            for url, filename, subdir, digest in entries:
                self.assertTrue(url.startswith("https://download.qt.io/online/qtsdkrepository/"), url)
                self.assertIn(qt.QT_VERSION, url)
                self.assertTrue(filename.endswith(".7z"), filename)
                self.assertIn(subdir, (".", "lib"))
                self.assertRegex(digest, r"^[0-9a-f]{64}$")

    def test_install_qt_verifies_sha256_extracts_and_checks_required_files(self):
        payload = b"fake-qtbase-7z"
        digest = hashlib.sha256(payload).hexdigest()
        fake_archives = {"Linux": (("https://example.invalid/qtbase.7z", "qtbase.7z", ".", digest),)}
        fake_required = {"Linux": ("lib/cmake/Qt6Core/Qt6CoreConfig.cmake",)}

        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory) / "qt"

            def fake_run(cmd, cwd=None, check=True):
                target = Path(cwd) / "lib/cmake/Qt6Core/Qt6CoreConfig.cmake"
                target.parent.mkdir(parents=True, exist_ok=True)
                target.write_text("# ok\n", encoding="utf-8")

            with patch.object(qt, "ARCHIVES", fake_archives), \
                    patch.object(qt, "REQUIRED_FILES", fake_required):
                installed = qt.install_qt(
                    root, system="Linux",
                    opener=lambda url, timeout=120: FakeResponse(payload),
                    runner=fake_run,
                )
                self.assertEqual(installed, root)
                self.assertTrue((root / "lib/cmake/Qt6Core/Qt6CoreConfig.cmake").is_file())
                # Re-running with required files present does not re-download.
                qt.install_qt(root, system="Linux", opener=lambda *a, **kw: (_ for _ in ()).throw(AssertionError("re-downloaded")))

            bad_root = Path(directory) / "bad-qt"
            with patch.object(qt, "ARCHIVES", fake_archives), \
                    patch.object(qt, "REQUIRED_FILES", fake_required), \
                    self.assertRaisesRegex(SystemExit, "SHA-256 mismatch"):
                qt.install_qt(
                    bad_root, system="Linux",
                    opener=lambda url, timeout=120: FakeResponse(b"corrupted"),
                    runner=fake_run,
                )

    def test_extract_archive_prefers_seven_zip_on_windows_and_cmake_on_posix(self):
        calls = []

        def record(cmd, **kwargs):
            calls.append((cmd, kwargs))

        with tempfile.TemporaryDirectory() as directory:
            dest = Path(directory) / "out"
            archive = Path(directory) / "a.7z"
            with patch.object(qt, "find_seven_zip", return_value="C:/7z.exe"):
                qt.extract_archive(archive, dest, system="Windows", runner=record)
                qt.extract_archive(archive, dest, system="Linux", runner=record)
                qt.extract_archive(archive, dest, system="Darwin", runner=record)
        self.assertEqual(calls[0][0][0], "C:/7z.exe")
        self.assertIn("-mmt=4", calls[0][0])
        self.assertEqual(calls[1][0][:3], ["cmake", "-E", "tar"])
        self.assertEqual(calls[2][0][:3], ["cmake", "-E", "tar"])


class PinnedDownloadTests(unittest.TestCase):
    def run_download(self, outcomes):
        """Serve ``outcomes`` in order; return the written bytes and the waits."""
        remaining = list(outcomes)
        waits = []

        def opener(url, timeout):
            outcome = remaining.pop(0)
            if isinstance(outcome, Exception):
                raise outcome
            return outcome

        with tempfile.TemporaryDirectory() as directory:
            target = Path(directory) / "archive"
            pinned_download.download("https://example.invalid/a", target, opener=opener, sleep=waits.append)
            self.assertEqual(remaining, [])
            return target.read_bytes(), waits

    def test_transient_failures_are_tried_again(self):
        short = FakeResponse(b"half of an arch")
        short.length = 5
        content, waits = self.run_download([TimeoutError("handshake timed out"), short, FakeResponse(b"archive")])
        self.assertEqual(content, b"archive")
        self.assertEqual(len(waits), 2)

    def test_last_failure_is_reported(self):
        with self.assertRaisesRegex(OSError, "third"):
            self.run_download([OSError("first"), OSError("second"), OSError("third")])


class BootstrapLlvmTests(unittest.TestCase):
    def _build_tar(self, path: Path, mode: str) -> None:
        prefix = f"clang+llvm-{llvm.VERSION}-x86_64-pc-windows-msvc/bin"
        with tarfile.open(path, mode) as bundle:
            clang = tarfile.TarInfo(f"{prefix}/clang.exe")
            clang_bytes = b"clang-binary"
            clang.size = len(clang_bytes)
            bundle.addfile(clang, io.BytesIO(clang_bytes))
            for link_name in ("clang++.exe", "clang-cl.exe"):
                link = tarfile.TarInfo(f"{prefix}/{link_name}")
                link.type = tarfile.LNKTYPE
                link.linkname = f"{prefix}/clang.exe"
                bundle.addfile(link)
            for name in ("clangd.exe", "lld-link.exe"):
                data = f"{name}-bytes".encode()
                info = tarfile.TarInfo(f"{prefix}/{name}")
                info.size = len(data)
                bundle.addfile(info, io.BytesIO(data))

    def test_extract_tools_handles_hardlinks_and_sha256_mismatch(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            archive = root / llvm.ARCHIVE
            self._build_tar(archive, "w:xz")
            digest = llvm.sha256_file(archive)

            out = root / "fallback"
            llvm.extract_tools(archive, out, expected=digest, seven_zip="")
            self.assertEqual((out / "clang.exe").read_bytes(), b"clang-binary")
            self.assertEqual((out / "clang-cl.exe").read_bytes(), b"clang-binary")
            self.assertEqual((out / "clang++.exe").read_bytes(), b"clang-binary")
            self.assertEqual((out / "clangd.exe").read_bytes(), b"clangd.exe-bytes")
            self.assertEqual((out / "lld-link.exe").read_bytes(), b"lld-link.exe-bytes")

            with self.assertRaisesRegex(SystemExit, "SHA-256 mismatch"):
                llvm.extract_tools(archive, root / "bad", expected="0" * 64, seven_zip="")

    def test_extract_tools_uses_seven_zip_to_unpack_raw_tar(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            archive = root / llvm.ARCHIVE
            raw_tar = root / "source.tar"
            self._build_tar(raw_tar, "w:")
            archive.write_bytes(b"compressed-placeholder")
            digest = llvm.sha256_file(archive)

            def fake_7z(cmd, check=True):
                out_arg = next(arg for arg in cmd if arg.startswith("-o"))
                unpack_dir = Path(out_arg[2:])
                (unpack_dir / "clang+llvm.tar").write_bytes(raw_tar.read_bytes())

            out = root / "fast"
            with patch.object(llvm.subprocess, "run", side_effect=fake_7z) as run_mock:
                llvm.extract_tools(archive, out, expected=digest, seven_zip="7z.exe")
            self.assertEqual(run_mock.call_count, 1)
            self.assertIn("-mmt=4", run_mock.call_args.args[0])
            self.assertEqual((out / "clang-cl.exe").read_bytes(), b"clang-binary")
            self.assertEqual((out / "lld-link.exe").read_bytes(), b"lld-link.exe-bytes")


class HeadlessParallelAndWorkflowTests(unittest.TestCase):
    def test_ctest_parallelism_uses_env_and_caps_to_host_cores(self):
        self.assertEqual(headless.ctest_parallelism({}, cpu_count=4), 4)
        self.assertEqual(headless.ctest_parallelism({}, cpu_count=3), 3)
        self.assertEqual(headless.ctest_parallelism({"CMAKE_BUILD_PARALLEL_LEVEL": "4"}, cpu_count=3), 3)
        self.assertEqual(headless.ctest_parallelism({"BE_CTEST_PARALLEL_LEVEL": "2", "CMAKE_BUILD_PARALLEL_LEVEL": "4"}, cpu_count=8), 2)
        for bad in ("0", "-1", "abc"):
            with self.subTest(bad=bad), self.assertRaisesRegex(SystemExit, "Invalid CTest parallelism"):
                headless.ctest_parallelism({"BE_CTEST_PARALLEL_LEVEL": bad}, cpu_count=4)

    def test_be_headless_workflow_uses_pinned_qt_bootstrap_and_four_way_parallel(self):
        text = (HERE.parent / "workflows" / "be-headless.yml").read_text(encoding="utf-8")
        self.assertIn("CMAKE_BUILD_PARALLEL_LEVEL: 4", text)
        self.assertIn("ubuntu-24.04", text)
        self.assertIn("windows-2022", text)
        self.assertNotIn("macos-", text)
        self.assertNotIn("runner.os == 'macOS'", text)
        self.assertIn("bootstrap_qt.py", text)
        self.assertIn("libgl-dev", text)
        self.assertIn("bootstrap_llvm.py", text)
        self.assertIn("check-headless.py", text)
        self.assertNotIn("install-qt-action", text)
        self.assertNotIn("aqtsource", text)


if __name__ == "__main__":
    unittest.main()
