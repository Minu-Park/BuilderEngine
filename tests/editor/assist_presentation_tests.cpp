// BuilderEditor assistance presentation (#1053 P4b3): completion popup,
// signature-help overlay and hover tooltips in QML over the Qt-free engine
// assistance functions and the LanguageClient request APIs. Client cases use
// a real clangd; a missing clangd fails (the client never reaches Ready)
// instead of skipping.
#include "CodeDocumentBridge.h"
#include "CodePalette.h"
#include "DesignSystem.h"
#include "theme/DesignSystemTheme.h"
#include "LanguageClient.h"

#include "builder/engine/language.hpp"
#include "builder/script/build.hpp"

#include <QApplication>
#include <QDeadlineTimer>
#include <QFont>
#include <QSignalSpy>
#include <QQmlEngine>
#include <QQuickItem>
#include <QQuickTextDocument>
#include <QQuickView>
#include <QTemporaryDir>
#include <QTextDocument>
#include <QtQml/qqmlextensionplugin.h>
#include <QtTest>

#include <algorithm>
#include <utility>

Q_IMPORT_QML_PLUGIN(Playground_UIPlugin)
Q_IMPORT_QML_PLUGIN(Builder_EditorPlugin)

namespace {

// Deadline for clangd answers, not a product timing: the first parse of the
// wrapper takes about 3 s alone but 27-30 s with 20 clangd processes running.
constexpr int kClangdTimeoutMs = 60000;
// How long one request may stay unanswered before a test asks again.
constexpr int kClangdAnswerTimeoutMs = 15000;

bool startFailed(const LanguageClient* client) {
    return client->stateName() == QStringLiteral("Failed")
        && !client->stateDetail().contains(QStringLiteral("restart scheduled"));
}

// Waits for Ready. Returns at once when the client gave up on clangd, which
// it does before kClangdTimeoutMs.
bool waitUntilReady(const LanguageClient* client) {
    (void)QTest::qWaitFor([client] {
        return client->stateName() == QStringLiteral("Ready") || startFailed(client);
    }, kClangdTimeoutMs);
    return client->stateName() == QStringLiteral("Ready");
}

QByteArray describe(const LanguageClient* client) {
    return QStringLiteral("clangd state '%1' (%2)").arg(client->stateName(), client->stateDetail()).toUtf8();
}

// Answers in `spy`, leaving out requests that a newer one replaced.
qsizetype answerCount(const QSignalSpy& spy) {
    return std::count_if(spy.begin(), spy.end(), [](const QList<QVariant>& arguments) {
        return arguments.first().toMap().value(QStringLiteral("status")).toInt()
            != static_cast<int>(builder::engine::ResultStatus::Superseded);
    });
}

// clangd can answer from a snapshot it has not parsed yet, even after it
// published diagnostics, and the editor does not ask again by itself. Calls
// `ask` until `shown` holds, waiting for the answer in between: a request
// sent earlier would only replace the pending one.
template <typename Shown, typename Ask>
bool askUntilShown(const LanguageClient* client, const QSignalSpy& answers, Shown shown, Ask ask) {
    const QDeadlineTimer deadline(kClangdTimeoutMs);
    while (!shown() && !deadline.hasExpired() && !startFailed(client)) {
        ask();
        const qsizetype before = answerCount(answers);
        (void)QTest::qWaitFor([&] { return shown() || answerCount(answers) > before; },
                              kClangdAnswerTimeoutMs);
        if (!shown()) {
            QTest::qWait(200);
        }
    }
    return shown();
}

QByteArray describe(const LanguageClient* client, const QSignalSpy& answers) {
    QString last = QStringLiteral("none");
    if (!answers.isEmpty()) {
        const QVariantMap result = answers.last().first().toMap();
        last = QStringLiteral("status %1, %2 items, label '%3'")
                   .arg(result.value(QStringLiteral("status")).toInt())
                   .arg(result.value(QStringLiteral("items")).toList().size())
                   .arg(result.value(QStringLiteral("label")).toString());
    }
    return describe(client) + QStringLiteral(", %1 answers, last: %2").arg(answers.size()).arg(last).toUtf8();
}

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

void collectByObjectName(QObject* object, const QString& name, QList<QObject*>* found, QSet<QObject*>* visited) {
    if (!object || visited->contains(object)) {
        return;
    }
    visited->insert(object);
    if (object->objectName() == name) {
        found->push_back(object);
    }
    // Delegate items live in the visual tree (childItems), which is not the
    // same as the QObject parent tree for ListView delegates.
    if (auto* item = qobject_cast<QQuickItem*>(object)) {
        for (QQuickItem* child : item->childItems()) {
            collectByObjectName(child, name, found, visited);
        }
    }
    for (QObject* child : object->children()) {
        collectByObjectName(child, name, found, visited);
    }
}

QList<QObject*> findByObjectName(QObject* object, const QString& name) {
    QList<QObject*> found;
    QSet<QObject*> visited;
    collectByObjectName(object, name, &found, &visited);
    return found;
}

struct LocalView {
    QQuickView* view = nullptr;
    QObject* root = nullptr;
    QQuickItem* edit = nullptr;
    QQuickItem* popup = nullptr;
    QQuickItem* signature = nullptr;
    QQuickItem* tooltip = nullptr;
    CodeDocumentBridge* bridge = nullptr;
    CodePalette* palette = nullptr;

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
        root = view->rootObject();
        edit = root->property("textEdit").value<QQuickItem*>();
        bridge = root->property("bridge").value<CodeDocumentBridge*>();
        palette = root->property("editorPalette").value<CodePalette*>();
        popup = root->property("completionPopup").value<QQuickItem*>();
        signature = root->property("signatureHelp").value<QQuickItem*>();
        tooltip = root->property("hoverTooltip").value<QQuickItem*>();
        edit->forceActiveFocus();
        return edit && bridge && palette && popup && signature && tooltip;
    }
    void setCursor(int position) {
        edit->setProperty("cursorPosition", position);
        QCoreApplication::processEvents();
    }
    void key(Qt::Key k, Qt::KeyboardModifiers m = Qt::NoModifier) {
        QTest::keyClick(view, k, m);
        QCoreApplication::processEvents();
    }
    void type(const QString& s) {
        for (QChar c : s) {
            QTest::keyClick(view, c.toLatin1());
            QCoreApplication::processEvents();
        }
    }
    bool popupVisible() const { return popup->property("visible").toBool(); }
    QVariantList popupItems() const { return root->property("completionVisibleItems").toList(); }
    int popupCurrentIndex() const { return root->property("completionCurrentIndex").toInt(); }
    QString popupCurrentText() const {
        const QVariantList items = popupItems();
        const int index = popupCurrentIndex();
        if (index < 0 || index >= items.size()) {
            return QString();
        }
        return items.at(index).toMap().value(QStringLiteral("insertText")).toString();
    }
    bool signatureVisible() const { return signature->property("visible").toBool(); }
    bool tooltipVisible() const { return tooltip->property("visible").toBool(); }
    QString tooltipPlainText() const { return tooltip->property("plainText").toString(); }
    // Window/client coordinates of the centre of the glyph at a UTF-16 pos.
    QPoint windowPointForPosition(int utf16Position) {
        QRectF rect;
        const bool ok = QMetaObject::invokeMethod(edit, "positionToRectangle",
                                                  Q_RETURN_ARG(QRectF, rect), Q_ARG(int, utf16Position));
        if (!ok) {
            return {};
        }
        return edit->mapToScene(rect.center()).toPoint();
    }
    ~LocalView() { delete view; }
};

