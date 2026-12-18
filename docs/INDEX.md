# BuilderEngine documentation index

## Read Order

Apply [AGENTS.md](../AGENTS.md) once. Consult [MEMORY.md](../MEMORY.md) only for applicable standing decisions. Read the assigned issue/PR if present, select only applicable owner contracts below, and inspect the public declarations, owning implementation and focused tests. Combine routes for cross-owner changes; read shared rules once. In an enclosing checkout, follow consumer workflow and integration acceptance separately. A standalone checkout never requires consumer documentation.

## Source Of Truth

| Task | Primary contract | Add only when affected |
| --- | --- | --- |
| Development, change scope, repository rules | [development](workflow/development.md) | [test-design](workflow/test-design.md) |
| Review and disposition | [review](workflow/review.md) | [test-design](workflow/test-design.md), affected owner contracts |
| Publication, stack order, merge and cleanup | [publication](workflow/publication.md) | [review](workflow/review.md), [PR validation](workflow/validation.md), [PR tools](../tools/git/README.md) |
| PR watch, CI and exact-head evidence | [PR validation](workflow/validation.md) | [test execution](operations/validation.md), [publication](workflow/publication.md) |
| Agent delegation and implementation briefs | [delegation](workflow/delegation.md) | [review](workflow/review.md), [development](workflow/development.md) |
| Documentation changes | [documentation](workflow/documentation.md) | — |
| Test design and regression selection | [test-design](workflow/test-design.md) | [validation](operations/validation.md) |
| Engine targets, dependency boundaries, script layer, runtime and BuilderEditor | [architecture](architecture.md) | [build](operations/build.md) |
| Provenance of imported legacy and script code | [provenance](provenance.md) | [architecture](architecture.md) |
| Build, native and headless validation | [build](operations/build.md) | [validation](operations/validation.md), [README](../README.md) |

## Evidence and history

Current implementation is established by source and tests. Keep task status, dated validation reports and completed plans in the owning issue/PR or Git history.
