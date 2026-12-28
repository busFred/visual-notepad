#include "CustomizeColorsDialog.h"
#include "DesktopSettings.h"
#include "PreferencesDialog.h"
#include "Settings.h"
#include "Theme.h"

#include <QAbstractItemView>
#include <QApplication>
#include <QComboBox>
#include <QLineEdit>
#include <QMainWindow>
#include <QMenuBar>
#include <QDialogButtonBox>
#include <QFontDatabase>
#include <QFontInfo>
#include <QFontMetricsF>
#include <QGlyphRun>
#include <QPushButton>
#include <QScopeGuard>
#include <QSettings>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QTest>
#include <QTextLayout>

using namespace vn;
using theme::Role;

class TestTheme : public QObject
{
    Q_OBJECT

private Q_SLOTS:
    void init();

    void defaultIsModern();
    void switchingThemeIsLive();
    void overrideSurvivesThemeSwitch();
    void resetRestoresDefault();
    void notifierFiresOnChange();
    void standardMatchesOriginalColors();
    void classicUsesWindowsClassicColors();
    void legacySettingsMigrateToStandard();
    void pictureCacheSizeSettingIsClamped();
    void dialogCancelWritesNothing();
    void mnemonicsShowWhileAltOrMenuKeyboard();
    void dialogApplyWritesOverride();
    void dialogResetAndDefaults();
    void dialogHitTest();
    void dialogPickersFollowItem();
    void editorColorReachesFieldsAndLists();
    void uiFontIsSegoeOrBundledSelawik();
    void parsesPangoFontDescriptions();
    void cinnamonOnWaylandNeedsXWaylandForItsTitleBar_data();
    void cinnamonOnWaylandNeedsXWaylandForItsTitleBar();
    void editorFontIsBundledInconsolata();
    void backticksTogetherKeepTheirShape();
    void editorFontIsBundledWithAnotherInconsolataInstalled();
    void documentFontsKeepTheirDesignWidths();
    void textFontIsBundledSelawikAtAFixedSize();

private:
    QTemporaryDir m_dir;
    int m_count = 0;
};

void TestTheme::init()
{
    QVERIFY(m_dir.isValid());
    Settings::instance().useFile(m_dir.filePath(QStringLiteral("settings%1.ini").arg(m_count++)));
    theme::apply(*qApp);
}

void TestTheme::defaultIsModern()
{
    QCOMPARE(theme::currentThemeId(), QStringLiteral("modern"));
    QCOMPARE(QApplication::palette().color(QPalette::Base), QColor(0xFFFFFF));
    QCOMPARE(QApplication::palette().color(QPalette::Window), QColor(0xF9F9F9));
    QCOMPARE(theme::color(Role::menuHover), QColor(0xE5E5E5));
}

void TestTheme::switchingThemeIsLive()
{
    Settings::instance().setValue(key::theme, QStringLiteral("standard"));
    QCOMPARE(QApplication::palette().color(QPalette::Base), QColor(0xFFFFFF));
    QCOMPARE(QApplication::palette().color(QPalette::Window), QColor(0xDDDAD4));
    QCOMPARE(theme::color(Role::menuBar), QColor(0xD4D0C8));
    QVERIFY(qApp->styleSheet().contains(QStringLiteral("#d4d0c8")));
    Settings::instance().setValue(key::theme, QStringLiteral("modern"));
    QCOMPARE(QApplication::palette().color(QPalette::Window), QColor(0xF9F9F9));
    QVERIFY(!qApp->styleSheet().contains(QStringLiteral("#d4d0c8")));
}