QObject* findSymbolText(QQuickItem* popup, const QString& text) {
    for (QObject* candidate : findByObjectName(popup, QStringLiteral("completionSymbolText"))) {
        if (candidate->property("text").toString() == text) {
            return candidate;
        }
    }
    return nullptr;
}

} // namespace

class AssistPresentationTests : public QObject {
    Q_OBJECT

private slots:
    void initTestCase() {
        Playground::UI::installDesignSystem(*qApp);
        Playground::UI::resetThemePalette();
    }

    void paletteCompletionRoles() {
        CodePalette palette;
        QCOMPARE(palette.completionFunction(), QColor(QStringLiteral("#2b5b84")));
        QCOMPARE(palette.completionClass(), QColor(QStringLiteral("#115e59")));
        QCOMPARE(palette.completionVariable(), QColor(QStringLiteral("#334155")));
        QCOMPARE(palette.completionConstant(), QColor(QStringLiteral("#9f1239")));
        QCOMPARE(palette.completionKeyword(), QColor(QStringLiteral("#1e3a8a")));
        QCOMPARE(palette.completionAnnotation(), palette.disabledText());

        palette.setDisabledText(QColor(QStringLiteral("#123456")));
        QCOMPARE(palette.completionAnnotation(), QColor(QStringLiteral("#123456")));
        palette.setSurface(QColor(QStringLiteral("#111827")));
        QVERIFY(palette.dark());
        int h = 0, s = 0, l = 0;
        palette.completionFunction().getHsl(&h, &s, &l);
        QVERIFY(l >= 170);
        palette.completionVariable().getHsl(&h, &s, &l);
        QVERIFY(l >= 170);
    }

    // The default catalog carries only BuilderEngine's own script names.
    void catalogHasOnlyEngineEntries() {
        LocalView local;
        QVERIFY2(local.load(), "Builder.Editor view failed to load");
        bool sawCheckpoint = false;
        for (const QVariant& row : local.bridge->localCatalog()) {
            const QString insertText = row.toMap().value(QStringLiteral("insertText")).toString();
            if (insertText == QStringLiteral("checkpoint()")) sawCheckpoint = true;
            QVERIFY2(insertText != QStringLiteral("get()"), "catalog contains a host name");
            QVERIFY2(insertText != QStringLiteral("show()"), "catalog contains a host name");
        }
        QVERIFY(sawCheckpoint);
        QVERIFY(local.bridge->builtinHelp(QStringLiteral("notAToken"), QString()).isEmpty());
    }

    // No language client: '@' shows the local catalog, navigation and Escape
    // follow the legacy completer, and Enter commits a block marker with its
    // closer as one undo step.
    void catalogPopupNavigateEscapeAndMarkerCommit() {
        LocalView local;
        QVERIFY2(local.load(), "Builder.Editor view failed to load");
        local.bridge->loadText(QString());
        QCoreApplication::processEvents();
        local.setCursor(0);

        local.type(QStringLiteral("@in"));
        QTRY_VERIFY_WITH_TIMEOUT(local.popupVisible(), 5000);
        const QVariantList items = local.popupItems();
        QVERIFY(items.size() >= 3);
        const QVariantMap first = items.first().toMap();
        QCOMPARE(first.value(QStringLiteral("insertText")).toString(), QStringLiteral("@init"));
        QCOMPARE(first.value(QStringLiteral("annotation")).toString(),
                 QStringLiteral("Isolated worker initialization"));
        QCOMPARE(first.value(QStringLiteral("kind")).toString(), QStringLiteral("Keyword"));
        QCOMPARE(local.popupCurrentIndex(), 0);

        // Row presentation: '@' names are bold, marker names use the marker
        // accent, the annotation is muted at FONT_COMPACT, width clamps 200..340.
        (void)local.view->grabWindow(); // force ListView delegate polish
        QTRY_VERIFY_WITH_TIMEOUT(findSymbolText(local.popup, QStringLiteral("@init")) != nullptr, 5000);
        QObject* symbol = findSymbolText(local.popup, QStringLiteral("@init"));
        QVERIFY(symbol != nullptr);
        QVERIFY(symbol->property("font").value<QFont>().bold());
        QCOMPARE(symbol->property("color").value<QColor>(), local.palette->markerAccent(0));
        QObject* annotation = nullptr;
        for (QObject* candidate : findByObjectName(local.popup, QStringLiteral("completionAnnotationText"))) {
            if (candidate->property("text").toString() == QStringLiteral("Isolated worker initialization")) {
                annotation = candidate;
            }
        }
        QVERIFY(annotation != nullptr);
        QCOMPARE(annotation->property("color").value<QColor>(), local.palette->completionAnnotation());
        QCOMPARE(annotation->property("font").value<QFont>().pixelSize(), 10);
        const double popupWidth = local.popup->property("width").toDouble();
        QVERIFY(popupWidth >= 200.0 && popupWidth <= 340.0);

        local.key(Qt::Key_Down);
        QCOMPARE(local.popupCurrentIndex(), 1);
        local.key(Qt::Key_Up);
        QCOMPARE(local.popupCurrentIndex(), 0);
        local.key(Qt::Key_PageDown);
        QCOMPARE(local.popupCurrentIndex(), items.size() - 1);
        local.key(Qt::Key_PageUp);
        QCOMPARE(local.popupCurrentIndex(), 0);

        local.key(Qt::Key_Escape);
        QVERIFY(!local.popupVisible());
        QCOMPARE(local.bridge->coreText(), QStringLiteral("@in"));

        local.type(QStringLiteral("i"));
        QTRY_VERIFY_WITH_TIMEOUT(local.popupVisible(), 5000);
        QCOMPARE(local.popupCurrentText(), QStringLiteral("@init"));
        local.key(Qt::Key_Return);
        QTRY_COMPARE_WITH_TIMEOUT(local.bridge->coreText(), QStringLiteral("@init\n\n@endinit"), 5000);
        QVERIFY(!local.popupVisible());
        // The marker commit (with its closer) is exactly one undo step.
        local.key(Qt::Key_Z, Qt::ControlModifier);
        QCOMPARE(local.bridge->coreText(), QStringLiteral("@ini"));

        // Backtab hides the popup and then outdents as usual.
        local.bridge->loadText(QStringLiteral("    @in"));
        QCoreApplication::processEvents();
        local.setCursor(7);
        local.key(Qt::Key_Space, Qt::ControlModifier);
        QTRY_VERIFY_WITH_TIMEOUT(local.popupVisible(), 5000);
        local.key(Qt::Key_Backtab);
        QVERIFY(!local.popupVisible());
        QCOMPARE(local.bridge->coreText(), QStringLiteral("@in"));
    }

