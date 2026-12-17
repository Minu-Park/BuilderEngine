#pragma once

/**
 * @brief Detects MSVC and Windows SDK paths for clang-cl C++ builds.
 */

#include <QString>
#include <QStringList>
#include <QProcessEnvironment>

struct WindowsToolchainPaths {
    // MSVC toolchain (from VS or Build Tools via vswhere)
    QString msvcIncludeDir;   // VC/Tools/MSVC/<ver>/include
    QString msvcLibDir;       // VC/Tools/MSVC/<ver>/lib/x64

    // Windows SDK (from Windows Kits or the app-local Microsoft NuGet package)
    QString sdkUcrtIncludeDir;   // Windows Kits/10/Include/<ver>/ucrt
    QString sdkUmIncludeDir;     // Windows Kits/10/Include/<ver>/um
    QString sdkSharedIncludeDir; // Windows Kits/10/Include/<ver>/shared
    QString sdkUcrtLibDir;       // Windows Kits/10/Lib/<ver>/ucrt/x64
    QString sdkUmLibDir;         // Windows Kits/10/Lib/<ver>/um/x64

    bool hasMsvc() const;
    bool hasSdk() const;
    bool isComplete() const;

    QStringList includeDirectories() const;
    QStringList libraryDirectories() const;

    QProcessEnvironment buildEnvironment() const;

    QString diagnosticSummary() const;
};

class WindowsToolchain {
public:
    static WindowsToolchainPaths detect();

    static QString findBundledClangCl();

    static QString userFriendlyError(const WindowsToolchainPaths& paths);

private:
    static QString findVsInstallationPath();
    static QString findLatestMsvcVersion(const QString& vsPath);
    static QString findWindowsSdkRoot();
    static QString findLatestSdkVersion(const QString& sdkRoot);
    static QString findAppLocalWindowsSdkRoot();
};
