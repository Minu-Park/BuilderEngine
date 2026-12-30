// Language presentation (#1053 P4b2): diagnostics/semantic tokens from a
// real clangd service, decorations, palette derivation, member-access and
// directive keys, and off-GUI-thread teardown. If clangd is missing these
// tests fail (the client never reaches Ready) instead of skipping.
#include "CodeDecorations.h"
#include "CodeDocumentBridge.h"
#include "CodeGutter.h"
#include "CodePalette.h"
#include "DesignSystem.h"
#include "LanguageClient.h"

#include "builder/engine/language.hpp"
#include "builder/script/build.hpp"

#include <QApplication>
#include <QElapsedTimer>
#include <QFile>
#include <QSignalSpy>
#include <QQmlEngine>
#include <QQuickItem>
#include <QQuickTextDocument>
#include <QQuickView>
#include <QTemporaryDir>
#include <QTextBlock>
#include <QTextDocument>
#include <QTextLayout>
#include <QtQml/qqmlextensionplugin.h>
#include <QtTest>

#include <atomic>
#include <cstdio>
#include <sstream>
#include <thread>

#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <TlHelp32.h>
#else
#include <csignal>
#include <unistd.h>
#endif

Q_IMPORT_QML_PLUGIN(Playground_UIPlugin)
Q_IMPORT_QML_PLUGIN(Builder_EditorPlugin)

namespace {

builder::engine::LanguageService::Options makeOptions(const QString& scratchDir) {
    builder::engine::LibraryRegistry registry;
    const builder::script::ScriptEnvironment environment =
        builder::script::detectScriptEnvironment(builder::engine::ToolPaths{},
                                                 builder::engine::ToolchainDefaults{}, registry);
    builder::engine::LanguageService::Options options;
    options.environment = environment.build;
    options.scratchDir = scratchDir.toStdString();
    options.documentBuilder = builder::script::analysisDocumentBuilder();
    options.completionFilter = builder::script::analysisCompletionFilter();
    return options;
}

// Kills this test process's own child processes whose executable name
// contains `needle` (the clangd or fake server the client started). Other
// suites run in parallel processes, so only direct children are touched.
bool killChildrenMatching(const char* needle) {
    bool killed = false;
#if defined(_WIN32)
    HANDLE snapshot = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (!snapshot || snapshot == INVALID_HANDLE_VALUE) return false;
    const DWORD self = GetCurrentProcessId();
    PROCESSENTRY32 entry{};
    entry.dwSize = sizeof(entry);
    if (Process32First(snapshot, &entry)) {
        do {
            if (entry.th32ParentProcessID != self) continue;
            const QString exe = QString::fromWCharArray(entry.szExeFile);
            if (!exe.contains(QString::fromLatin1(needle), Qt::CaseInsensitive)) continue;
            HANDLE process = OpenProcess(PROCESS_TERMINATE, FALSE, entry.th32ProcessID);
            if (process) {
                killed = TerminateProcess(process, 1) != FALSE || killed;
                CloseHandle(process);
            }
        } while (Process32Next(snapshot, &entry));
    }
    CloseHandle(snapshot);
#else
    const std::string command =
        "pgrep -P " + std::to_string(static_cast<long long>(getpid())) + " 2>/dev/null";
    FILE* pipe = popen(command.c_str(), "r");
    if (!pipe) return false;
    std::vector<long long> pids;
    char buffer[128];
    while (std::fgets(buffer, sizeof(buffer), pipe)) {
        try {
            pids.push_back(std::stoll(buffer));
        } catch (...) {
        }
    }
    pclose(pipe);
    for (const long long pid : pids) {
        const std::string psCommand = "ps -o comm= -p " + std::to_string(pid) + " 2>/dev/null";
        FILE* psPipe = popen(psCommand.c_str(), "r");
        if (!psPipe) continue;
        std::string comm;
        while (std::fgets(buffer, sizeof(buffer), psPipe)) comm += buffer;
        pclose(psPipe);
        if (comm.find(needle) == std::string::npos) continue;
        killed = (::kill(pid_t(pid), SIGKILL) == 0) || killed;
    }
#endif
    return killed;
}

bool hasUnderlineFormat(QTextDocument* document, int blockNumber, int utf16Start, int utf16Length,
                        const QColor& underlineColor) {
    const QTextBlock block = document->findBlockByNumber(blockNumber);
    if (!block.isValid() || !block.layout()) {
        return false;
    }
    const int relStart = utf16Start - block.position();
    for (const QTextLayout::FormatRange& range : block.layout()->formats()) {
        if (range.start == relStart && range.length == utf16Length
            && range.format.underlineStyle() == QTextCharFormat::WaveUnderline
            && range.format.underlineColor() == underlineColor) {
            return true;
        }
    }
    return false;
}

bool hasForegroundFormat(QTextDocument* document, int blockNumber, int utf16Start, int utf16Length,
                         const QColor& foreground) {
    const QTextBlock block = document->findBlockByNumber(blockNumber);
    if (!block.isValid() || !block.layout()) {
        return false;
    }
    const int relStart = utf16Start - block.position();
    for (const QTextLayout::FormatRange& range : block.layout()->formats()) {
        if (range.start == relStart && range.length == utf16Length && range.format.foreground() == foreground) {
            return true;
        }
    }
    return false;
}

bool hasBoldCommentFormat(QTextDocument* document, int blockNumber, int utf16Start, int utf16Length,
                          const QColor& foreground) {
    const QTextBlock block = document->findBlockByNumber(blockNumber);
    if (!block.isValid() || !block.layout()) {
        return false;
    }
    const int relStart = utf16Start - block.position();
    for (const QTextLayout::FormatRange& range : block.layout()->formats()) {
        if (range.start == relStart && range.length == utf16Length && range.format.foreground() == foreground
            && range.format.fontWeight() == QFont::Bold) {
            return true;
        }
    }
    return false;
}

struct LocalView {
    QQuickView* view = nullptr;
    QQuickItem* edit = nullptr;
    CodeDocumentBridge* bridge = nullptr;
    CodeGutter* gutter = nullptr;
    CodeDecorations* decorations = nullptr;
    CodePalette* palette = nullptr;
    QTextDocument* document = nullptr;

