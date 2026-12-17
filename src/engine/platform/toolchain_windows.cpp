// Windows MSVC + Windows SDK detection, moved from the legacy CodeEditor
// WindowsToolchain (see docs/provenance.md). vswhere / registry / Windows Kits
// discovery is kept; the host's tool choices arrive through ToolPaths instead
// of QCoreApplication dynamic properties, and the vswhere probe runs through
// runProcess instead of an owned QProcess. Off Windows, detection returns an
// empty toolchain.

#include "builder/engine/toolchain.hpp"

#include <QDir>
#include <QFileInfo>
#include <QVersionNumber>

#ifdef Q_OS_WIN
#include <QSettings>
#endif

#include <chrono>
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

QString findVsInstallationPath() {
#ifdef Q_OS_WIN
    const QString vswhere = QStringLiteral("%1/Microsoft Visual Studio/Installer/vswhere.exe")
                                .arg(QString::fromLocal8Bit(qgetenv("ProgramFiles(x86)")));
    if (!QFileInfo(vswhere).isExecutable()) {
        return QString();
    }

    ProcessSpec spec;
    spec.program = toStd(vswhere);
    spec.arguments = {"-latest",
                      "-products", "*",
                      "-requires", "Microsoft.VisualStudio.Component.VC.Tools.x86.x64",
                      "-property", "installationPath",
                      "-utf8"};
    spec.timeout = std::chrono::milliseconds(5000);
    const ProcessResult result = runProcess(spec);
    if (result.status != ProcessStatus::Exited || result.exitCode != 0) {
        return QString();
    }

    const QString output = QString::fromUtf8(result.standardOutput.c_str(),
                                              static_cast<qsizetype>(result.standardOutput.size()))
                               .trimmed();
    if (!output.isEmpty() && QFileInfo(output).isDir()) {
        return QDir::cleanPath(output);
    }
#endif
    return QString();
}

QString findLatestMsvcVersion(const QString& vsPath) {
    const QDir msvcDir(vsPath + QStringLiteral("/VC/Tools/MSVC"));
    if (!msvcDir.exists()) {
        return QString();
    }

    QVersionNumber latest;
    QString latestName;

    const QStringList entries = msvcDir.entryList(QDir::Dirs | QDir::NoDotAndDotDot);
    for (const QString& entry : entries) {
        const QVersionNumber ver = QVersionNumber::fromString(entry);
        if (!ver.isNull() && ver > latest) {
            latest = ver;
            latestName = entry;
        }
    }
    return latestName;
}

QString findWindowsSdkRoot() {
#ifdef Q_OS_WIN
    QSettings reg(QStringLiteral("HKEY_LOCAL_MACHINE\\SOFTWARE\\Microsoft\\Windows Kits\\Installed Roots"),
                  QSettings::NativeFormat);
    const QString root = reg.value(QStringLiteral("KitsRoot10")).toString();
    if (!root.isEmpty() && QFileInfo(root).isDir()) {
        return QDir::cleanPath(root);
    }

    // Fallback to common paths
    const QStringList candidates = {
        QStringLiteral("C:/Program Files (x86)/Windows Kits/10"),
        QStringLiteral("C:/Program Files/Windows Kits/10")
    };
    for (const QString& candidate : candidates) {
        if (QFileInfo(candidate).isDir()) {
            return candidate;
        }
    }
#endif
    return QString();
}

QString findLatestSdkVersion(const QString& sdkRoot) {
    const QDir includeDir(sdkRoot + QStringLiteral("/Include"));
    if (!includeDir.exists()) {
        return QString();
    }

    QVersionNumber latest;
    QString latestName;

    const QStringList entries = includeDir.entryList(QDir::Dirs | QDir::NoDotAndDotDot);
    for (const QString& entry : entries) {
        if (!entry.startsWith(QStringLiteral("10."))) {
            continue;
        }
        // Verify this version actually has ucrt
        const QString ucrtDir = includeDir.filePath(entry + QStringLiteral("/ucrt"));
        if (!QFileInfo(ucrtDir).isDir()) {
            continue;
        }
        const QVersionNumber ver = QVersionNumber::fromString(entry);
        if (!ver.isNull() && ver > latest) {
            latest = ver;
            latestName = entry;
        }
    }
    return latestName;
}