void TestTheme::pictureCacheSizeSettingIsClamped()
{
    Settings &settings = Settings::instance();
    QCOMPARE(settings.number(key::pictureCacheMiB), 128); // Missing key.
    QCOMPARE(settings.defaultValue(key::pictureCacheMiB).toInt(), 128);
    QSignalSpy changed(&settings, &Settings::changed);
    settings.setValue(key::pictureCacheMiB, 512);
    QCOMPARE(changed.size(), 1);
    QCOMPARE(changed.first().first().toString(), QString::fromLatin1(key::pictureCacheMiB));
    QCOMPARE(settings.number(key::pictureCacheMiB), 512);

    // Stored by hand (an INI file holds text), also outside the range.
    const QString path = m_dir.filePath(QStringLiteral("hand.ini"));
    {
        QSettings ini(path, QSettings::IniFormat);
        ini.setValue(QString::fromLatin1(key::pictureCacheMiB), QStringLiteral("5"));
    }
    settings.useFile(path);
    QCOMPARE(settings.number(key::pictureCacheMiB), 16);
    settings.setValue(key::pictureCacheMiB, 100000);
    QCOMPARE(settings.number(key::pictureCacheMiB), 2048);
    settings.setValue(key::pictureCacheMiB, -3);
    QCOMPARE(settings.number(key::pictureCacheMiB), 16);
    settings.setValue(key::pictureCacheMiB, 16);
    QCOMPARE(settings.number(key::pictureCacheMiB), 16);
    settings.setValue(key::pictureCacheMiB, 2048);
    QCOMPARE(settings.number(key::pictureCacheMiB), 2048);
    {
        QSettings ini(path, QSettings::IniFormat);
        ini.setValue(QString::fromLatin1(key::pictureCacheMiB), QStringLiteral("notanumber"));
    }
    settings.useFile(path);
    QCOMPARE(settings.number(key::pictureCacheMiB), 16); // Unreadable text still ends up in range.
    settings.reset(key::pictureCacheMiB);
    QCOMPARE(settings.number(key::pictureCacheMiB), 128);
}

void TestTheme::overrideSurvivesThemeSwitch()
{
    Settings &settings = Settings::instance();
    settings.setColorOverride(QStringLiteral("modern"), QStringLiteral("editor"), QColor(0x102030));
    QCOMPARE(theme::color(Role::editor), QColor(0x102030));
    QCOMPARE(QApplication::palette().color(QPalette::Base), QColor(0x102030));
    QCOMPARE(settings.overriddenColors(QStringLiteral("modern")), QStringList{QStringLiteral("editor")});

    settings.setValue(key::theme, QStringLiteral("standard"));
    QCOMPARE(theme::color(Role::editor), QColor(0xFFFFFF));
    QVERIFY(settings.overriddenColors(QStringLiteral("standard")).isEmpty());

    settings.setValue(key::theme, QStringLiteral("modern"));
    QCOMPARE(theme::color(Role::editor), QColor(0x102030));
}

void TestTheme::resetRestoresDefault()
{
    Settings &settings = Settings::instance();
    settings.setColorOverride(QStringLiteral("modern"), QStringLiteral("accent"), QColor(0xFF0000));
    QCOMPARE(theme::color(Role::accent), QColor(0xFF0000));
    settings.resetColorOverride(QStringLiteral("modern"), QStringLiteral("accent"));
    QCOMPARE(theme::color(Role::accent), QColor(0x005FB8));
    QVERIFY(settings.overriddenColors(QStringLiteral("modern")).isEmpty());
}

void TestTheme::notifierFiresOnChange()
{
    QSignalSpy colors(&theme::notifier(), &theme::Notifier::changed);
    QSignalSpy keys(&Settings::instance(), &Settings::changed);
    Settings::instance().setColorOverride(QStringLiteral("modern"), QStringLiteral("gripDots"), QColor(0x123456));
    QCOMPARE(colors.count(), 1);
    QCOMPARE(keys.last().first().toString(), QStringLiteral("colors/modern/gripDots"));
    Settings::instance().setValue(key::theme, QStringLiteral("standard"));
    QCOMPARE(colors.count(), 2);
    // Overrides of another theme do not change what is shown, but are cheap to re-apply.
    {
        const theme::UpdateBlocker blocker;
        Settings::instance().setColorOverride(QStringLiteral("standard"), QStringLiteral("text"), QColor(0x111111));
        Settings::instance().setColorOverride(QStringLiteral("standard"), QStringLiteral("accent"), QColor(0x222222));
        QCOMPARE(colors.count(), 2);
    }
    QCOMPARE(colors.count(), 3);
}

