// ScriptEditorView (P4c2b): the QML composition over ScriptEditorModel and
// the embedded CodeEditorView, loaded offscreen in a QQuickView like the
// other editor tests. Build-dependent slots use a real toolchain and skip
// without one (the build_client_tests pattern).
#include "CodeDocumentBridge.h"
#include "DesignSystem.h"
#include "LanguageClient.h"
#include "ScriptEditorModel.h"

#include "builder/engine/toolchain.hpp"
#include "builder/script/build.hpp"
#include "builder/script/language.hpp"

#include <QApplication>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QImage>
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
#include <cmath>
#include <memory>
#include <optional>

Q_IMPORT_QML_PLUGIN(Playground_UIPlugin)
Q_IMPORT_QML_PLUGIN(Builder_EditorPlugin)

namespace {

std::optional<builder::script::ScriptEnvironment> detectEnvironment() {
    builder::engine::LibraryRegistry registry;
    builder::script::ScriptEnvironment environment = builder::script::detectScriptEnvironment(
        builder::engine::ToolPaths{}, builder::engine::ToolchainDefaults{}, registry);
    if (!environment.build.validationError().empty()) {
        return std::nullopt;
    }
    return environment;
}

struct BuildWatcher {
    bool done = false;
    builder::contracts::BuildResult result;

    void watch(ScriptEditorModel* model) {
        QObject::connect(model, &ScriptEditorModel::buildFinished, model,
                         [this](const builder::contracts::BuildResult& buildResult) {
                             result = buildResult;
                             done = true;
                         });
    }

    bool wait(int timeoutMs = 120000) {
        QElapsedTimer timer;
        timer.start();
        while (!done && timer.elapsed() < timeoutMs) {
            QCoreApplication::processEvents();
            QTest::qWait(20);
        }
        return done;
    }
};

QQuickItem* findItem(QObject* root, const char* name) {
    return root ? root->findChild<QQuickItem*>(QString::fromLatin1(name)) : nullptr;
}

// View/Repeater delegates are visual children without QObject parents under
// the view, so findChildren misses them; walk the visual tree instead.
void collectVisualByObjectName(QQuickItem* item, const QString& name, QList<QQuickItem*>& out) {
    if (!item) {
        return;
    }
    for (QQuickItem* child : item->childItems()) {
        if (child->objectName() == name) {
            out.append(child);
        }
        collectVisualByObjectName(child, name, out);
    }
}

void clickItem(QQuickView* view, QQuickItem* item) {
    const QPoint scene = item->mapToScene(QPointF(item->width() / 2.0, item->height() / 2.0)).toPoint();
    QTest::mouseClick(view, Qt::LeftButton, Qt::NoModifier, scene);
}

QString comboText(QQuickItem* combo, int index) {
    QString result;
    QMetaObject::invokeMethod(combo, "textAt", Qt::DirectConnection, Q_RETURN_ARG(QString, result),
                              Q_ARG(int, index));
    return result;
}

struct ViewHandle {
    std::unique_ptr<QQuickView> view;
    QObject* root = nullptr;
    ScriptEditorModel* model = nullptr;
    CodeDocumentBridge* bridge = nullptr;
    QQuickItem* codeEditor = nullptr;
    QQuickItem* edit = nullptr;

    bool load() {
        view = std::make_unique<QQuickView>();
        view->engine()->addImportPath(QStringLiteral(":/qt/qml"));
        view->setResizeMode(QQuickView::SizeRootObjectToView);
        view->loadFromModule(QStringLiteral("Builder.Editor"), QStringLiteral("ScriptEditorView"));
        if (view->status() != QQuickView::Ready) {
            return false;
        }
        view->resize(900, 640);
        view->show();
        if (!QTest::qWaitForWindowExposed(view.get())) {
            return false;
        }
        root = view->rootObject();
        if (!root) {
            return false;
        }
        model = root->property("model").value<ScriptEditorModel*>();
        bridge = root->property("bridge").value<CodeDocumentBridge*>();
        codeEditor = root->property("codeEditor").value<QQuickItem*>();
        edit = codeEditor ? codeEditor->property("textEdit").value<QQuickItem*>() : nullptr;
        return model && bridge && codeEditor && edit;
    }

    QString viewText() const {
        return edit->property("textDocument").value<QQuickTextDocument*>()->textDocument()->toPlainText();
    }

    void setSource(const std::string& source) {
        QVERIFY(model->workspace().replaceText(model->workspace().currentId(), source).isOk());
        QCoreApplication::processEvents();
    }

    void activateTab(const QString& value) {
        QQuickItem* tabs = findItem(root, "ProcessingViewTabs");
        QVERIFY(tabs);
        QVERIFY(QMetaObject::invokeMethod(tabs, "activated", Q_ARG(QString, value)));
        QCoreApplication::processEvents();
    }
};

// Polls grabs until the target card's four outer corner pixels are all on
// the sentinel backdrop (outside the rounded card). Scale-aware, so the
// same check runs at 1x and at 2x (the hidpi ctest entry).
bool cornersStaySentinel(QQuickView* view, QQuickItem* target, const QColor& sentinel) {
    const auto nearSentinel = [&sentinel](const QColor& color) {
        return color.isValid() && std::abs(color.red() - sentinel.red()) < 32
            && std::abs(color.green() - sentinel.green()) < 32
            && std::abs(color.blue() - sentinel.blue()) < 32;
    };
    for (int attempt = 0; attempt < 50; ++attempt) {
        QTest::qWait(50);
        const QImage image = view->grabWindow();
        if (image.isNull() || view->width() <= 0) {
            continue;
        }
        const double scale = double(image.width()) / double(view->width());
        const QPointF origin = target->mapToScene(QPointF(0, 0));
        const int fx = qRound(origin.x() * scale);
        const int fy = qRound(origin.y() * scale);
        const int fw = qRound(target->width() * scale);
        const int fh = qRound(target->height() * scale);
        if (fx < 0 || fy < 0 || fw < 2 || fh < 2 || fx + fw > image.width()
            || fy + fh > image.height()) {
            continue;
        }
        if (nearSentinel(image.pixelColor(fx, fy))
            && nearSentinel(image.pixelColor(fx + fw - 1, fy))
            && nearSentinel(image.pixelColor(fx, fy + fh - 1))
            && nearSentinel(image.pixelColor(fx + fw - 1, fy + fh - 1))) {
            return true;
        }
    }
    return false;
}

QQuickItem* parameterControl(ViewHandle& v, const QString& parameterName, const char* objectName) {
    QQuickItem* page = findItem(v.root, "ProcessingParameterPage");
    if (!page) {
        return nullptr;
    }
    QList<QQuickItem*> rows;
    collectVisualByObjectName(page, QStringLiteral("parameterRow"), rows);
    for (QQuickItem* row : rows) {
        if (row->property("parameterName").toString() == parameterName) {
            QList<QQuickItem*> controls;
            collectVisualByObjectName(row, QString::fromLatin1(objectName), controls);
            return controls.isEmpty() ? nullptr : controls.first();
        }
    }
    return nullptr;
}

} // namespace

class ScriptEditorViewTests : public QObject {
    Q_OBJECT

    QString capturedErrorTitle_;
    QString capturedErrorMessage_;
    int capturedErrorCount_ = 0;
    double capturedSliderValue_ = 0;

private slots:
    void captureErrorOccurred(const QString& title, const QString& message) {
        capturedErrorTitle_ = title;
        capturedErrorMessage_ = message;
        ++capturedErrorCount_;
    }

    void captureSliderValue(double value) { capturedSliderValue_ = value; }

    void initTestCase() { Playground::UI::installDesignSystem(*qApp); }

    void cleanupTestCase() { Playground::UI::resetThemePalette(); }

    void createsAndBindsModelBridge() {
        ViewHandle v;
        QVERIFY2(v.load(), "ScriptEditorView failed to load");
        QCOMPARE(v.model->bridge(), v.bridge);
        const QString expected =
            QString::fromUtf8(builder::script::document::defaultTemplate());
        QCOMPARE(v.bridge->coreText(), expected);
        QCOMPARE(v.viewText(), expected);
        QVERIFY(v.bridge->viewMatchesCore());
        QCOMPARE(v.model->documents().size(), 1);
        QCOMPARE(v.model->currentIndex(), 0);

        // Typing in the embedded editor reaches the workspace document.
        v.edit->forceActiveFocus();
        QVERIFY(v.edit->hasActiveFocus());
        v.edit->setProperty("cursorPosition", 0);
        QTest::keyClick(v.view.get(), 'x');
        QCoreApplication::processEvents();
        const QString workspaceText = QString::fromUtf8(
            v.model->workspace().document(v.model->workspace().currentId())->textView());
        QVERIFY(workspaceText.startsWith(QLatin1Char('x')));
        QVERIFY(v.bridge->viewMatchesCore());
        QVERIFY(v.model->documents().at(0).toMap().value(QStringLiteral("modified")).toBool());

        // A host-assigned model replaces the owned one and binds its bridge.
        auto external = std::make_unique<ScriptEditorModel>();
        v.root->setProperty("model", QVariant::fromValue(external.get()));
        QCoreApplication::processEvents();
        QCOMPARE(v.root->property("model").value<ScriptEditorModel*>(), external.get());
        QCOMPARE(external->bridge(), v.bridge);
        QCOMPARE(v.bridge->coreText(), expected);
        QVERIFY(v.bridge->viewMatchesCore());
    }

