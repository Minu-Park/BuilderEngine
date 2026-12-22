// Library registry implementation, moved from the legacy CodeEditor
// LibraryRegistry (see docs/provenance.md). The Qt Core logic (QSettings INI
// persistence, QDir/QFileInfo validation) is kept; the process-wide singleton
// and QObject signals are replaced by host ownership, a change handler and a
// revision counter. Persistence uses the BuilderEngine INI keys; the legacy
// CodeEditor keys are neither read nor migrated.

#include "builder/engine/toolchain.hpp"
#include "process_internal.hpp"

#include <QDir>
#include <QFileInfo>
#include <QSettings>
#include <QStringList>

#include <algorithm>
#include <map>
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

QSettings librarySettings(const QString& settingsPath) {
    return QSettings(settingsPath, QSettings::IniFormat);
}

QString joinSemicolon(const std::vector<std::string>& values) {
    QStringList list;
    for (const std::string& value : values) {
        list.append(toQt(value));
    }
    return list.join(QStringLiteral(";"));
}

QStringList splitPipe(const std::string& paths) {
    return toQt(paths).split(QLatin1Char('|'), Qt::SkipEmptyParts);
}

bool hasMatchingLibraryFile(const QStringList& directories, const QStringList& patterns) {
    for (const QString& rawPath : directories) {
        if (!QDir(rawPath.trimmed()).entryList(patterns, QDir::Files).isEmpty()) {
            return true;
        }
    }
    return false;
}

// Exact file-name check (no entryList patterns), so characters in a
// library name are never treated as wildcards. QFileInfo::isFile
// follows symlinks, so a symlinked library counts as the file.
bool hasExactLibraryFile(const QStringList& directories, const QStringList& fileNames) {
    for (const QString& rawPath : directories) {
        const QDir dir(rawPath.trimmed());
        for (const QString& fileName : fileNames) {
            if (QFileInfo(dir.filePath(fileName)).isFile()) {
                return true;
            }
        }
    }
    return false;
}

bool sameContent(const Library& a, const Library& b) {
    return a.id == b.id && a.displayName == b.displayName && a.includeDir == b.includeDir
        && a.libraryDir == b.libraryDir && a.runtimeDir == b.runtimeDir
        && a.libraries == b.libraries && a.signatureHeaders == b.signatureHeaders;
}

bool sameEntry(const Library& a, const Library& b) {
    return sameContent(a, b) && a.available == b.available;
}

using LibraryMap = std::map<std::string, Library>;

bool sameMap(const LibraryMap& a, const LibraryMap& b) {
    if (a.size() != b.size()) {
        return false;
    }
    for (const auto& [id, library] : a) {
        const auto it = b.find(id);
        if (it == b.end() || !sameEntry(library, it->second)) {
            return false;
        }
    }
    return true;
}

// Ids whose content or availability differs between the two maps, in id order.
std::vector<std::string> changedIds(const LibraryMap& before, const LibraryMap& after) {
    std::vector<std::string> result;
    for (const auto& [id, library] : before) {
        const auto it = after.find(id);
        if (it == after.end() || !sameEntry(library, it->second)) {
            result.push_back(id);
        }
    }
    for (const auto& [id, library] : after) {
        (void)library;
        if (before.find(id) == before.end()) {
            result.push_back(id);
        }
    }
    std::sort(result.begin(), result.end());
    return result;
}

Library resolveEntry(const Library& lib) {
    Library resolved = lib;
    resolved.available = validateLibrary(resolved).ok;
    return resolved;
}

void resolveAllEntries(LibraryMap& libraries) {
    for (auto& [id, library] : libraries) {
        (void)id;
        library = resolveEntry(library);
    }
}

