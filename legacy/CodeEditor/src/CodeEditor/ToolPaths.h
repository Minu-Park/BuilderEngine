#pragma once

#include <QCoreApplication>
#include <QThread>
#include <QVariant>

namespace CodeEditorTools {
/** @brief Consumer-selected runtime tools; empty values retain platform discovery. */
struct Paths {
    QString compiler;
    QString languageServer;
    QString windowsSdk;
    /** @brief Optional consumer guidance appended when Windows toolchain components are missing. */
    QString toolchainInstallHint;
};

/** @brief Sets process-wide tool locations before creating compiler/editor services. */
inline void configure(const Paths& paths)
{
    auto* app = QCoreApplication::instance();
    Q_ASSERT(app && app->thread() == QThread::currentThread());
    app->setProperty("CodeEditor.Compiler", paths.compiler);
    app->setProperty("CodeEditor.LanguageServer", paths.languageServer);
    app->setProperty("CodeEditor.WindowsSdk", paths.windowsSdk);
    app->setProperty("CodeEditor.ToolchainInstallHint", paths.toolchainInstallHint);
}

/** @brief Returns the consumer-selected tool locations without probing consumer layouts. */
inline Paths configured()
{
    const auto* app = QCoreApplication::instance();
    if (!app) return {};
    return {app->property("CodeEditor.Compiler").toString(),
            app->property("CodeEditor.LanguageServer").toString(),
            app->property("CodeEditor.WindowsSdk").toString(),
            app->property("CodeEditor.ToolchainInstallHint").toString()};
}
}