    // Tab first grows the common prefix (case-folded, spelled as in the first
    // visible row), then commits; completing a directive arms the Tab
    // expansion that lands inside its parentheses.
    void tabCommonPrefixAndDirectiveExpansion() {
        LocalView local;
        QVERIFY2(local.load(), "Builder.Editor view failed to load");
        local.bridge->loadText(QString());
        QCoreApplication::processEvents();
        local.setCursor(0);

        // Case folding: typed "@INTER" grows to the first row's spelling.
        local.type(QStringLiteral("@INTER"));
        QTRY_VERIFY_WITH_TIMEOUT(local.popupVisible(), 5000);
        local.key(Qt::Key_Tab);
        QTRY_COMPARE_WITH_TIMEOUT(local.bridge->coreText(), QStringLiteral("@INTERactive"), 5000);
        QVERIFY(local.popupVisible());
        local.key(Qt::Key_Escape);
        QVERIFY(!local.popupVisible());

        local.bridge->loadText(QString());
        QCoreApplication::processEvents();
        local.setCursor(0);
        local.type(QStringLiteral("@inter"));
        QTRY_VERIFY_WITH_TIMEOUT(local.popupVisible(), 5000);
        QCOMPARE(local.popupItems().size(), 2);
        local.key(Qt::Key_Tab);
        QTRY_COMPARE_WITH_TIMEOUT(local.bridge->coreText(), QStringLiteral("@interactive"), 5000);
        QVERIFY(local.popupVisible());
        // The common prefix cannot grow further: Tab now commits the row.
        local.key(Qt::Key_Tab);
        QTRY_COMPARE_WITH_TIMEOUT(local.bridge->coreText(), QStringLiteral("// @interactive"), 5000);
        QVERIFY(!local.popupVisible());
        QVERIFY(local.bridge->hasPendingExpansion());
        // The armed expansion lands inside the directive's parentheses.
        local.key(Qt::Key_Tab);
        QTRY_COMPARE_WITH_TIMEOUT(local.bridge->coreText(),
                                  QStringLiteral("// @interactive-range()"), 5000);
        const int caret = local.edit->property("cursorPosition").toInt();
        QCOMPARE(caret, local.bridge->coreText().indexOf(QLatin1Char('(')) + 1);
    }

    // Ctrl+Space with no language client shows the local catalog; a mouse
    // click commits a row (emphasized dialect call color/bold, no-parameter
    // caret after the closing parenthesis).
    void explicitCatalogMouseClickCommits() {
        LocalView local;
        QVERIFY2(local.load(), "Builder.Editor view failed to load");
        local.bridge->loadText(QString());
        QCoreApplication::processEvents();
        local.setCursor(0);

        local.type(QStringLiteral("checkpoint"));
        QCoreApplication::processEvents();
        QVERIFY(!local.popupVisible());
        local.key(Qt::Key_Space, Qt::ControlModifier);
        QTRY_VERIFY_WITH_TIMEOUT(local.popupVisible(), 5000);
        QCOMPARE(local.popupCurrentText(), QStringLiteral("checkpoint()"));

        (void)local.view->grabWindow(); // force ListView delegate polish
        QTRY_VERIFY_WITH_TIMEOUT(findSymbolText(local.popup, QStringLiteral("checkpoint()")) != nullptr, 5000);
        QObject* symbol = findSymbolText(local.popup, QStringLiteral("checkpoint()"));
        QVERIFY(symbol != nullptr);
        QVERIFY(symbol->property("font").value<QFont>().bold());
        QCOMPARE(symbol->property("color").value<QColor>(), local.palette->emphasizedCall());

        auto* symbolItem = qobject_cast<QQuickItem*>(symbol);
        QVERIFY(symbolItem != nullptr);
        const QPoint clickPoint = symbolItem->mapToScene(
            QPointF(symbolItem->property("width").toReal() / 2.0, symbolItem->property("height").toReal() / 2.0)).toPoint();
        QTest::mouseClick(local.view, Qt::LeftButton, Qt::NoModifier, clickPoint);
        QCoreApplication::processEvents();
        QTRY_COMPARE_WITH_TIMEOUT(local.bridge->coreText(), QStringLiteral("checkpoint()"), 5000);
        QCOMPARE(local.edit->property("cursorPosition").toInt(), 12);
    }