// Persists the entries under the BuilderEngine INI keys. Returns why it
// failed, or an empty string.
std::string writeSettings(const std::string& settingsPath, const LibraryMap& libraries) {
    if (settingsPath.empty()) {
        return {};
    }
    QSettings settings = librarySettings(toQt(settingsPath));
    settings.remove(QStringLiteral("BuilderEngine/Libraries"));

    QStringList ids;
    for (const auto& [id, library] : libraries) {
        ids.append(toQt(id));
        const QString group = QStringLiteral("BuilderEngine/Libraries/%1").arg(toQt(id));
        settings.setValue(group + QStringLiteral("/DisplayName"), toQt(library.displayName));
        settings.setValue(group + QStringLiteral("/IncludeDir"), toQt(library.includeDir));
        settings.setValue(group + QStringLiteral("/LibraryDir"), toQt(library.libraryDir));
        settings.setValue(group + QStringLiteral("/RuntimeDir"), toQt(library.runtimeDir));
        settings.setValue(group + QStringLiteral("/Libraries"), joinSemicolon(library.libraries));
        settings.setValue(group + QStringLiteral("/SignatureHeaders"),
                          joinSemicolon(library.signatureHeaders));
    }

    settings.setValue(QStringLiteral("BuilderEngine/Libraries/List"), ids);
    settings.sync();
    switch (settings.status()) {
    case QSettings::NoError:
        return {};
    case QSettings::AccessError:
        return "The library settings could not be written: " + settingsPath;
    case QSettings::FormatError:
        break;
    }
    return "The library settings file is malformed: " + settingsPath;
}

void notify(const LibraryRegistry::ChangeHandler& handler, const std::vector<std::string>& ids) {
    if (handler) {
        handler(ids);
    }
}

} // namespace

// --- Validation (moved from the legacy LibraryRegistry statics) -----------

LibraryValidation validateLibraryPaths(const Library& library) {
    LibraryValidation result;

    if (toQt(library.includeDir).trimmed().isEmpty()) {
        result.errorDetail = "Include directory is empty.";
        return result;
    }

    const QStringList includeDirs = splitPipe(library.includeDir);
    if (includeDirs.isEmpty()) {
        result.errorDetail = "No include directories are configured.";
        return result;
    }
    bool signatureHeaderFound = library.signatureHeaders.empty();

    for (const QString& rawPath : includeDirs) {
        const QString path = rawPath.trimmed();
        if (!QFileInfo(path).isDir()) {
            result.errorDetail = toStd(QStringLiteral("Include directory does not exist: %1").arg(path));
            return result;
        }
        if (!library.signatureHeaders.empty()) {
            const QDir dir(path);
            for (const std::string& header : library.signatureHeaders) {
                if (QFileInfo(dir.filePath(toQt(header))).exists()) {
                    signatureHeaderFound = true;
                    break;
                }
            }
        }
    }

    if (!signatureHeaderFound) {
        QStringList headers;
        for (const std::string& header : library.signatureHeaders) {
            headers.append(toQt(header));
        }
        result.errorDetail = toStd(QStringLiteral("Missing signature headers (e.g. %1) in include directories.")
                                       .arg(headers.join(QStringLiteral(", "))));
        return result;
    }

    // A header-only entry (no link libraries) needs no library directory,
    // but a configured one must still exist (checked below).
    if (library.libraries.empty() && toQt(library.libraryDir).trimmed().isEmpty()) {
        result.ok = true;
        return result;
    }

    if (toQt(library.libraryDir).trimmed().isEmpty()) {
        result.errorDetail = "Library directory is empty.";
        return result;
    }

    const QStringList libraryDirs = splitPipe(library.libraryDir);
    if (libraryDirs.isEmpty()) {
        result.errorDetail = "No library directories are configured.";
        return result;
    }
    for (const QString& rawPath : libraryDirs) {
        const QString path = rawPath.trimmed();
        if (!QFileInfo(path).isDir()) {
            result.errorDetail = toStd(QStringLiteral("Library directory does not exist: %1").arg(path));
            return result;
        }
    }

    result.ok = true;
    return result;
}

