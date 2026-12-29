#include "script/script_internal.hpp"

#include "builder/script/build.hpp"
#include "builder/script/host_profile.hpp"

namespace builder::script {
namespace {

std::string_view completionName(std::string_view completionText) {
    std::string_view name = completionText;
    const std::size_t callStart = name.find('(');
    if (callStart != std::string_view::npos) {
        name = name.substr(0, callStart);
    }
    const std::size_t scopeSeparator = name.rfind("::");
    if (scopeSeparator != std::string_view::npos) {
        name = name.substr(scopeSeparator + 2);
    }
    return name;
}

bool startsWith(std::string_view text, std::string_view prefix) {
    return text.size() >= prefix.size() && text.substr(0, prefix.size()) == prefix;
}

bool isGeneratedCompletion(std::string_view completionText, const HostProfile& profile) {
    const std::string_view name = completionName(completionText);
    for (const std::string& prefix : profile.hiddenNamePrefixes) {
        if (prefix.empty()) {
            continue;
        }
        if (startsWith(completionText, prefix) || startsWith(name, prefix)) {
            return true;
        }
    }
    if (startsWith(name, "_dynamicFilter")
        || startsWith(name, "DynamicFilter")
        || startsWith(name, "DYNAMIC_FILTER_")
        || startsWith(name, "set_script_")) {
        return true;
    }

    static constexpr std::string_view generatedNames[] = {
        "builder_engine_build_identity",
        "builder_engine_version",
        "builder_script_interface",
        "initialize_script",
        "process_script",
        "release_script",
        "runDynamicFilterScript",
        "set_script_host",
        "set_script_log_callback",
        "_dynamicFilterCurrentInvocation",
        "_dynamicFilterInvocationStart",
        "_dynamicFilterLastCheckpoint",
        "_dynamicFilterScriptParamCount",
        "_dynamicFilterScriptParams",
        "_dynamicFilterScriptTask",
        "_dynamicFilterScriptInitialized",
        "_dynamicFilterScriptInvocationFailed",
        "_dynamicFilterScriptReleaseRequested",
    };
    for (const std::string_view generated : generatedNames) {
        if (name == generated) {
            return true;
        }
    }
    return false;
}

} // namespace

bool isGeneratedSymbol(std::string_view completionInsertText, const HostProfile& profile) {
    return isGeneratedCompletion(completionInsertText, profile);
}

engine::DocumentBuilder analysisDocumentBuilder(const HostProfile& profile) {
    return [profile](std::string_view scriptCode) -> std::optional<engine::AnalysisDocument> {
        const std::vector<Parameter> parameters = parseParameters(scriptCode);
        const GeneratedSource generated = generateUnifiedSource(scriptCode, parameters, profile);
        return engine::AnalysisDocument{generated.text, generated.sourceMap};
    };
}

engine::CompletionFilter analysisCompletionFilter(const HostProfile& profile) {
    return [profile](std::string_view insertText) {
        return !isGeneratedSymbol(insertText, profile);
    };
}

} // namespace builder::script