    // Committing with a fuzzy (non-prefix) typed filter deletes the typed
    // prefix through cmdCommitCompletion's typed-prefix fallback. This is
    // the case that fails when the commit is made without the typed prefix.
    void fuzzyTypedPrefixCommitDeletesTypedText() {
        LocalView local;
        QVERIFY2(local.load(), "Builder.Editor view failed to load");
        local.bridge->loadText(QString());
        QCoreApplication::processEvents();
        local.setCursor(0);

        local.type(QStringLiteral("init"));
        local.key(Qt::Key_Space, Qt::ControlModifier);
        QTRY_VERIFY_WITH_TIMEOUT(local.popupVisible(), 5000);
        int target = -1;
        const QVariantList items = local.popupItems();
        for (int i = 0; i < items.size(); ++i) {
            if (items.at(i).toMap().value(QStringLiteral("insertText")).toString() == QStringLiteral("@init")) {
                target = i;
            }
        }
        QVERIFY(target >= 0);
        while (local.popupCurrentIndex() < target) {
            local.key(Qt::Key_Down);
        }
        QCOMPARE(local.popupCurrentText(), QStringLiteral("@init"));
        local.key(Qt::Key_Return);
        QTRY_COMPARE_WITH_TIMEOUT(local.bridge->coreText(), QStringLiteral("@init\n\n@endinit"), 5000);
    }

    // The open popup follows the word being typed: once nothing matches it is
    // hidden and Enter belongs to the editor again. Results are delivered
    // through the bridge signal, so each answer (or its absence) is exact.
    void popupFollowsTypedWord_data() {
        QTest::addColumn<QString>("source");
        QTest::addColumn<QString>("typed");
        QTest::addColumn<bool>("emptyAnswer");
        QTest::addColumn<bool>("visible");
        QTest::addColumn<QString>("afterEnter");

        QTest::newRow("still matches") << "int wid" << "t" << false << true << "int width";
        QTest::newRow("nothing matches") << "int wid" << "o" << false << false << "int wido\n";
        QTest::newRow("member access") << "frame.wid" << "o" << false << false << "frame.wido\n";
        QTest::newRow("empty answer") << "int wid" << "" << true << false << "int wid\n";
    }
    void popupFollowsTypedWord() {
        QFETCH(QString, source);
        QFETCH(QString, typed);
        QFETCH(bool, emptyAnswer);
        QFETCH(bool, visible);
        QFETCH(QString, afterEnter);
        LocalView local;
        QVERIFY2(local.load(), "Builder.Editor view failed to load");
        local.bridge->loadText(source);
        QCoreApplication::processEvents();
        local.setCursor(source.size());

        // Requested one character earlier: the filter is the word at the caret.
        const auto answer = [&](const QStringList& names) {
            QVariantList items;
            for (const QString& name : names) {
                items.push_back(QVariantMap{{QStringLiteral("insertText"), name}});
            }
            emit local.bridge->completionReady(
                QVariantMap{{QStringLiteral("status"), 0},
                            {QStringLiteral("offset"), local.bridge->utf16ToByteOffset(source.size() - 1)},
                            {QStringLiteral("items"), items}});
            QCoreApplication::processEvents();
        };
        answer({QStringLiteral("width"), QStringLiteral("widest")});
        QVERIFY(local.popupVisible());
        QCOMPARE(local.popupItems().size(), 2);

        local.type(typed);
        if (emptyAnswer) {
            answer({});
        }
        QTRY_COMPARE_WITH_TIMEOUT(local.popupVisible(), visible, 5000);
        local.key(Qt::Key_Return);
        QTRY_COMPARE_WITH_TIMEOUT(local.bridge->coreText(), afterEnter, 5000);
        QVERIFY(!local.popupVisible());
    }

    // Real clangd: explicit completion, Enter commits push_back() with the
    // caret inside the parentheses and requests signature help.
    void clangdCompletionEnterCommitRequestsSignature() {
        QTemporaryDir scratch;
        QVERIFY(scratch.isValid());
        LocalView local;
        QVERIFY2(local.load(), "Builder.Editor view failed to load");
        auto* client = new LanguageClient(local.bridge, makeOptions(scratch.path()), local.bridge);
        local.bridge->setLanguageClient(client);
        client->start();
        QVERIFY2(waitUntilReady(client), describe(client).constData());

        QSignalSpy completionSpy(client, SIGNAL(completionReady(QVariantMap)));
        QSignalSpy signatureSpy(client, SIGNAL(signatureHelpReady(QVariantMap)));
        QSignalSpy diagnosticsSpy(client, SIGNAL(diagnosticsReady()));
        const QString source = QStringLiteral("std::vector<int> v;\nv.push_b");
        local.bridge->loadText(QStringLiteral("std::vector<int> v;\nv"));
        QCoreApplication::processEvents();
        // The sync is queued now, so diagnostics of the empty document the
        // client synced first are no longer reported; drop earlier ones.
        diagnosticsSpy.clear();
        // Wait until clangd has analyzed the synced document once.
        QTRY_VERIFY_WITH_TIMEOUT(diagnosticsSpy.count() >= 1, kClangdTimeoutMs);
        local.setCursor(QStringLiteral("std::vector<int> v;\nv").size());
        auto popupListsPushBack = [&local] {
            for (const QVariant& item : local.popupItems()) {
                if (item.toMap().value(QStringLiteral("insertText")).toString() == QStringLiteral("push_back()")) {
                    return true;
                }
            }
            return false;
        };
        const auto pushBackShown = [&] { return local.popupVisible() && popupListsPushBack(); };
        const auto askExplicitly = [&local] {
            if (local.popupVisible()) {
                local.key(Qt::Key_Escape);
            }
            local.key(Qt::Key_Space, Qt::ControlModifier);
        };
        // Member access requests immediately while typing ".push_b".
        bool typed = false;
        const bool shownWhileTyping = askUntilShown(client, completionSpy, pushBackShown, [&] {
            if (std::exchange(typed, true)) {
                askExplicitly();
            } else {
                local.type(QStringLiteral(".push_b"));
            }
        });
        QVERIFY2(shownWhileTyping, describe(client, completionSpy).constData());
        local.key(Qt::Key_Escape);
        QVERIFY(!local.popupVisible());
        QCOMPARE(local.bridge->coreText(), source);

        // Explicit completion at the same caret shows it again for commit.
        QVERIFY2(askUntilShown(client, completionSpy, pushBackShown, askExplicitly),
                 describe(client, completionSpy).constData());
        int guard = 0;
        while (local.popupCurrentText() != QStringLiteral("push_back()") && guard++ < 100) {
            local.key(Qt::Key_Down);
        }
        QCOMPARE(local.popupCurrentText(), QStringLiteral("push_back()"));

        local.key(Qt::Key_Return);
        QTRY_COMPARE_WITH_TIMEOUT(local.bridge->coreText(),
                                  QStringLiteral("std::vector<int> v;\nv.push_back()"), 5000);
        QCOMPARE(local.edit->property("cursorPosition").toInt(),
                 local.bridge->coreText().indexOf(QLatin1Char('(')) + 1);
        QTRY_VERIFY_WITH_TIMEOUT(signatureSpy.count() >= 1, kClangdTimeoutMs);
        const QVariantMap signature = signatureSpy.first().first().toMap();
        QCOMPARE(signature.value(QStringLiteral("status")).toInt(), 0);
        QVERIFY(signature.value(QStringLiteral("label")).toString().contains(QStringLiteral("push_back")));
    }