    bool load() {
        view = new QQuickView;
        view->engine()->addImportPath(QStringLiteral(":/qt/qml"));
        view->setResizeMode(QQuickView::SizeRootObjectToView);
        view->loadFromModule(QStringLiteral("Builder.Editor"), QStringLiteral("CodeEditorView"));
        if (view->status() != QQuickView::Ready) {
            return false;
        }
        view->resize(700, 500);
        view->show();
        if (!QTest::qWaitForWindowExposed(view)) {
            return false;
        }
        QObject* root = view->rootObject();
        edit = root->property("textEdit").value<QQuickItem*>();
        bridge = root->property("bridge").value<CodeDocumentBridge*>();
        gutter = root->property("gutter").value<CodeGutter*>();
        decorations = root->property("decorations").value<CodeDecorations*>();
        palette = root->property("editorPalette").value<CodePalette*>();
        document = edit->property("textDocument").value<QQuickTextDocument*>()->textDocument();
        edit->forceActiveFocus();
        return edit && bridge && gutter && decorations && palette && document;
    }
    void setCursor(int position) { edit->setProperty("cursorPosition", position); }
    void key(Qt::Key k, Qt::KeyboardModifiers m = Qt::NoModifier) { QTest::keyClick(view, k, m); }
    void type(const QString& s) { for (QChar c : s) QTest::keyClick(view, c.toLatin1()); }
    ~LocalView() { delete view; }
};

} // namespace

class LanguagePresentationTests : public QObject {
    Q_OBJECT

    LocalView shared_;

    QTextDocument* sharedDocument() const { return shared_.document; }

private slots:
    void initTestCase() {
        Playground::UI::installDesignSystem(*qApp);
        Playground::UI::resetThemePalette();
        QVERIFY2(shared_.load(), "shared Builder.Editor view failed to load");
    }

    void cleanupTestCase() {
        Playground::UI::resetThemePalette();
    }

    void paletteDerivation() {
        CodePalette palette;
        QCOMPARE(palette.keyword(), QColor(QStringLiteral("#1e3a8a")));
        QCOMPARE(palette.marker0Line(), QColor(QStringLiteral("#eff6ff")));
        QCOMPARE(palette.marker1Line(), QColor(QStringLiteral("#f5f3ff")));
        QVERIFY(palette.markerAccent(0) != palette.markerAccent(1));

        palette.setSecondaryText(QColor(QStringLiteral("#123456")));
        QCOMPARE(palette.comment(), QColor(QStringLiteral("#123456")));
        palette.setSelection(QColor(QStringLiteral("#336699")));
        QCOMPARE(palette.occurrence().red(), 0x33);
        QVERIFY(palette.occurrence().alpha() < 255);
        palette.setError(QColor(QStringLiteral("#ff0000")));
        QCOMPARE(palette.errorUnderline(), QColor(QStringLiteral("#ff0000")));
        // Error-line background: surface (white) tinted 16% toward error.
        QCOMPARE(palette.errorLine().red(), 255);
        QVERIFY(palette.errorLine().green() > 180 && palette.errorLine().green() < 240);

        // Dark surface: hue anchors lighten, line backgrounds darken to tints.
        palette.setSurface(QColor(QStringLiteral("#111827")));
        QVERIFY(palette.dark());
        int h = 0, s = 0, l = 0;
        palette.keyword().getHsl(&h, &s, &l);
        QVERIFY(l >= 170);
        palette.marker1Line().getHsl(&h, &s, &l);
        QVERIFY(l < 120);
        QVERIFY(palette.currentLine() != palette.surface());
    }

