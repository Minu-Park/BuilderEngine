#include "script/script_internal.hpp"

#include "builder/script/build.hpp"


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

bool isGeneratedCompletion(std::string_view completionText) {
    if (completionText.find("DynamicFilterAbi::") != std::string_view::npos) {
        return true;
    }
    const std::string_view name = completionName(completionText);
    if (startsWith(name, "_dynamicFilter")
        || startsWith(name, "DynamicFilter")
        || startsWith(name, "DYNAMIC_FILTER_")
        || startsWith(name, "set_script_")) {
        return true;
    }

    static constexpr std::string_view generatedNames[] = {
        "builder_engine_build_identity",
        "builder_engine_version",
        "defaultChannelsForPixelFormat",
        "initialize_script",
        "inputImageData",
        "isInputImagePointer",
        "kInputImagePoolLimit",
        "process_frame",
        "process_frame_with_metadata_v1",
        "process_frame_with_sources_v1",
        "release_script",
        "release_script_image_output",
        "releaseImageOutput",
        "retainImageOutput",
        "runDynamicFilterScript",
        "RuntimeFrameMetadataInputViewV1",
        "RuntimeFrameMetadataOutputViewV1",
        "RuntimeFrameView",
        "RuntimeImageResourceView",
        "RuntimeOutputDestinationView",
        "RuntimePointCloudView",
        "RuntimeRangeGeometryModeV1",
        "RuntimeRangeGeometryResourceViewV1",
        "RuntimeRangeGeometryUnitV1",
        "RuntimeRangeGeometryViewV1",
        "RuntimeRangeView",
        "RuntimeRasterCoverageInputViewV1",
        "RuntimeRasterCoverageKindV1",
        "RuntimeRasterCoverageRegionViewV1",
        "RuntimeRasterCoverageResourceViewV1",
        "RuntimeRasterCoverageStateV1",
        "RuntimeOriginalPartViewV1",
        "RuntimeOriginalAttributeTypeV1",
        "RuntimeOriginalAttributeViewV1",
        "RuntimeOriginalComponentViewV1",
        "RuntimeOriginalInputViewV1",
        "script_images_carry_significant_bits",
        "set_script_frame_metadata_output_callback_v1",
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
        "_inputOriginals",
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

bool isGeneratedSymbol(std::string_view completionInsertText) {
    return isGeneratedCompletion(completionInsertText);
}

engine::DocumentBuilder analysisDocumentBuilder() {
    return [](std::string_view scriptCode) -> std::optional<engine::AnalysisDocument> {
        const std::vector<Parameter> parameters = parseParameters(scriptCode);
        const GeneratedSource generated = generateUnifiedSource(scriptCode, parameters);
        return engine::AnalysisDocument{generated.text, generated.sourceMap};
    };
}

engine::CompletionFilter analysisCompletionFilter() {
    return [](std::string_view insertText) {
        return !isGeneratedSymbol(insertText);
    };
}

} // namespace builder::script