    // A completion whose request offset no longer applies (caret moved over
    // characters outside [identifier , whitespace]) and a completion that
    // arrives while unfocused must not be shown. Both fail if the legacy
    // position/focus guards in the presentation are dropped.
    void staleAndUnfocusedCompletionNotShown() {
        QTemporaryDir scratch;
        QVERIFY(scratch.isValid());
        LocalView local;
        QVERIFY2(local.load(), "Builder.Editor view failed to load");
        auto* client = new LanguageClient(local.bridge, makeOptions(scratch.path()), local.bridge);
        local.bridge->setLanguageClient(client);
        client->start();
        QVERIFY2(waitUntilReady(client), describe(client).constData());

        const QString source = QStringLiteral("int good = 1;\nint other = 2;\n");
        local.bridge->loadText(source);
        QCoreApplication::processEvents();
        QVERIFY(!local.popupVisible());

        // Request at byte 4, then move the caret (no edit) past ';' and '=':
        // completionStillApplies rejects the late result.
        QSignalSpy completionSpy(client, SIGNAL(completionReady(QVariantMap)));
        client->requestCompletion(4, QStringLiteral("int").toStdString(), false);
        local.setCursor(14);
        QTRY_VERIFY_WITH_TIMEOUT(completionSpy.count() >= 1, kClangdTimeoutMs);
        QCoreApplication::processEvents();
        QVERIFY(!local.popupVisible());

        // Unfocused: request at the caret itself (position still applies),
        // but the editor has no focus, so nothing is shown.
        local.edit->setFocus(false);
        QCoreApplication::processEvents();
        QVERIFY(!local.edit->property("activeFocus").toBool());
        const int countBefore = completionSpy.count();
        const int caretByte = local.bridge->utf16ToByteOffset(local.edit->property("cursorPosition").toInt());
        client->requestCompletion(static_cast<size_t>(caretByte), "", false);
        QTRY_VERIFY_WITH_TIMEOUT(completionSpy.count() > countBefore, kClangdTimeoutMs);
        QCoreApplication::processEvents();
        QVERIFY(!local.popupVisible());
        local.edit->forceActiveFocus();
        QCoreApplication::processEvents();

        // Document changed before the result: the client revision guard
        // drops it, so nothing is shown either.
        local.bridge->loadText(source);
        QCoreApplication::processEvents();
        local.setCursor(0);
        client->requestCompletion(4, QStringLiteral("int").toStdString(), false);
        local.type(QStringLiteral(";"));
        QTest::qWait(1500);
        QVERIFY(!local.popupVisible());
    }

    // Signature overlay: a label that does not name the call before the
    // caret is never shown; a matching label shows with the active
    // parameter bold, advancing at the comma boundary; typing '(' requests
    // a real signature and ')' hides it.
    void signatureOverlayMatchingAndCommaBoundary() {
        QTemporaryDir scratch;
        QVERIFY(scratch.isValid());
        LocalView local;
        QVERIFY2(local.load(), "Builder.Editor view failed to load");
        auto* client = new LanguageClient(local.bridge, makeOptions(scratch.path()), local.bridge);
        local.bridge->setLanguageClient(client);
        client->start();
        QVERIFY2(waitUntilReady(client), describe(client).constData());

        const QString source = QStringLiteral("double r = std::clamp(1.0, 0.0, 2.0);\nint total = 1;\n");
        local.bridge->loadText(source);
        QCoreApplication::processEvents();

        // Capture the current service revision through a real request.
        const std::string sourceUtf8 = source.toStdString();
        const size_t requestByte = sourceUtf8.find("clamp(") + 6;
        QSignalSpy signatureSpy(client, SIGNAL(signatureHelpReady(QVariantMap)));
        client->requestSignatureHelp(requestByte);
        QTRY_VERIFY_WITH_TIMEOUT(signatureSpy.count() >= 1, kClangdTimeoutMs);
        const qulonglong revision = signatureSpy.first().first().toMap()
            .value(QStringLiteral("revision")).toULongLong();
        QVERIFY(revision > 0);

        const int clampCaret = source.indexOf(QStringLiteral("clamp(")) + 6;
        local.setCursor(clampCaret);
        const int clampByte = local.bridge->utf16ToByteOffset(clampCaret);

        auto deliver = [&](const QString& label, const QStringList& parameters) {
            builder::engine::SignatureHelp result;
            result.status = builder::engine::ResultStatus::Ok;
            result.revision = revision;
            result.offset = static_cast<size_t>(clampByte);
            result.label = label.toStdString();
            for (const QString& parameter : parameters) {
                result.parameterLabels.push_back(parameter.toStdString());
            }
            client->deliverSignatureHelp(result);
            QCoreApplication::processEvents();
        };

        // Mismatched label: signatureMatches rejects it, nothing is shown.
        deliver(QStringLiteral("int total(int value)"), {QStringLiteral("int value")});
        QVERIFY(!local.signatureVisible());

        // Matching label: shown, first parameter active/bold.
        deliver(QStringLiteral("double std::clamp(double value, double lo, double hi)"),
                {QStringLiteral("double value"), QStringLiteral("double lo"), QStringLiteral("double hi")});
        QVERIFY(local.signatureVisible());
        QVERIFY(local.signature->property("beforeText").toString().contains(QStringLiteral("clamp")));
        QCOMPARE(local.signature->property("activeText").toString(), QStringLiteral("double value"));

        // Caret right after the first comma: the boundary path advances the
        // active (bold) parameter synchronously from the cached label.
        local.setCursor(source.indexOf(QStringLiteral("1.0,")) + 4);
        QVERIFY(local.signatureVisible());
        QCOMPARE(local.signature->property("activeText").toString(), QStringLiteral("double lo"));

        // Leaving the parentheses hides the overlay.
        local.setCursor(source.indexOf(QStringLiteral("2.0)")) + 4);
        QVERIFY(!local.signatureVisible());

        // Real request path: typing '(' asks clangd and shows its label;
        // typing ')' hides and clears it.
        local.bridge->loadText(QStringLiteral("checkpoint"));
        QCoreApplication::processEvents();
        local.setCursor(10);
        const auto checkpointShown = [&local] {
            return local.signatureVisible()
                && local.root->property("signatureLabelText").toString().contains(QStringLiteral("checkpoint"));
        };
        QSignalSpy answers(client, SIGNAL(signatureHelpReady(QVariantMap)));
        bool typed = false;
        const bool signatureShown = askUntilShown(client, answers, checkpointShown, [&] {
            if (std::exchange(typed, true)) {
                client->requestSignatureHelp(static_cast<size_t>(
                    local.bridge->utf16ToByteOffset(local.edit->property("cursorPosition").toInt())));
            } else {
                local.type(QStringLiteral("("));
            }
        });
        QVERIFY2(signatureShown, describe(client, answers).constData());
        local.type(QStringLiteral(")"));
        QTRY_VERIFY_WITH_TIMEOUT(!local.signatureVisible(), 5000);
    }

