// Gate 2 (#1053): one static Playground.UI plugin and one theme authority
// across multiple independent QML engines consuming the installed SDK.
//
// Two QQuickViews (each with its own QQmlEngine) load Builder.Editor
// CodeEditorView. Both resolve Ui.Theme; their revision values stay equal to
// each other and to the canonical DesignSystemTheme authority, and a palette
// change through the public Playground::UI::setThemePalette updates the root
// background Rectangle (bound to Ui.Theme.colors.surface) in both views.
#include "DesignSystem.h"
#include "theme/DesignSystemTheme.h"

#include <QApplication>
#include <QColor>
#include <QQmlEngine>
#include <QQuickItem>
#include <QQuickView>
#include <QtQml/qqmlextensionplugin.h>
#include <QtTest>

Q_IMPORT_QML_PLUGIN(Playground_UIPlugin)
Q_IMPORT_QML_PLUGIN(Builder_EditorPlugin)

namespace {
struct ViewHandle {
    QQuickView* view = nullptr;
    QObject* root = nullptr;
    QObject* background = nullptr;
    QObject* theme = nullptr;

    bool load() {
        view = new QQuickView;
        view->engine()->addImportPath(QStringLiteral(":/qt/qml"));
        view->setResizeMode(QQuickView::SizeRootObjectToView);
        view->loadFromModule(QStringLiteral("Builder.Editor"), QStringLiteral("CodeEditorView"));
        if (view->status() != QQuickView::Ready)
            return false;
        view->resize(480, 320);
        view->show();
        if (!QTest::qWaitForWindowExposed(view))
            return false;
        root = view->rootObject();
        if (!root)
            return false;
        background = root->property("background").value<QObject*>();
        theme = root->property("theme").value<QObject*>();
        return background && theme;
    }

    QColor background_color() const {
        return background->property("color").value<QColor>();
    }

    quint64 theme_revision() const {
        return theme->property("revision").toULongLong();
    }

    QString icon(const QString& name) const {
        QString result;
        if (!QMetaObject::invokeMethod(theme, "icon", Qt::DirectConnection,
                                       Q_RETURN_ARG(QString, result),
                                       Q_ARG(QString, name), Q_ARG(int, 24))) {
            return {};
        }
        return result;
    }

    ~ViewHandle() { delete view; }
};
} // namespace

class ThemeAuthorityTests : public QObject {
    Q_OBJECT

    ViewHandle first_;
    ViewHandle second_;

private slots:
    void initTestCase() {
        Playground::UI::installDesignSystem(*qApp);
        Playground::UI::resetThemePalette();
        QVERIFY2(first_.load(), "first Builder.Editor view failed to load");
        QVERIFY2(second_.load(), "second Builder.Editor view failed to load");
        // Two independent QML engines, not one shared engine.
        QVERIFY(first_.view->engine() != second_.view->engine());
    }

    void cleanupTestCase() {
        Playground::UI::resetThemePalette();
    }

    void twoEnginesResolveOneThemeRevision() {
        const auto& authority = Playground::UI::DesignSystemTheme::instance();
        const quint64 revision = first_.theme_revision();
        QCOMPARE(second_.theme_revision(), revision);
        QCOMPARE(revision, authority.revision());
        // Each engine owns its per-engine facade over the same authority.
        QVERIFY(first_.theme != second_.theme);
    }

    void paletteChangeUpdatesBothEditorBackgrounds() {
        const auto& authority = Playground::UI::DesignSystemTheme::instance();
        const QColor factorySurface = Playground::UI::defaultThemePalette().value(QStringLiteral("surface"));
        QVERIFY(factorySurface.isValid());
        QTRY_COMPARE(first_.background_color(), factorySurface);
        QTRY_COMPARE(second_.background_color(), factorySurface);
        const quint64 startRevision = first_.theme_revision();
        QCOMPARE(second_.theme_revision(), startRevision);

        const QColor patched1(QStringLiteral("#123456"));
        QVERIFY(Playground::UI::setThemePalette({{QStringLiteral("surface"), patched1}}));
        QTRY_COMPARE(first_.background_color(), patched1);
        QTRY_COMPARE(second_.background_color(), patched1);
        QVERIFY(first_.theme_revision() > startRevision);
        QCOMPARE(first_.theme_revision(), second_.theme_revision());
        QCOMPARE(first_.theme_revision(), authority.revision());
        QCOMPARE(Playground::UI::themePalette().value(QStringLiteral("surface")), patched1);

        const QColor patched2(QStringLiteral("#0a5c3e"));
        QVERIFY(Playground::UI::setThemePalette({{QStringLiteral("surface"), patched2}}));
        QTRY_COMPARE(first_.background_color(), patched2);
        QTRY_COMPARE(second_.background_color(), patched2);
        QCOMPARE(first_.theme_revision(), second_.theme_revision());
        QCOMPARE(first_.theme_revision(), authority.revision());
        QCOMPARE(first_.theme_revision(), startRevision + 2);

        Playground::UI::resetThemePalette();
        QTRY_COMPARE(first_.background_color(), factorySurface);
        QTRY_COMPARE(second_.background_color(), factorySurface);
        QCOMPARE(first_.theme_revision(), second_.theme_revision());
        QCOMPARE(first_.theme_revision(), authority.revision());
        QCOMPARE(first_.theme_revision(), startRevision + 3);
    }

    void namedScriptEditorIconsResolveThroughTheme() {
        const QStringList names = {
            QStringLiteral("wrench"), QStringLiteral("plug-connected"),
            QStringLiteral("plug-disconnected"), QStringLiteral("setting")};
        for (const QString& name : names) {
            const QString url = first_.icon(name);
            QVERIFY2(!url.isEmpty(), qPrintable(QStringLiteral("unresolved icon: ") + name));
            QVERIFY2(url.contains(name), qPrintable(url));
            QCOMPARE(second_.icon(name), url);
        }
    }
};

int main(int argc, char** argv) {
    QApplication app(argc, argv);
    ThemeAuthorityTests tests;
    return QTest::qExec(&tests, argc, argv);
}

#include "theme_authority_tests.moc"