void TestTheme::standardMatchesOriginalColors()
{
    Settings::instance().setValue(key::theme, QStringLiteral("standard"));
    // Roles split from the old shared colours keep their old value.
    for (const Role role : {Role::menuBar, Role::menu, Role::tabStrip, Role::statusBar})
        QCOMPARE(theme::color(role), QColor(0xD4D0C8));
    QCOMPARE(theme::color(Role::activeTab), theme::color(Role::editor));
    QCOMPARE(theme::color(Role::inactiveTab), theme::color(Role::sideBar));
    // The classic highlight: white on navy, for menus, lists and selected text.
    for (const Role role : {Role::menuHover, Role::selection})
        QCOMPARE(theme::color(role), QColor(0x0A246A));
    for (const Role role : {Role::menuHoverText, Role::selectionText})
        QCOMPARE(theme::color(role), QColor(0xFFFFFF));
    QCOMPARE(QApplication::palette().color(QPalette::Highlight), QColor(0x0A246A));
    QCOMPARE(QApplication::palette().color(QPalette::HighlightedText), QColor(0xFFFFFF));
}

void TestTheme::dialogCancelWritesNothing()
{
    CustomizeColorsDialog dialog;
    QCOMPARE(dialog.windowTitle(), QStringLiteral("Customize Colors — Windows Modern"));
    QPushButton *apply = dialog.buttonBox()->button(QDialogButtonBox::Apply);
    QVERIFY(!apply->isEnabled());
    dialog.stage(Role::editor, QColor(0x445566));
    QVERIFY(dialog.hasStagedChanges());
    QVERIFY(apply->isEnabled());
    QCOMPARE(dialog.color(Role::editor), QColor(0x445566));
    // Staging does not touch the app.
    QCOMPARE(theme::color(Role::editor), QColor(0xFFFFFF));
    dialog.buttonBox()->button(QDialogButtonBox::Cancel)->click();
    QCOMPARE(dialog.result(), int(QDialog::Rejected));
    QVERIFY(Settings::instance().overriddenColors(QStringLiteral("modern")).isEmpty());
    QCOMPARE(theme::color(Role::editor), QColor(0xFFFFFF));
}

void TestTheme::dialogApplyWritesOverride()
{
    CustomizeColorsDialog dialog;
    dialog.stage(Role::editor, QColor(0x445566));
    dialog.buttonBox()->button(QDialogButtonBox::Apply)->click();
    QCOMPARE(Settings::instance().colorOverride(QStringLiteral("modern"), QStringLiteral("editor")), QColor(0x445566));
    QCOMPARE(theme::color(Role::editor), QColor(0x445566));
    QVERIFY(!dialog.hasStagedChanges());
    QVERIFY(!dialog.buttonBox()->button(QDialogButtonBox::Apply)->isEnabled());

    // OK applies too.
    dialog.stage(Role::text, QColor(0x010203));
    dialog.buttonBox()->button(QDialogButtonBox::Ok)->click();
    QCOMPARE(theme::color(Role::text), QColor(0x010203));
}

void TestTheme::dialogResetAndDefaults()
{
    Settings::instance().setColorOverride(QStringLiteral("modern"), QStringLiteral("editor"), QColor(0x445566));
    CustomizeColorsDialog dialog;
    QCOMPARE(dialog.color(Role::editor), QColor(0x445566));
    // Staging the default removes the override on Apply.
    dialog.stage(Role::editor, QColor(0xFFFFFF));
    dialog.applyChanges();
    QVERIFY(Settings::instance().overriddenColors(QStringLiteral("modern")).isEmpty());
    QCOMPARE(theme::color(Role::editor), QColor(0xFFFFFF));
    // Staging the colour already in effect is not a change.
    dialog.stage(Role::editor, QColor(0xFFFFFF));
    QVERIFY(!dialog.hasStagedChanges());
}