LibraryValidation validateLinkLibraries(const Library& library) {
    LibraryValidation result;
    const QStringList libraryDirs = splitPipe(library.libraryDir);

    for (const std::string& libNameStd : library.libraries) {
        const QString libName = toQt(detail::normalizedLinkLibraryName(libNameStd));
        // Accept exactly the files the linker would find for this name:
        // the same names the build passes to the linker ("-l<name>" on
        // POSIX, "<name>.lib" on Windows). A "lib<name>.lib" file cannot
        // satisfy "<name>" on Windows, because the build never passes
        // that file name to the linker.
#if defined(Q_OS_WIN)
        const QStringList candidates = {
            libName.endsWith(QStringLiteral(".lib"), Qt::CaseInsensitive)
                ? libName
                : libName + QStringLiteral(".lib")
        };
#elif defined(Q_OS_MACOS)
        const QStringList candidates = {
            QStringLiteral("lib") + libName + QStringLiteral(".dylib"),
            QStringLiteral("lib") + libName + QStringLiteral(".tbd"),
            QStringLiteral("lib") + libName + QStringLiteral(".a")
        };
#else // Linux
        const QStringList candidates = {
            QStringLiteral("lib") + libName + QStringLiteral(".so"),
            QStringLiteral("lib") + libName + QStringLiteral(".a")
        };
#endif

        if (!hasExactLibraryFile(libraryDirs, candidates)) {
            result.errorDetail = toStd(QStringLiteral("Library binary for '%1' not found in library directories.")
                                           .arg(libName));
            return result;
        }
    }

    result.ok = true;
    return result;
}

LibraryValidation validateRuntimeLibraries(const Library& library) {
    LibraryValidation result;

#ifdef Q_OS_WIN
    // A header-only entry (no link libraries) needs no runtime
    // directory, but a configured one must still exist (checked below).
    if (library.libraries.empty() && toQt(library.runtimeDir).trimmed().isEmpty()) {
        result.ok = true;
        return result;
    }

    if (toQt(library.runtimeDir).trimmed().isEmpty()) {
        result.errorDetail = "Runtime directory is empty.";
        return result;
    }

    const QStringList runtimeDirs = splitPipe(library.runtimeDir);
    if (runtimeDirs.isEmpty()) {
        result.errorDetail = "No runtime directories are configured.";
        return result;
    }
    for (const QString& rawPath : runtimeDirs) {
        const QString path = rawPath.trimmed();
        if (!QFileInfo(path).isDir()) {
            result.errorDetail = toStd(QStringLiteral("Runtime directory does not exist: %1").arg(path));
            return result;
        }
    }

    for (const std::string& libNameStd : library.libraries) {
        QString runtimeLibraryName = toQt(detail::normalizedLinkLibraryName(libNameStd));
        if (runtimeLibraryName.endsWith(QStringLiteral(".lib"), Qt::CaseInsensitive)) {
            runtimeLibraryName.chop(4);
        }
        // Unlike link libraries, runtime DLL names often carry a version
        // suffix, so the wildcard stays here.
        const QStringList patterns = {
            runtimeLibraryName + QStringLiteral("*.dll"),
            QStringLiteral("lib") + runtimeLibraryName + QStringLiteral("*.dll")
        };

        if (!hasMatchingLibraryFile(runtimeDirs, patterns)) {
            result.errorDetail = toStd(QStringLiteral("Runtime binary for '%1' not found in the specified runtime directories.")
                                           .arg(toQt(libNameStd)));
            return result;
        }
    }
#endif

    result.ok = true;
    return result;
}

LibraryValidation validateLibrary(const Library& library) {
    for (auto validator : {&validateLibraryPaths, &validateLinkLibraries, &validateRuntimeLibraries}) {
        const LibraryValidation result = validator(library);
        if (!result.ok) {
            return result;
        }
    }
    return LibraryValidation{true, {}};
}

// --- LibraryRegistry --------------------------------------------------------

struct LibraryRegistry::Impl {
    std::string settingsPath;
    LibraryMap libraries; // ordered by id
    std::uint64_t revision = 0;
    std::string saveError;
    ChangeHandler handler;
};