    void toolbarHasNoAiPromptButton() {
        ViewHandle v;
        QVERIFY2(v.load(), "ScriptEditorView failed to load");
        QVERIFY(!findItem(v.root, "ProcessingAiPromptButton"));
        QVERIFY(findItem(v.root, "ProcessingToolBar"));
        QVERIFY(findItem(v.root, "ProcessingCompileButton"));
        QVERIFY(findItem(v.root, "ProcessingEnableToggle"));
        QVERIFY(findItem(v.root, "ProcessingExecutionLimits"));
    }

    void loadToggleAndLimitsRequests() {
        ViewHandle v;
        QVERIFY2(v.load(), "ScriptEditorView failed to load");
        QQuickItem* toggle = findItem(v.root, "ProcessingEnableToggle");
        QQuickItem* limits = findItem(v.root, "ProcessingExecutionLimits");
        QVERIFY(toggle && limits);
        // Limits sits at the far right, after the load toggle (legacy order).
        QVERIFY(limits->x() > toggle->x());

        QSignalSpy loadSpy(v.model, &ScriptEditorModel::loadToggleRequested);
        QSignalSpy limitsSpy(v.model, &ScriptEditorModel::limitsRequested);

        QCOMPARE(toggle->property("shownGlyph").toString(), QStringLiteral("plug-disconnected"));
        QCOMPARE(toggle->property("tooltip").toString(), QStringLiteral("Load script"));
        clickItem(v.view.get(), toggle);
        QCOMPARE(loadSpy.count(), 1);
        QCOMPARE(loadSpy.at(0).at(0).toBool(), true);
        QVERIFY(toggle->property("stateToggle").toBool());
        QVERIFY(!toggle->property("checked").toBool());

        v.model->setLoaded(true);
        QCoreApplication::processEvents();
        QCOMPARE(toggle->property("shownGlyph").toString(), QStringLiteral("plug-connected"));
        QCOMPARE(toggle->property("tooltip").toString(), QStringLiteral("Unload script"));
        clickItem(v.view.get(), toggle);
        QCOMPARE(loadSpy.count(), 2);
        QCOMPARE(loadSpy.at(1).at(0).toBool(), false);
        QVERIFY(toggle->property("checked").toBool());
        v.model->setLoaded(false);
        QTRY_VERIFY(!toggle->property("checked").toBool());

        clickItem(v.view.get(), limits);
        QCOMPARE(limitsSpy.count(), 1);
    }

    void buildButtonFollowsCanBuild() {
        auto environment = detectEnvironment();
        if (!environment) {
            QSKIP("no usable compiler toolchain detected");
        }
        QTemporaryDir scratch;
        QVERIFY(scratch.isValid());
        ViewHandle v;
        QVERIFY2(v.load(), "ScriptEditorView failed to load");
        QQuickItem* build = findItem(v.root, "ProcessingCompileButton");
        QVERIFY(build);
        QCOMPARE(build->property("glyph").toString(), QStringLiteral("wrench"));
        QCOMPARE(build->property("tooltip").toString(), QStringLiteral("Build in Script Editor"));
        QVERIFY(!build->property("enabled").toBool()); // no environment yet

        v.model->setEnvironment(*environment);
        v.model->setScratchRoot((scratch.path() + QStringLiteral("/scratch")).toStdString());
        v.setSource("auto img = get().image();\nif (img.isValid()) {\n    show(img);\n}\n");
        QTRY_VERIFY(build->property("enabled").toBool());

        BuildWatcher watcher;
        watcher.watch(v.model);
        clickItem(v.view.get(), build);
        QTRY_VERIFY(v.model->building());
        QTRY_VERIFY(!build->property("enabled").toBool());
        QVERIFY2(watcher.wait(), "build did not finish");
        QCOMPARE(watcher.result.status, builder::contracts::BuildStatus::Succeeded);
        QTRY_VERIFY(!build->property("enabled").toBool()); // clean again
    }

    void documentComboAndDelete() {
        ViewHandle v;
        QVERIFY2(v.load(), "ScriptEditorView failed to load");
        QQuickItem* combo = findItem(v.root, "ProcessingScriptComboBox");
        QQuickItem* add = findItem(v.root, "ProcessingTabAddBtn");
        QQuickItem* remove = findItem(v.root, "ProcessingTabDeleteBtn");
        QVERIFY(combo && add && remove);
        QCOMPARE(combo->property("count").toInt(), 1);
        QCOMPARE(comboText(combo, 0), QStringLiteral("Untitled"));
        QVERIFY(!remove->property("enabled").toBool()); // one document: refused

        clickItem(v.view.get(), add);
        QCoreApplication::processEvents();
        QCOMPARE(v.model->documents().size(), 2);
        QCOMPARE(v.model->currentIndex(), 1);
        QCOMPARE(combo->property("count").toInt(), 2);
        QCOMPARE(comboText(combo, 1), QStringLiteral("Untitled 2"));
        QVERIFY(remove->property("enabled").toBool());

        // The modified marker follows the document title.
        v.setSource("changed\n");
        QCOMPARE(comboText(combo, 1), QStringLiteral("Untitled 2*"));

        // Activating another entry switches the presented document.
        QVERIFY(QMetaObject::invokeMethod(combo, "activated", Q_ARG(int, 0)));
        QTRY_COMPARE(v.model->currentIndex(), 0);
        QTRY_COMPARE(combo->property("currentIndex").toInt(), 0);
        QVERIFY(v.bridge->coreText().startsWith(QStringLiteral("// Native Image Script Template\n")));
        QVERIFY(QMetaObject::invokeMethod(combo, "activated", Q_ARG(int, 1)));
        QTRY_COMPARE(v.model->currentIndex(), 1);
        QCOMPARE(v.bridge->coreText(), QStringLiteral("changed\n"));

        clickItem(v.view.get(), remove);
        QCoreApplication::processEvents();
        QCOMPARE(v.model->documents().size(), 1);
        QCOMPARE(v.model->currentIndex(), 0);
        QVERIFY(!remove->property("enabled").toBool());
        QCOMPARE(combo->property("count").toInt(), 1);
    }

