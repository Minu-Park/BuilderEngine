// Fresh external consumer of the installed BuilderEngine package.
#include "builder/contracts/build.hpp"
#include "builder/engine/document.hpp"
#include "builder/script/build.hpp"

#include <cstdio>
#include <string>

int main() {
    builder::engine::Workspace workspace;
    const auto id = workspace.createDocument("int main() {\n}\n");
    auto* doc = workspace.findDocument(id);
    auto tab = doc->cmdTab(doc->version(), builder::contracts::Selection{13, 13});
    if (!tab.isOk() || doc->textView() != "int main() {\n    }\n") return 1;
    if (!doc->undo(doc->version()).isOk() || doc->textView() != "int main() {\n}\n") return 2;
    builder::contracts::BuildRequest request{doc->version(), {1}};

    builder::script::HostProfile profile;
    profile.interfaceId = "builder-engine-test-host-v1";
    profile.includeDirs = {std::string(BUILDER_ENGINE_CONSUMER_HOST_DIR)};
    profile.prelude = "#include \"script_host.hpp\"\n";
    profile.sources = {std::string(BUILDER_ENGINE_CONSUMER_HOST_DIR) + "/script_host.cpp"};
    profile.invocationType = "script_host::Input";
    profile.inputDeclaration = "const script_host::Input& in";
    profile.scriptTemplate = "// Consumer host template\n";
    if (builder::script::document::defaultTemplate(profile) != profile.scriptTemplate) return 3;

    builder::engine::LibraryRegistry registry;
    const builder::script::ScriptEnvironment environment = builder::script::detectScriptEnvironment(
        builder::engine::ToolPaths{}, builder::engine::ToolchainDefaults{}, registry, profile);
    if (environment.hostContentId.empty()) return 4;
    if (environment.build.extraIncludeDirs.empty()
        || environment.build.extraIncludeDirs.back() != profile.includeDirs.front()) return 5;
    if (builder::script::configurationId(environment).value == 0U) return 6;

    std::printf("consumer ok: revision %llu\n", static_cast<unsigned long long>(request.document.revision));
    return 0;
}