void TestTheme::dialogHitTest()
{
    CustomizeColorsDialog dialog;
    const auto items = CustomizeColorsDialog::items();
    auto label = [&](const QPoint &p) { return items.value(dialog.itemAt(p)).label; };
    // Empty editor space, in the lower right of the preview.
    QCOMPARE(label(QPoint(520, 150)), QStringLiteral("Editor"));
    QCOMPARE(label(QPoint(300, 8)), QString()); // Outside the mini window.
    QCOMPARE(label(QPoint(300, 180)), QStringLiteral("Editor"));
    QCOMPARE(label(QPoint(300, 12 + 10)), QStringLiteral("Menu bar"));
    QCOMPARE(label(QPoint(590, 222)), QString());
    QCOMPARE(label(QPoint(300, 208)), QStringLiteral("Status bar"));

    // Clicking the preview selects the item in the list.
    QTest::mouseClick(dialog.preview(), Qt::LeftButton, {}, QPoint(520, 150));
    QCOMPARE(items.at(dialog.currentItem()).label, QStringLiteral("Editor"));
    QTest::mouseClick(dialog.preview(), Qt::LeftButton, {}, QPoint(300, 208));
    QCOMPARE(items.at(dialog.currentItem()).label, QStringLiteral("Status bar"));
}

// An item offers only the colours it has: Line numbers is a foreground,
// Menu bar a background, Editor both.
void TestTheme::dialogPickersFollowItem()
{
    CustomizeColorsDialog dialog;
    auto *background = dialog.findChild<QPushButton *>(QStringLiteral("BackgroundButton"));
    auto *foreground = dialog.findChild<QPushButton *>(QStringLiteral("ForegroundButton"));
    QVERIFY(background && foreground);
    const auto items = CustomizeColorsDialog::items();
    auto select = [&](const QString &label) {
        for (int i = 0; i < items.size(); ++i) {
            if (items.at(i).label == label)
                dialog.setCurrentItem(i);
        }
    };
    select(QStringLiteral("Line numbers"));
    QVERIFY(!background->isEnabled());
    QVERIFY(foreground->isEnabled());
    QCOMPARE(foreground->text(), QStringLiteral("#9A9A9A"));
    select(QStringLiteral("Menu bar"));
    QVERIFY(background->isEnabled());
    QVERIFY(!foreground->isEnabled());
    select(QStringLiteral("Editor"));
    QVERIFY(background->isEnabled());
    QVERIFY(foreground->isEnabled());
}

// Windows Classic: #C0C0C0 faces and the #000080 highlight.
void TestTheme::classicUsesWindowsClassicColors()
{
    Settings::instance().setValue(key::theme, QStringLiteral("classic"));
    QCOMPARE(theme::themeLabel(theme::currentThemeId()), QStringLiteral("Windows Classic"));
    for (const Role role : {Role::menuBar, Role::menu, Role::tabStrip, Role::statusBar, Role::button})
        QCOMPARE(theme::color(role), QColor(0xC0C0C0));
    for (const Role role : {Role::menuHover, Role::selection})
        QCOMPARE(theme::color(role), QColor(0x000080));
    QCOMPARE(theme::color(Role::editor), QColor(0xFFFFFF));
    QCOMPARE(QApplication::palette().color(QPalette::Highlight), QColor(0x000080));
}

