"""Run the hosted BE headless proof in an already configured C++ environment.

Configures the per-OS ``be-headless-*`` preset (tests ON; editor and
examples OFF), builds it, runs the full ctest suite, and then verifies the
JUnit report against the exact expected test roster. Two silent-pass holes
in the test harness are closed here:

- Several tests print ``skip ...`` to stderr and exit 0 when no compiler or
  clangd is found. The captured ctest log is scanned for those markers and
  the lane fails if any appear, so hosted CI cannot go green without the
  real toolchain.
- A missing or renamed test would shrink the suite unnoticed, so the JUnit
  roster must match EXPECTED_TESTS exactly, with no skipped, failed or
  error case.
"""

import os
from pathlib import Path
import platform
import re
import subprocess
import sys
import xml.etree.ElementTree as ET

ROOT = Path(__file__).resolve().parents[2]
BUILD = ROOT / "build" / "headless"
PRESETS = {
    "Linux": "be-headless-linux",
    "Darwin": "be-headless-macos",
    "Windows": "be-headless-windows",
}
EXPECTED_TESTS = {
    "BuilderEngineDocumentTests",
    "BuilderEngineCompletionTests",
    "BuilderEngineWorkspaceTests",
    "BuilderEngineScriptTests",
    "BuilderEngineToolchainTests",
    "BuilderEngineLanguageTests",
    "BuilderEngineRangeGeometryTests",
    "BuilderEngineRuntimeTests",
    "BuilderEngineScriptLanguageTests",
    "BuilderEngineProcessTests",
    "BuilderEngineLspTests",
    "BuilderEnginePolicyHeadersQtFree",
    "BuilderEnginePolicySourcesQtFree",
    "BuilderEnginePolicyRejectsGuiLink",
    "BuilderEnginePolicyRejectsRuntimeQtLink",
    "BuilderEngineInstalledConsumer",
    "BuilderEngineParentProject",
}
# Harness skip lines, e.g. "skip compile <tag>: ...", "skip buildScript <tag>: ...",
# "skip generated <tag>: ...", "skip <tag>: ..." and
# "skip unicodePathAndDependency: ...".
SKIP_MARKER = re.compile(r"^skip \S+(?: \S+)?: ", re.M)


DEFAULT_CTEST_PARALLEL = 4


def run(*command):
    print("+", *command, flush=True)
    subprocess.run(command, cwd=ROOT, check=True)


def ctest_parallelism(env=None, *, cpu_count=None):
    """Select parallel ctest worker count from env or host CPUs, capped to host cores."""
    source = os.environ if env is None else env
    raw = (source.get("BE_CTEST_PARALLEL_LEVEL") or source.get("CMAKE_BUILD_PARALLEL_LEVEL") or "").strip()
    if raw:
        if not raw.isdigit() or int(raw) < 1:
            raise SystemExit(f"Invalid CTest parallelism setting: {raw!r}")
        requested = int(raw)
    else:
        requested = DEFAULT_CTEST_PARALLEL
    cores = os.cpu_count() if cpu_count is None else cpu_count
    if cores and cores >= 1:
        return min(requested, cores)
    return requested


def configure_command(preset):
    command = ["cmake", "--preset", preset]
    qt_prefix = os.environ.get("CMAKE_PREFIX_PATH", "")
    if qt_prefix:
        command.append("-DCMAKE_PREFIX_PATH=" + qt_prefix)
    return command


def check_configuration():
    required = {
        "CMAKE_BUILD_TYPE": "Release",
        "BUILDER_ENGINE_BUILD_TESTS": "ON",
        "BUILDER_ENGINE_BUILD_EDITOR": "OFF",
        "BUILDER_ENGINE_BUILD_EXAMPLES": "OFF",
    }
    cache = {}
    for line in (BUILD / "CMakeCache.txt").read_text(encoding="utf-8").splitlines():
        if line and not line.startswith(("#", "//")) and "=" in line:
            key, value = line.split("=", 1)
            cache[key.split(":", 1)[0]] = value
    for key, value in required.items():
        if cache.get(key) != value:
            raise SystemExit(f"Incorrect headless setting: {key}={cache.get(key)!r}, expected {value!r}")


def check_results(report):
    cases = list(ET.parse(report).iter("testcase"))
    names = {case.get("name") for case in cases}
    if names != EXPECTED_TESTS:
        raise SystemExit(
            "Headless test roster mismatch: "
            f"missing={sorted(EXPECTED_TESTS - names)} extra={sorted(names - EXPECTED_TESTS)}")
    if len(cases) != len(names) or None in names:
        raise SystemExit("The headless test results contain duplicate or unnamed cases")
    for case in cases:
        if any(case.find(result) is not None for result in ("skipped", "failure", "error")):
            raise SystemExit(f"Headless test did not pass: {case.get('name')}")


def check_skip_markers(log):
    text = log.decode("utf-8", "replace")
    hits = [line for line in SKIP_MARKER.finditer(text)]
    if hits:
        shown = "\n".join(text[m.start():text.find("\n", m.start())] for m in hits[:10])
        raise SystemExit(
            "Test harness reported toolchain/clangd skip(s); hosted CI requires the real "
            f"toolchain:\n{shown}")


def main():
    preset = PRESETS.get(platform.system())
    if preset is None:
        raise SystemExit(f"Unsupported host platform for the headless preset: {platform.system()!r}")
    run(*configure_command(preset))
    check_configuration()
    run("cmake", "--build", "--preset", preset)
    report = BUILD / "ctest-junit.xml"
    log = BUILD / "ctest.log"
    parallel = ctest_parallelism()
    ctest_cmd = [
        "ctest", "--preset", preset, "--parallel", str(parallel),
        "--no-tests=error", "--output-junit", str(report),
    ]
    print("+", *ctest_cmd, flush=True)
    with log.open("wb") as stream:
        result = subprocess.run(ctest_cmd, cwd=ROOT, stdout=stream, stderr=subprocess.STDOUT)
    data = log.read_bytes() if log.is_file() else b""
    try:
        sys.stdout.buffer.write(data)
        sys.stdout.buffer.flush()
    except (AttributeError, OSError):
        sys.stdout.write(data.decode("utf-8", "replace"))
    # ctest's console output holds only progress lines; per-test stdout/stderr
    # (where the harness prints its skip markers) is in LastTest.log. Scan
    # both, and fail closed when LastTest.log is missing so the skip guard can
    # never pass without having seen the test output.
    last_test_log = BUILD / "Testing" / "Temporary" / "LastTest.log"
    if not last_test_log.is_file():
        raise SystemExit(f"ctest wrote no {last_test_log}; cannot verify the no-skip rule")
    data += last_test_log.read_bytes()
    check_skip_markers(data)
    if result.returncode != 0:
        raise SystemExit(f"ctest failed with exit code {result.returncode}; see {log}")
    check_results(report)


if __name__ == "__main__":
    main()