    void diagnosticSeverityKeepsSyntaxColors() {
        LocalView local;
        QVERIFY2(local.load(), "local Builder.Editor view failed to load");
        CodeDocumentBridge* bridge = local.bridge;
        bridge->loadText(QStringLiteral("const int fixed = 3; // note\nint other = 4;\n"));
        QCoreApplication::processEvents();

        const auto diagnostic = [](size_t start, size_t end, builder::contracts::Severity severity,
                                   const char* message) {
            builder::contracts::Diagnostic result;
            result.range = builder::contracts::ByteRange{start, end};
            result.severity = severity;
            result.message = message;
            return result;
        };
        const auto formatAt = [&](int line, int column) {
            const QTextBlock block = local.document->findBlockByNumber(line);
            for (const QTextLayout::FormatRange& range : block.layout()->formats()) {
                if (column >= range.start && column < range.start + range.length) {
                    return range.format;
                }
            }
            return QTextCharFormat();
        };
        using builder::contracts::Severity;
        // The error lies inside the warning and comes later in the list.
        bridge->applyDiagnostics({diagnostic(0, 28, Severity::Warning, "whole line"),
                                  diagnostic(10, 15, Severity::Error, "name"),
                                  diagnostic(29, 32, Severity::Hint, "hint")});
        // `fixed` is also a semantic token: it must not remove the underline.
        CodeDocumentBridge::SemanticPresentation token;
        token.utf16Start = 10;
        token.utf16End = 15;
        token.type = QStringLiteral("function");
        bridge->applySemanticTokens({token});
        bridge->flushDiagnosticsToHighlighter();

        const CodePalette& palette = *local.palette;
        QVERIFY(palette.warningUnderline() != palette.errorUnderline());
        const auto check = [&](int line, int column, const QColor& underline, const QColor& foreground) {
            const QTextCharFormat format = formatAt(line, column);
            return format.underlineStyle() == QTextCharFormat::WaveUnderline
                && format.underlineColor() == underline && format.foreground().color() == foreground;
        };
        QVERIFY(check(0, 0, palette.warningUnderline(), palette.keyword()));
        QVERIFY(check(0, 18, palette.warningUnderline(), palette.number()));
        QVERIFY(check(0, 24, palette.warningUnderline(), palette.comment()));
        QVERIFY(check(0, 12, palette.errorUnderline(), palette.semanticFunction()));
        QVERIFY(check(1, 0, palette.noteUnderline(), palette.keyword()));
        QCOMPARE(formatAt(1, 12).underlineStyle(), QTextCharFormat::NoUnderline);

        // Where ranges overlap, the most severe diagnostic is reported.
        QCOMPARE(bridge->diagnosticAt(12).value(QStringLiteral("message")).toString(), QStringLiteral("name"));
        QCOMPARE(bridge->diagnosticAt(2).value(QStringLiteral("message")).toString(), QStringLiteral("whole line"));

        // Clearing removes the underline and keeps the colors.
        bridge->applyDiagnostics({});
        bridge->flushDiagnosticsToHighlighter();
        QCOMPARE(formatAt(0, 0).underlineStyle(), QTextCharFormat::NoUnderline);
        QCOMPARE(formatAt(0, 0).foreground().color(), palette.keyword());
    }