// Settings from before the split: "legacy" and its custom colours become
// Windows Standard.
void TestTheme::legacySettingsMigrateToStandard()
{
    const QString path = m_dir.filePath(QStringLiteral("old.ini"));
    {
        QSettings old(path, QSettings::IniFormat);
        old.setValue(QStringLiteral("view/theme"), QStringLiteral("legacy"));
        old.setValue(QStringLiteral("colors/legacy/editor"), QStringLiteral("#efeeeb"));
    }
    Settings::instance().useFile(path);
    theme::apply(*qApp);
    QCOMPARE(theme::currentThemeId(), QStringLiteral("standard"));
    QCOMPARE(theme::color(Role::editor), QColor(0xEFEEEB));
    QCOMPARE(Settings::instance().overriddenColors(QStringLiteral("standard")), QStringList{QStringLiteral("editor")});
    QVERIFY(Settings::instance().overriddenColors(QStringLiteral("legacy")).isEmpty());
}

// Without Segoe UI installed, the bundled Selawik must load and be used.
void TestTheme::uiFontIsSegoeOrBundledSelawik()
{
    const QString family = QApplication::font().families().value(0);
    QVERIFY2(family == QStringLiteral("Segoe UI") || family == QStringLiteral("Selawik"), qPrintable(family));
    QCOMPARE(QFontInfo(QApplication::font()).family(), family);
    QFont semibold = QApplication::font();
    semibold.setWeight(QFont::DemiBold);
    QCOMPARE(QFontInfo(semibold).family(), family);
}

void TestTheme::parsesPangoFontDescriptions()
{
    using desktop::parseFontDescription;
    auto d = parseFontDescription(QStringLiteral("Segoe UI 10"));
    QCOMPARE(d.families, QStringList{QStringLiteral("Segoe UI")});
    QCOMPARE(d.size, 10.0);
    QVERIFY(!d.pixels);
    QCOMPARE(d.weight, QFont::Normal);

    d = parseFontDescription(QStringLiteral("Noto Sans, Sans Semi-Bold Italic 10.5"));
    QCOMPARE(d.families, (QStringList{QStringLiteral("Noto Sans"), QStringLiteral("Sans")}));
    QCOMPARE(d.size, 10.5);
    QCOMPARE(d.weight, QFont::DemiBold);
    QVERIFY(d.italic);

    // A trailing comma ends the family list, so a style-like name stays.
    d = parseFontDescription(QStringLiteral("Black, 12"));
    QCOMPARE(d.families, QStringList{QStringLiteral("Black")});
    QCOMPARE(d.weight, QFont::Normal);

    d = parseFontDescription(QStringLiteral("Ubuntu Condensed 13px @wght=500 #tnum"));
    QCOMPARE(d.families, QStringList{QStringLiteral("Ubuntu")});
    QCOMPARE(d.size, 13.0);
    QVERIFY(d.pixels);

    d = parseFontDescription(QStringLiteral("Cantarell"));
    QCOMPARE(d.families, QStringList{QStringLiteral("Cantarell")});
    QCOMPARE(d.size, 0.0);
}

void TestTheme::cinnamonOnWaylandNeedsXWaylandForItsTitleBar_data()
{
    QTest::addColumn<QByteArray>("desktop");
    QTest::addColumn<QByteArray>("sessionType");
    QTest::addColumn<QByteArray>("waylandDisplay");
    QTest::addColumn<QByteArray>("x11Display");
    QTest::addColumn<bool>("needed");

    const QByteArray none;
    QTest::newRow("Cinnamon, Wayland") << QByteArray("X-Cinnamon") << QByteArray("wayland") << QByteArray("wayland-0") << QByteArray(":0") << true;
    QTest::newRow("session type only") << QByteArray("X-Cinnamon") << QByteArray("wayland") << none << QByteArray(":0") << true;
    QTest::newRow("display only") << QByteArray("X-Cinnamon") << none << QByteArray("wayland-0") << QByteArray(":0") << true;
    QTest::newRow("no XWayland") << QByteArray("X-Cinnamon") << QByteArray("wayland") << QByteArray("wayland-0") << none << false;
    QTest::newRow("Cinnamon, X11") << QByteArray("X-Cinnamon") << QByteArray("x11") << none << QByteArray(":0") << false;
    QTest::newRow("KDE, Wayland") << QByteArray("KDE") << QByteArray("wayland") << QByteArray("wayland-0") << QByteArray(":0") << false;
    QTest::newRow("GNOME, Wayland") << QByteArray("ubuntu:GNOME") << QByteArray("wayland") << QByteArray("wayland-0") << QByteArray(":0") << false;
    QTest::newRow("no desktop") << none << none << none << none << false;
}

