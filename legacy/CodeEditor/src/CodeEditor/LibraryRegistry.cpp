#include "CodeEditor/LibraryRegistry.h"

#include <QDir>
#include <QFileInfo>
#include <QList>
#include <QSettings>

namespace {

/** @brief Opens the explicitly configured registry settings file. */
QSettings librarySettings(const QString& settingsPath) {
    return QSettings(settingsPath, QSettings::IniFormat);
}

/** @brief Checks configured directories for a matching library file. */
bool hasMatchingLibraryFile(const QStringList& directories, const QStringList& patterns) {
    for (const QString& rawPath : directories) {
        if (!QDir(rawPath.trimmed()).entryList(patterns, QDir::Files).isEmpty()) {
            return true;
        }
    }
    return false;
}

} // namespace

LibraryRegistry::LibraryRegistry()
    : QObject(nullptr) {}

LibraryRegistry* LibraryRegistry::instance() {
    static LibraryRegistry manager;
    return &manager;
}

void LibraryRegistry::initialize(const QString& settingsFilePath) {
    _settingsPath = settingsFilePath;
    loadLibraries();
}

void LibraryRegistry::loadLibraries() {
    if (_settingsPath.isEmpty()) {
        loadDefaults();
        return;
    }
    QSettings settings = librarySettings(_settingsPath);

    if (!settings.contains(QStringLiteral("CodeEditor/Libraries/List"))) {
        loadDefaults();
        return;
    }

    QStringList ids = settings.value(QStringLiteral("CodeEditor/Libraries/List")).toStringList();

    _libraries.clear();
    for (const QString& id : ids) {
        if (id.trimmed().isEmpty()) continue;

        const QString group = QStringLiteral("CodeEditor/Libraries/%1").arg(id);
        CodeEditorLibrary lib;
        lib.id = id;
        lib.displayName = settings.value(group + QStringLiteral("/DisplayName"), id).toString();
        lib.includeDir = settings.value(group + QStringLiteral("/IncludeDir")).toString();
        lib.libraryDir = settings.value(group + QStringLiteral("/LibraryDir")).toString();
        lib.runtimeDir = settings.value(group + QStringLiteral("/RuntimeDir")).toString();

        const QString libsStr = settings.value(group + QStringLiteral("/Libraries")).toString();
        lib.libraries = libsStr.split(QStringLiteral(";"), Qt::SkipEmptyParts);

        const QString headersStr = settings.value(group + QStringLiteral("/SignatureHeaders")).toString();
        lib.signatureHeaders = headersStr.split(QStringLiteral(";"), Qt::SkipEmptyParts);

        _libraries.insert(id, lib);
    }

    resolveAll();
}

void LibraryRegistry::saveLibraries() {
    if (_settingsPath.isEmpty()) {
        return;
    }
    QSettings settings = librarySettings(_settingsPath);

    settings.remove(QStringLiteral("CodeEditor/Libraries"));

    QStringList ids;
    for (auto it = _libraries.constBegin(); it != _libraries.constEnd(); ++it) {
        const CodeEditorLibrary& lib = it.value();
        ids.append(lib.id);

        const QString group = QStringLiteral("CodeEditor/Libraries/%1").arg(lib.id);
        settings.setValue(group + QStringLiteral("/DisplayName"), lib.displayName);
        settings.setValue(group + QStringLiteral("/IncludeDir"), lib.includeDir);
        settings.setValue(group + QStringLiteral("/LibraryDir"), lib.libraryDir);
        settings.setValue(group + QStringLiteral("/RuntimeDir"), lib.runtimeDir);
        settings.setValue(group + QStringLiteral("/Libraries"), lib.libraries.join(QStringLiteral(";")));
        settings.setValue(group + QStringLiteral("/SignatureHeaders"), lib.signatureHeaders.join(QStringLiteral(";")));
    }

    settings.setValue(QStringLiteral("CodeEditor/Libraries/List"), ids);
}


QList<CodeEditorLibrary> LibraryRegistry::availableLibraries() const {
    QList<CodeEditorLibrary> result;
    for (const CodeEditorLibrary& library : _libraries) {
        if (library.available) {
            result.append(library);
        }
    }
    return result;
}