    void diagnosticsSemanticTokensAndRequests() {
        QTemporaryDir scratch;
        QVERIFY(scratch.isValid());
        LocalView local;
        QVERIFY2(local.load(), "local Builder.Editor view failed to load");
        CodeDocumentBridge* bridge = local.bridge;

        QObject threadGuard;
        std::atomic<bool> wrongThread{false};
        const std::thread::id guiThread = std::this_thread::get_id();
        auto* client = new LanguageClient(bridge, makeOptions(scratch.path()), bridge);
        connect(client, &LanguageClient::diagnosticsReady, &threadGuard, [&] {
            if (std::this_thread::get_id() != guiThread) {
                wrongThread.store(true);
            }
        });
        connect(client, &LanguageClient::hoverReady, &threadGuard, [&] {
            if (std::this_thread::get_id() != guiThread) {
                wrongThread.store(true);
            }
        });
        bridge->setLanguageClient(client);
        const int stoppedBefore = LanguageClient::stoppedServiceCount();
        client->start();
        QTRY_COMPARE_WITH_TIMEOUT(client->stateName(), QStringLiteral("Ready"), 20000);

        const QString source = QStringLiteral("// 한국어 😀 주석\n")
            + QStringLiteral("int broken = undefined_name;\n")
            + QStringLiteral("int good = 1;\n")
            + QStringLiteral("double doubled = std::clamp(good, 0, 2);\n")
            + QStringLiteral("std::clamp(good, 0, 2);\n");
        bridge->loadText(source);
        QCoreApplication::processEvents();

        const int undefinedPos = source.indexOf(QStringLiteral("undefined_name"));
        QVERIFY(undefinedPos > 0);
        QTRY_VERIFY_WITH_TIMEOUT(!bridge->diagnosticAt(undefinedPos).isEmpty(), 20000);
        const QVariantMap diagnostic = bridge->diagnosticAt(undefinedPos);
        QCOMPARE(diagnostic.value(QStringLiteral("start")).toInt(), undefinedPos);
        QCOMPARE(diagnostic.value(QStringLiteral("end")).toInt(), undefinedPos + 14);
        QCOMPARE(diagnostic.value(QStringLiteral("severityName")).toString(), QStringLiteral("error"));
        QVERIFY(diagnostic.value(QStringLiteral("message")).toString().contains(QStringLiteral("undefined_name")));
        QVERIFY(!wrongThread.load());
        QVERIFY(bridge->isErrorLine(1));

        const QColor errorColor = local.palette->property("errorUnderline").value<QColor>();
        QVERIFY(errorColor.isValid());
        QTRY_VERIFY_WITH_TIMEOUT(
            hasUnderlineFormat(local.document, 1, undefinedPos, 14, errorColor), 10000);
        QCOMPARE(local.gutter->property("errorColor").value<QColor>(), errorColor);

        // Decorations: error line flagged, other lines not.
        bool sawErrorLine = false;
        for (const QVariant& rowValue : local.decorations->refreshDecorations()) {
            const QVariantMap row = rowValue.toMap();
            if (row.value(QStringLiteral("line")).toInt() == 1) {
                sawErrorLine = row.value(QStringLiteral("error")).toBool();
            }
        }
        QVERIFY(sawErrorLine);

        // Semantic tokens: std::clamp is a (non-emphasized) function token.
        const int clampPos = source.indexOf(QStringLiteral("clamp"));
        QTRY_VERIFY_WITH_TIMEOUT(
            [&] {
                for (const QVariant& tokenValue : bridge->semanticTokens()) {
                    const QVariantMap token = tokenValue.toMap();
                    if (token.value(QStringLiteral("start")).toInt() == clampPos
                        && token.value(QStringLiteral("type")).toString() == QStringLiteral("function")) {
                        return true;
                    }
                }
                return false;
            }(),
            20000);
        const QColor semanticFunction = local.palette->property("semanticFunction").value<QColor>();
        QTRY_VERIFY_WITH_TIMEOUT(
            hasForegroundFormat(local.document, 3, clampPos, 5, semanticFunction), 10000);

        // A result for an old revision is dropped (revision 0 is never current).
        const int countBefore = bridge->diagnosticCount();
        QVERIFY(countBefore > 0);
        builder::contracts::Diagnostic bogus;
        bogus.range = builder::contracts::ByteRange{0, 1};
        bogus.severity = builder::contracts::Severity::Error;
        bogus.message = "stale bogus";
        bogus.source = "test";
        client->deliverDiagnostics(0, {bogus});
        QCOMPARE(bridge->diagnosticCount(), countBefore);
        QVERIFY(!bridge->diagnosticAt(source.indexOf(QStringLiteral("good")))
                     .value(QStringLiteral("message")).toString().contains(QStringLiteral("stale")));

        // Invalidation clears diagnostics and semantic tokens immediately.
        QVERIFY(bridge->externalEdit(source.size(), source.size(), QStringLiteral("// tail\n")));
        QTRY_VERIFY_WITH_TIMEOUT(bridge->diagnosticCount() == 0, 20000);
        QTRY_VERIFY_WITH_TIMEOUT(bridge->semanticTokens().isEmpty(), 20000);

        // Hover and completion request APIs (P4b3 plugs its UI into these).
        const std::string sourceUtf8 = source.toStdString();
        const size_t brokenByte = sourceUtf8.find("broken");
        QSignalSpy hoverSpy(client, SIGNAL(hoverReady(QVariantMap)));
        client->requestHover(brokenByte);
        QTRY_VERIFY_WITH_TIMEOUT(hoverSpy.count() >= 1, 20000);
        const QVariantMap hover = hoverSpy.first().first().toMap();
        QCOMPARE(hover.value(QStringLiteral("status")).toInt(), 0);
        QVERIFY(!wrongThread.load());
        QVERIFY(hover.value(QStringLiteral("text")).toString().contains(QStringLiteral("broken")));

        const size_t clampParenByte = sourceUtf8.find("clamp(") + 6;
        QSignalSpy completionSpy(client, SIGNAL(completionReady(QVariantMap)));
        client->requestCompletion(clampParenByte, "", true);
        QTRY_VERIFY_WITH_TIMEOUT(completionSpy.count() >= 1, 20000);
        const QVariantMap completion = completionSpy.first().first().toMap();
        QCOMPARE(completion.value(QStringLiteral("status")).toInt(), 0);
        bool listsGood = false;
        int itemCount = 0;
        for (const QVariant& itemValue : completion.value(QStringLiteral("items")).toList()) {
            ++itemCount;
            if (itemValue.toMap().value(QStringLiteral("insertText")).toString() == QStringLiteral("good")) {
                listsGood = true;
            }
        }
        qInfo("completion items=%d listsGood=%d", itemCount, static_cast<int>(listsGood));
        QVERIFY(itemCount > 0);
        QVERIFY(listsGood);

        QSignalSpy signatureSpy(client, SIGNAL(signatureHelpReady(QVariantMap)));
        client->requestSignatureHelp(clampParenByte);
        QTRY_VERIFY_WITH_TIMEOUT(signatureSpy.count() >= 1, 20000);
        const QVariantMap signature = signatureSpy.first().first().toMap();
        QCOMPARE(signature.value(QStringLiteral("status")).toInt(), 0);
        QVERIFY(signature.value(QStringLiteral("label")).toString().contains(QStringLiteral("clamp")));

        // Destroying the view destroys the client; the service is destroyed
        // on its worker thread (checked structurally in the teardown slot).
        delete local.view;
        local.view = nullptr;
        QTRY_VERIFY_WITH_TIMEOUT(LanguageClient::stoppedServiceCount() > stoppedBefore, 20000);
    }