    // A warning tooltip is labelled and colored as a warning, not as an error.
    void warningTooltip() {
        LocalView local;
        QVERIFY2(local.load(), "Builder.Editor view failed to load");
        local.bridge->loadText(QStringLiteral("const int fixed = 3;\n"));
        QCoreApplication::processEvents();
        builder::contracts::Diagnostic warning;
        warning.range = builder::contracts::ByteRange{0, 20};
        warning.severity = builder::contracts::Severity::Warning;
        warning.message = "No slider for 'fixed'";
        local.bridge->applyDiagnostics({warning});
        local.setCursor(12);
        QTRY_VERIFY_WITH_TIMEOUT(local.tooltipVisible(), 8000);
        QCOMPARE(local.tooltipPlainText(), QStringLiteral("Warning: No slider for 'fixed'"));
        const QList<QObject*> texts = findByObjectName(local.tooltip, QStringLiteral("hoverTooltipText"));
        QCOMPARE(texts.size(), 1);
        QCOMPARE(texts.first()->property("color").value<QColor>(), local.palette->warningText());
    }

    // Hover: diagnostic (error color) first, then built-in help (including
    // '@' tokens), then the clangd hover; the mouse path is suppressed by
    // the 2 s keyboard lockout and works after it expires.
    void hoverTooltipPaths() {
        QTemporaryDir scratch;
        QVERIFY(scratch.isValid());
        LocalView local;
        QVERIFY2(local.load(), "Builder.Editor view failed to load");
        auto* client = new LanguageClient(local.bridge, makeOptions(scratch.path()), local.bridge);
        local.bridge->setLanguageClient(client);
        client->start();
        QVERIFY2(waitUntilReady(client), describe(client).constData());

        // Diagnostic at the caret.
        const QString broken = QStringLiteral("int broken = undefined_name;\nint good = 1;\n");
        local.bridge->loadText(broken);
        QCoreApplication::processEvents();
        const int undefinedPos = broken.indexOf(QStringLiteral("undefined_name"));
        QTRY_VERIFY_WITH_TIMEOUT(!local.bridge->diagnosticAt(undefinedPos).isEmpty(), kClangdTimeoutMs);
        local.setCursor(undefinedPos + 2);
        QTRY_VERIFY_WITH_TIMEOUT(local.tooltipVisible(), 8000);
        QVERIFY(local.tooltipPlainText().startsWith(QStringLiteral("Error:")));
        QVERIFY(local.tooltipPlainText().contains(QStringLiteral("undefined_name")));
        QCOMPARE(local.tooltip->property("severity").toString(), QStringLiteral("error"));
        const QList<QObject*> tooltipTexts = findByObjectName(local.tooltip, QStringLiteral("hoverTooltipText"));
        QCOMPARE(tooltipTexts.size(), 1);
        QCOMPARE(tooltipTexts.first()->property("color").value<QColor>(), local.palette->errorUnderline());
        // Typing hides the tooltip.
        local.type(QStringLiteral("x"));
        QVERIFY(!local.tooltipVisible());

        // Built-in help for a catalog call.
        const QString getter = QStringLiteral("checkpoint();\n");
        local.bridge->loadText(getter);
        QCoreApplication::processEvents();
        local.setCursor(getter.indexOf(QStringLiteral("checkpoint")) + 1);
        QTRY_VERIFY_WITH_TIMEOUT(local.tooltipVisible(), 8000);
        QVERIFY(local.tooltipPlainText().contains(QStringLiteral("void checkpoint")));

        // Built-in help for an '@' keyword token.
        local.bridge->loadText(QStringLiteral("@init\n"));
        QCoreApplication::processEvents();
        local.setCursor(3);
        QTRY_VERIFY_WITH_TIMEOUT(local.tooltipVisible(), 8000);
        QVERIFY(local.tooltipPlainText().contains(QStringLiteral("Script lifecycle")));

        // Clangd hover for an ordinary identifier. A hover answered from an
        // unparsed snapshot is empty and the one-shot cursor-hover timer
        // does not retry, so re-place the caret (restarting the timer) until
        // the parsed document answers.
        const QString plain = QStringLiteral("int broken = 1;\n");
        local.bridge->loadText(plain);
        QCoreApplication::processEvents();
        const int brokenPos = plain.indexOf(QStringLiteral("broken")) + 1;
        bool clangdHoverShown = false;
        for (int attempt = 0; attempt < 10 && !clangdHoverShown; ++attempt) {
            local.setCursor(brokenPos + (attempt % 2));
            for (int i = 0; i < 10 && !clangdHoverShown; ++i) {
                QTest::qWait(200);
                clangdHoverShown = local.tooltipVisible()
                    && local.tooltipPlainText().contains(QStringLiteral("broken"));
            }
        }
        QVERIFY(clangdHoverShown);

        // Mouse hover: suppressed inside the 2 s keyboard lockout...
        const QString words = QStringLiteral("int broken = 1;\nint other = 2;\n");
        local.bridge->loadText(words);
        QCoreApplication::processEvents();
        local.setCursor(words.size());
        local.key(Qt::Key_Right);
        const int otherPos = words.indexOf(QStringLiteral("other")) + 2;
        QTest::mouseMove(local.view, local.windowPointForPosition(otherPos));
        QTest::qWait(1100);
        QVERIFY(!local.tooltipVisible());
        // ...and live after it expires (fresh mouse motion over the word).
        QTest::qWait(1300);
        QTest::mouseMove(local.view, local.windowPointForPosition(otherPos + 1));
        QTRY_VERIFY_WITH_TIMEOUT(local.tooltipVisible() && local.tooltipPlainText().contains(QStringLiteral("other")),
                                 10000);
    }

