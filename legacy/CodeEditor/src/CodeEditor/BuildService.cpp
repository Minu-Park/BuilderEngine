#include "CodeEditor/BuildService.h"

#ifdef Q_OS_WIN
#include "CodeEditor/WindowsToolchain.h"
#endif

#include <QCoreApplication>
#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QRegularExpression>
#include <QStandardPaths>
#include <QTextStream>

namespace {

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

QStringList configuredDirectories(const QString& paths) {
    return paths.split(QLatin1Char('|'), Qt::SkipEmptyParts);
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
    out << "@echo off\n"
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

QString findCxxCompiler(const QString& cmakeDefault) {
#ifdef Q_OS_WIN
    const QString bundled = WindowsToolchain::findBundledClangCl();
    if (!bundled.isEmpty()) {
        return bundled;
    }
#endif

    if (!cmakeDefault.trimmed().isEmpty()) {
        const QFileInfo info(cmakeDefault);
        if (info.isAbsolute() && info.isFile()) {
            return normalizedCxxCompilerPath(cmakeDefault);
        }
        const QString found = QStandardPaths::findExecutable(cmakeDefault);
        if (!found.isEmpty()) {
            return normalizedCxxCompilerPath(found);
        }
    }

    const QStringList candidates = {
        QStringLiteral("clang++"),
        QStringLiteral("c++"),
        QStringLiteral("g++"),
        QStringLiteral("cl.exe"),
        QStringLiteral("/usr/bin/clang++"),
        QStringLiteral("/usr/bin/c++"),
        QStringLiteral("/usr/bin/g++"),
        QStringLiteral("/opt/homebrew/opt/llvm/bin/clang++"),
        QStringLiteral("/opt/homebrew/bin/clang++"),
        QStringLiteral("/usr/local/bin/clang++"),
        QStringLiteral("/usr/local/bin/g++")
    };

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
    return cmakeDefault;
}

} // namespace

BuildEnvironment BuildEnvironment::detect(const QString& cmakeCompiler,
                                          const QString& cmakeCompilerId,
                                          const QString& sharedSuffix) {
    BuildEnvironment environment;
    environment.compilerPath = findCxxCompiler(cmakeCompiler);
    environment.compilerId = cmakeCompilerId;
    environment.sharedLibrarySuffix = sharedSuffix;
    if (environment.sharedLibrarySuffix.isEmpty()) {
#ifdef Q_OS_WIN
        environment.sharedLibrarySuffix = QStringLiteral(".dll");
#elif defined(Q_OS_MACOS)
        environment.sharedLibrarySuffix = QStringLiteral(".dylib");
#else
        environment.sharedLibrarySuffix = QStringLiteral(".so");
#endif
    }
    environment.libraries = LibraryRegistry::instance()->availableLibraries();

#ifdef Q_OS_WIN
    if (environment.isClangCl()) {
        const WindowsToolchainPaths toolchain = WindowsToolchain::detect();
        environment.systemIncludeDirs = toolchain.includeDirectories();
        environment.systemLibDirs = toolchain.libraryDirectories();
    }
#endif
    return environment;
}

bool BuildEnvironment::isMsvc() const {
    return isClangCl()
        || compilerId.contains(QStringLiteral("MSVC"), Qt::CaseInsensitive)
        || compilerPath.endsWith(QStringLiteral("cl.exe"), Qt::CaseInsensitive)
        || compilerPath == QStringLiteral("cl");
}

bool BuildEnvironment::isClangCl() const {
    const QString fileName = QFileInfo(compilerPath).fileName();
    return fileName.compare(QStringLiteral("clang-cl.exe"), Qt::CaseInsensitive) == 0
        || fileName.compare(QStringLiteral("clang-cl"), Qt::CaseInsensitive) == 0;
}

bool BuildEnvironment::validate(QString* error) const {
    if (compilerPath.trimmed().isEmpty()) {
        if (error) {
            *error = QStringLiteral("Compiler path is empty.");
        }
        return false;
    }
    if (!isMsvc() && looksLikeCCompilerDriver(compilerPath)) {
        if (error) {
            *error = QStringLiteral("Compiler path must point to a C++ compiler driver such as clang++, g++, or c++.");
        }
        return false;
    }

    bool compilerOk = false;
    if (QFileInfo(compilerPath).isAbsolute()) {
        QFileInfo info(compilerPath);
        compilerOk = info.exists() && info.isExecutable();
    } else if (isMsvc()) {
        compilerOk = true;
    } else {
        compilerOk = !QStandardPaths::findExecutable(compilerPath).isEmpty();
    }

    if (!compilerOk) {
        if (error) {
            *error = QStringLiteral("Compiler executable not found or not executable: %1").arg(compilerPath);
        }
        return false;
    }

#ifdef Q_OS_WIN
    if (isClangCl() && systemIncludeDirs.isEmpty()) {
        if (error) {
            const WindowsToolchainPaths toolchain = WindowsToolchain::detect();
            *error = WindowsToolchain::userFriendlyError(toolchain);
            if (error->isEmpty()) {
                *error = QStringLiteral("Windows SDK or MSVC toolchain not found. Install Visual Studio Build Tools.");
            }
        }
        return false;
    }
#endif

    for (const CodeEditorLibrary& library : libraries) {
        const auto res = LibraryRegistry::validateLibrary(library);
        if (!res.ok) {
            if (error) {
                *error = QStringLiteral("%1 verification failed: %2")
                    .arg(library.displayName, res.errorDetail);
            }
            return false;
        }
    }
    return true;
}

bool CppBuildService::prepare(const BuildEnvironment& environment,
                              const CompileRequest& request,
                              CompilePlan* plan,
                              QString* error) {
    if (!plan) {
        if (error) {
            *error = QStringLiteral("Build plan output is null.");
        }
        return false;
    }
    if (!environment.validate(error)) {
        return false;
    }
    if (request.scratchDir.trimmed().isEmpty()) {
        if (error) {
            *error = QStringLiteral("Scratch directory is empty.");
        }
        return false;
    }
    if (!QDir().mkpath(request.scratchDir)) {
        if (error) {
            *error = QStringLiteral("Failed to create scratch directory: %1").arg(request.scratchDir);
        }
        return false;
    }

    const QString sourceFileName = request.sourceFileName.isEmpty()
        ? QStringLiteral("translation_unit.cpp")
        : request.sourceFileName;
    const QString sourcePath = QDir(request.scratchDir).filePath(sourceFileName);
    if (!QFileInfo::exists(sourcePath)) {
        if (error) {
            *error = QStringLiteral("Source file is missing: %1").arg(sourcePath);
        }
        return false;
    }

    QStringList includeDirs = environment.extraIncludeDirs;
    includeDirs.append(request.extraIncludeDirs);
    includeDirs.removeDuplicates();

    // Artifacts follow the source base name, e.g. `unit.cpp` -> `libunit_<ms>.dylib`.
    QString artifactBaseName = QFileInfo(sourceFileName).completeBaseName();
    if (artifactBaseName.isEmpty()) {
        artifactBaseName = QStringLiteral("translation_unit");
    }
    const QString timestamp = QString::number(QDateTime::currentMSecsSinceEpoch());
    const QString outputFileName = environment.isMsvc()
        ? QStringLiteral("%1_%2%3").arg(artifactBaseName, timestamp, environment.sharedLibrarySuffix)
        : QStringLiteral("lib%1_%2%3").arg(artifactBaseName, timestamp, environment.sharedLibrarySuffix);
    const QString outputPath = QDir(request.scratchDir).filePath(outputFileName);

    QStringList arguments;
    if (environment.isMsvc()) {
        arguments << QStringLiteral("/nologo")
                  << QStringLiteral("/O2")
                  << QStringLiteral("/EHsc")
                  << QStringLiteral("/utf-8")
                  << QStringLiteral("/std:c++20")
                  << QStringLiteral("/LD")
                  << sourceFileName;
        for (const QString& includeDir : includeDirs) {
            if (!includeDir.trimmed().isEmpty()) {
                arguments << QStringLiteral("/I") + includeDir.trimmed();
            }
        }
        for (const CodeEditorLibrary& library : environment.libraries) {
            for (const QString& includeDir : configuredDirectories(library.includeDir)) {
                arguments << QStringLiteral("/I") + includeDir.trimmed();
            }
        }

        QStringList linkArgs;
        for (const CodeEditorLibrary& library : environment.libraries) {
            for (const QString& libraryDir : configuredDirectories(library.libraryDir)) {
                linkArgs << QStringLiteral("/LIBPATH:") + libraryDir.trimmed();
            }
            for (const QString& libraryName : library.libraries) {
                linkArgs << (libraryName.endsWith(QStringLiteral(".lib"), Qt::CaseInsensitive)
                    ? libraryName
                    : libraryName + QStringLiteral(".lib"));
            }
        }
        linkArgs << QStringLiteral("/OUT:") + outputFileName;
        arguments << QStringLiteral("/link") << linkArgs;
    } else {
        arguments << QStringLiteral("-O2")
                  << QStringLiteral("-shared")
                  << QStringLiteral("-fPIC")
                  << QStringLiteral("-std=c++20");
        for (const QString& includeDir : includeDirs) {
            if (!includeDir.trimmed().isEmpty()) {
                arguments << QStringLiteral("-I") + includeDir.trimmed();
            }
        }
        for (const CodeEditorLibrary& library : environment.libraries) {
            for (const QString& includeDir : configuredDirectories(library.includeDir)) {
                arguments << QStringLiteral("-I") + includeDir.trimmed();
            }
            for (const QString& libraryDir : configuredDirectories(library.libraryDir)) {
                arguments << QStringLiteral("-L") + libraryDir.trimmed();
                arguments << QStringLiteral("-Wl,-rpath,") + libraryDir.trimmed();
            }
            for (const QString& libraryName : library.libraries) {
                arguments << (libraryName.startsWith(QStringLiteral("-l"))
                    ? libraryName : QStringLiteral("-l") + libraryName);
            }
        }
        arguments << sourceFileName;
        arguments << QStringLiteral("-o") << outputFileName;
    }

    plan->workingDirectory = request.scratchDir;
    plan->sourcePath = sourcePath;
    plan->outputPath = outputPath;
    plan->outputFileName = outputFileName;
    plan->compilerPath = environment.compilerPath;
    plan->arguments = arguments;

#ifdef Q_OS_WIN
    if (environment.isClangCl()) {
        QStringList withSystemPaths;
        withSystemPaths << QStringLiteral("-fuse-ld=lld");
        for (const QString& dir : environment.systemIncludeDirs) {
            withSystemPaths << QStringLiteral("-imsvc") << dir;
        }
        withSystemPaths << plan->arguments;
        plan->arguments = withSystemPaths;
        for (const QString& dir : environment.systemLibDirs) {
            plan->arguments << (QStringLiteral("/LIBPATH:") + dir);
        }
    } else if (environment.isMsvc()) {
        const QString vcVarsBatch = findMsvcVcVarsBatch(environment.compilerPath);
        if (!vcVarsBatch.isEmpty()) {
            const QString batchPath = QDir(request.scratchDir).filePath(
                QStringLiteral("compile_%1.cmd").arg(artifactBaseName));
            if (!writeMsvcCompileBatch(batchPath, vcVarsBatch, environment.compilerPath, arguments, error)) {
                return false;
            }
            plan->compilerPath = QStringLiteral("cmd.exe");
            plan->arguments = {
                QStringLiteral("/D"),
                QStringLiteral("/C"),
                QDir::toNativeSeparators(batchPath)
            };
        }
    }
#endif
    return true;
}

CppBuildService::CppBuildService(QObject* parent)
    : QObject(parent), _process(new QProcess(this)) {
    connect(_process, &QProcess::readyReadStandardOutput, this, &CppBuildService::readProcessOutput);
    connect(_process, &QProcess::readyReadStandardError, this, &CppBuildService::readProcessOutput);
    connect(_process, &QProcess::finished, this, &CppBuildService::handleProcessFinished);
    connect(_process, &QProcess::errorOccurred, this, &CppBuildService::handleProcessError);
}

CppBuildService::~CppBuildService() {
    kill();
    waitForFinished();
}

bool CppBuildService::startCompile(const CompileRequest& request, QString* error) {
    return startCompile(BuildEnvironment::detect(), request, error);
}

bool CppBuildService::startCompile(const BuildEnvironment& environment,
                                   const CompileRequest& request,
                                   QString* error) {
    if (isRunning()) {
        kill();
        waitForFinished();
    }
    _outputLog.clear();
    if (!prepare(environment, request, &_activePlan, error)) {
        return false;
    }
    _process->setWorkingDirectory(_activePlan.workingDirectory);
    emit compileStarted(_activePlan.compilerPath, _activePlan.arguments, _activePlan.workingDirectory);
    _process->start(_activePlan.compilerPath, _activePlan.arguments);
    return true;
}

void CppBuildService::kill() {
    if (_process) {
        _process->kill();
    }
}

void CppBuildService::waitForFinished() {
    if (_process) {
        _process->waitForFinished();
    }
}

bool CppBuildService::isRunning() const {
    return _process && _process->state() == QProcess::Running;
}

QString CppBuildService::activeLibraryPath() const {
    return _activePlan.outputPath;
}

QString CppBuildService::activeSourcePath() const {
    return _activePlan.sourcePath;
}

void CppBuildService::handleProcessFinished(int exitCode, QProcess::ExitStatus exitStatus) {
    readProcessOutput();
    emit compileFinished(exitCode, exitStatus, _outputLog);
}

void CppBuildService::handleProcessError(const QProcess::ProcessError error) {
    if (error != QProcess::FailedToStart) {
        return;
    }

    readProcessOutput();
    const QString processError = _process ? _process->errorString() : QString();
    if (!processError.isEmpty()) {
        if (!_outputLog.isEmpty() && !_outputLog.endsWith(QLatin1Char('\n'))) {
            _outputLog.append(QLatin1Char('\n'));
        }
        _outputLog.append(processError);
    }
    emit compileFinished(-1, QProcess::NormalExit, _outputLog);
}

void CppBuildService::readProcessOutput() {
    if (!_process) {
        return;
    }
    QByteArray data = _process->readAllStandardOutput();
    if (!data.isEmpty()) {
        _outputLog.append(QString::fromLocal8Bit(data));
    }
    data = _process->readAllStandardError();
    if (!data.isEmpty()) {
        _outputLog.append(QString::fromLocal8Bit(data));
    }
}