LibraryRegistry::LibraryRegistry(std::string settingsFilePath)
    : impl_(std::make_unique<Impl>()) {
    impl_->settingsPath = std::move(settingsFilePath);
    load();
    // The constructor load establishes the baseline: it does not count as a
    // change (revision stays 0, no handler could be registered yet).
    impl_->revision = 0;
}

LibraryRegistry::~LibraryRegistry() = default;

const std::string& LibraryRegistry::settingsFilePath() const noexcept {
    return impl_->settingsPath;
}

void LibraryRegistry::load() {
    if (impl_->settingsPath.empty()) {
        // Legacy initialize({}) cleared the in-memory registry.
        LibraryMap empty;
        if (!sameMap(impl_->libraries, empty)) {
            impl_->libraries = std::move(empty);
            ++impl_->revision;
            notify(impl_->handler, {});
        }
        return;
    }

    QSettings settings = librarySettings(toQt(impl_->settingsPath));
    if (!settings.contains(QStringLiteral("BuilderEngine/Libraries/List"))) {
        // No inferred defaults, and the empty registry is persisted so the
        // canonical List key exists from now on.
        const bool changed = !impl_->libraries.empty();
        impl_->libraries.clear();
        save();
        if (changed) {
            ++impl_->revision;
            notify(impl_->handler, {});
        }
        return;
    }

    const QStringList ids = settings.value(QStringLiteral("BuilderEngine/Libraries/List")).toStringList();
    LibraryMap loaded;
    for (const QString& id : ids) {
        if (id.trimmed().isEmpty()) {
            continue;
        }
        const QString group = QStringLiteral("BuilderEngine/Libraries/%1").arg(id);
        Library lib;
        lib.id = toStd(id);
        lib.displayName = toStd(settings.value(group + QStringLiteral("/DisplayName"), id).toString());
        lib.includeDir = toStd(settings.value(group + QStringLiteral("/IncludeDir")).toString());
        lib.libraryDir = toStd(settings.value(group + QStringLiteral("/LibraryDir")).toString());
        lib.runtimeDir = toStd(settings.value(group + QStringLiteral("/RuntimeDir")).toString());
        for (const QString& name : settings.value(group + QStringLiteral("/Libraries")).toString()
                                       .split(QStringLiteral(";"), Qt::SkipEmptyParts)) {
            lib.libraries.push_back(toStd(name));
        }
        for (const QString& header : settings.value(group + QStringLiteral("/SignatureHeaders")).toString()
                                             .split(QStringLiteral(";"), Qt::SkipEmptyParts)) {
            lib.signatureHeaders.push_back(toStd(header));
        }
        loaded[lib.id] = lib;
    }
    resolveAllEntries(loaded);

    if (!sameMap(impl_->libraries, loaded)) {
        impl_->libraries = std::move(loaded);
        ++impl_->revision;
        notify(impl_->handler, {});
    }
}

void LibraryRegistry::save() {
    impl_->saveError = writeSettings(impl_->settingsPath, impl_->libraries);
}

const std::string& LibraryRegistry::saveError() const noexcept {
    return impl_->saveError;
}

void LibraryRegistry::resolveAll() {
    LibraryMap resolved = impl_->libraries;
    resolveAllEntries(resolved);
    std::vector<std::string> changed = changedIds(impl_->libraries, resolved);
    if (changed.empty()) {
        return;
    }
    impl_->libraries = std::move(resolved);
    ++impl_->revision;
    notify(impl_->handler, changed);
}

bool LibraryRegistry::isAvailable(const std::string& id) const {
    const auto it = impl_->libraries.find(id);
    return it != impl_->libraries.end() && it->second.available;
}

std::optional<Library> LibraryRegistry::library(const std::string& id) const {
    const auto it = impl_->libraries.find(id);
    if (it == impl_->libraries.end()) {
        return std::nullopt;
    }
    return it->second;
}

std::vector<Library> LibraryRegistry::libraries() const {
    std::vector<Library> result;
    result.reserve(impl_->libraries.size());
    for (const auto& [id, library] : impl_->libraries) {
        (void)id;
        result.push_back(library);
    }
    return result;
}