    // Playground design parity: the hover tooltip and signature help use
    // the surface fill, CONTROL_RADIUS and UI font (not the gray workspace
    // surface / mono face), the tooltip height tightly hugs its text, and
    // the completion popup stays inside a short editor even at the bottom
    // line. A very long template annotation elides on the right while the
    // symbol name stays fully visible and never overlaps the annotation.
    void assistSurfacesMatchPlaygroundDesignAndClampInShortEditor() {
        LocalView local;
        QVERIFY2(local.load(), "Builder.Editor view failed to load");
        const double controlRadius =
            Playground::UI::DesignSystemTheme::instance().metric("CONTROL_RADIUS");

        // Hover tooltip through the built-in help path.
        const QString helper = QStringLiteral("checkpoint();\n");
        local.bridge->loadText(helper);
        QCoreApplication::processEvents();
        local.setCursor(helper.indexOf(QStringLiteral("checkpoint")) + 1);
        QTRY_VERIFY_WITH_TIMEOUT(local.tooltipVisible(), 8000);
        QCOMPARE(local.tooltip->property("color").value<QColor>(), local.palette->surface());
        QCOMPARE(local.tooltip->property("radius").toDouble(), controlRadius);
        QVERIFY(local.tooltip->property("clip").toBool());
        const QList<QObject*> tooltipTexts =
            findByObjectName(local.tooltip, QStringLiteral("hoverTooltipText"));
        QCOMPARE(tooltipTexts.size(), 1);
        QObject* tooltipText = tooltipTexts.first();
        const QFont tooltipFont = tooltipText->property("font").value<QFont>();
        QVERIFY2(tooltipFont.family().contains(QStringLiteral("Inter"), Qt::CaseInsensitive),
                 qPrintable(QStringLiteral("tooltip font family=%1").arg(tooltipFont.family())));
        QCOMPARE(tooltipFont.pixelSize(), 12);
        const double tooltipHeight = local.tooltip->property("height").toDouble();
        const double tooltipTextHeight = tooltipText->property("contentHeight").toDouble();
        QVERIFY2(tooltipHeight >= tooltipTextHeight + 12 - 0.5
                     && tooltipHeight <= tooltipTextHeight + 12 + 2.5,
                 qPrintable(QStringLiteral("tooltip height=%1 textHeight=%2")
                                .arg(tooltipHeight)
                                .arg(tooltipTextHeight)));
        const double tooltipY = local.tooltip->property("y").toDouble();
        const double rootHeight = local.root->property("height").toDouble();
        QVERIFY(tooltipY >= 0 && tooltipY + tooltipHeight <= rootHeight + 0.5);

        // Signature help shares the tooltip surface.
        QCOMPARE(local.signature->property("color").value<QColor>(), local.palette->surface());
        QCOMPARE(local.signature->property("radius").toDouble(), controlRadius);
        QVERIFY(local.signature->property("clip").toBool());

        // Short editor, caret on the last line, long template annotation.
        local.view->resize(700, 200);
        QCoreApplication::processEvents();
        QString manyLines;
        for (int i = 0; i < 30; ++i) {
            manyLines += QStringLiteral("int x%1 = %1;\n").arg(i);
        }
        local.bridge->loadText(manyLines);
        QCoreApplication::processEvents();
        local.setCursor(manyLines.size());
        QCoreApplication::processEvents();
        (void)local.view->grabWindow();

        const QString longAnnotation =
            QStringLiteral("<typename Elem, unsigned long Maxcode, codecvt_mode Mode>");
        QVariantList items;
        items.append(QVariantMap{{QStringLiteral("insertText"), QStringLiteral("codecvt_utf8")},
                                 {QStringLiteral("annotation"), longAnnotation},
                                 {QStringLiteral("kind"), QStringLiteral("Function")}});
        items.append(QVariantMap{{QStringLiteral("insertText"), QStringLiteral("cout")},
                                 {QStringLiteral("annotation"), QStringLiteral("ostream")},
                                 {QStringLiteral("kind"), QStringLiteral("Variable")}});
        for (int i = 2; i < 12; ++i) {
            items.append(QVariantMap{
                {QStringLiteral("insertText"), QStringLiteral("filler%1()").arg(i)},
                {QStringLiteral("annotation"),
                 QStringLiteral("filler annotation %1 with a fairly long description").arg(i)},
                {QStringLiteral("kind"), QStringLiteral("Function")}});
        }
        local.root->setProperty("completionVisibleItems", items);
        local.root->setProperty("completionCurrentIndex", 0);
        QCoreApplication::processEvents();
        QVERIFY(QMetaObject::invokeMethod(local.root, "showCompletionPopup"));
        QTRY_VERIFY_WITH_TIMEOUT(local.popupVisible(), 5000);
        (void)local.view->grabWindow();
        QCoreApplication::processEvents();

        const double shortRootHeight = local.root->property("height").toDouble();
        const double shortRootWidth = local.root->property("width").toDouble();
        QVERIFY(shortRootHeight < 250);
        QCOMPARE(local.popup->property("color").value<QColor>(), local.palette->surface());
        QCOMPARE(local.popup->property("radius").toDouble(), controlRadius);
        QVERIFY(local.popup->property("clip").toBool());
        QCOMPARE(findByObjectName(local.popup, QStringLiteral("completionPopupScrollBar")).size(), 1);
        const double popupX = local.popup->property("x").toDouble();
        const double popupY = local.popup->property("y").toDouble();
        const double popupWidth = local.popup->property("width").toDouble();
        const double popupHeight = local.popup->property("height").toDouble();
        QVERIFY2(popupY >= 0 && popupY + popupHeight <= shortRootHeight + 0.5,
                 qPrintable(QStringLiteral("popup y=%1 height=%2 rootHeight=%3")
                                .arg(popupY)
                                .arg(popupHeight)
                                .arg(shortRootHeight)));
        QVERIFY(popupX >= 0 && popupX + popupWidth <= shortRootWidth - 16 + 0.5);
        QVERIFY(popupWidth <= 340.0);
        QVERIFY(popupHeight <= shortRootHeight - 8 + 0.5);

        // The symbol keeps priority over the long annotation: fully
        // visible, while the annotation elides and never overlaps it.
        QTRY_VERIFY_WITH_TIMEOUT(findSymbolText(local.popup, QStringLiteral("codecvt_utf8")) != nullptr,
                                 5000);
        QObject* symbol = findSymbolText(local.popup, QStringLiteral("codecvt_utf8"));
        QVERIFY(symbol != nullptr);
        const double symbolX = symbol->property("x").toDouble();
        const double symbolWidth = symbol->property("width").toDouble();
        const double symbolImplicit = symbol->property("implicitWidth").toDouble();
        QVERIFY2(symbolWidth >= symbolImplicit - 0.5,
                 qPrintable(QStringLiteral("symbolWidth=%1 implicit=%2")
                                .arg(symbolWidth)
                                .arg(symbolImplicit)));
        QObject* annotation = nullptr;
        for (QObject* candidate : findByObjectName(local.popup, QStringLiteral("completionAnnotationText"))) {
            if (candidate->property("text").toString() == longAnnotation) {
                annotation = candidate;
            }
        }
        QVERIFY(annotation != nullptr);
        QVERIFY(annotation->property("visible").toBool());
        const double annotationX = annotation->property("x").toDouble();
        const double annotationWidth = annotation->property("width").toDouble();
        const double annotationImplicit = annotation->property("implicitWidth").toDouble();
        QVERIFY2(annotationWidth < annotationImplicit,
                 qPrintable(QStringLiteral("annotationWidth=%1 implicit=%2")
                                .arg(annotationWidth)
                                .arg(annotationImplicit)));
        QVERIFY(annotationWidth >= 24);
        QVERIFY(annotationX >= symbolX + symbolWidth - 0.5);

        // A short annotation fits in full beside its symbol.
        QObject* coutSymbol = findSymbolText(local.popup, QStringLiteral("cout"));
        QVERIFY(coutSymbol != nullptr);
        QVERIFY(coutSymbol->property("width").toDouble()
                >= coutSymbol->property("implicitWidth").toDouble() - 0.5);
        QObject* coutAnnotation = nullptr;
        for (QObject* candidate : findByObjectName(local.popup, QStringLiteral("completionAnnotationText"))) {
            if (candidate->property("text").toString() == QStringLiteral("ostream")) {
                coutAnnotation = candidate;
            }
        }
        QVERIFY(coutAnnotation != nullptr);
        QVERIFY(coutAnnotation->property("width").toDouble()
                >= coutAnnotation->property("implicitWidth").toDouble() - 0.5);
        QVERIFY(coutAnnotation->property("x").toDouble()
                >= coutSymbol->property("x").toDouble() + coutSymbol->property("width").toDouble() - 0.5);
    }