// The host may point windowsSdk at a directory of installer-acquired Microsoft
// C++ SDK NuGet packages (each version directory holding base/c and x64/c).
// This replaces the legacy application-local lookup that read a dynamic
// property; no application-directory probing remains.
QString findAppLocalWindowsSdkRoot(const std::string& windowsSdk) {
#ifdef Q_OS_WIN
    if (windowsSdk.empty()) {
        return QString();
    }
    const QDir sdkDir(toQt(windowsSdk));
    if (!sdkDir.exists()) {
        return QString();
    }

    QVersionNumber latest;
    QString latestName;
    const QStringList entries = sdkDir.entryList(QDir::Dirs | QDir::NoDotAndDotDot);
    for (const QString& entry : entries) {
        const QVersionNumber version = QVersionNumber::fromString(entry);
        const QString packageRoot = sdkDir.filePath(entry);
        if (!version.isNull() && version > latest
            && QFileInfo(packageRoot + QStringLiteral("/base/c/Include")).isDir()
            && QFileInfo(packageRoot + QStringLiteral("/x64/c")).isDir()) {
            latest = version;
            latestName = entry;
        }
    }
    return latestName.isEmpty() ? QString() : sdkDir.filePath(latestName);
#else
    (void)windowsSdk;
    return QString();
#endif
}

} // namespace

bool WindowsToolchain::hasMsvc() const {
    return !msvcIncludeDir.empty() && QFileInfo(toQt(msvcIncludeDir)).isDir()
        && !msvcLibDir.empty() && QFileInfo(toQt(msvcLibDir)).isDir();
}

bool WindowsToolchain::hasSdk() const {
    return !sdkUcrtIncludeDir.empty() && QFileInfo(toQt(sdkUcrtIncludeDir)).isDir()
        && !sdkUmIncludeDir.empty() && QFileInfo(toQt(sdkUmIncludeDir)).isDir()
        && !sdkSharedIncludeDir.empty() && QFileInfo(toQt(sdkSharedIncludeDir)).isDir()
        && !sdkUcrtLibDir.empty() && QFileInfo(toQt(sdkUcrtLibDir)).isDir()
        && !sdkUmLibDir.empty() && QFileInfo(toQt(sdkUmLibDir)).isDir();
}

bool WindowsToolchain::isComplete() const {
    return hasMsvc() && hasSdk();
}

std::vector<std::string> WindowsToolchain::includeDirectories() const {
    std::vector<std::string> dirs;
    if (!msvcIncludeDir.empty()) dirs.push_back(msvcIncludeDir);
    if (!sdkUcrtIncludeDir.empty()) dirs.push_back(sdkUcrtIncludeDir);
    if (!sdkUmIncludeDir.empty()) dirs.push_back(sdkUmIncludeDir);
    if (!sdkSharedIncludeDir.empty()) dirs.push_back(sdkSharedIncludeDir);
    return dirs;
}

std::vector<std::string> WindowsToolchain::libraryDirectories() const {
    std::vector<std::string> dirs;
    if (!msvcLibDir.empty()) dirs.push_back(msvcLibDir);
    if (!sdkUcrtLibDir.empty()) dirs.push_back(sdkUcrtLibDir);
    if (!sdkUmLibDir.empty()) dirs.push_back(sdkUmLibDir);
    return dirs;
}

std::vector<std::pair<std::string, std::string>> WindowsToolchain::environment() const {
    std::vector<std::pair<std::string, std::string>> result;

    const std::vector<std::string> includePaths = includeDirectories();
    if (!includePaths.empty()) {
        std::string joined = includePaths.front();
        for (std::size_t i = 1; i < includePaths.size(); ++i) {
            joined += ';';
            joined += includePaths[i];
        }
        result.emplace_back("INCLUDE", std::move(joined));
    }

    const std::vector<std::string> libPaths = libraryDirectories();
    if (!libPaths.empty()) {
        std::string joined = libPaths.front();
        for (std::size_t i = 1; i < libPaths.size(); ++i) {
            joined += ';';
            joined += libPaths[i];
        }
        result.emplace_back("LIB", std::move(joined));
    }

    return result;
}

std::string WindowsToolchain::diagnosticSummary() const {
    const QStringList lines = {
        QStringLiteral("MSVC Include: %1 [%2]").arg(toQt(msvcIncludeDir), hasMsvc() ? QStringLiteral("OK") : QStringLiteral("MISSING")),
        QStringLiteral("MSVC Lib:     %1").arg(toQt(msvcLibDir)),
        QStringLiteral("SDK ucrt:     %1 [%2]").arg(toQt(sdkUcrtIncludeDir), hasSdk() ? QStringLiteral("OK") : QStringLiteral("MISSING")),
        QStringLiteral("SDK um:       %1").arg(toQt(sdkUmIncludeDir)),
        QStringLiteral("SDK shared:   %1").arg(toQt(sdkSharedIncludeDir)),
        QStringLiteral("SDK ucrt lib: %1").arg(toQt(sdkUcrtLibDir)),
        QStringLiteral("SDK um lib:   %1").arg(toQt(sdkUmLibDir)),
    };
    return toStd(lines.join(QLatin1Char('\n')));
}