    void tabsSwitchPages() {
        ViewHandle v;
        QVERIFY2(v.load(), "ScriptEditorView failed to load");
        QQuickItem* tabs = findItem(v.root, "ProcessingViewTabs");
        QQuickItem* pages = findItem(v.root, "ProcessingViewPages");
        QQuickItem* frame = findItem(v.root, "ProcessingEditorSurface");
        QQuickItem* codePage = findItem(v.root, "ProcessingEditorContainer");
        QQuickItem* parameterPage = findItem(v.root, "ProcessingParameterPage");
        QVERIFY(tabs && pages && frame && codePage && parameterPage);
        // Explicitly left-aligned inside the one surface frame.
        QCOMPARE(tabs->x(), qreal(0));
        QVERIFY(tabs->width() < frame->width());
        // Integrated header: the execution toolbar sits at the right end of
        // the page-tab row, after the tabs, in build/load/limits order.
        QQuickItem* toolbar = findItem(v.root, "ProcessingToolBar");
        QQuickItem* separator = findItem(v.root, "ProcessingViewSeparator");
        QQuickItem* build = findItem(v.root, "ProcessingCompileButton");
        QQuickItem* toggle = findItem(v.root, "ProcessingEnableToggle");
        QQuickItem* limits = findItem(v.root, "ProcessingExecutionLimits");
        QVERIFY(toolbar && separator && build && toggle && limits);
        QVERIFY(toggle->mapToScene(QPointF(0, 0)).x()
                > tabs->mapToScene(QPointF(tabs->width(), 0)).x());
        QVERIFY(build->x() < toggle->x() && toggle->x() < limits->x());
        {
            const QPointF separatorInFrame = separator->mapToItem(frame, QPointF(0, 0));
            QObject* theme = v.root->property("theme").value<QObject*>();
            QVERIFY(theme);
            const qreal borderWidth = theme->property("metrics").toMap()
                .value(QStringLiteral("CONTROL_BORDER_WIDTH")).toDouble();
            QCOMPARE(separatorInFrame.x(), borderWidth);
            QCOMPARE(separator->width(), frame->width() - 2 * borderWidth);
            const QPointF tabsInFrame = tabs->mapToItem(frame, QPointF(0, 0));
            QCOMPARE(separatorInFrame.y() + separator->height(),
                     tabsInFrame.y() + tabs->height());
            // The selected tab's half-pill sits flush on the separator.
            QList<QQuickItem*> indicators;
            collectVisualByObjectName(tabs, QStringLiteral("tabIndicator"), indicators);
            QVERIFY(!indicators.isEmpty());
            bool pillFlush = false;
            for (QQuickItem* indicator : indicators) {
                const QPointF pillInFrame = indicator->mapToItem(frame, QPointF(0, 0));
                if (indicator->property("visible").toBool()
                    && qAbs(pillInFrame.y() + indicator->height()
                            - (tabsInFrame.y() + tabs->height())) <= 1.0) {
                    pillFlush = true;
                }
            }
            QVERIFY2(pillFlush, "selected half-pill must sit flush on the header separator");
        }
        // At the 380 DIP minimum dock width the tabs and the right-aligned
        // toolbar never overlap, and the toolbar hugs the right inset.
        v.view->resize(380, 480);
        QCoreApplication::processEvents();
        QTest::qWait(50);
        {
            const qreal tabsRight = tabs->mapToScene(QPointF(tabs->width(), 0)).x();
            const qreal toolbarLeft = toolbar->mapToScene(QPointF(0, 0)).x();
            QVERIFY2(tabsRight <= toolbarLeft + 1.0,
                     qPrintable(QStringLiteral("tabs right %1 overlaps toolbar left %2 at 380px")
                                    .arg(tabsRight).arg(toolbarLeft)));
            const QPointF frameOrigin = frame->mapToScene(QPointF(0, 0));
            const qreal toolbarRightInFrame =
                toolbar->mapToScene(QPointF(toolbar->width(), 0)).x() - frameOrigin.x();
            QObject* theme = v.root->property("theme").value<QObject*>();
            QVERIFY(theme);
            const double compactInset = theme->property("metrics").toMap()
                .value(QStringLiteral("LAYOUT_COMPACT_INSET")).toDouble();
            const qreal borderWidth = theme->property("metrics").toMap()
                .value(QStringLiteral("CONTROL_BORDER_WIDTH")).toDouble();
            QVERIFY2(std::abs(toolbarRightInFrame
                              - (frame->width() - borderWidth - compactInset)) <= 2.0,
                     qPrintable(QStringLiteral("toolbar right inset off: %1").arg(toolbarRightInFrame)));
        }
        v.view->resize(900, 640);
        QCoreApplication::processEvents();
        QCOMPARE(tabs->property("currentValue").toString(), QStringLiteral("code"));
        QCOMPARE(pages->property("currentIndex").toInt(), 0);
        QVERIFY(codePage->property("visible").toBool());
        QVERIFY(!parameterPage->property("visible").toBool());

        v.activateTab(QStringLiteral("parameters"));
        QCOMPARE(tabs->property("currentValue").toString(), QStringLiteral("parameters"));
        QCOMPARE(pages->property("currentIndex").toInt(), 1);
        QVERIFY(parameterPage->property("visible").toBool());
        QVERIFY(!codePage->property("visible").toBool());

        v.activateTab(QStringLiteral("code"));
        QCOMPARE(pages->property("currentIndex").toInt(), 0);
        QVERIFY(codePage->property("visible").toBool());
    }

    void editorFrameRadiusInsetAndCorners() {
        ViewHandle v;
        QVERIFY2(v.load(), "ScriptEditorView failed to load");
        QQuickItem* frame = findItem(v.root, "ProcessingEditorSurface");
        QQuickItem* tabs = findItem(v.root, "ProcessingViewTabs");
        QQuickItem* pages = findItem(v.root, "ProcessingViewPages");
        QQuickItem* statusBar = findItem(v.root, "EditorStatusBar");
        QVERIFY(frame && tabs && pages && statusBar && v.codeEditor);

        QObject* theme = v.root->property("theme").value<QObject*>();
        QVERIFY(theme);
        const QVariantMap metrics = theme->property("metrics").toMap();
        const double radiusToken = metrics.value(QStringLiteral("CONTROL_RADIUS")).toDouble();
        const double borderToken = metrics.value(QStringLiteral("CONTROL_BORDER_WIDTH")).toDouble();
        // Native parity: the QSS ProcessingEditorSurface literal is 8px, and
        // CONTROL_RADIUS is the 8px token (TREE_FRAME_RADIUS is 10px).
        QCOMPARE(radiusToken, 8.0);
        QCOMPARE(frame->property("radius").toDouble(), radiusToken);

        // Outer inset: the frame floats SPACE_CONTENT inside the view on
        // every side; inner inset: the frame layout sits flush inside its
        // 1 DIP border, so every separator runs edge-to-edge. The 32 DIP
        // header and the code page margins keep opaque children clear of
        // the 8 DIP corner arcs (verified by the sentinel pixels below).
        const double contentToken = metrics.value(QStringLiteral("SPACE_CONTENT")).toDouble();
        const double tightToken = metrics.value(QStringLiteral("SPACE_TIGHT")).toDouble();
        const double controlHeightToken =
            metrics.value(QStringLiteral("CONTROL_HEIGHT")).toDouble();
        const double compactInsetToken =
            metrics.value(QStringLiteral("LAYOUT_COMPACT_INSET")).toDouble();
        const double cardInsetYToken =
            metrics.value(QStringLiteral("LAYOUT_CARD_INSET_Y")).toDouble();
        const double expectedInnerInset = borderToken;
        const double headerHeight = std::max(28.0, controlHeightToken + 2 * tightToken);
        auto* rootItem = qobject_cast<QQuickItem*>(v.root);
        QVERIFY(rootItem);
        const QPointF frameInRoot = frame->mapToItem(rootItem, QPointF(0, 0));
        QCOMPARE(frameInRoot.x(), contentToken);
        QCOMPARE(frameInRoot.y(), contentToken);
        QCOMPARE(frame->width(), rootItem->width() - 2 * contentToken);
        QCOMPARE(frame->height(), rootItem->height() - 2 * contentToken);

        const QPointF tabsInFrame = tabs->mapToItem(frame, QPointF(0, 0));
        QCOMPARE(tabsInFrame.x(), expectedInnerInset);
        QCOMPARE(tabsInFrame.y(), expectedInnerInset);
        QCOMPARE(tabs->height(), headerHeight);

        QQuickItem* headerSeparator = findItem(v.root, "ProcessingViewSeparator");
        QQuickItem* tabBar = findItem(v.root, "ProcessingTabBar");
        QQuickItem* tabBarSeparator = findItem(v.root, "ProcessingTabBarSeparator");
        QQuickItem* toolbar = findItem(v.root, "ProcessingToolBar");
        QQuickItem* parameterGrid = findItem(v.root, "ProcessingInteractiveGridLayout");
        QVERIFY(headerSeparator && tabBar && tabBarSeparator && toolbar && parameterGrid);
        const QPointF headerSeparatorInFrame = headerSeparator->mapToItem(frame, QPointF(0, 0));
        QCOMPARE(headerSeparatorInFrame.x(), expectedInnerInset);
        QCOMPARE(headerSeparator->width(), frame->width() - 2 * expectedInnerInset);
        QCOMPARE(headerSeparatorInFrame.y() + headerSeparator->height(),
                 tabsInFrame.y() + tabs->height());
        const QPointF toolbarInFrame = toolbar->mapToItem(frame, QPointF(0, 0));
        QVERIFY(toolbarInFrame.y() >= expectedInnerInset);
        QVERIFY(toolbarInFrame.y() + toolbar->height()
                <= expectedInnerInset + headerHeight);

        // Code page file bar: tab-strip margins, then a full-width rule
        // separating it from the editor split.
        const QPointF tabBarInFrame = tabBar->mapToItem(frame, QPointF(0, 0));
        QCOMPARE(tabBarInFrame.x(), expectedInnerInset + contentToken);
        QCOMPARE(tabBarInFrame.y(), expectedInnerInset + headerHeight + cardInsetYToken);
        QCOMPARE(tabBarInFrame.x() + tabBar->width(),
                 frame->width() - expectedInnerInset - compactInsetToken);
        const QPointF tabBarSeparatorInFrame =
            tabBarSeparator->mapToItem(frame, QPointF(0, 0));
        QCOMPARE(tabBarSeparatorInFrame.x(), expectedInnerInset);
        QCOMPARE(tabBarSeparator->width(), frame->width() - 2 * expectedInnerInset);
        QCOMPARE(tabBarSeparatorInFrame.y(),
                 tabBarInFrame.y() + tabBar->height() + cardInsetYToken);

        // The parameter grid rows space by SPACE_ROW.
        QCOMPARE(parameterGrid->property("rowSpacing").toDouble(),
                 metrics.value(QStringLiteral("SPACE_ROW")).toDouble());
        // The status bar paints nothing itself: the frame owns the surface,
        // so its bottom corners stay clean at any scale.
        QCOMPARE(statusBar->property("color").value<QColor>().alpha(), 0);

        const QPointF editorInFrame = v.codeEditor->mapToItem(frame, QPointF(0, 0));
        QCOMPARE(editorInFrame.x(), expectedInnerInset);
        QVERIFY(editorInFrame.y() > expectedInnerInset + headerHeight);
        QCOMPARE(editorInFrame.x() + v.codeEditor->width(),
                 frame->width() - expectedInnerInset);
        const QPointF statusInFrame = statusBar->mapToItem(frame, QPointF(0, 0));
        QCOMPARE(statusInFrame.x(), expectedInnerInset);
        // The page stack fills the inset content area; with the console
        // collapsed the outer splitter gives the frame the full inset
        // height (no handle gap), so the status bar sits flush with the
        // frame's bottom inner edge.
        const QPointF pagesInFrame = pages->mapToItem(frame, QPointF(0, 0));
        QCOMPARE(pagesInFrame.x(), expectedInnerInset);
        QCOMPARE(pagesInFrame.y() + pages->height(), frame->height() - expectedInnerInset);
        QCOMPARE(statusInFrame.y() + statusBar->height(), frame->height() - expectedInnerInset);

        // Sentinel backdrop: recolour only the view background rectangle, so
        // any child painting over a frame corner shows against the backdrop
        // that should show through outside the rounded frame. Sampling is
        // scale-aware, so the same checks run at 1x and at 2x (the hidpi
        // ctest entry sets QT_SCALE_FACTOR=2 before QApplication).
        QQuickItem* backdrop = nullptr;
        for (QQuickItem* child : rootItem->childItems()) {
            if (QLatin1String(child->metaObject()->className()) == QLatin1String("QQuickRectangle")
                && child->width() == rootItem->width() && child->height() == rootItem->height()) {
                backdrop = child;
                break;
            }
        }
        QVERIFY2(backdrop, "view background rectangle not found");
        const QColor sentinel(QStringLiteral("#ff00ff"));
        backdrop->setProperty("color", sentinel);
        QCoreApplication::processEvents();

        const auto nearSentinel = [&sentinel](const QColor& color) {
            return color.isValid() && std::abs(color.red() - sentinel.red()) < 32
                && std::abs(color.green() - sentinel.green()) < 32
                && std::abs(color.blue() - sentinel.blue()) < 32;
        };
        bool grabbed = false;
        // Polls grabs until the target card's four outer corner pixels are
        // all on the sentinel backdrop (outside the rounded card). When
        // asked, also reports whether the code surface painted inside.
        const auto cornersCleanNow = [&](QQuickItem* target, bool sampleCodeContent,
                                         bool* contentPaintedOut) {
            bool cornersClean = false;
            if (contentPaintedOut) {
                *contentPaintedOut = false;
            }
            for (int attempt = 0; attempt < 50; ++attempt) {
                QTest::qWait(50);
                const QImage image = v.view->grabWindow();
                if (image.isNull() || v.view->width() <= 0) {
                    continue;
                }
                grabbed = true;
                const double scale = double(image.width()) / double(v.view->width());
                const QPointF frameOrigin = target->mapToScene(QPointF(0, 0));
                const int fx = qRound(frameOrigin.x() * scale);
                const int fy = qRound(frameOrigin.y() * scale);
                const int fw = qRound(target->width() * scale);
                const int fh = qRound(target->height() * scale);
                if (fx < 0 || fy < 0 || fw < 2 || fh < 2 || fx + fw > image.width()
                    || fy + fh > image.height()) {
                    continue;
                }
                cornersClean = nearSentinel(image.pixelColor(fx, fy))
                    && nearSentinel(image.pixelColor(fx + fw - 1, fy))
                    && nearSentinel(image.pixelColor(fx, fy + fh - 1))
                    && nearSentinel(image.pixelColor(fx + fw - 1, fy + fh - 1));
                bool contentPainted = false;
                if (sampleCodeContent) {
                    const QPointF contentPoint = v.codeEditor->mapToScene(
                        QPointF(v.codeEditor->width() - 5, v.codeEditor->height() - 5));
                    const int cx = qBound(0, int(contentPoint.x() * scale), image.width() - 1);
                    const int cy = qBound(0, int(contentPoint.y() * scale), image.height() - 1);
                    contentPainted = !nearSentinel(image.pixelColor(cx, cy));
                    if (contentPaintedOut) {
                        *contentPaintedOut = contentPainted;
                    }
                }
                if (cornersClean && (!sampleCodeContent || contentPainted)) {
                    break;
                }
            }
            return cornersClean;
        };

        bool contentPainted = false;
        const bool codeCornersClean = cornersCleanNow(frame, true, &contentPainted);
        if (!grabbed) {
            // Same policy as renderScreenshot(): an empty offscreen readback
            // skips only the pixel checks; the layout asserts above still ran.
            QSKIP("offscreen grabWindow returned no image");
        }
        QVERIFY2(contentPainted, "code surface never painted over the sentinel backdrop");
        QVERIFY2(codeCornersClean, "child content paints over a frame corner on the code page");

        // The same four corners stay clean on the parameters page ...
        v.activateTab(QStringLiteral("parameters"));
        QTest::qWait(100);
        QVERIFY2(cornersCleanNow(frame, false, nullptr),
                 "child content paints over a frame corner on the parameters page");

        // ... and with the console expanded as its own card below the
        // editor frame: both cards' four corners stay clean.
        v.activateTab(QStringLiteral("code"));
        v.root->setProperty("splitFraction", 0.7);
        QCoreApplication::processEvents();
        QTest::qWait(100);
        QQuickItem* consolePane = findItem(v.root, "ProcessingConsoleContainer");
        QVERIFY(consolePane);
        QVERIFY2(consolePane->height() > 0, "console must be expanded for the corner check");
        QCOMPARE(consolePane->x(), frame->x());
        QCOMPARE(consolePane->width(), frame->width());
        QCOMPARE(consolePane->y(), frame->y() + frame->height() + 9);
        bool consoleContentPainted = false;
        const bool consoleCornersClean = cornersCleanNow(frame, true, &consoleContentPainted);
        QVERIFY2(consoleContentPainted, "code surface never painted with the console open");
        QVERIFY2(consoleCornersClean, "child content paints over a frame corner with the console open");
        QVERIFY2(cornersCleanNow(consolePane, false, nullptr),
                 "child content paints over a console card corner with the console open");
        v.root->setProperty("splitFraction", 1.0);
    }