    // Teardown with an open popup and with a pending completion request is
    // safe: the view (and the client it owns) dies without delivering into
    // dead objects.
    void teardownWithOpenPopupAndPendingRequest() {
        {
            LocalView local;
            QVERIFY2(local.load(), "Builder.Editor view failed to load");
            local.bridge->loadText(QString());
            QCoreApplication::processEvents();
            local.setCursor(0);
            local.type(QStringLiteral("@in"));
            QTRY_VERIFY_WITH_TIMEOUT(local.popupVisible(), 5000);
            delete local.view;
            local.view = nullptr;
            QCoreApplication::processEvents();
        }
        {
            QTemporaryDir scratch;
            QVERIFY(scratch.isValid());
            LocalView local;
            QVERIFY2(local.load(), "Builder.Editor view failed to load");
            auto* client = new LanguageClient(local.bridge, makeOptions(scratch.path()), local.bridge);
            local.bridge->setLanguageClient(client);
            const int stoppedBefore = LanguageClient::stoppedServiceCount();
            client->start();
            QVERIFY2(waitUntilReady(client), describe(client).constData());
            local.bridge->loadText(QStringLiteral("sho"));
            QCoreApplication::processEvents();
            local.setCursor(3);
            local.key(Qt::Key_Space, Qt::ControlModifier); // completion in flight
            delete local.view;
            local.view = nullptr;
            QTRY_VERIFY_WITH_TIMEOUT(LanguageClient::stoppedServiceCount() > stoppedBefore, kClangdTimeoutMs);
            QCoreApplication::processEvents();
        }
    }
};

int main(int argc, char** argv) {
    QApplication app(argc, argv);
    AssistPresentationTests tests;
    return QTest::qExec(&tests, argc, argv);
}

#include "assist_presentation_tests.moc"