    void memberAccessAndDirectiveKeys() {
        CodeDocumentBridge* bridge = shared_.bridge;
        shared_.edit->forceActiveFocus();
        QTRY_VERIFY(shared_.edit->hasActiveFocus());
        // '.' and '>' are ordinary typing now: the former member-access
        // correction was removed with the built-in library helpers, so a
        // declared pointer variable no longer rewrites '.' to "->".
        bridge->loadText(QStringLiteral("int* mat;\nmat"));
        QCoreApplication::processEvents();
        shared_.setCursor(bridge->coreText().size());
        shared_.type(QStringLiteral("."));
        QCoreApplication::processEvents();
        QCOMPARE(bridge->coreText(), QStringLiteral("int* mat;\nmat."));

        bridge->loadText(QStringLiteral("int mat;\nmat-"));
        QCoreApplication::processEvents();
        shared_.setCursor(bridge->coreText().size());
        shared_.type(QStringLiteral(">"));
        QCoreApplication::processEvents();
        QCOMPARE(bridge->coreText(), QStringLiteral("int mat;\nmat->"));

        // Directive moves into a trailing comment after typing, as its own
        // undo step on top of the coalesced typing step.
        bridge->loadText(QString());
        QCoreApplication::processEvents();
        shared_.setCursor(0);
        shared_.type(QStringLiteral("@interactive"));
        QCoreApplication::processEvents();
        QCOMPARE(bridge->coreText(), QStringLiteral("// @interactive"));
        QCOMPARE(bridge->undoDepth(), 2);
        shared_.key(Qt::Key_Z, Qt::ControlModifier);
        QCoreApplication::processEvents();
        QCOMPARE(bridge->coreText(), QStringLiteral("@interactive"));
        shared_.key(Qt::Key_Z, Qt::ControlModifier);
        QCoreApplication::processEvents();
        QCOMPARE(bridge->coreText(), QString());
        QCOMPARE(sharedDocument()->toPlainText(), bridge->coreText());

        // Directive highlight: bold in the comment color over the token.
        bridge->loadText(QStringLiteral("// @interactive\n"));
        QCoreApplication::processEvents();
        const QColor comment = shared_.palette->property("comment").value<QColor>();
        QTRY_VERIFY(hasBoldCommentFormat(sharedDocument(), 0, 3, 12, comment));
    }

    void decorationsVisibleOnlyAndPaletteRecolor() {
        CodeDocumentBridge* bridge = shared_.bridge;
        QString source = QStringLiteral("@init\nint alpha = 1;\nint beta = alpha;\n@endinit\nint gamma = alpha;\n");
        for (int i = 0; i < 120; ++i) {
            source += QStringLiteral("int x%1 = alpha;\n").arg(i);
        }
        shared_.view->resize(600, 400);
        bridge->loadText(source);
        QCoreApplication::processEvents();
        const int caret = source.indexOf(QStringLiteral("beta = alpha")) + 7;
        shared_.setCursor(caret);
        QCoreApplication::processEvents();

        const QVariantList rows = shared_.decorations->refreshDecorations();
        QVERIFY(!rows.isEmpty());
        QVERIFY(rows.size() < 60); // only visible rows, not the whole document
        int currentCount = 0;
        int firstLine = rows.first().toMap().value(QStringLiteral("line")).toInt();
        int lastLine = rows.last().toMap().value(QStringLiteral("line")).toInt();
        QMap<int, QVariantMap> byLine;
        int occurrenceCount = 0;
        const QStringList allLines = source.split(u'\n');
        auto lineStartUtf16 = [&allLines](int line) {
            int start = 0;
            for (int i = 0; i < line && i < allLines.size(); ++i) {
                start += allLines[i].size() + 1;
            }
            return start;
        };
        const int windowStart = lineStartUtf16(firstLine);
        const int windowEnd = lineStartUtf16(lastLine) + allLines.value(lastLine).size();
        for (const QVariant& rowValue : rows) {
            const QVariantMap row = rowValue.toMap();
            byLine[row.value(QStringLiteral("line")).toInt()] = row;
            if (row.value(QStringLiteral("current")).toBool()) {
                ++currentCount;
            }
            for (const QVariant& occurrence : row.value(QStringLiteral("occurrences")).toList()) {
                ++occurrenceCount;
                const int start = occurrence.toList().value(0).toInt();
                const int end = occurrence.toList().value(1).toInt();
                QVERIFY(start >= windowStart && end <= windowEnd);
            }
        }
        QCOMPARE(currentCount, 1);
        QCOMPARE(byLine.value(0).value(QStringLiteral("marker")).toInt(), 0);
        QCOMPARE(byLine.value(1).value(QStringLiteral("marker")).toInt(), 0);
        QCOMPARE(byLine.value(3).value(QStringLiteral("marker")).toInt(), 0);
        QCOMPARE(byLine.value(4).value(QStringLiteral("marker")).toInt(), -1);
        QVERIFY(occurrenceCount >= 2);

        // Palette change recolors live (no text reload).
        const QColor lightKeyword = shared_.palette->property("keyword").value<QColor>();
        const QColor lightCurrent = shared_.palette->property("currentLine").value<QColor>();
        QVERIFY(Playground::UI::setThemePalette({{QStringLiteral("surface"), QColor(QStringLiteral("#111827"))}}));
        QTRY_VERIFY(shared_.palette->property("keyword").value<QColor>() != lightKeyword);
        QTRY_VERIFY(shared_.palette->property("currentLine").value<QColor>() != lightCurrent);
        int h = 0, s = 0, l = 0;
        shared_.palette->property("keyword").value<QColor>().getHsl(&h, &s, &l);
        QVERIFY(l >= 170);
        QCOMPARE(bridge->coreText(), source);
        Playground::UI::resetThemePalette();
        QTRY_COMPARE(shared_.palette->property("keyword").value<QColor>(), lightKeyword);
    }

    // A request made while the service is still starting is answered once it
    // is up: reaching Ready must not re-sync an already queued document and
    // thereby turn the answer stale.
    void requestDuringStartIsAnswered() {
        QTemporaryDir scratch;
        QVERIFY(scratch.isValid());
        CodeDocumentBridge bridge;
        const std::string source = "int broken = 1;\nint other = broken + 1;\n";
        bridge.loadText(QString::fromStdString(source));
        auto* client = new LanguageClient(&bridge, makeOptions(scratch.path()), &bridge);
        QSignalSpy hoverSpy(client, SIGNAL(hoverReady(QVariantMap)));
        client->start();
        QCOMPARE(client->stateName(), QStringLiteral("Starting"));
        client->requestHover(source.find("broken"));
        QTRY_COMPARE_WITH_TIMEOUT(hoverSpy.count(), 1, 20000);
        QCOMPARE(hoverSpy.first().first().toMap().value(QStringLiteral("status")).toInt(), 0);
    }