std::vector<Library> LibraryRegistry::availableLibraries() const {
    std::vector<Library> result;
    for (const auto& [id, library] : impl_->libraries) {
        (void)id;
        if (library.available) {
            result.push_back(library);
        }
    }
    return result;
}

std::vector<std::string> LibraryRegistry::libraryIds() const {
    std::vector<std::string> result;
    result.reserve(impl_->libraries.size());
    for (const auto& [id, library] : impl_->libraries) {
        (void)library;
        result.push_back(id);
    }
    return result;
}

std::vector<std::string> LibraryRegistry::runtimeDirectories() const {
    std::vector<std::string> result;
    QStringList seen;
    auto appendDir = [&result, &seen](const QString& dirPath) {
        const QFileInfo info(dirPath.trimmed());
        if (!info.isDir()) {
            return;
        }
        const QString cleanPath = QDir::cleanPath(info.absoluteFilePath());
        if (!seen.contains(cleanPath, Qt::CaseInsensitive)) {
            seen.append(cleanPath);
            result.push_back(toStd(cleanPath));
        }
    };
    for (const Library& library : availableLibraries()) {
        const QStringList runtimeDirs = splitPipe(library.runtimeDir);
        for (const QString& runtimeDir : runtimeDirs) {
            appendDir(runtimeDir);
        }
#if !defined(Q_OS_WIN)
        if (runtimeDirs.isEmpty()) {
            for (const QString& libraryDir : splitPipe(library.libraryDir)) {
                appendDir(libraryDir);
            }
        }
#endif
    }
    return result;
}

void LibraryRegistry::addOrUpdate(const Library& library) {
    LibraryMap next = impl_->libraries;
    next[library.id] = library;
    resolveAllEntries(next);
    std::vector<std::string> changed = changedIds(impl_->libraries, next);
    if (changed.empty()) {
        return;
    }
    impl_->libraries = std::move(next);
    save();
    ++impl_->revision;
    notify(impl_->handler, changed);
}

void LibraryRegistry::remove(const std::string& id) {
    if (impl_->libraries.find(id) == impl_->libraries.end()) {
        return;
    }
    LibraryMap next = impl_->libraries;
    next.erase(id);
    resolveAllEntries(next);
    std::vector<std::string> changed = changedIds(impl_->libraries, next);
    impl_->libraries = std::move(next);
    save();
    ++impl_->revision;
    notify(impl_->handler, changed);
}

void LibraryRegistry::setLibraries(const std::vector<Library>& libraries) {
    LibraryMap next;
    for (const Library& library : libraries) {
        next[library.id] = library; // later duplicates win
    }
    resolveAllEntries(next);
    if (sameMap(impl_->libraries, next)) {
        return;
    }
    impl_->libraries = std::move(next);
    save();
    ++impl_->revision;
    notify(impl_->handler, {}); // whole-registry replacement
}

void LibraryRegistry::clear() {
    setLibraries({});
}

std::string LibraryRegistry::lastBrowseDirectory() const {
    if (impl_->settingsPath.empty()) {
        return {};
    }
    return toStd(librarySettings(toQt(impl_->settingsPath))
                     .value(QStringLiteral("BuilderEngine/LastBrowseDirectory"))
                     .toString());
}

void LibraryRegistry::setLastBrowseDirectory(const std::string& directory) {
    if (impl_->settingsPath.empty() || directory.empty()) {
        return;
    }
    QSettings settings = librarySettings(toQt(impl_->settingsPath));
    settings.setValue(QStringLiteral("BuilderEngine/LastBrowseDirectory"),
                      QDir::cleanPath(toQt(directory)));
    settings.sync();
    // Not an entry change: revision and the change handler are unaffected.
}

std::uint64_t LibraryRegistry::revision() const noexcept {
    return impl_->revision;
}

void LibraryRegistry::setChangeHandler(ChangeHandler handler) {
    impl_->handler = std::move(handler);
}

} // namespace builder::engine
