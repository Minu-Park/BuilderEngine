# Provenance

BuilderEngine started as a fresh repository without imported history
(owner decision on Minu-Park/Playground#1053, P1). Instead of carrying the
history of its sources, each imported file records the exact source commit
below. Use those commits to trace a line back to its original history.

## Imported sources

| Destination | Source repository | Source commit | Notes |
| --- | --- | --- | --- |
| `legacy/CodeEditor/` | `Minu-Park/CodeEditor` | `dcca47b7d5403e6927a362833659d2b468011e32` (v0.2.1, 2026-12-16) | Verbatim `git archive` of `CMakeLists.txt`, `README.md`, `RELEASE_NOTE.md`, `src/`, `tests/`. Reference and regression baseline only. |

Playground itself is the consumer reference at
`Minu-Park/Playground@42edb7220c7c` (CodeEditor gitlink `dcca47b7`,
GraphicsEngine gitlink `d1d43124`). P1 imports no Playground file. The
Playground Script editor sources (Script dialect, catalog, wrapper and
Script Editor UI) move in P2, and each moved file will be listed here with its
Playground commit.

## Code written for BuilderEngine

These files are new code written for this repository. They grew out of the
#1053 feasibility spikes, which were never published; the evidence for those
spikes is recorded in the #1053 comments.

| Path | Origin |
| --- | --- |
| `src/contracts/` | New in P1. |
| `src/engine/document/`, `src/engine/include/builder/engine/` | Spike A native document core (revision-checked edits, undo coalescing, native editing commands, UTF-8/UTF-16 mapping, tokenizer). |
| `src/engine/platform/` | Gate 4 platform layer (process groups with cancellation and timeout, clangd JSON-RPC session). |
| `tests/engine/` | Spike A core tests and Gate 4 platform tests. |
| `tests/policy/`, `tests/consumer/`, `cmake/` | New in P1. |

## Updating legacy sources

`legacy/CodeEditor/` is not edited in place. If a later CodeEditor commit must
be compared, re-import it with `git archive <commit>` and update the commit in
the table above in the same change.