    // Killing clangd after Ready restarts the service: the Failed state
    // announces the scheduled restart, requests while down complete as
    // Unavailable, and on the new Ready the current document resynchronizes
    // so diagnostics and semantic tokens return without any edit. Results
    // from the old service (its revision) are dropped afterwards.
    void restartAfterClangdKill() {
        QTemporaryDir scratch;
        QVERIFY(scratch.isValid());
        LocalView local;
        QVERIFY2(local.load(), "local Builder.Editor view failed to load");
        CodeDocumentBridge* bridge = local.bridge;

        auto* client = new LanguageClient(bridge, makeOptions(scratch.path()), bridge);
        client->setRestartDelaysForTest({800, 800, 800});
        bridge->setLanguageClient(client);
        client->start();
        QTRY_COMPARE_WITH_TIMEOUT(client->stateName(), QStringLiteral("Ready"), 20000);

        const QString source = QStringLiteral("// 한국어 😀 주석\n")
            + QStringLiteral("int broken = undefined_name;\n")
            + QStringLiteral("int good = 1;\n")
            + QStringLiteral("double doubled = std::clamp(good, 0, 2);\n")
            + QStringLiteral("std::clamp(good, 0, 2);\n");
        bridge->loadText(source);
        QCoreApplication::processEvents();
        const int undefinedPos = source.indexOf(QStringLiteral("undefined_name"));
        const int clampPos = source.indexOf(QStringLiteral("clamp"));
        QVERIFY(undefinedPos > 0);
        QVERIFY(clampPos > 0);
        QTRY_VERIFY_WITH_TIMEOUT(!bridge->diagnosticAt(undefinedPos).isEmpty(), 20000);

        // Capture the pre-kill service revision through a hover result.
        const std::string sourceUtf8 = source.toStdString();
        QSignalSpy hoverSpy(client, SIGNAL(hoverReady(QVariantMap)));
        client->requestHover(sourceUtf8.find("broken"));
        QTRY_VERIFY_WITH_TIMEOUT(hoverSpy.count() >= 1, 20000);
        const auto oldRevision = hoverSpy.first().first().toMap().value(QStringLiteral("revision")).toULongLong();
        QVERIFY(oldRevision > 0);

        QVERIFY2(killChildrenMatching("clangd"), "no clangd child process to kill");
        QTRY_COMPARE_WITH_TIMEOUT(client->stateName(), QStringLiteral("Failed"), 20000);
        QTRY_VERIFY_WITH_TIMEOUT(client->stateDetail().contains(QStringLiteral("restart scheduled")), 20000);

        // While down, a completion request completes once as Unavailable.
        QSignalSpy completionSpy(client, SIGNAL(completionReady(QVariantMap)));
        client->requestCompletion(sourceUtf8.find("clamp(") + 6, "", true);
        QTRY_VERIFY_WITH_TIMEOUT(completionSpy.count() >= 1, 20000);
        QCOMPARE(completionSpy.first().first().toMap().value(QStringLiteral("status")).toInt(), 4);

        QTRY_COMPARE_WITH_TIMEOUT(client->stateName(), QStringLiteral("Ready"), 20000);
        // The resync invalidates the old analysis first (tokens cleared),
        // then the new service republishes. Waiting for the cleared state
        // proves the returns below come from the new service, not leftovers.
        QTRY_VERIFY_WITH_TIMEOUT(bridge->semanticTokens().isEmpty(), 20000);
        // No edit happened in between: the resync on the new Ready brings
        // diagnostics and semantic tokens back.
        QTRY_VERIFY_WITH_TIMEOUT(!bridge->diagnosticAt(undefinedPos).isEmpty(), 20000);
        QTRY_VERIFY_WITH_TIMEOUT(
            [&] {
                for (const QVariant& tokenValue : bridge->semanticTokens()) {
                    const QVariantMap token = tokenValue.toMap();
                    if (token.value(QStringLiteral("start")).toInt() == clampPos
                        && token.value(QStringLiteral("type")).toString() == QStringLiteral("function")) {
                        return true;
                    }
                }
                return false;
            }(),
            20000);

        // A stale result from the old service is dropped: diagnostics,
        // semantic tokens and request results for its revision never apply.
        const int diagnosticCount = bridge->diagnosticCount();
        const QVariantList tokensBefore = bridge->semanticTokens();
        builder::contracts::Diagnostic bogus;
        bogus.range = builder::contracts::ByteRange{0, 1};
        bogus.severity = builder::contracts::Severity::Error;
        bogus.message = "stale from old service";
        bogus.source = "test";
        client->deliverDiagnostics(oldRevision, {bogus});
        QCOMPARE(bridge->diagnosticCount(), diagnosticCount);
        builder::engine::SemanticToken bogusToken;
        bogusToken.range = builder::contracts::ByteRange{0, 1};
        bogusToken.type = "function";
        client->deliverSemanticTokens(oldRevision, {bogusToken}, 0);
        QTest::qWait(300);
        QCOMPARE(bridge->semanticTokens(), tokensBefore);
        QSignalSpy staleSpy(client, SIGNAL(completionReady(QVariantMap)));
        builder::engine::Completion staleCompletion;
        staleCompletion.status = builder::engine::ResultStatus::Ok;
        staleCompletion.revision = oldRevision;
        staleCompletion.offset = 0;
        client->deliverCompletion(staleCompletion);
        QCOMPARE(staleSpy.count(), 0);

        delete local.view;
        local.view = nullptr;
    }

