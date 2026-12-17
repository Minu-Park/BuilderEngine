#include "CodeEditor/WindowsToolchain.h"
#include "CodeEditor/ToolPaths.h"

#include <QCoreApplication>
#include <QDir>
#include <QDirIterator>
#include <QFileInfo>
#include <QProcess>
#include <QVersionNumber>

#ifdef Q_OS_WIN
#include <QSettings>
#endif

// WindowsToolchainPaths implementation

bool WindowsToolchainPaths::hasMsvc() const {
    return !msvcIncludeDir.isEmpty() && QFileInfo(msvcIncludeDir).isDir()
        && !msvcLibDir.isEmpty() && QFileInfo(msvcLibDir).isDir();
}

bool WindowsToolchainPaths::hasSdk() const {
    return !sdkUcrtIncludeDir.isEmpty() && QFileInfo(sdkUcrtIncludeDir).isDir()
        && !sdkUmIncludeDir.isEmpty() && QFileInfo(sdkUmIncludeDir).isDir()
        && !sdkSharedIncludeDir.isEmpty() && QFileInfo(sdkSharedIncludeDir).isDir()
        && !sdkUcrtLibDir.isEmpty() && QFileInfo(sdkUcrtLibDir).isDir()
        && !sdkUmLibDir.isEmpty() && QFileInfo(sdkUmLibDir).isDir();
}

bool WindowsToolchainPaths::isComplete() const {
    return hasMsvc() && hasSdk();
}

QStringList WindowsToolchainPaths::includeDirectories() const {
    QStringList dirs;
    if (!msvcIncludeDir.isEmpty()) dirs << msvcIncludeDir;
    if (!sdkUcrtIncludeDir.isEmpty()) dirs << sdkUcrtIncludeDir;
    if (!sdkUmIncludeDir.isEmpty()) dirs << sdkUmIncludeDir;
    if (!sdkSharedIncludeDir.isEmpty()) dirs << sdkSharedIncludeDir;
    return dirs;
}

QStringList WindowsToolchainPaths::libraryDirectories() const {
    QStringList dirs;
    if (!msvcLibDir.isEmpty()) dirs << msvcLibDir;
    if (!sdkUcrtLibDir.isEmpty()) dirs << sdkUcrtLibDir;
    if (!sdkUmLibDir.isEmpty()) dirs << sdkUmLibDir;
    return dirs;
}

QProcessEnvironment WindowsToolchainPaths::buildEnvironment() const {
    QProcessEnvironment env = QProcessEnvironment::systemEnvironment();

    QStringList includePaths = includeDirectories();
    if (!includePaths.isEmpty()) {
        env.insert(QStringLiteral("INCLUDE"), includePaths.join(QLatin1Char(';')));
    }

    QStringList libPaths = libraryDirectories();
    if (!libPaths.isEmpty()) {
        env.insert(QStringLiteral("LIB"), libPaths.join(QLatin1Char(';')));
    }

    return env;
}

QString WindowsToolchainPaths::diagnosticSummary() const {
    QStringList lines;
    lines << QStringLiteral("MSVC Include: %1 [%2]").arg(msvcIncludeDir, hasMsvc() ? QStringLiteral("OK") : QStringLiteral("MISSING"));
    lines << QStringLiteral("MSVC Lib:     %1").arg(msvcLibDir);
    lines << QStringLiteral("SDK ucrt:     %1 [%2]").arg(sdkUcrtIncludeDir, hasSdk() ? QStringLiteral("OK") : QStringLiteral("MISSING"));
    lines << QStringLiteral("SDK um:       %1").arg(sdkUmIncludeDir);
    lines << QStringLiteral("SDK shared:   %1").arg(sdkSharedIncludeDir);
    lines << QStringLiteral("SDK ucrt lib: %1").arg(sdkUcrtLibDir);
    lines << QStringLiteral("SDK um lib:   %1").arg(sdkUmLibDir);
    return lines.join(QLatin1Char('\n'));
}

// WindowsToolchain implementation