void TestTheme::cinnamonOnWaylandNeedsXWaylandForItsTitleBar()
{
#ifndef Q_OS_LINUX
    QSKIP("Linux only");
#endif
    const char *names[] = {"XDG_CURRENT_DESKTOP", "XDG_SESSION_TYPE", "WAYLAND_DISPLAY", "DISPLAY"};
    const char *columns[] = {"desktop", "sessionType", "waylandDisplay", "x11Display"};
    const auto put = [](const char *name, const QByteArray &value) {
        if (value.isNull())
            qunsetenv(name);
        else
            qputenv(name, value);
    };
    QByteArray before[4];
    for (int i = 0; i < 4; ++i) {
        before[i] = qgetenv(names[i]);
        put(names[i], *static_cast<const QByteArray *>(QTest::qData(columns[i], QMetaType::QByteArray)));
    }
    const bool needed = desktop::needsXWaylandTitleBar();
    for (int i = 0; i < 4; ++i)
        put(names[i], before[i]);
    QTEST(needed, "needed");
}

// The bundled Inconsolata SemiExpanded must be used on every system (even
// with Consolas installed), at Consolas's character width and Windows's 9 pt,
// without stretching fallback glyphs.
void TestTheme::editorFontIsBundledInconsolata()
{
    QCOMPARE(theme::editorFont().pointSize(), 9);
    QCOMPARE(theme::defaultEditorFont().pointSize(), 9);
    QFont font = theme::editorFont();
    font.setPixelSize(100);
    const QString family = QFontInfo(font).family();
    QCOMPARE(family, QStringLiteral("Inconsolata"));
    QVERIFY(QFontInfo(font).fixedPitch());
    QCOMPARE(qRound(QFontMetricsF(font).horizontalAdvance(u'M')), 55);
    font.setBold(true);
    QCOMPARE(QFontInfo(font).family(), family);
    QCOMPARE(qRound(QFontMetricsF(font).horizontalAdvance(u'M')), 55);

    QFont plain = font;
    plain.setStretch(QFont::AnyStretch);
    plain.setBold(false);
    font.setBold(false);
    const QString cjk = QStringLiteral("中文");
    QCOMPARE(QFontMetricsF(font).horizontalAdvance(cjk), QFontMetricsF(plain).horizontalAdvance(cjk));
}

// The bundled Inconsolata is changed for this (scripts/whole_backticks.py):
// as it comes, those of a code fence look cut off at the top. Both cuts.
void TestTheme::backticksTogetherKeepTheirShape()
{
    for (const bool bold : {false, true}) {
        QFont font = theme::defaultEditorFont();
        font.setBold(bold);
        const auto glyphs = [&font](const QString &text) {
            QTextLayout layout(text, font);
            layout.beginLayout();
            layout.createLine().setLineWidth(10000);
            layout.endLayout();
            QList<quint32> found;
            for (const QGlyphRun &run : layout.glyphRuns())
                found += run.glyphIndexes();
            return found;
        };
        const QList<quint32> one = glyphs(QStringLiteral("`"));
        QCOMPARE(one.size(), 1);
        QCOMPARE(glyphs(QStringLiteral("``")), QList<quint32>(2, one.at(0)));
        QCOMPARE(glyphs(QStringLiteral("```")), QList<quint32>(3, one.at(0)));
        // The font's own accents still take their places.
        QCOMPARE(glyphs(QStringLiteral("e\u0301")), glyphs(QStringLiteral("\u00e9")));
    }
}