    // Fake LSP server for the restart slots below: answers initialize, and
    // in `die-after-didopen` mode exits right after the first document sync,
    // so every service generation crashes after Ready. Mode and start count
    // live in `fake-mode.txt` / `starts.txt` in the scratch (working) dir.
    bool writeFakeEditorServer(const QString& path) {
        const QString script = QStringLiteral(
            "#!/usr/bin/env python3\n"
            "import sys, json, os\n"
            "def read_msg(f):\n"
            "    n = None\n"
            "    while True:\n"
            "        line = f.readline()\n"
            "        if not line:\n"
            "            return None\n"
            "        line = line.strip()\n"
            "        if not line:\n"
            "            if n is not None:\n"
            "                break\n"
            "            continue\n"
            "        if line.lower().startswith(b'content-length:'):\n"
            "            n = int(line.split(b':', 1)[1].strip())\n"
            "    body = f.read(n) if n else b''\n"
            "    return json.loads(body.decode('utf-8')) if body else {}\n"
            "def send(o):\n"
            "    b = json.dumps(o).encode('utf-8')\n"
            "    sys.stdout.buffer.write(b'Content-Length: %d\\r\\n\\r\\n' % len(b) + b)\n"
            "    sys.stdout.buffer.flush()\n"
            "def note(s):\n"
            "    try:\n"
            "        with open('starts.txt', 'a', encoding='utf-8') as fh:\n"
            "            fh.write(s + '\\n')\n"
            "    except OSError:\n"
            "        pass\n"
            "mode = ''\n"
            "try:\n"
            "    with open('fake-mode.txt', 'r', encoding='utf-8') as fh:\n"
            "        mode = fh.read().strip()\n"
            "except OSError:\n"
            "    pass\n"
            "note('start')\n"
            "while True:\n"
            "    msg = read_msg(sys.stdin.buffer)\n"
            "    if msg is None:\n"
            "        break\n"
            "    method = msg.get('method', '')\n"
            "    mid = msg.get('id')\n"
            "    if method == 'initialize':\n"
            "        send({'jsonrpc': '2.0', 'id': mid, 'result': {'capabilities': {'positionEncoding': 'utf-8'}}})\n"
            "    elif method in ('textDocument/didOpen', 'textDocument/didChange'):\n"
            "        note('didopen')\n"
            "        if mode == 'die-after-didopen':\n"
            "            doc = msg.get('params', {}).get('textDocument', {})\n"
            "            send({'jsonrpc': '2.0', 'method': 'textDocument/publishDiagnostics', 'params': {'uri': doc.get('uri', ''), 'version': doc.get('version', 0), 'diagnostics': []}})\n"
            "            sys.stdout.buffer.flush()\n"
            "            os._exit(1)\n"
            "    elif mid is not None:\n"
            "        result = {'data': []} if method == 'textDocument/semanticTokens/full' else None\n"
            "        send({'jsonrpc': '2.0', 'id': mid, 'result': result})\n");
        QFile file(path);
        if (!file.open(QIODevice::WriteOnly | QIODevice::Truncate)) return false;
        file.write(script.toUtf8());
        file.close();
        return file.setPermissions(QFileDevice::ExeOwner | QFileDevice::ExeGroup | QFileDevice::ExeOther
                                   | QFileDevice::ReadOwner | QFileDevice::ReadGroup | QFileDevice::ReadOther
                                   | QFileDevice::WriteOwner);
    }

    int fakeStartCount(const QTemporaryDir& scratch) {
        QFile file(QStringLiteral("%1/starts.txt").arg(scratch.path()));
        if (!file.open(QIODevice::ReadOnly)) return 0;
        int count = 0;
        for (const QString& line : QString::fromUtf8(file.readAll()).split(u'\n')) {
            if (line == QStringLiteral("start")) ++count;
        }
        return count;
    }

    // A service that reaches Ready and dies three restarts in a row stays
    // Failed after the third attempt: exactly four server starts (initial
    // plus three restarts), then no scheduled restart.
    void restartAttemptLimitHolds() {
#if defined(_WIN32)
        QSKIP("fake LSP server needs a python3 script");
#else
        QTemporaryDir scratch;
        QVERIFY(scratch.isValid());
        const QString scriptPath = QStringLiteral("%1/fake-lsp.py").arg(scratch.path());
        QVERIFY(writeFakeEditorServer(scriptPath));
        {
            QFile mode(QStringLiteral("%1/fake-mode.txt").arg(scratch.path()));
            QVERIFY(mode.open(QIODevice::WriteOnly));
            QVERIFY(mode.write("die-after-didopen") > 0);
        }

        auto* bridge = new CodeDocumentBridge();
        bridge->loadText(QStringLiteral("int broken = undefined_name;\n"));
        builder::engine::LanguageService::Options options = makeOptions(scratch.path());
        options.tools.languageServer = scriptPath.toStdString();
        auto* client = new LanguageClient(bridge, options);
        client->setRestartDelaysForTest({60, 60, 60});
        bridge->setLanguageClient(client);
        client->start();

        QTRY_VERIFY_WITH_TIMEOUT(fakeStartCount(scratch) >= 4, 20000);
        QTRY_COMPARE_WITH_TIMEOUT(client->stateName(), QStringLiteral("Failed"), 20000);
        QVERIFY(!client->stateDetail().contains(QStringLiteral("restart scheduled")));
        QTest::qWait(800);
        QCOMPARE(fakeStartCount(scratch), 4);
        QCOMPARE(client->stateName(), QStringLiteral("Failed"));
        delete client;
        delete bridge;
#endif
    }

