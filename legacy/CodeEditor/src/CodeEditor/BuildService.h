#pragma once

#include "CodeEditor/LibraryRegistry.h"

#include <QObject>
#include <QProcess>
#include <QString>
#include <QStringList>

/**
 * @brief Resolved compiler and library paths used to compile editor C++ output.
 */
struct BuildEnvironment {
    QString compilerPath;
    QString compilerId;
    QString sharedLibrarySuffix;
    QStringList extraIncludeDirs;
    QList<CodeEditorLibrary> libraries;
    QStringList systemIncludeDirs;
    QStringList systemLibDirs;

    /**
     * @brief Detects a C++ compiler and loads available registry libraries.
     * @param cmakeCompiler Optional host-provided compiler path from its own build.
     * @param cmakeCompilerId Optional host-provided compiler id.
     * @param sharedSuffix Optional shared-library suffix; a platform default is used when empty.
     */
    static BuildEnvironment detect(const QString& cmakeCompiler = {},
                                   const QString& cmakeCompilerId = {},
                                   const QString& sharedSuffix = {});

    bool isMsvc() const;
    bool isClangCl() const;
    bool validate(QString* error) const;
};

/**
 * @brief One compile of an already-written C++ translation unit to a shared library.
 */
struct CompileRequest {
    QString scratchDir;
    QString sourceFileName;
    QStringList extraIncludeDirs;
};

/**
 * @brief Concrete compiler invocation produced from a compile request.
 */
struct CompilePlan {
    QString workingDirectory;
    QString sourcePath;
    QString outputPath;
    QString outputFileName;
    QString compilerPath;
    QStringList arguments;
};

class CppBuildService : public QObject {
    Q_OBJECT
public:
    explicit CppBuildService(QObject* parent = nullptr);
    ~CppBuildService() override;

    static bool prepare(const BuildEnvironment& environment,
                        const CompileRequest& request,
                        CompilePlan* plan,
                        QString* error);

    /**
     * @brief Starts a compile using the detected toolchain and current registry.
     * @param request Scratch directory and source file name already written by the caller.
     * @param error Optional preflight failure detail.
     * @return True when the compile request was accepted. Asynchronous process-start
     *         failures are reported through compileFinished().
     */
    bool startCompile(const CompileRequest& request, QString* error);

    /**
     * @brief Starts a compile with an explicitly resolved environment.
     * @param environment Compiler, library, and platform paths for the invocation.
     * @param request Scratch directory and source file name already written by the caller.
     * @param error Optional preflight failure detail.
     * @return True when the compile request was accepted. Asynchronous process-start
     *         failures are reported through compileFinished().
     */
    bool startCompile(const BuildEnvironment& environment,
                      const CompileRequest& request,
                      QString* error);

    void kill();
    void waitForFinished();
    bool isRunning() const;
    QString activeLibraryPath() const;
    QString activeSourcePath() const;

signals:
    void compileStarted(const QString& compilerPath, const QStringList& arguments, const QString& workingDir);
    void compileFinished(int exitCode, QProcess::ExitStatus exitStatus, const QString& logOutput);

private slots:
    void handleProcessFinished(int exitCode, QProcess::ExitStatus exitStatus);
    void handleProcessError(QProcess::ProcessError error);
    void readProcessOutput();

private:
    QProcess* _process = nullptr;
    CompilePlan _activePlan;
    QString _outputLog;
};