WindowsToolchain detectWindowsToolchain(const ToolPaths& tools) {
    WindowsToolchain paths;

#ifdef Q_OS_WIN
    // 1. Find MSVC via vswhere
    const QString vsPath = findVsInstallationPath();
    if (!vsPath.isEmpty()) {
        const QString msvcVersion = findLatestMsvcVersion(vsPath);
        if (!msvcVersion.isEmpty()) {
            const QString msvcBase = QStringLiteral("%1/VC/Tools/MSVC/%2").arg(vsPath, msvcVersion);
            paths.msvcIncludeDir = toStd(msvcBase + QStringLiteral("/include"));
            paths.msvcLibDir = toStd(msvcBase + QStringLiteral("/lib/x64"));
        }
    }

    // 2. Prefer a complete Windows SDK installed by the user.
    const QString sdkRoot = findWindowsSdkRoot();
    if (!sdkRoot.isEmpty()) {
        const QString sdkVersion = findLatestSdkVersion(sdkRoot);
        if (!sdkVersion.isEmpty()) {
            const QString includeBase = QStringLiteral("%1/Include/%2").arg(sdkRoot, sdkVersion);
            paths.sdkUcrtIncludeDir = toStd(includeBase + QStringLiteral("/ucrt"));
            paths.sdkUmIncludeDir = toStd(includeBase + QStringLiteral("/um"));
            paths.sdkSharedIncludeDir = toStd(includeBase + QStringLiteral("/shared"));

            const QString libBase = QStringLiteral("%1/Lib/%2").arg(sdkRoot, sdkVersion);
            paths.sdkUcrtLibDir = toStd(libBase + QStringLiteral("/ucrt/x64"));
            paths.sdkUmLibDir = toStd(libBase + QStringLiteral("/um/x64"));
        }
    }

    // 3. The host can point windowsSdk at Microsoft C++ SDK NuGet packages
    // acquired directly. Their layout is intentionally separate from Windows
    // Kits, and is only consulted when no complete SDK was found above.
    if (!paths.hasSdk()) {
        const QString sdkPackageRoot = findAppLocalWindowsSdkRoot(tools.windowsSdk);
        if (!sdkPackageRoot.isEmpty()) {
            const QString includeRoot = sdkPackageRoot + QStringLiteral("/base/c/Include");
            const QString sdkVersion = findLatestSdkVersion(sdkPackageRoot + QStringLiteral("/base/c"));
            if (!sdkVersion.isEmpty()) {
                const QString includeBase = includeRoot + QLatin1Char('/') + sdkVersion;
                const QString libRoot = sdkPackageRoot + QStringLiteral("/x64/c");
                paths.sdkUcrtIncludeDir = toStd(includeBase + QStringLiteral("/ucrt"));
                paths.sdkUmIncludeDir = toStd(includeBase + QStringLiteral("/um"));
                paths.sdkSharedIncludeDir = toStd(includeBase + QStringLiteral("/shared"));
                paths.sdkUcrtLibDir = toStd(libRoot + QStringLiteral("/ucrt/x64"));
                paths.sdkUmLibDir = toStd(libRoot + QStringLiteral("/um/x64"));
            }
        }
    }
#else
    (void)tools;
#endif

    return paths;
}

std::string windowsToolchainError(const WindowsToolchain& toolchain, const ToolPaths& tools) {
    QStringList missing;
    if (!toolchain.hasMsvc()) {
        missing << QStringLiteral("MSVC C++ Build Tools (Visual Studio Installer > Individual Components > 'MSVC v143 - VS 2022 C++ x64/x86 build tools')");
    }
    if (!toolchain.hasSdk()) {
        missing << QStringLiteral("Windows SDK C++ headers and libraries (install a Windows 10/11 SDK)");
    }

    if (missing.isEmpty()) {
        return {};
    }

    // The host knows how its installation can add these components; the engine
    // does not. The hint replaces the default download guidance wholesale.
    const QString hint = toQt(tools.toolchainInstallHint);
    return toStd(QStringLiteral(
                     "C++ compilation requires the following components (free via Visual Studio Build Tools):\n\n"
                     "  - %1\n\n%2")
                     .arg(missing.join(QStringLiteral("\n  - ")),
                          hint.isEmpty() ? QStringLiteral("Download: https://visualstudio.microsoft.com/visual-cpp-build-tools/") : hint));
}

} // namespace builder::engine
