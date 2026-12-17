#include "script/script_internal.hpp"

#include "builder/script/build.hpp"

#include <filesystem>
#include <fstream>
#include <utility>

namespace builder::script {
namespace {

std::string joinPath(const std::string& dir, const std::string& fileName) {
    // QDir::filePath joins with '/' and tolerates a trailing separator.
    if (dir.empty()) {
        return fileName;
    }
    if (dir.back() == '/') {
        return dir + fileName;
    }
    return dir + "/" + fileName;
}

bool writeTextFile(const std::string& path, std::string_view text) {
    std::ofstream file(std::filesystem::path(path), std::ios::binary | std::ios::trunc);
    if (!file) {
        return false;
    }
    file.write(text.data(), static_cast<std::streamsize>(text.size()));
    return static_cast<bool>(file);
}

} // namespace

ScriptEnvironment detectScriptEnvironment(const engine::ToolPaths& tools,
                                          const engine::ToolchainDefaults& defaults,
                                          const engine::LibraryRegistry& registry,
                                          const std::vector<std::string>& extraIncludeDirs) {
    ScriptEnvironment environment;
    environment.build = engine::detectBuildEnvironment(tools, defaults, registry);
    for (const std::string& dir : extraIncludeDirs) {
        environment.build.extraIncludeDirs.push_back(dir);
    }
    environment.capabilities = detectCapabilities(registry.availableLibraries());
    return environment;
}

contracts::EnvironmentId configurationId(const ScriptEnvironment& environment) {
    std::string salt = "script-abi-";
    salt += std::to_string(kScriptAbiVersion);
    salt += ":opencv=";
    salt += environment.capabilities.hasOpenCv ? "1" : "0";
    salt += ":pcl=";
    salt += environment.capabilities.hasPcl ? "1" : "0";
    return engine::environmentFingerprint(environment.build, salt);
}

std::optional<ScriptBuildPlan> prepareScriptBuild(const ScriptEnvironment& environment,
                                                  std::string_view scriptCode,
                                                  const std::string& scratchDir,
                                                  std::string* error) {
    const std::string sourcePath = joinPath(scratchDir, kUnifiedSourceFileName);

    const std::vector<Parameter> parameters = parseParameters(scriptCode);
    const GeneratedSource generated = generateUnifiedSource(
        environment.capabilities, scriptCode, parameters);
    if (!writeTextFile(sourcePath, generated.text)) {
        if (error) {
            *error = "Failed to create dynamic filter source: " + sourcePath;
        }
        return std::nullopt;
    }

    engine::CompileRequest compileRequest;
    compileRequest.scratchDir = scratchDir;
    compileRequest.sourceFileName = kUnifiedSourceFileName;
    const std::optional<engine::CompilePlan> plan =
        engine::prepareCompile(environment.build, compileRequest, error);
    if (!plan) {
        return std::nullopt;
    }

    ScriptBuildPlan result;
    result.compile = std::move(*plan);
    result.userScriptStartLine = generated.userScriptStartLine;
    result.sourceMap = generated.sourceMap;
    result.configuration = configurationId(environment);
    return result;
}

} // namespace builder::script
