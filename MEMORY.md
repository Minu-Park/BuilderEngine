# BuilderEngine standing decisions

Recorded owner decisions that outlive a single task. Live task status belongs in the owning issue/PR.

- Engine dependency boundary (Minu-Park/Playground#1053): Contracts and Runtime are Qt-free; the Engine uses Qt Core only inside the private platform layer behind std-only internal headers; public headers include no Qt. The BuilderEditor QML module is optional and not part of the headless build.
- Hosted CI is automatic: BE Validation runs on every non-draft pull-request head but not on pushes to `main`, on GitHub-hosted Windows/Linux runners (macOS is local/manual only), with the real clang/clangd toolchain and a no-skip guard. This intentionally differs from GE/Playground manual dispatch because BE has a single cheap headless lane in a public repository.
- The editor configuration is out of hosted CI scope: it needs the PlaygroundUI SDK, which only Playground provides. Editor coverage stays in Playground CI and manual runs.
- The CMake `project(BuilderEngine VERSION ...)` is the only version number; releases are the matching `vX.Y.Z` git tags. Version and tag changes need explicit owner approval and a delegator merge.