// Markdown text is in the bundled Selawik at Windows's size (its 9 pt UI font
// 15% larger) on every system, whatever the UI font is, so documents lay out
// the same everywhere. Bold and semibold use its own cuts.
// An Inconsolata the user installed (normal width; stood in for by a cut-down
// copy) must not replace the bundled SemiExpanded cut.
void TestTheme::editorFontIsBundledWithAnotherInconsolataInstalled()
{
    const QString path = QFINDTESTDATA("fonts/Inconsolata-NormalWidthStandIn.ttf");
    QVERIFY(!path.isEmpty());
    const int id = QFontDatabase::addApplicationFont(path);
    QVERIFY(id >= 0);
    const auto remove = qScopeGuard([id] { QFontDatabase::removeApplicationFont(id); });
    const auto advance = [](QFont font) {
        font.setPixelSize(100);
        font.setHintingPreference(QFont::PreferNoHinting);
        return qRound(QFontMetricsF(font).horizontalAdvance(u'M'));
    };
    // Asked for no width, Qt takes the installed one on Windows and Linux
    // (what editorFont() must not do). Core Text matched the bundled cut
    // even so on GitHub's macOS runners, where the installed copy cannot
    // win this way; the checks below hold either way.
    QFont any;
    any.setFamilies({QStringLiteral("Inconsolata")});
#ifdef Q_OS_MACOS
    QVERIFY(advance(any) == 50 || advance(any) == 55);
#else
    QCOMPARE(advance(any), 50);
#endif
    QFont font = theme::editorFont();
    QCOMPARE(QFontInfo(font).family(), QStringLiteral("Inconsolata"));
    QCOMPARE(advance(font), 55);
    font.setBold(true);
    QCOMPARE(advance(font), 55);
}

// Document text keeps its design widths, whatever hinting the system sets
// (full hinting rounds each width to whole pixels, and lines break at other
// words): what the Visual view, printing and diagrams all measure with.
void TestTheme::documentFontsKeepTheirDesignWidths()
{
    const QString text = QStringLiteral("The quick brown fox jumps over the lazy dog; sphinx of black quartz.");
    for (QFont font : {theme::textFont(), theme::editorFont()}) {
        QCOMPARE(font.hintingPreference(), QFont::PreferVerticalHinting);
        QFont design = font;
        design.setHintingPreference(QFont::PreferNoHinting);
        QCOMPARE(QFontMetricsF(font).horizontalAdvance(text), QFontMetricsF(design).horizontalAdvance(text));
    }
}

void TestTheme::textFontIsBundledSelawikAtAFixedSize()
{
    const QFont before = QApplication::font();
    const auto restore = qScopeGuard([&before] { QApplication::setFont(before); });
    QFont ui(QStringLiteral("DejaVu Serif"), 17);
    ui.setFamilies({QStringLiteral("DejaVu Serif")});
    QApplication::setFont(ui);
    for (const QFont &font : {theme::textFont(), theme::defaultTextFont()}) {
        QCOMPARE(font.pointSizeF(), 9 * 1.15);
        QCOMPARE(QFontInfo(font).family(), QStringLiteral("Selawik"));
        // The UI font stays behind it for scripts Selawik lacks.
        QVERIFY(font.families().contains(QStringLiteral("DejaVu Serif")));
    }
    QFont font = theme::textFont();
    font.setPixelSize(100);
    font.setHintingPreference(QFont::PreferNoHinting); // (Design widths.)
    // Selawik's own advance widths (Segoe UI's, nearly), not another font's;
    // diagrams measure the same (SELAWIK_SAMPLE_WIDTH in core/src/mermaid.rs).
    QCOMPARE(qRound(QFontMetricsF(font).horizontalAdvance(QStringLiteral("Visual Notepad"))), 676);
    for (const auto weight : {QFont::DemiBold, QFont::Bold}) {
        font.setWeight(weight);
        QCOMPARE(QFontInfo(font).family(), QStringLiteral("Selawik"));
        QCOMPARE(QFontInfo(font).weight(), int(weight));
    }
}