    // Fixed scrollbar gutters: the code editor and the console reserve
    // their right scrollbar gutter up front (TextEdit rightPadding for the
    // editor, a constant text width inset for console rows), so entering
    // overflow never rewraps or shifts content. With both scrollbars
    // visible and scrolled to the bottom, neither clipped content nor a
    // thumb touches the rounded card corners (sentinel backdrop).
    void fixedScrollbarGuttersAndOverflowCorners() {
        ViewHandle v;
        QVERIFY2(v.load(), "ScriptEditorView failed to load");
        v.root->setProperty("splitFraction", 0.7);
        QCoreApplication::processEvents();
        QTest::qWait(100);

        QQuickItem* frame = findItem(v.root, "ProcessingEditorSurface");
        QQuickItem* consoleCard = findItem(v.root, "ProcessingConsoleContainer");
        QQuickItem* consoleList = findItem(v.root, "ProcessingConsoleLog");
        QQuickItem* consoleScrollBar = findItem(v.root, "ProcessingConsoleScrollBar");
        QQuickItem* codeScrollBar = findItem(v.root, "codeEditorVerticalScrollBar");
        QVERIFY(frame && consoleCard && consoleList && consoleScrollBar && codeScrollBar);
        QCOMPARE(v.codeEditor->property("verticalScrollBar").value<QObject*>(),
                 static_cast<QObject*>(codeScrollBar));

        QObject* theme = v.root->property("theme").value<QObject*>();
        QVERIFY(theme);
        const QVariantMap metrics = theme->property("metrics").toMap();
        const double contentToken = metrics.value(QStringLiteral("SPACE_CONTENT")).toDouble();
        const double tightToken = metrics.value(QStringLiteral("SPACE_TIGHT")).toDouble();
        const double rowToken = metrics.value(QStringLiteral("SPACE_ROW")).toDouble();
        QCOMPARE(contentToken, 12.0);
        QCOMPARE(tightToken, 4.0);
        QCOMPARE(rowToken, 8.0);

        // The code editor reserves its gutter before any overflow: the
        // reserved width is SPACE_CONTENT + SPACE_TIGHT (16 DIP = the
        // 12 DIP scrollbar track plus a 4 DIP breathing gap), applied as
        // the TextEdit rightPadding, and the bar starts hidden.
        QCOMPARE(v.codeEditor->property("scrollBarGutter").toDouble(),
                 contentToken + tightToken);
        const double rightPaddingBefore = v.edit->property("rightPadding").toDouble();
        QVERIFY2(rightPaddingBefore > 0, "code editor must reserve a right gutter");
        QCOMPARE(rightPaddingBefore, contentToken + tightToken);
        v.setSource("short\n");
        QCoreApplication::processEvents();
        QTest::qWait(100);
        QTRY_VERIFY(!codeScrollBar->property("visible").toBool());
        QVERIFY(codeScrollBar->property("size").toDouble() >= 1.0);
        QCOMPARE(v.edit->property("rightPadding").toDouble(), rightPaddingBefore);

        // The console viewport fills its pane flush (like the code
        // editor's Flickable) and keeps its text inset through the
        // Flickable content margins alone (SPACE_ROW top and bottom),
        // so neither scrollbar gains an anchor inset and a single log
        // line needs no scrollbar.
        QCOMPARE(consoleList->property("topMargin").toDouble(), rowToken);
        QCOMPARE(consoleList->property("bottomMargin").toDouble(), rowToken);
        QCOMPARE(consoleList->y(), 0.0);
        QVERIFY(consoleList->parentItem());
        QCOMPARE(consoleList->parentItem()->height() - (consoleList->y() + consoleList->height()),
                 0.0);
        v.model->console()->append(std::vector<ScriptConsoleModel::Line>{
            {QStringLiteral("first log line"), QStringLiteral("normal"), 0, ""}});
        QCoreApplication::processEvents();
        QTest::qWait(100);
        QList<QQuickItem*> rows;
        collectVisualByObjectName(consoleList, QStringLiteral("consoleRow"), rows);
        QVERIFY(!rows.isEmpty());
        QList<QQuickItem*> firstTexts;
        collectVisualByObjectName(rows.first(), QStringLiteral("consoleRowText"), firstTexts);
        QVERIFY(!firstTexts.isEmpty());
        const qreal consoleTextWidthBefore = firstTexts.first()->width();
        QVERIFY(consoleTextWidthBefore > 0);
        QVERIFY(!consoleScrollBar->property("visible").toBool());

        // Many overflowing lines: the scrollbar appears, the view goes to
        // the bottom, and every visible row's text keeps the exact width
        // reserved before overflow (constant gutter, no rewrap shift).
        std::vector<ScriptConsoleModel::Line> overflow;
        overflow.reserve(120);
        for (int i = 0; i < 120; ++i) {
            overflow.push_back({QStringLiteral("overflow log line %1 with enough words to wrap").arg(i),
                                QStringLiteral("normal"), 0, ""});
        }
        v.model->console()->append(std::move(overflow));
        QCoreApplication::processEvents();
        QTest::qWait(100);
        QTRY_VERIFY(consoleScrollBar->property("visible").toBool());
        QVERIFY(consoleScrollBar->property("size").toDouble() < 1.0);
        QVERIFY(QMetaObject::invokeMethod(consoleList, "positionViewAtEnd"));
        QCoreApplication::processEvents();
        QTest::qWait(100);
        rows.clear();
        collectVisualByObjectName(consoleList, QStringLiteral("consoleRow"), rows);
        QVERIFY(!rows.isEmpty());
        bool sawText = false;
        for (QQuickItem* row : rows) {
            QList<QQuickItem*> texts;
            collectVisualByObjectName(row, QStringLiteral("consoleRowText"), texts);
            if (texts.isEmpty()) {
                continue;
            }
            sawText = true;
            QCOMPARE(texts.first()->width(), consoleTextWidthBefore);
        }
        QVERIFY(sawText);

        // The code editor overflowing: the same constant rightPadding, the
        // scrollbar shown, and the view scrolled to the bottom.
        QString longSource;
        for (int i = 0; i < 200; ++i) {
            longSource += QStringLiteral("int value%1 = %1;\n").arg(i);
        }
        v.setSource(longSource.toStdString());
        QCoreApplication::processEvents();
        QTest::qWait(100);
        QTRY_VERIFY(codeScrollBar->property("visible").toBool());
        QVERIFY(codeScrollBar->property("size").toDouble() < 1.0);
        QCOMPARE(v.edit->property("rightPadding").toDouble(), rightPaddingBefore);
        const int caretEnd = v.viewText().size();
        v.edit->setProperty("cursorPosition", caretEnd);
        QCoreApplication::processEvents();
        QTest::qWait(100);
        QQuickItem* flick = v.codeEditor->property("flickable").value<QQuickItem*>();
        QVERIFY(flick);
        QTRY_VERIFY(flick->property("contentY").toDouble() > 0);

        // Both vertical scrollbars share the exact same 4 DIP top/bottom
        // padding and 4 DIP right padding from their pane edges (the
        // Flickable content margins inset the text, not the bars): with
        // both bars visible, their tracks start and end 4 DIP inside the
        // code Flickable and the console ListView respectively, at the
        // top and at the bottom, on a 12 DIP track (2 + 6 DIP thumb + 4).
        QCOMPARE(codeScrollBar->property("implicitWidth").toDouble(), 12.0);
        QCOMPARE(consoleScrollBar->property("implicitWidth").toDouble(), 12.0);
        QCOMPARE(codeScrollBar->property("leftPadding").toDouble(), 2.0);
        QCOMPARE(codeScrollBar->property("rightPadding").toDouble(), 4.0);
        QCOMPARE(consoleScrollBar->property("rightPadding").toDouble(),
                 codeScrollBar->property("rightPadding").toDouble());
        QCOMPARE(codeScrollBar->property("topPadding").toDouble(), 4.0);
        QCOMPARE(codeScrollBar->property("bottomPadding").toDouble(), 4.0);
        QCOMPARE(consoleScrollBar->property("topPadding").toDouble(),
                 codeScrollBar->property("topPadding").toDouble());
        QCOMPARE(consoleScrollBar->property("bottomPadding").toDouble(),
                 codeScrollBar->property("bottomPadding").toDouble());
        const QPointF codeBarInPane = codeScrollBar->mapToItem(flick, QPointF(0, 0));
        const QPointF consoleBarInPane =
            consoleScrollBar->mapToItem(consoleList, QPointF(0, 0));
        QCOMPARE(codeBarInPane.y() + codeScrollBar->property("topPadding").toDouble(), 4.0);
        QCOMPARE(consoleBarInPane.y() + consoleScrollBar->property("topPadding").toDouble(),
                 4.0);
        QCOMPARE(flick->height() - (codeBarInPane.y() + codeScrollBar->height())
                     + codeScrollBar->property("bottomPadding").toDouble(),
                 4.0);
        QCOMPARE(consoleList->height() - (consoleBarInPane.y() + consoleScrollBar->height())
                     + consoleScrollBar->property("bottomPadding").toDouble(),
                 4.0);
        // Both bars sit flush with their pane's right edge, so the thumb
        // keeps the same 4 DIP clearance from the right border as from
        // the top and bottom edges.
        QCOMPARE(codeBarInPane.x() + codeScrollBar->width(), flick->width());
        QCOMPARE(consoleBarInPane.x() + consoleScrollBar->width(), consoleList->width());

        // Sentinel backdrop: both cards' four outer corners stay on the
        // backdrop with both scrollbars visible (the editor's at maximum
        // scroll, the console's at the end) at this scale.
        auto* rootItem = qobject_cast<QQuickItem*>(v.root);
        QVERIFY(rootItem);
        QQuickItem* backdrop = nullptr;
        for (QQuickItem* child : rootItem->childItems()) {
            if (QLatin1String(child->metaObject()->className()) == QLatin1String("QQuickRectangle")
                && child->width() == rootItem->width() && child->height() == rootItem->height()) {
                backdrop = child;
                break;
            }
        }
        QVERIFY2(backdrop, "view background rectangle not found");
        const QColor sentinel(QStringLiteral("#ff00ff"));
        backdrop->setProperty("color", sentinel);
        QCoreApplication::processEvents();
        const QImage probe = v.view->grabWindow();
        if (probe.isNull()) {
            QSKIP("offscreen grabWindow returned no image");
        }
        QVERIFY2(cornersStaySentinel(v.view.get(), consoleCard, sentinel),
                 "console content or scrollbar paints over a card corner when overflowing");
        QVERIFY2(cornersStaySentinel(v.view.get(), frame, sentinel),
                 "code editor content or scrollbar paints over a frame corner when overflowing");
    }

