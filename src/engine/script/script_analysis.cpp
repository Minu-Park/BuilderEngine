#include "script/script_internal.hpp"

#include "builder/script/build.hpp"

#include <filesystem>
#include <system_error>

namespace builder::script {
namespace {

bool hasConfiguredHeader(const std::vector<engine::Library>& libraries,
                         const std::vector<std::string_view>& headers) {
    for (const engine::Library& library : libraries) {
        if (!library.available) {
            continue;
        }
        for (const std::string& rawIncludeDir : detail::splitKeepEmpty(library.includeDir, '|')) {
            const std::string_view includeDir = detail::trimScriptWhitespace(rawIncludeDir);
            if (includeDir.empty()) {
                continue;
            }
            for (const std::string_view header : headers) {
                std::error_code ec;
                const std::filesystem::path candidate =
                    std::filesystem::path(std::string(includeDir)) / std::string(header);
                if (std::filesystem::is_regular_file(candidate, ec)) {
                    return true;
                }
            }
        }
    }
    return false;
}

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

bool isGeneratedCompletion(std::string_view completionText) {
    const std::string_view name = completionName(completionText);
    if (startsWith(name, "_dynamicFilter")
        || startsWith(name, "DynamicFilter")
        || startsWith(name, "DYNAMIC_FILTER_")
        || startsWith(name, "set_script_")) {
        return true;
    }

    static constexpr std::string_view generatedNames[] = {
        "defaultChannelsForPixelFormat",
        "initialize_script",
        "inputImageData",
        "isInputImagePointer",
        "kInputImagePoolLimit",
        "process_frame",
        "release_script",
        "release_script_image_output",
        "releaseImageOutput",
        "retainImageOutput",
        "runDynamicFilterScript",
        "storeImageLease",
        "retainInputImageOutput",
        "_bitsPerPixel",
        "_channels",
        "_height",
        "_imageLeaseMutex",
        "_imageLeases",
        "_imgData",
        "_inputImagePool",
        "_inputImageStorage",
        "_inputImgData",
        "_nextImageLeaseId",
        "_pixelFormat",
        "_sourceFormat",
        "_step",
        "_width",
    };
    for (const std::string_view generated : generatedNames) {
        if (name == generated) {
            return true;
        }
    }
    return false;
}

} // namespace

Capabilities detectCapabilities(const std::vector<engine::Library>& libraries) {
    Capabilities capabilities;
    // Capability detection follows configured header content, not user-facing names.
    capabilities.hasOpenCv = hasConfiguredHeader(libraries, {"opencv2/core.hpp", "opencv2/opencv.hpp"});
    capabilities.hasPcl = hasConfiguredHeader(libraries, {"pcl/point_cloud.h"});
    return capabilities;
}

bool isGeneratedSymbol(std::string_view completionInsertText) {
    return isGeneratedCompletion(completionInsertText);
}

engine::DocumentBuilder analysisDocumentBuilder(Capabilities capabilities) {
    return [capabilities](std::string_view scriptCode) -> std::optional<engine::AnalysisDocument> {
        const std::vector<Parameter> parameters = parseParameters(scriptCode);
        const GeneratedSource generated = generateUnifiedSource(capabilities, scriptCode, parameters);
        return engine::AnalysisDocument{generated.text, generated.sourceMap};
    };
}

engine::CompletionFilter analysisCompletionFilter() {
    return [](std::string_view insertText) {
        return !isGeneratedSymbol(insertText);
    };
}

} // namespace builder::script