QStringList LibraryRegistry::runtimeDirectories() const {
    QStringList result;
    auto appendDir = [&result](const QString& dirPath) {
        const QFileInfo info(dirPath.trimmed());
        if (!info.isDir()) {
            return;
        }
        const QString cleanPath = QDir::cleanPath(info.absoluteFilePath());
        if (!result.contains(cleanPath, Qt::CaseInsensitive)) {
            result.append(cleanPath);
        }
    };
    for (const CodeEditorLibrary& library : availableLibraries()) {
        const QStringList runtimeDirs = library.runtimeDir.split(QLatin1Char('|'), Qt::SkipEmptyParts);
        for (const QString& runtimeDir : runtimeDirs) {
            appendDir(runtimeDir);
        }
#if !defined(Q_OS_WIN)
        if (runtimeDirs.isEmpty()) {
            for (const QString& libraryDir : library.libraryDir.split(QLatin1Char('|'), Qt::SkipEmptyParts)) {
                appendDir(libraryDir);
            }
        }
#endif
    }
    return result;
}

QString LibraryRegistry::lastBrowseDirectory() const {
    if (_settingsPath.isEmpty()) {
        return {};
    }
    return librarySettings(_settingsPath).value(QStringLiteral("CodeEditor/LastBrowseDirectory")).toString();
}

void LibraryRegistry::setLastBrowseDirectory(const QString& directory) {
    if (_settingsPath.isEmpty() || directory.isEmpty()) {
        return;
    }
    QSettings settings = librarySettings(_settingsPath);
    settings.setValue(QStringLiteral("CodeEditor/LastBrowseDirectory"), QDir::cleanPath(directory));
}

void LibraryRegistry::resolveAll() {
    for (auto it = _libraries.begin(); it != _libraries.end(); ++it) {
        CodeEditorLibrary lib = resolve(it.value());
        const bool changed = (it.value().available != lib.available)
            || (it.value().includeDir != lib.includeDir)
            || (it.value().libraryDir != lib.libraryDir)
            || (it.value().runtimeDir != lib.runtimeDir)
            || (it.value().libraries != lib.libraries)
            || (it.value().signatureHeaders != lib.signatureHeaders);

        it.value() = lib;
        if (changed) {
            emit libraryChanged(it.key());
        }
    }
}

bool LibraryRegistry::isAvailable(const QString& id) const {
    return _libraries.contains(id) && _libraries.value(id).available;
}

CodeEditorLibrary LibraryRegistry::library(const QString& id) const {
    return _libraries.value(id);
}

QList<CodeEditorLibrary> LibraryRegistry::libraries() const {
    return _libraries.values();
}

QStringList LibraryRegistry::libraryIds() const {
    return _libraries.keys();
}

void LibraryRegistry::addOrUpdateLibrary(const CodeEditorLibrary& lib) {
    _libraries.insert(lib.id, lib);
    saveLibraries();
    resolveAll();
    emit librariesChanged();
}

void LibraryRegistry::removeLibrary(const QString& id) {
    if (_libraries.remove(id) > 0) {
        saveLibraries();
        resolveAll();
        emit librariesChanged();
    }
}

void LibraryRegistry::setLibraries(const QList<CodeEditorLibrary>& libs) {
    _libraries.clear();
    for (const auto& lib : libs) {
        _libraries.insert(lib.id, lib);
    }
    saveLibraries();
    resolveAll();
    emit librariesChanged();
}

void LibraryRegistry::resetToDefaults() {
    loadDefaults();
    emit librariesChanged();
}

void LibraryRegistry::loadDefaults() {
    // There are intentionally no inferred defaults. Third-party libraries are
    // a user-owned registry: a configured entry is the only authority for its
    // include, link, and runtime paths.
    _libraries.clear();

    saveLibraries();
    resolveAll();
}

CodeEditorLibrary LibraryRegistry::resolve(const CodeEditorLibrary& lib) const {
    CodeEditorLibrary resolved = lib;
    resolved.available = validateLibrary(resolved).ok;
    return resolved;
}