void TestTheme::mnemonicsShowWhileAltOrMenuKeyboard()
{
    const auto shown = [] { return qApp->style()->styleHint(QStyle::SH_UnderlineShortcut) != 0; };
    QMainWindow window;
    window.menuBar()->addMenu(QStringLiteral("&File"))->addAction(QStringLiteral("&Save"));
    auto *button = new QPushButton(QStringLiteral("&Save"));
    window.setCentralWidget(button);
    window.show();
    QVERIFY(QTest::qWaitForWindowExposed(&window));
    window.activateWindow();
    button->setFocus();
    QVERIFY(!shown());

    // Held for a combination: shown, then gone once Alt is released.
    QTest::keyPress(button, Qt::Key_Alt, Qt::AltModifier);
    QVERIFY(shown());
    QTest::keyClick(button, Qt::Key_Up, Qt::AltModifier);
    QTest::keyRelease(button, Qt::Key_Alt);
    QTRY_VERIFY(!shown());

    // Tapped: the menu bar takes the keyboard and the underlines stay until
    // Escape leaves it.
    QTest::keyClick(button, Qt::Key_Alt);
    QTRY_VERIFY(window.menuBar()->activeAction());
    QVERIFY(shown());
    QTest::keyClick(window.menuBar(), Qt::Key_Escape);
    QTRY_VERIFY(!shown());

    // A click hides them.
    QTest::keyPress(button, Qt::Key_Alt, Qt::AltModifier);
    QVERIFY(shown());
    QTest::mouseClick(button, Qt::LeftButton, Qt::AltModifier);
    QVERIFY(!shown());
    QTest::keyRelease(button, Qt::Key_Alt);
}

QTEST_MAIN(TestTheme)
#include "test_theme.moc"

// Like the classic Window colour: the Editor background also fills text boxes
// and the lists of drop-downs.
void TestTheme::editorColorReachesFieldsAndLists()
{
    const QColor cream(0xEFEEEB);
    Settings::instance().setValue(key::theme, QStringLiteral("standard"));
    Settings::instance().setColorOverride(QStringLiteral("standard"), QStringLiteral("editor"), cream);
    PreferencesDialog::showPage(nullptr, QStringLiteral("editor"));
    QWidget *prefs = nullptr;
    for (QWidget *w : QApplication::topLevelWidgets()) {
        if (w->objectName() == QLatin1String("PreferencesDialog") && w->isVisible())
            prefs = w;
    }
    QVERIFY(prefs);
    QVERIFY(QTest::qWaitForWindowExposed(prefs));

    auto *edit = prefs->findChild<QLineEdit *>();
    QVERIFY(edit);
    const QImage field = edit->grab().toImage();
    QCOMPARE(QColor(field.pixel(field.width() - 6, field.height() / 2)), cream);

    auto *combo = prefs->findChild<QComboBox *>();
    QVERIFY(combo);
    const QImage closed = combo->grab().toImage();
    QCOMPARE(QColor(closed.pixel(6, closed.height() / 2)), cream);
    combo->showPopup();
    QAbstractItemView *view = combo->view();
    QTRY_VERIFY(view->isVisible());
    // An item that is neither hovered nor current, at its right end.
    const int row = combo->currentIndex() == 0 ? 1 : 0;
    const QRect item = view->visualRect(view->model()->index(row, 0));
    const QImage list = view->viewport()->grab().toImage();
    QCOMPARE(QColor(list.pixel(item.right() - 4, item.center().y())), cream);
    combo->hidePopup();
    prefs->close();

    // The colour pickers' fields too.
    CustomizeColorsDialog dialog;
    dialog.show();
    QVERIFY(QTest::qWaitForWindowExposed(&dialog));
    auto *picker = dialog.findChild<QPushButton *>(QStringLiteral("BackgroundButton"));
    QVERIFY(picker);
    const QImage pickerImage = picker->grab().toImage();
    QCOMPARE(QColor(pickerImage.pixel(pickerImage.width() - 30, pickerImage.height() / 2)), cream);
}