WindowsToolchainPaths WindowsToolchain::detect() {
    WindowsToolchainPaths paths;

#ifdef Q_OS_WIN
    // 1. Find MSVC via vswhere
    const QString vsPath = findVsInstallationPath();
    if (!vsPath.isEmpty()) {
        const QString msvcVersion = findLatestMsvcVersion(vsPath);
        if (!msvcVersion.isEmpty()) {
            const QString msvcBase = QStringLiteral("%1/VC/Tools/MSVC/%2").arg(vsPath, msvcVersion);
            paths.msvcIncludeDir = msvcBase + QStringLiteral("/include");
            paths.msvcLibDir = msvcBase + QStringLiteral("/lib/x64");
        }
    }

    // 2. Prefer a complete Windows SDK installed by the user.
    const QString sdkRoot = findWindowsSdkRoot();
    if (!sdkRoot.isEmpty()) {
        const QString sdkVersion = findLatestSdkVersion(sdkRoot);
        if (!sdkVersion.isEmpty()) {
            const QString includeBase = QStringLiteral("%1/Include/%2").arg(sdkRoot, sdkVersion);
            paths.sdkUcrtIncludeDir = includeBase + QStringLiteral("/ucrt");
            paths.sdkUmIncludeDir = includeBase + QStringLiteral("/um");
            paths.sdkSharedIncludeDir = includeBase + QStringLiteral("/shared");

            const QString libBase = QStringLiteral("%1/Lib/%2").arg(sdkRoot, sdkVersion);
            paths.sdkUcrtLibDir = libBase + QStringLiteral("/ucrt/x64");
            paths.sdkUmLibDir = libBase + QStringLiteral("/um/x64");
        }
    }

    // 3. The installer can acquire the Microsoft C++ SDK NuGet packages
    // directly. Their layout is intentionally separate from Windows Kits.
    if (!paths.hasSdk()) {
        const QString sdkPackageRoot = findAppLocalWindowsSdkRoot();
        if (!sdkPackageRoot.isEmpty()) {
            const QString includeRoot = sdkPackageRoot + QStringLiteral("/base/c/Include");
            const QString sdkVersion = findLatestSdkVersion(sdkPackageRoot + QStringLiteral("/base/c"));
            if (!sdkVersion.isEmpty()) {
                const QString includeBase = includeRoot + QLatin1Char('/') + sdkVersion;
                const QString libRoot = sdkPackageRoot + QStringLiteral("/x64/c");
                paths.sdkUcrtIncludeDir = includeBase + QStringLiteral("/ucrt");
                paths.sdkUmIncludeDir = includeBase + QStringLiteral("/um");
                paths.sdkSharedIncludeDir = includeBase + QStringLiteral("/shared");
                paths.sdkUcrtLibDir = libRoot + QStringLiteral("/ucrt/x64");
                paths.sdkUmLibDir = libRoot + QStringLiteral("/um/x64");
            }
        }
    }
#endif

    return paths;
}

QString WindowsToolchain::findBundledClangCl() {
    const auto selected = CodeEditorTools::configured().compiler;
    if (!selected.isEmpty()) return QFileInfo(selected).isExecutable() ? selected : QString{};
    const QDir appDir(QCoreApplication::applicationDirPath());
    const QStringList candidates = {
        appDir.filePath(QStringLiteral("clang-cl.exe")),
    };
    for (const QString& candidate : candidates) {
        if (QFileInfo(candidate).isExecutable()) {
            return candidate;
        }
    }
    return QString();
}

QString WindowsToolchain::userFriendlyError(const WindowsToolchainPaths& paths) {
    QStringList missing;
    if (!paths.hasMsvc()) {
        missing << QStringLiteral("MSVC C++ Build Tools (Visual Studio Installer > Individual Components > 'MSVC v143 - VS 2022 C++ x64/x86 build tools')");
    }
    if (!paths.hasSdk()) {
        missing << QStringLiteral("Windows SDK C++ headers and libraries (install a Windows 10/11 SDK)");
    }

    if (missing.isEmpty()) {
        return QString();
    }

    // The consumer knows how its installation can add these components; the module does not.
    const QString hint = CodeEditorTools::configured().toolchainInstallHint;
    return QStringLiteral(
        "C++ compilation requires the following components (free via Visual Studio Build Tools):\n\n"
        "  - %1\n\n%2")
        .arg(missing.join(QStringLiteral("\n  - ")),
             hint.isEmpty() ? QStringLiteral("Download: https://visualstudio.microsoft.com/visual-cpp-build-tools/") : hint);
}

QString WindowsToolchain::findVsInstallationPath() {
#ifdef Q_OS_WIN
    const QString vswhere = QStringLiteral("%1/Microsoft Visual Studio/Installer/vswhere.exe")
        .arg(QString::fromLocal8Bit(qgetenv("ProgramFiles(x86)")));

    if (!QFileInfo(vswhere).isExecutable()) {
        return QString();
    }

    QProcess proc;
    proc.setProgram(vswhere);
    proc.setArguments({
        QStringLiteral("-latest"),
        QStringLiteral("-products"), QStringLiteral("*"),
        QStringLiteral("-requires"), QStringLiteral("Microsoft.VisualStudio.Component.VC.Tools.x86.x64"),
        QStringLiteral("-property"), QStringLiteral("installationPath"),
        QStringLiteral("-utf8")
    });
    proc.start();
    if (!proc.waitForFinished(5000)) {
        return QString();
    }

    const QString output = QString::fromUtf8(proc.readAllStandardOutput()).trimmed();
    if (!output.isEmpty() && QFileInfo(output).isDir()) {
        return QDir::cleanPath(output);
    }
#endif
    return QString();
}

QString WindowsToolchain::findLatestMsvcVersion(const QString& vsPath) {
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

QString WindowsToolchain::findWindowsSdkRoot() {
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

QString WindowsToolchain::findLatestSdkVersion(const QString& sdkRoot) {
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

QString WindowsToolchain::findAppLocalWindowsSdkRoot() {
#ifdef Q_OS_WIN
    const auto selected = CodeEditorTools::configured().windowsSdk;
    if (selected.isEmpty()) return {};
    const QDir sdkDir(selected);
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
    return QString();
#endif
}