    void statusBarCaretSaveAndClangd() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        ViewHandle v;
        QVERIFY2(v.load(), "ScriptEditorView failed to load");
        QQuickItem* cursorLabel = findItem(v.root, "EditorStatusCursorPos");
        QQuickItem* fileTypeLabel = findItem(v.root, "EditorStatusFileType");
        QQuickItem* saveLabel = findItem(v.root, "EditorStatusSaveStatus");
        QQuickItem* clangdLabel = findItem(v.root, "EditorStatusClangd");
        QQuickItem* statusBar = findItem(v.root, "EditorStatusBar");
        QVERIFY(cursorLabel && fileTypeLabel && saveLabel && clangdLabel && statusBar);
        QCOMPARE(statusBar->height(), qreal(22));
        QCOMPARE(fileTypeLabel->property("text").toString(), QStringLiteral("C++"));
        QCOMPARE(clangdLabel->property("text").toString(), QStringLiteral("clangd"));
        QCOMPARE(v.bridge->languageState(), QString());

        v.setSource("ab\ncde\nf\n");
        v.edit->setProperty("cursorPosition", 4);
        QCoreApplication::processEvents();
        QTRY_COMPARE(cursorLabel->property("text").toString(), QStringLiteral("Ln 2, Col 2"));
        v.edit->setProperty("cursorPosition", 7);
        QCoreApplication::processEvents();
        QTRY_COMPARE(cursorLabel->property("text").toString(), QStringLiteral("Ln 3, Col 1"));

        QTRY_COMPARE(saveLabel->property("text").toString(), QStringLiteral("Modified"));
        QVERIFY(v.model->saveCurrent(dir.filePath(QStringLiteral("status.pgscript")))
                    .value(QStringLiteral("ok"))
                    .toBool());
        QCoreApplication::processEvents();
        QTRY_COMPARE(saveLabel->property("text").toString(), QStringLiteral("Saved"));