    // A start that never reaches Ready (clangd missing) is not retried.
    void noRetryWhenClangdMissing() {
        QTemporaryDir scratch;
        QVERIFY(scratch.isValid());
        auto* bridge = new CodeDocumentBridge();
        builder::engine::LanguageService::Options options = makeOptions(scratch.path());
        options.tools.languageServer = QStringLiteral("%1/no-such-clangd").arg(scratch.path()).toStdString();
        auto* client = new LanguageClient(bridge, options);
        client->setRestartDelaysForTest({60, 60, 60});
        bridge->setLanguageClient(client);
        QStringList seenStates;
        connect(client, &LanguageClient::stateChanged, this,
                [&] { seenStates.append(client->stateName()); });
        client->start();
        QTRY_COMPARE_WITH_TIMEOUT(client->stateName(), QStringLiteral("Failed"), 20000);
        QVERIFY(client->stateDetail().contains(QStringLiteral("not found")));
        QVERIFY(!client->stateDetail().contains(QStringLiteral("restart scheduled")));
        QTest::qWait(600);
        QCOMPARE(client->stateName(), QStringLiteral("Failed"));
        QCOMPARE(seenStates, QStringList({QStringLiteral("Starting"), QStringLiteral("Failed")}));
        delete client;
        delete bridge;
    }

    // Destroying the client while a restart is pending cancels it: the
    // deletion returns promptly, the service is torn down off the GUI
    // thread, and no new server starts afterwards.
    void destructionDuringPendingRestart() {
#if defined(_WIN32)
        QSKIP("fake LSP server needs a python3 script");
#else
        QTemporaryDir scratch;
        QVERIFY(scratch.isValid());
        const QString scriptPath = QStringLiteral("%1/fake-lsp.py").arg(scratch.path());
        QVERIFY(writeFakeEditorServer(scriptPath));
        {
            QFile mode(QStringLiteral("%1/fake-mode.txt").arg(scratch.path()));
            QVERIFY(mode.open(QIODevice::WriteOnly));
            QVERIFY(mode.write("die-after-didopen") > 0);
        }

        auto* bridge = new CodeDocumentBridge();
        bridge->loadText(QStringLiteral("int broken = undefined_name;\n"));
        builder::engine::LanguageService::Options options = makeOptions(scratch.path());
        options.tools.languageServer = scriptPath.toStdString();
        auto* client = new LanguageClient(bridge, options);
        client->setRestartDelaysForTest({3000, 3000, 3000});
        bridge->setLanguageClient(client);
        const int stoppedBefore = LanguageClient::stoppedServiceCount();
        client->start();
        QTRY_VERIFY_WITH_TIMEOUT(
            client->stateDetail().contains(QStringLiteral("restart scheduled")), 20000);

        QElapsedTimer deletionTimer;
        deletionTimer.start();
        delete client;
        client = nullptr;
        QVERIFY(deletionTimer.elapsed() < 2000);
        QTRY_VERIFY_WITH_TIMEOUT(LanguageClient::stoppedServiceCount() > stoppedBefore, 20000);
        QTest::qWait(3400); // past the would-be restart delay
        QCOMPARE(fakeStartCount(scratch), 1);
        delete bridge;
#endif
    }

    void teardownWhileRequestsInFlight() {
        QTemporaryDir scratch;
        QVERIFY(scratch.isValid());
        auto* bridge = new CodeDocumentBridge();
        bridge->loadText(QStringLiteral("int broken = undefined_name;\nint other = 1;\n"));
        auto* client = new LanguageClient(bridge, makeOptions(scratch.path()));
        bridge->setLanguageClient(client);
        const int stoppedBefore = LanguageClient::stoppedServiceCount();
        std::ostringstream guiThread;
        guiThread << std::this_thread::get_id();

        std::atomic<int> deliveries{0};
        QObject guard;
        connect(client, &LanguageClient::hoverReady, &guard,
                [&deliveries](const QVariantMap&) { ++deliveries; });
        connect(client, &LanguageClient::completionReady, &guard,
                [&deliveries](const QVariantMap&) { ++deliveries; });

        client->start();
        QTRY_COMPARE_WITH_TIMEOUT(client->stateName(), QStringLiteral("Ready"), 20000);
        client->requestHover(4);
        client->requestCompletion(0, "", false);
        client->requestSemanticTokens();

        delete client; // must return promptly; the service dies on its worker
        QTRY_VERIFY_WITH_TIMEOUT(LanguageClient::stoppedServiceCount() > stoppedBefore, 20000);
        QVERIFY(LanguageClient::lastServiceDestroyedOnThread() != QString::fromStdString(guiThread.str()));
        const int afterDestroy = deliveries.load();
        QCoreApplication::processEvents();
        QTest::qWait(300);
        QCOMPARE(deliveries.load(), afterDestroy);
        delete bridge;
    }
};

int main(int argc, char** argv) {
    QApplication app(argc, argv);
    LanguagePresentationTests tests;
    return QTest::qExec(&tests, argc, argv);
}

#include "language_presentation_tests.moc"
