// Build environment detection, compile planning and compilation, moved from
// the legacy CodeEditor BuildService (see docs/provenance.md). Compiler
// detection, compile argument construction and the MSVC vcvars batch path are
// kept; the owned QProcess and its signals are replaced by runProcess (process
// tree containment, cancellation, timeout, bounded capture). Tool locations
// arrive through ToolPaths/ToolchainDefaults: there is no singleton, no
// QCoreApplication dynamic property and no application-directory probing.

#include "builder/engine/toolchain.hpp"
#include "process_internal.hpp"

#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QRegularExpression>
#include <QStandardPaths>
#include <QTextStream>
#include <QUuid>

#include <atomic>
#include <utility>

namespace builder::engine {
namespace {

QString toQt(const std::string& text) {
    return QString::fromUtf8(text.c_str(), static_cast<qsizetype>(text.size()));
}

std::string toStd(const QString& text) {
    const QByteArray bytes = text.toUtf8();
    return std::string(bytes.constData(), static_cast<std::size_t>(bytes.size()));
}

QString normalizedCxxCompilerPath(const QString& compilerPath) {
    if (compilerPath.trimmed().isEmpty()) {
        return compilerPath;
    }

    const QFileInfo compilerInfo(compilerPath);
    const QString fileName = compilerInfo.fileName();
    QString replacementName;
    if (fileName == QStringLiteral("clang")) {
        replacementName = QStringLiteral("clang++");
    } else if (fileName == QStringLiteral("gcc")) {
        replacementName = QStringLiteral("g++");
    } else if (fileName == QStringLiteral("cc")) {
        replacementName = QStringLiteral("c++");
    }

    if (replacementName.isEmpty()) {
        return compilerPath;
    }

    const QString siblingPath = compilerInfo.dir().filePath(replacementName);
    if (QFileInfo(siblingPath).isFile()) {
        return siblingPath;
    }
    return compilerPath;
}

QStringList configuredDirectories(const std::string& paths) {
    return toQt(paths).split(QLatin1Char('|'), Qt::SkipEmptyParts);
}

bool looksLikeCCompilerDriver(const QString& compilerPath) {
    const QString fileName = QFileInfo(compilerPath).fileName();
    return fileName == QStringLiteral("clang")
        || fileName == QStringLiteral("gcc")
        || fileName == QStringLiteral("cc");
}

QString quoteWindowsBatchArgument(const QString& argument) {
    if (argument.isEmpty()) {
        return QStringLiteral("\"\"");
    }

    const bool needsQuotes = argument.contains(QRegularExpression(QStringLiteral("[\\s&()^=;!'+,`]")));
    if (!needsQuotes && !argument.contains(QLatin1Char('"'))) {
        return argument;
    }

    QString quoted = argument;
    quoted.replace(QLatin1Char('"'), QStringLiteral("\"\""));
    return QStringLiteral("\"%1\"").arg(quoted);
}

QString findMsvcVcVarsBatch(const QString& compilerPath) {
    QFileInfo compilerInfo(compilerPath);
    if (!compilerInfo.isFile()) {
        return QString();
    }

    QDir dir = compilerInfo.dir();
    for (int i = 0; i < 8; ++i) {
        const QString candidate = dir.filePath(QStringLiteral("VC/Auxiliary/Build/vcvars64.bat"));
        if (QFileInfo(candidate).isFile()) {
            return QFileInfo(candidate).absoluteFilePath();
        }
        if (!dir.cdUp()) {
            break;
        }
    }

    const QStringList candidates = {
        QStringLiteral("C:/Program Files/Microsoft Visual Studio/2022/Professional/VC/Auxiliary/Build/vcvars64.bat"),
        QStringLiteral("C:/Program Files/Microsoft Visual Studio/2022/Community/VC/Auxiliary/Build/vcvars64.bat"),
        QStringLiteral("C:/Program Files/Microsoft Visual Studio/2022/BuildTools/VC/Auxiliary/Build/vcvars64.bat"),
        QStringLiteral("C:/Program Files/Microsoft Visual Studio/2022/Enterprise/VC/Auxiliary/Build/vcvars64.bat")
    };
    for (const QString& candidate : candidates) {
        if (QFileInfo(candidate).isFile()) {
            return QFileInfo(candidate).absoluteFilePath();
        }
    }
    return QString();
}

bool writeMsvcCompileBatch(
    const QString& batchPath,
    const QString& vcVarsBatch,
    const QString& compilerPath,
    const QStringList& arguments,
    QString* error) {
    QFile file(batchPath);
    if (!file.open(QIODevice::WriteOnly | QIODevice::Text)) {
        if (error) {
            *error = QStringLiteral("Failed to create MSVC build environment script: %1").arg(batchPath);
        }
        return false;
    }

    QTextStream out(&file);
    // This file is UTF-8, but cmd.exe reads it in the console code page, and
    // cl.exe writes its log in that code page too.
    out << "@echo off\n"
        << "chcp 65001 >nul\n"
        << "call " << quoteWindowsBatchArgument(QDir::toNativeSeparators(vcVarsBatch)) << " >nul\n"
        << "if errorlevel 1 exit /b %errorlevel%\n"
        << quoteWindowsBatchArgument(QDir::toNativeSeparators(compilerPath));
    for (const QString& argument : arguments) {
        out << " " << quoteWindowsBatchArgument(argument);
    }
    out << "\n"
        << "exit /b %errorlevel%\n";
    return true;
}

// Platform search, used only when neither ToolPaths nor the defaults name a
// compiler. Deliberately no application-directory probing: a host that bundles
// a compiler passes it as tools.compiler. On Windows the search prefers
// clang-cl (the legacy bundled-clang-cl preference, now via PATH): the
// MSVC-target clang++ driver rejects the shared-library flags below (-fPIC),
// while clang-cl takes the MSVC dialect this code path is built around.
QString findCxxCompilerBySearch() {
    QStringList candidates;
#if defined(Q_OS_WIN)
    candidates << QStringLiteral("clang-cl.exe");
#endif
    candidates << QStringLiteral("clang++")
               << QStringLiteral("c++")
               << QStringLiteral("g++")
               << QStringLiteral("cl.exe")
               << QStringLiteral("/usr/bin/clang++")
               << QStringLiteral("/usr/bin/c++")
               << QStringLiteral("/usr/bin/g++")
               << QStringLiteral("/opt/homebrew/opt/llvm/bin/clang++")
               << QStringLiteral("/opt/homebrew/bin/clang++")
               << QStringLiteral("/usr/local/bin/clang++")
               << QStringLiteral("/usr/local/bin/g++");

    for (const QString& candidate : candidates) {
        const QFileInfo info(candidate);
        if (info.isAbsolute() && info.isFile()) {
            return candidate;
        }
        const QString found = QStandardPaths::findExecutable(candidate);
        if (!found.isEmpty()) {
            return found;
        }
    }
    return QString();
}

// Resolves an explicitly requested compiler (tools.compiler, then the host
// defaults). An explicit request wins as given when it cannot be resolved, so
// validation reports it instead of silently substituting another compiler.
std::string resolveRequestedCompiler(const std::string& requested) {
    if (requested.empty()) {
        return toStd(findCxxCompilerBySearch());
    }
    const QString path = toQt(requested);
    const QFileInfo info(path);
    if (info.isAbsolute() && info.isFile()) {
        return toStd(normalizedCxxCompilerPath(path));
    }
    const QString found = QStandardPaths::findExecutable(path);
    if (!found.isEmpty()) {
        return toStd(normalizedCxxCompilerPath(found));
    }
    return requested;
}

// Compiler id inference for hosts that pass no defaults, matching the legacy
// isMsvc()/isClangCl() filename checks.
std::string inferredCompilerId(const std::string& compilerPath) {
    const QString fileName = QFileInfo(toQt(compilerPath)).fileName().toLower();
    if (fileName.startsWith(QStringLiteral("clang"))) {
        return "Clang";
    }
    if (fileName == QStringLiteral("cl.exe") || fileName == QStringLiteral("cl")) {
        return "MSVC";
    }
    if (fileName.startsWith(QStringLiteral("g++")) || fileName.startsWith(QStringLiteral("gcc"))
        || fileName.startsWith(QStringLiteral("c++"))) {
        return "GNU";
    }
    return {};
}

std::string platformSharedLibrarySuffix() {
#if defined(Q_OS_WIN)
    return ".dll";
#elif defined(Q_OS_MACOS)
    return ".dylib";
#else
    return ".so";
#endif
}

// --- environmentFingerprint serialization -----------------------------------
// Canonical, platform- and process-independent serialization fed into FNV-1a
// (64-bit). Every string is length-prefixed (uint64 little-endian byte count,
// then the UTF-8 bytes) and every list is count-prefixed (uint64
// little-endian element count, then the elements), so field boundaries can
// never be ambiguous. Field order:
//   version (uint64le, currently 3)
//   salt, compilerPath, compilerId, sharedLibrarySuffix, visibilityFlags
//   extraIncludeDirs (in order)
//   libraries (in compiler search order); per entry: id,
//     displayName, includeDir, libraryDir, runtimeDir, libraries (in order),
//     signatureHeaders (in order), available (one byte, 0 or 1)
//   systemIncludeDirs, systemLibDirs (in order)
//   processEnvironment (count, then name/value string pairs in order)
struct FingerprintHasher {
    std::uint64_t hash = 14695981039346656037ull; // FNV-1a 64 offset basis