        // A (never started) client publishes its state through the bridge.
        LanguageClient client(v.bridge, builder::engine::LanguageService::Options{});
        v.bridge->setLanguageClient(&client);
        QCoreApplication::processEvents();
        QCOMPARE(v.bridge->languageState(), QStringLiteral("Offline"));
        QTRY_COMPARE(clangdLabel->property("text").toString(), QStringLiteral("clangd: Offline"));
        v.bridge->setLanguageClient(nullptr);
        QCoreApplication::processEvents();
        QCOMPARE(v.bridge->languageState(), QString());
        QTRY_COMPARE(clangdLabel->property("text").toString(), QStringLiteral("clangd"));
    }

    void saveAndOpenErrorsAreReported() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        ViewHandle v;
        QVERIFY2(v.load(), "ScriptEditorView failed to load");
        capturedErrorCount_ = 0;
        QVERIFY(QObject::connect(v.root, SIGNAL(errorOccurred(QString, QString)), this,
                                 SLOT(captureErrorOccurred(QString, QString))));

        // Open error through the host-facing helper.
        bool opened = true;
        QVERIFY(QMetaObject::invokeMethod(v.root, "openScriptFile", Qt::DirectConnection,
                                          Q_RETURN_ARG(bool, opened),
                                          Q_ARG(QString, dir.filePath(QStringLiteral("missing.pgscript")))));
        QVERIFY(!opened);
        QCOMPARE(capturedErrorCount_, 1);
        QCOMPARE(capturedErrorTitle_, QStringLiteral("Load Error"));
        QVERIFY(!capturedErrorMessage_.isEmpty());

        // Untitled save asks the host for a path: no error is reported.
        QVERIFY(QMetaObject::invokeMethod(v.root, "saveCurrentDocument"));
        QCoreApplication::processEvents();
        QCOMPARE(capturedErrorCount_, 1);

        // A failing save (destination directory gone) reports its error.
        const QString subDir = dir.filePath(QStringLiteral("sub"));
        QVERIFY(QDir().mkpath(subDir));
        const QString path = subDir + QStringLiteral("/doc.pgscript");
        {
            QFile file(path);
            QVERIFY(file.open(QIODevice::WriteOnly | QIODevice::Text));
            QVERIFY(file.write("saved text\n") > 0);
        }
        QVERIFY(v.model->openFile(path).value(QStringLiteral("ok")).toBool());
        v.setSource("modified text\n");
        QVERIFY(QDir(subDir).removeRecursively());
        QVERIFY(QMetaObject::invokeMethod(v.root, "saveCurrentDocument"));
        QCoreApplication::processEvents();
        QCOMPARE(capturedErrorCount_, 2);
        QCOMPARE(capturedErrorTitle_, QStringLiteral("Save Error"));
        QVERIFY(!capturedErrorMessage_.isEmpty());
    }

    void emptyParametersState() {
        ViewHandle v;
        QVERIFY2(v.load(), "ScriptEditorView failed to load");
        QQuickItem* label = findItem(v.root, "ProcessingParamEmpty");
        QQuickItem* repeater = findItem(v.root, "parameterRepeater");
        QVERIFY(label && repeater);
        QCOMPARE(repeater->property("count").toInt(), 0);
        v.activateTab(QStringLiteral("parameters"));
        QVERIFY(label->property("visible").toBool());
        QCOMPARE(label->property("text").toString(),
                 QStringLiteral("Build a script to edit its interactive parameters."));
        QCOMPARE(label->property("color").value<QColor>(),
                 Playground::UI::themePalette().value(QStringLiteral("secondaryText")));
    }

    void consoleRevealColorsAndDoubleClick() {
        auto environment = detectEnvironment();
        if (!environment) {
            QSKIP("no usable compiler toolchain detected");
        }
        QTemporaryDir scratch;
        QVERIFY(scratch.isValid());
        ViewHandle v;
        QVERIFY2(v.load(), "ScriptEditorView failed to load");
        v.model->setEnvironment(*environment);
        v.model->setScratchRoot((scratch.path() + QStringLiteral("/scratch")).toStdString());
        v.setSource("// first\nundefinedProbe;\n");

        QQuickItem* consolePane = findItem(v.root, "ProcessingConsoleContainer");
        QQuickItem* consoleList = findItem(v.root, "ProcessingConsoleLog");
        QQuickItem* editorFrame = findItem(v.root, "ProcessingEditorSurface");
        QQuickItem* outerSplitter = findItem(v.root, "ProcessingEditorSplitter");
        QVERIFY(consolePane && consoleList && editorFrame && outerSplitter);
        QCOMPARE(v.root->property("consoleCollapsed").toBool(), true);
        QCOMPARE(consolePane->height(), qreal(0));
        QVERIFY(!consolePane->isVisible());
        QCOMPARE(outerSplitter->property("secondCollapsed").toBool(), true);
        // Zero handle gap: the editor card fills the whole splitter height.
        QCOMPARE(editorFrame->height(), outerSplitter->height());
        QCOMPARE(editorFrame->width(), outerSplitter->width());

        BuildWatcher watcher;
        watcher.watch(v.model);
        clickItem(v.view.get(), findItem(v.root, "ProcessingCompileButton"));
        QVERIFY2(watcher.wait(), "build did not finish");
        QCOMPARE(watcher.result.status, builder::contracts::BuildStatus::Failed);
        QCoreApplication::processEvents();

        // Revealed on the first build at about 132 px (32 DIP header plus
        // about 100 DIP of log area).
        QTRY_VERIFY(!v.root->property("consoleCollapsed").toBool());
        QTRY_VERIFY(consolePane->height() > 70 && consolePane->height() < 150);
        QVERIFY(consolePane->isVisible());
        QCOMPARE(outerSplitter->property("secondCollapsed").toBool(), false);
        // A separate rounded card below the editor frame, outside both pages.
        QCOMPARE(consolePane->x(), editorFrame->x());
        QCOMPARE(consolePane->width(), editorFrame->width());
        QCOMPARE(consolePane->y(), editorFrame->y() + editorFrame->height() + 9);
        QCOMPARE(consolePane->property("radius").toDouble(),
                 editorFrame->property("radius").toDouble());
        QCOMPARE(consolePane->property("color").value<QColor>(),
                 editorFrame->property("color").value<QColor>());
        // Console chrome: transparent header inheriting the card surface,
        // title, rule, Clear and Close.
        QQuickItem* consoleHeader = findItem(v.root, "ProcessingConsoleHeader");
        QQuickItem* consoleTitle = findItem(v.root, "ProcessingConsoleTitle");
        QQuickItem* consoleSeparator = findItem(v.root, "ProcessingConsoleHeaderSeparator");
        QQuickItem* clearButton = findItem(v.root, "ProcessingConsoleClear");
        QQuickItem* closeButton = findItem(v.root, "ProcessingConsoleClose");
        QVERIFY(consoleHeader && consoleTitle && consoleSeparator && clearButton && closeButton);
        QVERIFY(consoleHeader->isVisible() && clearButton->isVisible() && closeButton->isVisible());
        QCOMPARE(consoleTitle->property("text").toString(), QStringLiteral("Console Logs"));
        {
            const QVariantMap metrics = v.root->property("theme").value<QObject*>()
                ->property("metrics").toMap();
            const double expectedHeader = std::max(28.0,
                metrics.value(QStringLiteral("CONTROL_HEIGHT")).toDouble()
                    + 2 * metrics.value(QStringLiteral("SPACE_TIGHT")).toDouble());
            QCOMPARE(consoleHeader->height(), expectedHeader);
            QCOMPARE(consoleHeader->property("color").value<QColor>(),
                     QColor(Qt::transparent));
            const double borderWidth = metrics.value(QStringLiteral("CONTROL_BORDER_WIDTH")).toDouble();
            QCOMPARE(consoleHeader->width(), consolePane->width() - 2 * borderWidth);
            const QPointF separatorInCard = consoleSeparator->mapToItem(consolePane, QPointF(0, 0));
            QCOMPARE(separatorInCard.x(), borderWidth);
            QCOMPARE(separatorInCard.y(), borderWidth + expectedHeader);
        }
        QVERIFY(clearButton->property("enabled").toBool());
        QCOMPARE(closeButton->property("shownGlyph").toString(), QStringLiteral("close"));

        QQuickItem* errorRow = nullptr;
        QQuickItem* errorText = nullptr;
        QQuickItem* commandText = nullptr;
        QList<QQuickItem*> rows;
        collectVisualByObjectName(consoleList, QStringLiteral("consoleRow"), rows);
        for (QQuickItem* row : rows) {
            QList<QQuickItem*> texts;
            collectVisualByObjectName(row, QStringLiteral("consoleRowText"), texts);
            QQuickItem* text = texts.isEmpty() ? nullptr : texts.first();
            if (!text) {
                continue;
            }
            if (row->property("rowStyle").toString() == QStringLiteral("command")) {
                commandText = text;
            }
            if (row->property("rowStyle").toString() == QStringLiteral("error")
                && row->property("rowLine").toInt() == 2) {
                errorRow = row;
                errorText = text;
            }
        }
        QVERIFY2(errorRow && errorText, "no visible error console row for script line 2");
        QVERIFY(commandText);
        const QColor errorTextColor = Playground::UI::themePalette().value(QStringLiteral("errorText"));
        const QColor secondaryColor = Playground::UI::themePalette().value(QStringLiteral("secondaryText"));
        QCOMPARE(errorText->property("color").value<QColor>(), errorTextColor);
        QCOMPARE(commandText->property("color").value<QColor>(), secondaryColor);
        QCOMPARE(errorRow->property("rowFontFamily").toString(),
                 v.root->property("theme").value<QObject*>()->property("fonts").toMap().value(
                     QStringLiteral("FONT_MONO")).toString());
        // 12 px horizontal padding (the SPACE_CONTENT token), none vertical.
        const qreal padding =
            v.root->property("theme").value<QObject*>()->property("metrics").toMap().value(
                QStringLiteral("SPACE_CONTENT")).toDouble();
        QCOMPARE(errorText->x(), padding);
        QCOMPARE(errorRow->height(), errorText->property("implicitHeight").toDouble());
        // Long diagnostics wrap instead of eliding, in the caption face
        // (Text.ElideNone is 3 in Qt's TextElideMode order).
        QCOMPARE(errorText->property("elide").toInt(), 3);
        QVERIFY(errorText->property("wrapMode").toInt() != 0);
        QCOMPARE(errorText->property("font").value<QFont>().pixelSize(),
                 v.root->property("theme").value<QObject*>()->property("fonts").toMap().value(
                     QStringLiteral("FONT_CAPTION")).toInt());

        // Double-click reveals the referenced line and focuses the editor.
        v.edit->setProperty("cursorPosition", 0);
        QCoreApplication::processEvents();
        const QPoint scene = errorRow->mapToScene(
            QPointF(errorRow->width() / 2.0, errorRow->height() / 2.0)).toPoint();
        QTest::mouseDClick(v.view.get(), Qt::LeftButton, Qt::NoModifier, scene);
        QCoreApplication::processEvents();
        QTRY_COMPARE(v.edit->property("cursorPosition").toInt(), 9);
        QVERIFY(v.edit->hasActiveFocus());

        // The separate console card survives a page switch unchanged, and a
        // diagnostic double-click from Interactive Parameters returns to
        // Code Editor before focusing the line.
        const qreal consoleHeightBeforeSwitch = consolePane->height();
        const int consoleCountBeforeSwitch = v.model->console()->count();
        v.activateTab(QStringLiteral("parameters"));
        QCoreApplication::processEvents();
        QVERIFY(consolePane->isVisible());
        QCOMPARE(consolePane->height(), consoleHeightBeforeSwitch);
        QCOMPARE(v.model->console()->count(), consoleCountBeforeSwitch);
        v.edit->setProperty("cursorPosition", 0);
        QCoreApplication::processEvents();
        const QPoint parameterScene = errorRow->mapToScene(
            QPointF(errorRow->width() / 2.0, errorRow->height() / 2.0)).toPoint();
        QTest::mouseDClick(v.view.get(), Qt::LeftButton, Qt::NoModifier, parameterScene);
        QCoreApplication::processEvents();
        QCOMPARE(v.root->property("currentPage").toString(), QStringLiteral("code"));
        QTRY_COMPARE(v.edit->property("cursorPosition").toInt(), 9);
        QVERIFY(v.edit->hasActiveFocus());

        // At the narrow dock width the long error line wraps onto extra
        // lines instead of being elided away.
        v.view->resize(380, 480);
        QCoreApplication::processEvents();
        QTRY_VERIFY(errorText->property("implicitHeight").toDouble() > 22);
        v.view->resize(900, 640);
        QCoreApplication::processEvents();

        // Clear empties the console (and disables itself); Close collapses
        // the card back to the zero-gap full-height editor card.
        const int countBeforeClear = v.model->console()->count();
        QVERIFY(countBeforeClear > 0);
        clickItem(v.view.get(), clearButton);
        QCoreApplication::processEvents();
        QTRY_COMPARE(v.model->console()->count(), 0);
        QVERIFY(!clearButton->property("enabled").toBool());

        clickItem(v.view.get(), closeButton);
        QCoreApplication::processEvents();
        QTRY_VERIFY(v.root->property("consoleCollapsed").toBool());
        QTRY_COMPARE(consolePane->height(), qreal(0));
        QVERIFY(!consolePane->isVisible());
        QCOMPARE(outerSplitter->property("secondCollapsed").toBool(), true);
        QCOMPARE(editorFrame->height(), outerSplitter->height());
    }

    void parametersGrid() {
        auto environment = detectEnvironment();
        if (!environment) {
            QSKIP("no usable compiler toolchain detected");
        }
        QTemporaryDir scratch;
        QVERIFY(scratch.isValid());
        ViewHandle v;
        QVERIFY2(v.load(), "ScriptEditorView failed to load");
        v.model->setEnvironment(*environment);
        v.model->setScratchRoot((scratch.path() + QStringLiteral("/scratch")).toStdString());
        v.setSource("bool flag = true; // @interactive\n"
                    "int gain = 5; // @interactive-range(0, 10)\n"
                    "double ratio = 0.5; // @interactive-range(0.25, 1.5)\n"
                    "double fine = 0.0002; // @interactive-range(0, 0.0004)\n"
                    "int threshold = 2.9; // @interactive-range(0, 10)\n"
                    "double exponent = 2e-4; // @interactive\n"
                    "auto img = get().image();\n"
                    "if (img.isValid()) {\n    show(img);\n}\n");

        BuildWatcher watcher;
        watcher.watch(v.model);
        v.model->build();
        QVERIFY2(watcher.wait(), "build did not finish");
        QCOMPARE(watcher.result.status, builder::contracts::BuildStatus::Succeeded);
        QCOMPARE(v.model->parameters().size(), 6);

        v.activateTab(QStringLiteral("parameters"));
        QTest::qWait(100);
        QQuickItem* repeater = findItem(v.root, "parameterRepeater");
        QVERIFY(repeater);
        QTRY_COMPARE(repeater->property("count").toInt(), 6);
        QVERIFY(!findItem(v.root, "ProcessingParamEmpty")->property("visible").toBool());

        QSignalSpy requested(v.model, &ScriptEditorModel::parameterValueRequested);

        // Bool: the CheckBox shows the display name; toggling reaches the model.
        QQuickItem* checkbox = parameterControl(v, QStringLiteral("flag"), "ProcessingParamCheckBox");
        QVERIFY2(checkbox, "no CheckBox for the bool parameter");
        QCOMPARE(checkbox->property("text").toString(), QStringLiteral("flag"));
        QCOMPARE(checkbox->property("checkState").toInt(), static_cast<int>(Qt::Checked));
        QVERIFY(QMetaObject::invokeMethod(checkbox, "activate"));
        QCoreApplication::processEvents();
        QTRY_COMPARE(v.model->parameters().at(0).toMap().value(QStringLiteral("value")).toDouble(), 0.0);
        QTRY_COMPARE(checkbox->property("checkState").toInt(), static_cast<int>(Qt::Unchecked));
        QCOMPARE(requested.count(), 1);
        QCOMPARE(requested.at(0).at(0).toInt(), 0);
        QCOMPARE(requested.at(0).at(1).toDouble(), 0.0);

        // Numeric int: label + NumericField (int mode) + slider, clamped.
        QQuickItem* field = parameterControl(v, QStringLiteral("gain"), "ProcessingParamSpinBox");
        QQuickItem* slider = parameterControl(v, QStringLiteral("gain"), "ProcessingParamSlider");
        QVERIFY2(field && slider, "no NumericField/slider for the int parameter");
        QCOMPARE(field->property("valueText").toString(), QStringLiteral("5"));
        QCOMPARE(field->property("intMode").toBool(), true);
        QCOMPARE(field->property("minimumText").toString(), QStringLiteral("0"));
        QCOMPARE(field->property("maximumText").toString(), QStringLiteral("10"));
        QCOMPARE(slider->property("value").toDouble(), 5.0);
        QCOMPARE(slider->property("minimum").toDouble(), 0.0);
        QCOMPARE(slider->property("maximum").toDouble(), 10.0);
        QCOMPARE(slider->property("decimals").toInt(), 0);

        QVERIFY(QObject::connect(slider, SIGNAL(valueRequested(double)), this,
                                 SLOT(captureSliderValue(double))));
        QVERIFY(QMetaObject::invokeMethod(slider, "requestValue", Q_ARG(double, 99.0)));
        QCoreApplication::processEvents();
        // The slider itself clamps (the model would clamp a second time).
        QCOMPARE(capturedSliderValue_, 10.0);
        QTRY_COMPARE(v.model->parameters().at(1).toMap().value(QStringLiteral("value")).toDouble(), 10.0);
        QCOMPARE(requested.at(requested.count() - 1).at(1).toDouble(), 10.0);

        slider->forceActiveFocus();
        QVERIFY(slider->hasActiveFocus());
        QTest::keyClick(v.view.get(), Qt::Key_Left);
        QCoreApplication::processEvents();
        QTRY_COMPARE(v.model->parameters().at(1).toMap().value(QStringLiteral("value")).toDouble(), 9.0);
        QTest::keyClick(v.view.get(), Qt::Key_PageUp); // +10 steps, clamped
        QCoreApplication::processEvents();
        QTRY_COMPARE(v.model->parameters().at(1).toMap().value(QStringLiteral("value")).toDouble(), 10.0);

        // NumericField commits reach the model; out-of-range drafts revert.
        field->setProperty("text", QStringLiteral("7"));
        field->setProperty("editing", true);
        QVERIFY(QMetaObject::invokeMethod(field, "commit"));
        QCoreApplication::processEvents();
        QTRY_COMPARE(v.model->parameters().at(1).toMap().value(QStringLiteral("value")).toDouble(), 7.0);
        field->setProperty("text", QStringLiteral("99"));
        field->setProperty("editing", true);
        QVERIFY(QMetaObject::invokeMethod(field, "commit"));
        QCoreApplication::processEvents();
        QCOMPARE(v.model->parameters().at(1).toMap().value(QStringLiteral("value")).toDouble(), 7.0);

        // Decimal parameter: slider steps follow its decimals.
        QQuickItem* ratioSlider = parameterControl(v, QStringLiteral("ratio"), "ProcessingParamSlider");
        QVERIFY(ratioSlider);
        QCOMPARE(ratioSlider->property("decimals").toInt(), 2);
        QVERIFY(QMetaObject::invokeMethod(ratioSlider, "requestValue", Q_ARG(double, 0.876)));
        QCoreApplication::processEvents();
        const double ratio = v.model->parameters().at(2).toMap().value(QStringLiteral("value")).toDouble();
        QVERIFY2(std::abs(ratio - 0.88) < 1e-9, qPrintable(QStringLiteral("ratio=%1").arg(ratio)));

        // The slider and field must both be useful for the four-decimal range.
        auto* fineSlider = parameterControl(v, QStringLiteral("fine"), "ProcessingParamSlider");
        auto* fineField = parameterControl(v, QStringLiteral("fine"), "ProcessingParamSpinBox");
        QVERIFY(fineSlider && fineField);
        fineSlider->forceActiveFocus();
        QVERIFY(fineSlider->hasActiveFocus());
        QTest::keyClick(v.view.get(), Qt::Key_End);
        QTRY_COMPARE(fineField->property("valueText").toString(), QStringLiteral("0.0004"));
        QTest::keyClick(v.view.get(), Qt::Key_Left);
        QTRY_COMPARE(fineField->property("valueText").toString(), QStringLiteral("0.0003"));
        QVERIFY(QMetaObject::invokeMethod(fineField, "requestStep", Q_ARG(QVariant, QVariant(false))));
        QTRY_COMPARE(fineField->property("valueText").toString(), QStringLiteral("0.0002"));

        // The same value written with an exponent has the same field and
        // slider precision, including what End and the field step emit.
        auto* exponentSlider = parameterControl(v, QStringLiteral("exponent"), "ProcessingParamSlider");
        auto* exponentField = parameterControl(v, QStringLiteral("exponent"), "ProcessingParamSpinBox");
        QVERIFY(exponentSlider && exponentField);
        QCOMPARE(exponentField->property("valueText").toString(), QStringLiteral("0.0002"));
        exponentSlider->forceActiveFocus();
        QVERIFY(exponentSlider->hasActiveFocus());
        QTest::keyClick(v.view.get(), Qt::Key_End);
        QTRY_COMPARE(exponentField->property("valueText").toString(), QStringLiteral("0.0004"));
        QCOMPARE(requested.last().at(1).toDouble(), 0.0004);
        QVERIFY(QMetaObject::invokeMethod(exponentField, "requestStep", Q_ARG(QVariant, QVariant(false))));
        QTRY_COMPARE(exponentField->property("valueText").toString(), QStringLiteral("0.0003"));

        auto* threshold = parameterControl(v, QStringLiteral("threshold"), "ProcessingParamSpinBox");
        QVERIFY(threshold);
        QCOMPARE(threshold->property("valueText").toString(), QStringLiteral("2"));
    }

    void themeChangeUpdatesViewAndSlider() {
        // Both white cards follow a live surface change; the console header
        // stays transparent and inherits the console card surface.
        ViewHandle v;
        QVERIFY2(v.load(), "ScriptEditorView failed to load");
        QQuickItem* frame = findItem(v.root, "ProcessingEditorSurface");
        QQuickItem* consoleCard = findItem(v.root, "ProcessingConsoleContainer");
        QQuickItem* consoleHeader = findItem(v.root, "ProcessingConsoleHeader");
        QVERIFY(frame && consoleCard && consoleHeader);
        const QColor factorySurface = Playground::UI::themePalette().value(QStringLiteral("surface"));
        QTRY_COMPARE(frame->property("color").value<QColor>(), factorySurface);
        QTRY_COMPARE(consoleCard->property("color").value<QColor>(), factorySurface);
        QTRY_COMPARE(consoleHeader->property("color").value<QColor>(), QColor(Qt::transparent));
        const QColor patchedSurface(QStringLiteral("#123456"));
        QVERIFY(Playground::UI::setThemePalette({{QStringLiteral("surface"), patchedSurface}}));
        QTRY_COMPARE(frame->property("color").value<QColor>(), patchedSurface);
        QTRY_COMPARE(consoleCard->property("color").value<QColor>(), patchedSurface);
        QTRY_COMPARE(consoleHeader->property("color").value<QColor>(), QColor(Qt::transparent));
        Playground::UI::resetThemePalette();
        QTRY_COMPARE(frame->property("color").value<QColor>(), factorySurface);
        QTRY_COMPARE(consoleCard->property("color").value<QColor>(), factorySurface);
        QTRY_COMPARE(consoleHeader->property("color").value<QColor>(), QColor(Qt::transparent));

        // The parameter slider follows live track/fill/handle role changes.
        QQuickView sliderView;
        sliderView.engine()->addImportPath(QStringLiteral(":/qt/qml"));
        sliderView.setResizeMode(QQuickView::SizeRootObjectToView);
        sliderView.loadFromModule(QStringLiteral("Builder.Editor"), QStringLiteral("ParameterSlider"));
        QVERIFY2(sliderView.status() == QQuickView::Ready, "ParameterSlider failed to load");
        sliderView.resize(300, 48);
        sliderView.show();
        QVERIFY(QTest::qWaitForWindowExposed(&sliderView));
        QObject* slider = sliderView.rootObject();
        QVERIFY(slider);
        slider->setProperty("minimum", 0.0);
        slider->setProperty("maximum", 10.0);
        slider->setProperty("value", 5.0);
        QCoreApplication::processEvents();
        QObject* track = slider->property("track").value<QObject*>();
        QObject* fill = slider->property("fill").value<QObject*>();
        QObject* handle = slider->property("handle").value<QObject*>();
        QVERIFY(track && fill && handle);
        const auto palette = Playground::UI::themePalette();
        QTRY_COMPARE(track->property("color").value<QColor>(),
                     palette.value(QStringLiteral("progressTrack")));
        QTRY_COMPARE(fill->property("color").value<QColor>(),
                     palette.value(QStringLiteral("progressFill")));
        QTRY_COMPARE(slider->property("handleBorderColor").value<QColor>(),
                     palette.value(QStringLiteral("controlBorder")));

        const QColor patchedTrack(QStringLiteral("#aa1001"));
        const QColor patchedFill(QStringLiteral("#aa1002"));
        const QColor patchedBorder(QStringLiteral("#aa1003"));
        QVERIFY(Playground::UI::setThemePalette({{QStringLiteral("progressTrack"), patchedTrack},
                                                 {QStringLiteral("progressFill"), patchedFill},
                                                 {QStringLiteral("controlBorder"), patchedBorder}}));
        QTRY_COMPARE(track->property("color").value<QColor>(), patchedTrack);
        QTRY_COMPARE(fill->property("color").value<QColor>(), patchedFill);
        QTRY_COMPARE(slider->property("handleBorderColor").value<QColor>(), patchedBorder);
        Playground::UI::resetThemePalette();
    }

    void renderScreenshot() {
        ViewHandle v;
        QVERIFY2(v.load(), "ScriptEditorView failed to load");
        QCoreApplication::processEvents();
        QTest::qWait(200);
        const QImage image = v.view->grabWindow();
        if (image.isNull()) {
            QSKIP("offscreen grabWindow returned no image");
        }
        const QString path = QDir(QDir::tempPath()).filePath(QStringLiteral("builder-script-editor-view.png"));
        QVERIFY2(image.save(path), qPrintable(QStringLiteral("could not write ") + path));
        qDebug() << "ScriptEditorView screenshot:" << path;
    }
};

int main(int argc, char** argv) {
    QApplication app(argc, argv);
    ScriptEditorViewTests tests;
    return QTest::qExec(&tests, argc, argv);
}

#include "script_editor_view_tests.moc"