LibraryValidationResult LibraryRegistry::validatePaths(const CodeEditorLibrary& lib) {
    LibraryValidationResult result;

    if (lib.includeDir.trimmed().isEmpty()) {
        result.errorDetail = tr("Include directory is empty.");
        return result;
    }

    QStringList includeDirs = lib.includeDir.split(QLatin1Char('|'), Qt::SkipEmptyParts);
    if (includeDirs.isEmpty()) {
        result.errorDetail = tr("No include directories are configured.");
        return result;
    }
    bool signatureHeaderFound = lib.signatureHeaders.isEmpty();

    for (const QString& rawPath : includeDirs) {
        QString path = rawPath.trimmed();
        if (!QFileInfo(path).isDir()) {
            result.errorDetail = tr("Include directory does not exist: %1").arg(path);
            return result;
        }
        if (!lib.signatureHeaders.isEmpty()) {
            QDir dir(path);
            for (const QString& header : lib.signatureHeaders) {
                if (QFileInfo(dir.filePath(header)).exists()) {
                    signatureHeaderFound = true;
                    break;
                }
            }
        }
    }

    if (!signatureHeaderFound) {
        result.errorDetail = tr("Missing signature headers (e.g. %1) in include directories.")
                             .arg(lib.signatureHeaders.join(QStringLiteral(", ")));
        return result;
    }

    if (lib.libraryDir.trimmed().isEmpty()) {
        result.errorDetail = tr("Library directory is empty.");
        return result;
    }

    QStringList libraryDirs = lib.libraryDir.split(QLatin1Char('|'), Qt::SkipEmptyParts);
    if (libraryDirs.isEmpty()) {
        result.errorDetail = tr("No library directories are configured.");
        return result;
    }
    for (const QString& rawPath : libraryDirs) {
        QString path = rawPath.trimmed();
        if (!QFileInfo(path).isDir()) {
            result.errorDetail = tr("Library directory does not exist: %1").arg(path);
            return result;
        }
    }

    result.ok = true;
    return result;
}

LibraryValidationResult LibraryRegistry::validateLinkLibraries(const CodeEditorLibrary& lib) {
    LibraryValidationResult result;
    const QStringList libraryDirs = lib.libraryDir.split(QLatin1Char('|'), Qt::SkipEmptyParts);

    if (!lib.libraries.isEmpty()) {
        for (const QString& libName : lib.libraries) {
            // Generate name patterns depending on the OS
#if defined(Q_OS_WIN)
            const QString linkLibraryName = libName.endsWith(QStringLiteral(".lib"), Qt::CaseInsensitive)
                ? libName
                : libName + QStringLiteral("*.lib");
            QStringList patterns = {
                linkLibraryName,
                QStringLiteral("lib") + linkLibraryName
            };
#elif defined(Q_OS_MACOS)
            QStringList patterns = {
                QStringLiteral("lib") + libName + QStringLiteral("*.dylib"),
                QStringLiteral("lib") + libName + QStringLiteral("*.a")
            };
#else // Linux
            QStringList patterns = {
                QStringLiteral("lib") + libName + QStringLiteral("*.so"),
                QStringLiteral("lib") + libName + QStringLiteral("*.a")
            };
#endif

            if (!hasMatchingLibraryFile(libraryDirs, patterns)) {
                result.errorDetail = tr("Library binary for '%1' not found in library directories.")
                                     .arg(libName);
                return result;
            }
        }
    }

    result.ok = true;
    return result;
}

LibraryValidationResult LibraryRegistry::validateRuntimeLibraries(const CodeEditorLibrary& lib) {
    LibraryValidationResult result;

#ifdef Q_OS_WIN
    if (lib.runtimeDir.trimmed().isEmpty()) {
        result.errorDetail = tr("Runtime directory is empty.");
        return result;
    }

    const QStringList runtimeDirs = lib.runtimeDir.split(QLatin1Char('|'), Qt::SkipEmptyParts);
    if (runtimeDirs.isEmpty()) {
        result.errorDetail = tr("No runtime directories are configured.");
        return result;
    }
    for (const QString& rawPath : runtimeDirs) {
        const QString path = rawPath.trimmed();
        if (!QFileInfo(path).isDir()) {
            result.errorDetail = tr("Runtime directory does not exist: %1").arg(path);
            return result;
        }
    }

    if (!lib.libraries.isEmpty()) {
        for (const QString& libName : lib.libraries) {
            QString runtimeLibraryName = libName;
            if (runtimeLibraryName.endsWith(QStringLiteral(".lib"), Qt::CaseInsensitive)) {
                runtimeLibraryName.chop(4);
            }
            const QStringList patterns = {
                runtimeLibraryName + QStringLiteral("*.dll"),
                QStringLiteral("lib") + runtimeLibraryName + QStringLiteral("*.dll")
            };

            if (!hasMatchingLibraryFile(runtimeDirs, patterns)) {
                result.errorDetail = tr("Runtime binary for '%1' not found in the specified runtime directories.")
                                      .arg(libName);
                return result;
            }
        }
    }
#endif

    result.ok = true;
    return result;
}

LibraryValidationResult LibraryRegistry::validateLibrary(const CodeEditorLibrary& lib) {
    for (const auto validator : {validatePaths, validateLinkLibraries, validateRuntimeLibraries}) {
        const LibraryValidationResult result = validator(lib);
        if (!result.ok) {
            return result;
        }
    }
    return LibraryValidationResult{true, {}};
}
