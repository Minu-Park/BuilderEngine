# BuilderEngine Agent Guide

## Repository rules

- Use Korean for chat and English for docs. Source and tests establish current behavior; report discrepancies and update the owning contract.
- Contracts are Qt-free and the Runtime is Qt-free; the Engine uses Qt Core only inside the private platform layer (`src/engine/platform`) behind std-only internal headers, and public headers include no Qt. The optional BuilderEditor QML module needs the PlaygroundUI SDK and is owned by the host composition; do not link the SDK into the editor or move Qt across these boundaries. See [architecture](docs/architecture.md) and its [enforced rules](docs/architecture.md#enforced-rules).
- The engine owns the document, script-language/build, workspace, runtime and platform contracts. Hosts own isolation, worker/transport, theme installation and UI-thread marshaling: engine callbacks arrive on engine threads, and hosts marshal to their UI thread. Do not add host or consumer product names, external module paths, or global theme installation to the engine.
- Do not add AI-tool attribution to commit messages, author/committer identity, PR titles/descriptions or ordinary comments. Automated reviews may use the separate display label in the [review loop](docs/workflow/review.md#4-review-loop). Explicit owner approval is required for module versions, tags and release metadata.

## Work loop

1. Apply this guide once. Read the assigned issue/PR if present; consult [MEMORY.md](MEMORY.md) only for applicable standing decisions, then use the [single routing index](docs/INDEX.md#source-of-truth) to select only applicable contracts. Inspect owning public declarations, implementation and focused tests.
2. Follow [development](docs/workflow/development.md) and [test design](docs/workflow/test-design.md) for changes. Preserve unrelated work, update owning docs, collect [validation](docs/workflow/validation.md) evidence and report limitations. Follow [delegation](docs/workflow/delegation.md#delegation-contract) when applicable.
3. Follow [publication](docs/workflow/publication.md), [review](docs/workflow/review.md#4-review-loop), [CI evidence](docs/workflow/validation.md#ci-and-merge-evidence), and [merge](docs/workflow/publication.md#merge) at the applicable stage. An authorized coordinator dispatches BE Validation from trusted main after review; the merge gate re-verifies the prospective squash tree and a qualifying exact-head review through the [PR tools](tools/git/README.md). Do not call single-owner approval independent review.

## Documentation routing

Follow [documentation maintenance](docs/workflow/documentation.md). The index owns task-to-document routing; do not create client-specific copies. Completed plans and work history belong in Git, not another status document.
