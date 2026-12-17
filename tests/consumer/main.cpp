// Fresh external consumer of the installed BuilderEngine package.
#include "builder/contracts/build.hpp"
#include "builder/engine/document.hpp"

#include <cstdio>

int main() {
    builder::engine::Workspace workspace;
    const auto id = workspace.createDocument("int main() {\n}\n");
    auto* doc = workspace.findDocument(id);
    auto tab = doc->cmdTab(doc->version(), builder::contracts::Selection{13, 13});
    if (!tab.isOk() || doc->textView() != "int main() {\n    }\n") return 1;
    if (!doc->undo(doc->version()).isOk() || doc->textView() != "int main() {\n}\n") return 2;
    builder::contracts::BuildRequest request{doc->version(), {1}};
    std::printf("consumer ok: revision %llu\n", static_cast<unsigned long long>(request.document.revision));
    return 0;
}
