#pragma once

#include <QMap>
#include <QObject>
#include <QString>
#include <QStringList>

/** @brief Reports whether one configured library satisfies the active platform contract. */
struct LibraryValidationResult {
    bool ok = false;
    QString errorDetail;
};

/**
 * @brief One consumer-configured compile/runtime library entry.
 * @note Paths are explicit. The registry never probes system locations.
 */
struct CodeEditorLibrary {
    QString id;
    QString displayName;
    QString includeDir;
    QString libraryDir;
    QString runtimeDir;
    QStringList libraries;
    QStringList signatureHeaders;
    bool available = false;
};

/**
 * @brief Owns the editor's include/link/runtime library registry.
 * @note Persistence uses a host-provided INI path. Entries are ordinary configured
 *       libraries; consumers may derive optional capabilities from their contents.
 * @warning The singleton is not internally synchronized; access it only from its QObject thread.
 */
class LibraryRegistry : public QObject {
    Q_OBJECT
public:
    /**
     * @brief Returns the process-wide registry instance.
     * @return Non-owning pointer valid until process teardown.
     * @note The first call establishes the singleton's QObject thread affinity.
     */
    static LibraryRegistry* instance();

    /**
     * @brief Binds persistence to an INI file and loads canonical registry entries.
     * @param settingsFilePath Host-owned settings file. Empty keeps an in-memory registry.
     */
    void initialize(const QString& settingsFilePath);

    /**
     * @brief Validates configured include and library directories and signature headers.
     * @param lib Library entry to validate.
     * @return Validation outcome and failure detail.
     */
    static LibraryValidationResult validatePaths(const CodeEditorLibrary& lib);
    /**
     * @brief Validates that each requested link library exists on the active platform.
     * @param lib Library entry to validate.
     * @return Validation outcome and failure detail.
     */
    static LibraryValidationResult validateLinkLibraries(const CodeEditorLibrary& lib);
    /**
     * @brief Validates configured runtime directories and Windows runtime binaries.
     * @param lib Library entry to validate.
     * @return Validation outcome and failure detail.
     */
    static LibraryValidationResult validateRuntimeLibraries(const CodeEditorLibrary& lib);
    /**
     * @brief Runs every registry validation stage for one library.
     * @param lib Library entry to validate.
     * @return First failed stage, or a successful validation outcome.
     */
    static LibraryValidationResult validateLibrary(const CodeEditorLibrary& lib);

    /** @brief Replaces memory state with canonical entries from the configured settings file. */
    void loadLibraries();
    /** @brief Persists current entries when a settings file is configured. */
    void saveLibraries();
    /** @brief Recomputes availability for every entry and reports changed entries. */
    void resolveAll();

    /**
     * @brief Returns whether one identifier resolves to an available library.
     * @param id Stable library identifier.
     * @return `true` when the entry exists and passes active-platform validation.
     */
    bool isAvailable(const QString& id) const;
    /**
     * @brief Returns one library by identifier.
     * @param id Stable library identifier.
     * @return Stored entry, or an empty value when absent.
     */
    CodeEditorLibrary library(const QString& id) const;
    /**
     * @brief Returns every configured library in identifier order.
     * @return Copy of every stored entry.
     */
    QList<CodeEditorLibrary> libraries() const;
    /**
     * @brief Returns only entries that pass the active platform validation.
     * @return Copy of available entries in identifier order.
     */
    QList<CodeEditorLibrary> availableLibraries() const;
    /**
     * @brief Returns configured identifiers in sorted map order.
     * @return Stored library identifiers.
     */
    QStringList libraryIds() const;
    /**
     * @brief Returns unique existing runtime search directories from available entries.
     * @return Normalized runtime directories in registry order.
     */
    QStringList runtimeDirectories() const;

    /**
     * @brief Inserts or replaces one entry, then persists and resolves the registry.
     * @param lib Library entry keyed by its identifier.
     */
    void addOrUpdateLibrary(const CodeEditorLibrary& lib);
    /**
     * @brief Removes one identifier and persists the registry when it existed.
     * @param id Stable library identifier to remove.
     */
    void removeLibrary(const QString& id);
    /**
     * @brief Replaces the complete registry, then persists and resolves it.
     * @param libs Entries to store, with later duplicate identifiers replacing earlier ones.
     */
    void setLibraries(const QList<CodeEditorLibrary>& libs);
    /**
     * @brief Clears all entries because the neutral registry has no inferred defaults.
     * @note The empty registry is persisted when a settings path is configured.
     */
    void resetToDefaults();

    /**
     * @brief Returns the last persisted directory used by a consumer file dialog.
     * @return Persisted directory, or an empty string for an in-memory/unset registry.
     */
    QString lastBrowseDirectory() const;
    /**
     * @brief Persists a non-empty last browse directory when settings are configured.
     * @param directory Directory to normalize and persist.
     */
    void setLastBrowseDirectory(const QString& directory);

signals:
    /**
     * @brief Reports that one resolved entry changed.
     * @param id Stable identifier of the changed entry.
     */
    void libraryChanged(const QString& id);
    /** @brief Reports a complete registry mutation. */
    void librariesChanged();

private:
    /** @brief Creates the process-wide registry without a QObject parent. */
    LibraryRegistry();
    /** @brief Clears and, when configured, persists the intentionally empty neutral default. */
    void loadDefaults();
    /**
     * @brief Returns one entry with availability recomputed from its configured paths.
     * @param lib Stored library entry.
     * @return Copy with current availability state.
     */
    CodeEditorLibrary resolve(const CodeEditorLibrary& lib) const;

    QString _settingsPath;
    QMap<QString, CodeEditorLibrary> _libraries;
};