    void byte(unsigned char value) {
        hash ^= value;
        hash *= 1099511628211ull; // FNV prime
    }

    void u64(std::uint64_t value) {
        for (int i = 0; i < 8; ++i) {
            byte(static_cast<unsigned char>((value >> (8 * i)) & 0xffu));
        }
    }

    void text(const std::string& value) {
        u64(value.size());
        for (const unsigned char ch : value) {
            byte(ch);
        }
    }

    void texts(const std::vector<std::string>& values) {
        u64(values.size());
        for (const std::string& value : values) {
            text(value);
        }
    }
};

} // namespace

bool BuildEnvironment::isMsvc() const {
    const QString path = toQt(compilerPath);
    return isClangCl()
        || toQt(compilerId).contains(QStringLiteral("MSVC"), Qt::CaseInsensitive)
        || path.endsWith(QStringLiteral("cl.exe"), Qt::CaseInsensitive)
        || path == QStringLiteral("cl");
}

bool BuildEnvironment::isClangCl() const {
    const QString fileName = QFileInfo(toQt(compilerPath)).fileName();
    return fileName.compare(QStringLiteral("clang-cl.exe"), Qt::CaseInsensitive) == 0
        || fileName.compare(QStringLiteral("clang-cl"), Qt::CaseInsensitive) == 0;
}

std::string BuildEnvironment::validationError() const {
    const QString path = toQt(compilerPath);
    if (path.trimmed().isEmpty()) {
        return "Compiler path is empty.";
    }
    if (!isMsvc() && looksLikeCCompilerDriver(path)) {
        return "Compiler path must point to a C++ compiler driver such as clang++, g++, or c++.";
    }

    bool compilerOk = false;
    if (QFileInfo(path).isAbsolute()) {
        const QFileInfo info(path);
        compilerOk = info.exists() && info.isExecutable();
    } else if (isMsvc()) {
        compilerOk = true;
    } else {
        compilerOk = !QStandardPaths::findExecutable(path).isEmpty();
    }

    if (!compilerOk) {
        return toStd(QStringLiteral("Compiler executable not found or not executable: %1").arg(path));
    }

    if (!toolchainError.empty()) {
        return toolchainError;
    }
    if (isClangCl() && systemIncludeDirs.empty()) {
        return "Windows SDK or MSVC toolchain not found. Install Visual Studio Build Tools.";
    }

    for (const Library& library : libraries) {
        const LibraryValidation res = validateLibrary(library);
        if (!res.ok) {
            return toStd(QStringLiteral("%1 verification failed: %2")
                             .arg(toQt(library.displayName), toQt(res.errorDetail)));
        }
    }
    return {};
}

BuildEnvironment detectBuildEnvironment(const ToolPaths& tools,
                                        const ToolchainDefaults& defaults,
                                        const LibraryRegistry& registry) {
    BuildEnvironment environment;
    environment.compilerPath =
        resolveRequestedCompiler(!tools.compiler.empty() ? tools.compiler : defaults.compiler);
    environment.compilerId = defaults.compilerId.empty()
        ? inferredCompilerId(environment.compilerPath)
        : defaults.compilerId;
    environment.sharedLibrarySuffix = defaults.sharedLibrarySuffix.empty()
        ? platformSharedLibrarySuffix()
        : defaults.sharedLibrarySuffix;
    environment.libraries = registry.availableLibraries();

#ifdef Q_OS_WIN
    if (environment.isClangCl()) {
        const WindowsToolchain toolchain = detectWindowsToolchain(tools);
        environment.systemIncludeDirs = toolchain.includeDirectories();
        environment.systemLibDirs = toolchain.libraryDirectories();
        environment.processEnvironment = toolchain.environment();
        if (!toolchain.isComplete()) {
            environment.toolchainError = windowsToolchainError(toolchain, tools);
        }
    }
#endif
    return environment;
}

contracts::EnvironmentId environmentFingerprint(const BuildEnvironment& environment,
                                                const std::string& salt) {
    FingerprintHasher hasher;
    hasher.u64(3); // Version 1 ignored library search order; version 2 lacked visibility flags.
    hasher.text(salt);
    hasher.text(environment.compilerPath);
    hasher.text(environment.compilerId);
    hasher.text(environment.sharedLibrarySuffix);
    hasher.text(environment.isMsvc() ? "" : "-fvisibility=hidden -fvisibility-inlines-hidden");
    hasher.texts(environment.extraIncludeDirs);

    hasher.u64(environment.libraries.size());
    for (const Library& library : environment.libraries) {
        hasher.text(library.id);
        hasher.text(library.displayName);
        hasher.text(library.includeDir);
        hasher.text(library.libraryDir);
        hasher.text(library.runtimeDir);
        hasher.texts(library.libraries);
        hasher.texts(library.signatureHeaders);
        hasher.byte(library.available ? 1 : 0);
    }

    hasher.texts(environment.systemIncludeDirs);
    hasher.texts(environment.systemLibDirs);
    hasher.u64(environment.processEnvironment.size());
    for (const auto& [name, value] : environment.processEnvironment) {
        hasher.text(name);
        hasher.text(value);
    }
    return contracts::EnvironmentId{hasher.hash};
}

std::optional<CompilePlan> prepareCompile(const BuildEnvironment& environment,
                                          const CompileRequest& request,
                                          std::string* error) {
    auto fail = [error](std::string message) -> std::optional<CompilePlan> {
        if (error) {
            *error = std::move(message);
        }
        return std::nullopt;
    };

    if (const std::string validation = environment.validationError(); !validation.empty()) {
        return fail(validation);
    }
    if (toQt(request.scratchDir).trimmed().isEmpty()) {
        return fail("Scratch directory is empty.");
    }
    if (!QDir().mkpath(toQt(request.scratchDir))) {
        return fail(toStd(QStringLiteral("Failed to create scratch directory: %1")
                              .arg(toQt(request.scratchDir))));
    }

    const QString sourceFileName = request.sourceFileName.empty()
        ? QStringLiteral("translation_unit.cpp")
        : toQt(request.sourceFileName);
    const QString sourcePath = QFileInfo(sourceFileName).isAbsolute()
        ? sourceFileName
        : QDir(toQt(request.scratchDir)).filePath(sourceFileName);
    if (!QFileInfo::exists(sourcePath)) {
        return fail(toStd(QStringLiteral("Source file is missing: %1").arg(sourcePath)));
    }

    QStringList includeDirs;
    for (const std::string& dir : environment.extraIncludeDirs) {
        includeDirs.append(toQt(dir));
    }
    for (const std::string& dir : request.extraIncludeDirs) {
        includeDirs.append(toQt(dir));
    }
    includeDirs.removeDuplicates();

    // Artifacts follow the source base name, e.g. `unit.cpp` -> `libunit_<token>.dylib`.
    QString artifactBaseName = QFileInfo(sourceFileName).completeBaseName();
    if (artifactBaseName.isEmpty()) {
        artifactBaseName = QStringLiteral("translation_unit");
    }
    static std::atomic<unsigned long long> uniqueCounter{0};
    const QString token = QString::number(QDateTime::currentMSecsSinceEpoch())
        + QStringLiteral("_") + QString::number(uniqueCounter.fetch_add(1, std::memory_order_relaxed))
        + QStringLiteral("_")
        + QUuid::createUuid().toString(QUuid::WithoutBraces).left(8);
    const bool objectOutput = request.outputKind == CompileOutputKind::Object;
    const QString suffix = environment.isMsvc()
        ? (objectOutput ? QStringLiteral(".obj") : toQt(environment.sharedLibrarySuffix))
        : (objectOutput ? QStringLiteral(".o") : toQt(environment.sharedLibrarySuffix));
    QString outputFileName;
    if (objectOutput) {
        outputFileName = QStringLiteral("%1_%2%3").arg(artifactBaseName, token, suffix);
    } else if (environment.isMsvc()) {
        outputFileName = QStringLiteral("%1_%2%3").arg(artifactBaseName, token, suffix);
    } else {
        outputFileName = QStringLiteral("lib%1_%2%3").arg(artifactBaseName, token, suffix);
    }
    const QString outputPath = QDir(toQt(request.scratchDir)).filePath(outputFileName);

    QStringList arguments;
    if (environment.isMsvc()) {
        arguments << QStringLiteral("/nologo")
                  << QStringLiteral("/O2")
                  << QStringLiteral("/EHsc")
                  << QStringLiteral("/utf-8")
                  << QStringLiteral("/std:c++20");
        if (!objectOutput) {
            arguments << QStringLiteral("/LD");
        }
        arguments << sourceFileName;
        for (const QString& includeDir : includeDirs) {
            if (!includeDir.trimmed().isEmpty()) {
                arguments << QStringLiteral("/I") + includeDir.trimmed();
            }
        }
        for (const Library& library : environment.libraries) {
            for (const QString& includeDir : configuredDirectories(library.includeDir)) {
                arguments << QStringLiteral("/I") + includeDir.trimmed();
            }
        }

        if (objectOutput) {
            arguments << QStringLiteral("/c") << QStringLiteral("/Fo") + outputFileName;
        } else {
            for (const std::string& object : request.objectFiles) {
                arguments << toQt(object);
            }
            QStringList linkArgs;
            for (const Library& library : environment.libraries) {
                for (const QString& libraryDir : configuredDirectories(library.libraryDir)) {
                    const QString trimmedDir = libraryDir.trimmed();
                    if (!trimmedDir.isEmpty()) {
                        linkArgs << QStringLiteral("/LIBPATH:") + trimmedDir;
                    }
                }
                for (const std::string& libraryNameStd : library.libraries) {
                    const QString libraryName = toQt(detail::normalizedLinkLibraryName(libraryNameStd));
                    linkArgs << (libraryName.endsWith(QStringLiteral(".lib"), Qt::CaseInsensitive)
                        ? libraryName
                        : libraryName + QStringLiteral(".lib"));
                }
            }
            linkArgs << QStringLiteral("/OUT:") + outputFileName;
            arguments << QStringLiteral("/link") << linkArgs;
        }
    } else {
        arguments << QStringLiteral("-O2");
        if (!objectOutput) {
            arguments << QStringLiteral("-shared");
        }
        arguments << QStringLiteral("-fPIC")
                  << QStringLiteral("-fvisibility=hidden")
                  << QStringLiteral("-fvisibility-inlines-hidden")
                  << QStringLiteral("-std=c++20");
        for (const QString& includeDir : includeDirs) {
            if (!includeDir.trimmed().isEmpty()) {
                arguments << QStringLiteral("-I") + includeDir.trimmed();
            }
        }
        QStringList linkLibraries;
        for (const Library& library : environment.libraries) {
            for (const QString& includeDir : configuredDirectories(library.includeDir)) {
                arguments << QStringLiteral("-I") + includeDir.trimmed();
            }
            if (!objectOutput) {
                for (const QString& libraryDir : configuredDirectories(library.libraryDir)) {
                    const QString trimmedDir = libraryDir.trimmed();
                    if (!trimmedDir.isEmpty()) {
                        arguments << QStringLiteral("-L") + trimmedDir;
                        arguments << QStringLiteral("-Wl,-rpath,") + trimmedDir;
                    }
                }
                for (const std::string& libraryNameStd : library.libraries) {
                    linkLibraries << QStringLiteral("-l")
                        + toQt(detail::normalizedLinkLibraryName(libraryNameStd));
                }
            }
        }
        arguments << sourceFileName;
        if (objectOutput) {
            arguments << QStringLiteral("-c");
        } else {
            for (const std::string& object : request.objectFiles) {
                arguments << toQt(object);
            }
            // Resolve references from the translation unit before one-pass linkers
            // inspect its configured libraries; preserve their relative ordering.
            arguments << linkLibraries;
        }
        arguments << QStringLiteral("-o") << outputFileName;
    }

    CompilePlan plan;
    plan.workingDirectory = request.scratchDir;
    plan.sourcePath = toStd(sourcePath);
    plan.outputPath = toStd(outputPath);
    plan.outputFileName = toStd(outputFileName);
    plan.compilerPath = environment.compilerPath;
    for (const QString& argument : arguments) {
        plan.arguments.push_back(toStd(argument));
    }
    plan.environment = environment.processEnvironment;

#ifdef Q_OS_WIN
    if (environment.isClangCl()) {
        QStringList withSystemPaths;
        if (!objectOutput) {
            withSystemPaths << QStringLiteral("-fuse-ld=lld");
        }
        for (const std::string& dir : environment.systemIncludeDirs) {
            withSystemPaths << QStringLiteral("-imsvc") << toQt(dir);
        }
        for (const QString& argument : arguments) {
            withSystemPaths << argument;
        }
        plan.arguments.clear();
        for (const QString& argument : withSystemPaths) {
            plan.arguments.push_back(toStd(argument));
        }
        if (!objectOutput) {
            for (const std::string& dir : environment.systemLibDirs) {
                plan.arguments.push_back(toStd(QStringLiteral("/LIBPATH:") + toQt(dir)));
            }
        }
    } else if (environment.isMsvc()) {
        const QString vcVarsBatch = findMsvcVcVarsBatch(toQt(environment.compilerPath));
        if (!vcVarsBatch.isEmpty()) {
            const QString batchPath = QDir(toQt(request.scratchDir)).filePath(
                QStringLiteral("compile_%1_%2.cmd").arg(artifactBaseName, token));
            QString batchError;
            if (!writeMsvcCompileBatch(batchPath, vcVarsBatch, toQt(environment.compilerPath), arguments, &batchError)) {
                return fail(toStd(batchError));
            }
            plan.compilerPath = "cmd.exe";
            plan.arguments = {"/D", "/C", toStd(QDir::toNativeSeparators(batchPath))};
        }
    }
#endif
    return plan;
}

CompileOutcome compile(const CompilePlan& plan,
                       const CancelToken& cancel,
                       std::chrono::milliseconds timeout,
                       std::size_t maxLogBytes) {
    ProcessSpec spec;
    spec.program = plan.compilerPath;
    spec.arguments = plan.arguments;
    spec.workingDirectory = plan.workingDirectory;
    spec.environment = plan.environment;
    spec.timeout = timeout;
    spec.maxCaptureBytes = maxLogBytes;

    const ProcessResult result = runProcess(spec, cancel);

    CompileOutcome outcome;
    outcome.status = result.status;
    outcome.exitCode = result.exitCode;
    // runProcess captures the two streams separately, so arrival-order
    // interleaving is not available here: the log is stdout followed by
    // stderr, truncated to maxLogBytes in total.
    std::string log = result.standardOutput + result.standardError;
    bool truncated = result.standardOutputTruncated || result.standardErrorTruncated;
    if (log.size() > maxLogBytes) {
        log.resize(maxLogBytes);
        truncated = true;
    }
    outcome.log = std::move(log);
    outcome.logTruncated = truncated;
    outcome.error = result.error;
    if (outcome.succeeded()) {
        outcome.libraryPath = plan.outputPath;
    }
    return outcome;
}

} // namespace builder::engine
