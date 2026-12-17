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
#include <sstream>
#include <thread>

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
    options.documentBuilder = builder::script::analysisDocumentBuilder(environment.capabilities);
    options.completionFilter = builder::script::analysisCompletionFilter();
    return options;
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
            + QStringLiteral("show(good);\n");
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

        const size_t showParenByte = sourceUtf8.find("show(") + 5;
        QSignalSpy completionSpy(client, SIGNAL(completionReady(QVariantMap)));
        client->requestCompletion(showParenByte, "", true);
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
        client->requestSignatureHelp(showParenByte);
        QTRY_VERIFY_WITH_TIMEOUT(signatureSpy.count() >= 1, 20000);
        const QVariantMap signature = signatureSpy.first().first().toMap();
        QCOMPARE(signature.value(QStringLiteral("status")).toInt(), 0);
        QVERIFY(signature.value(QStringLiteral("label")).toString().contains(QStringLiteral("show")));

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
        // '.' after a declared cv::Mat* pointer variable corrects to "->".
        bridge->loadText(QStringLiteral("cv::Mat* mat;\nmat"));
        QCoreApplication::processEvents();
        shared_.setCursor(bridge->coreText().size());
        shared_.type(QStringLiteral("."));
        QCoreApplication::processEvents();
        QCOMPARE(bridge->coreText(), QStringLiteral("cv::Mat* mat;\nmat->"));
        QCOMPARE(sharedDocument()->toPlainText(), bridge->coreText());

        // "->" after a value corrects back to '.'.
        bridge->loadText(QStringLiteral("cv::Mat mat;\nmat-"));
        QCoreApplication::processEvents();
        shared_.setCursor(bridge->coreText().size());
        shared_.type(QStringLiteral(">"));
        QCoreApplication::processEvents();
        QCOMPARE(bridge->coreText(), QStringLiteral("cv::Mat mat;\nmat."));

        // Ordinary '.' after an unknown type stays ordinary typing.
        bridge->loadText(QStringLiteral("int v;\nv"));
        QCoreApplication::processEvents();
        shared_.setCursor(bridge->coreText().size());
        shared_.type(QStringLiteral("."));
        QCoreApplication::processEvents();
        QCOMPARE(bridge->coreText(), QStringLiteral("int v;\nv."));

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

    void teardownWhileRequestsInFlight() {
        QTemporaryDir scratch;
        QVERIFY(scratch.isValid());
        auto* bridge = new CodeDocumentBridge();
        bridge->loadText(QStringLiteral("int broken = undefined_name;\nshow(1);\n"));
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
