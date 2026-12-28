// Proof pictures of what a release changes, for the owner to look at before
// it goes out. Every function does nothing (QSKIP) unless VN_SCREENSHOT_DIR
// names a folder, which then gets the PNGs. Formulas are drawn by the real
// worker, except where a delay or a missing sandbox is made up: there a
// stand-in worker (fake_math_worker) is named for the moment.
#include "DocumentTab.h"
#include "MainWindow.h"
#include "Settings.h"
#include "TextFile.h"
#include "Theme.h"
#include "editor/DocumentLayout.h"
#include "editor/TextView.h"
#include "markdown/DiagramDrawing.h"
#include "markdown/MarkdownModel.h"
#include "markdown/MathRenderer.h"
#include "markdown/VisualView.h"
#include "print/PrintDialog.h"
#include "PreferencesDialog.h"

#include <QApplication>
#include <QBuffer>
#include <QComboBox>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QFrame>
#include <QLabel>
#include <QMessageBox>
#include <QPainter>
#include <QPushButton>
#include <QScopeGuard>
#include <QScrollArea>
#include <QScrollBar>
#include <QStatusBar>
#include <QStackedWidget>
#include <QTemporaryDir>
#include <QTest>
#include <QTextBlock>
#include <QTextDocument>
#include <QTimer>
#include <QToolButton>
#include <QTreeWidget>

#include <functional>
#include "SaveGate.h"

#include <QScopeGuard>
#include <memory>

using namespace vn;

namespace {

QString shotDir()
{
    return qEnvironmentVariable("VN_SCREENSHOT_DIR");
}

#define NEED_DIR() \
    const QString dir = shotDir(); \
    if (dir.isEmpty()) \
        QSKIP("VN_SCREENSHOT_DIR not set"); \
    QVERIFY(QDir().mkpath(dir))

bool savePng(const QString &dir, const QString &name, const QImage &image)
{
    return !image.isNull() && image.save(QDir(dir).filePath(name));
}

// A Markdown document in a Visual view of its own, shown.
struct DocView
{
    QTextDocument doc;
    std::unique_ptr<MarkdownModel> model;
    std::unique_ptr<VisualView> view;

    explicit DocView(const QString &markdown, int width = 1000, int height = 700)
    {
        doc.setDocumentLayout(new DocumentLayout(&doc));
        doc.setPlainText(markdown);
        model = std::make_unique<MarkdownModel>(&doc);
        model->flush();
        view = std::make_unique<VisualView>(model.get());
        view->resize(width, height);
        view->show();
        (void)QTest::qWaitForWindowExposed(view.get());
    }
};

// The row of the lowest dark pixel: where the last line of text ends.
int lowestInkRow(const QImage &image)
{
    for (int y = image.height() - 1; y >= 0; --y)
        for (int x = 0; x < image.width(); ++x)
            if (qGray(image.pixel(x, y)) < 110)
                return y;
    return -1;
}

// The row where the last dark thing starts: the top of the last line of text.
int lowestInkTop(const QImage &image)
{
    const int bottom = lowestInkRow(image);
    int y = bottom;
    while (y > 0) {
        bool ink = false;
        for (int x = 0; x < image.width() && !ink; ++x)
            ink = qGray(image.pixel(x, y - 1)) < 110;
        if (!ink)
            break;
        --y;
    }
    return y;
}

// Takes a picture of the next modal widget that comes up, then closes it.
void shootNextModal(QWidget *window, const QString &path, QImage *where = nullptr)
{
    auto *timer = new QTimer(window);
    timer->setInterval(30);
    QObject::connect(timer, &QTimer::timeout, timer, [timer, path, where] {
        QWidget *modal = QApplication::activeModalWidget();
        if (!modal)
            return;
        timer->stop();
        timer->deleteLater();
        QTest::qWait(150); // (Laid out and painted.)
        const QImage image = modal->grab().toImage();
        image.save(path);
        if (auto *box = qobject_cast<QMessageBox *>(modal)) {
            const QString shown = box->informativeText();
            qInfo("%s: informative text %lld chars, ellipsis at %lld, dialog %dx%d", qPrintable(QFileInfo(path).fileName()),
                  qint64(shown.size()), qint64(shown.indexOf(QChar(0x2026))), modal->width(), modal->height());
        }
        if (where)
            *where = image;
        modal->close();
    });
    timer->start();
}

// "Dark": the colours of the theme replaced, as the figure lightbox test does.
const QList<std::pair<const char *, QColor>> &darkColors()
{
    static const QList<std::pair<const char *, QColor>> colors = {
        {"menuBar", QColor(0x2b2b2b)},  {"menu", QColor(0x2b2b2b)},        {"menuHover", QColor(0x094771)},
        {"menuHoverText", Qt::white},    {"tabStrip", QColor(0x252526)},    {"statusBar", QColor(0x2d2d2d)},
        {"activeTab", QColor(0x1e1e1e)}, {"inactiveTab", QColor(0x2d2d2d)}, {"inactiveTabText", QColor(0x9d9d9d)},
        {"sideBar", QColor(0x252526)},   {"sideBarHover", QColor(0x2a2d2e)}, {"panelTitle", QColor(0x3c3c3c)},
        {"divider", QColor(0x454545)},   {"surface", QColor(0x252526)},     {"button", QColor(0x333333)},
        {"buttonHover", QColor(0x3e3e3e)}, {"editor", QColor(0x1e1e1e)},    {"text", QColor(0xd4d4d4)},
        {"mutedText", QColor(0x9d9d9d)}, {"gutterText", QColor(0x858585)},  {"codeBlock", QColor(0x2a2a2a)},
        {"currentLine", QColor(0x2a2a2a)}, {"activeBlock", QColor(0x2a2d2e)},
    };
    return colors;
}

void setDark(bool dark)
{
    const QString themeId = theme::currentThemeId();
    const theme::UpdateBlocker blocker;
    for (const auto &[role, color] : darkColors()) {
        if (dark)
            Settings::instance().setColorOverride(themeId, QString::fromLatin1(role), color);
        else
            Settings::instance().resetColorOverride(themeId, QString::fromLatin1(role));
    }
}

// The darkest (or lightest) pixel of the picture, and the colour most pixels
// that are not background have (the glyphs' solid colour).
struct InkColours
{
    QColor extreme;
    QColor common;
};

InkColours measureInk(const QImage &whole, bool lightOnDark)
{
    // Not the first line (the current line has a background of its own) nor
    // the first pixels of a line (where the caret is).
    const QImage image = whole.copy(10, 24, whole.width() - 10, whole.height() - 24 - 40);
    InkColours out;
    int best = lightOnDark ? -1 : 256;
    for (int y = 0; y < image.height(); ++y) {
        for (int x = 0; x < image.width(); ++x) {
            const QRgb p = image.pixel(x, y);
            const int gray = qGray(p);
            if (lightOnDark ? gray > best : gray < best) {
                best = gray;
                out.extreme = QColor(p);
            }
        }
    }
    // The solid colour of the glyphs: the commonest among the pixels as
    // close to the extreme as antialiasing leaves them.
    QHash<QRgb, int> counts;
    for (int y = 0; y < image.height(); ++y)
        for (int x = 0; x < image.width(); ++x)
            if (qAbs(qGray(image.pixel(x, y)) - best) <= 12)
                ++counts[image.pixel(x, y)];
    int most = 0;
    for (auto it = counts.cbegin(); it != counts.cend(); ++it) {
        if (it.value() > most) {
            most = it.value();
            out.common = QColor(it.key());
        }
    }
    return out;
}

} // namespace

class TestReleaseShots : public QObject
{
    Q_OBJECT

private Q_SLOTS:
    void initTestCase();
    void init();
    void cleanup();
    void tagWideAndNarrow();
    void tagInline();
    void mathPendingAndArrived();
    void mathNoSandbox();
    void preferencesMarkdown();
    void rarePictureBar();
    void linkPromptControls();
    void linkFolderPrompt();
    void saveConflictLink();
    void autosaveLinkStatus();
    void savingLargeFile();
    void printStatusEquations();
    void outlineEdit();
    void plainText();
    void sideBySideTyping();
    void diagramsCached();
    void tableToolbar();

private:
    QString write(const QString &name, const QByteArray &content);
    static QString appPath() { return QString::fromUtf8(VN_APP_PATH); }
    static QString fakeWorker() { return QString::fromUtf8(FAKE_MATH_WORKER); }
    static void realWorker()
    {
        math::stopWorker();
        math::setWorkerProgram(appPath());
        math::forgetWorkerFailures();
    }

    QTemporaryDir m_dir;
};

void TestReleaseShots::initTestCase()
{
    QVERIFY(m_dir.isValid());
    Settings::instance().useFile(m_dir.filePath(QStringLiteral("settings.ini")));
    theme::apply(*qApp);
    MainWindow::setUrlOpener([](const QUrl &) {});
}

void TestReleaseShots::init()
{
    // The pictures are light, plain and the same on every machine.
    setDark(false);
    Settings::instance().reset(key::zoom);
    Settings::instance().reset(key::rareImages);
    Settings::instance().reset(key::autoSave);
    Settings::instance().reset(key::mathWithoutSandbox);
    Settings::instance().reset(key::mermaidTheme);
    Settings::instance().setValue(key::lineNumbers, false);
    realWorker();
}

void TestReleaseShots::cleanup()
{
    MainWindow::setLaunchConfirmer({});
    MainWindow::setSaveConflictHandler({});
    qunsetenv("VN_FAKE_WORKER_LOCKS");
    qunsetenv("VN_FAKE_WORKER_DELAY_MS");
    math::cancelAll();
    realWorker();
    setDark(false);
}

QString TestReleaseShots::write(const QString &name, const QByteArray &content)
{
    const QString path = m_dir.filePath(name);
    QFile file(path);
    if (!file.open(QIODevice::WriteOnly) || file.write(content) != content.size())
        return {};
    return path;
}

// 1 and 2: \tag, in a window wide enough and one too narrow for the number.
void TestReleaseShots::tagWideAndNarrow()
{
    NEED_DIR();
    const QString wide = QStringLiteral(
        "# Numbered equations\n\n"
        "Mass and energy are related by\n\n"
        "$$\nE = mc^2 \\tag{1}\n$$\n\n"
        "and a Gaussian integral carries a dotted number:\n\n"
        "$$\n\\int_{-\\infty}^{\\infty} e^{-x^2}\\,dx = \\sqrt{\\pi} \\tag{2.3}\n$$\n\n"
        "That is all.\n");
    {
        DocView dv(wide, 1000, 420);
        QVERIFY(dv.view->waitForMath(30'000));
        QTest::qWait(150);
        QVERIFY(savePng(dir, QStringLiteral("tag-wide.png"), dv.view->grab().toImage()));
    }
    const QString narrow = QStringLiteral(
        "# Numbered equations\n\n"
        "A long formula with a number:\n\n"
        "$$\n\\sum_{k=0}^{n} \\binom{n}{k} a^{n-k} b^{k} + \\sum_{j=1}^{m} \\frac{c_j}{d_j} + \\alpha\\beta\\gamma\\delta \\tag{3.1}\n$$\n\n"
        "A short one for comparison:\n\n"
        "$$\nE = mc^2 \\tag{1}\n$$\n");
    {
        DocView dv(narrow, 360, 520);
        QVERIFY(dv.view->waitForMath(30'000));
        QTest::qWait(150);
        QVERIFY(savePng(dir, QStringLiteral("tag-narrow.png"), dv.view->grab().toImage()));
    }
}

// 3: \tag inside inline math is dropped quietly.
void TestReleaseShots::tagInline()
{
    NEED_DIR();
    DocView dv(QStringLiteral("# Inline tags\n\n"
                              "The energy $E = mc^2 \\tag{9}$ of a body at rest, and the sum $\\sum_{i=1}^{n} i = \\frac{n(n+1)}{2} \\tag{8}$ "
                              "in the same paragraph, with no number shown next to either.\n"),
               1000, 260);
    QVERIFY(dv.view->waitForMath(30'000));
    QTest::qWait(150);
    QVERIFY(savePng(dir, QStringLiteral("tag-inline.png"), dv.view->grab().toImage()));
}

// 4: placeholders, then the formulas, in the same view and window.
void TestReleaseShots::mathPendingAndArrived()
{
    NEED_DIR();
    // The real worker, started late: it answers a second and a half after it
    // is asked for the first time.
    const QString script = write(QStringLiteral("slow-worker.sh"),
                                 QByteArray("#!/bin/sh\nsleep 1.5\nexec \"") + appPath().toUtf8() + "\" \"$@\"\n");
    QVERIFY(!script.isEmpty());
    QVERIFY(QFile::setPermissions(script, QFile::permissions(script) | QFile::ExeOwner | QFile::ExeGroup));
    math::stopWorker();
    math::setWorkerProgram(script);
    math::forgetWorkerFailures();
    DocView dv(QStringLiteral("# Series\n\n"
                              "The geometric series $\\sum_{n=0}^{\\infty} r^n$ converges for $|r|<1$, and then equals\n\n"
                              "$$ \\sum_{n=0}^{\\infty} r^n = \\frac{1}{1-r} $$\n\n"
                              "while the exponential series is\n\n"
                              "$$ e^{x} = \\sum_{n=0}^{\\infty} \\frac{x^n}{n!} $$\n\n"
                              "Closing paragraph: this text sits below the formulas.\n"),
               1000, 700);
    const QImage pending = dv.view->grab().toImage();
    QVERIFY(dv.view->hasPendingMath());
    QVERIFY(savePng(dir, QStringLiteral("math-pending.png"), pending));
    QVERIFY(dv.view->waitForMath(30'000));
    QTest::qWait(200);
    const QImage arrived = dv.view->grab().toImage();
    QVERIFY(savePng(dir, QStringLiteral("math-arrived.png"), arrived));
    qInfo("math-pending: last text line top %d bottom %d; math-arrived: top %d bottom %d", lowestInkTop(pending),
          lowestInkRow(pending), lowestInkTop(arrived), lowestInkRow(arrived));
}

// 5: no sandbox, setting off: the formulas show as their source.
void TestReleaseShots::mathNoSandbox()
{
    NEED_DIR();
    qputenv("VN_FAKE_WORKER_LOCKS", "0");
    math::stopWorker();
    math::setWorkerProgram(fakeWorker());
    math::forgetWorkerFailures();
    Settings::instance().setValue(key::mathWithoutSandbox, false);
    DocView dv(QStringLiteral("# Without a sandbox\n\n"
                              "Inline $a^2 + b^2 = c^2$ in a sentence.\n\n"
                              "$$ \\frac{-b \\pm \\sqrt{b^2 - 4ac}}{2a} $$\n\n"
                              "Text after the formulas.\n"),
               1000, 420);
    QVERIFY(dv.view->waitForMath(30'000));
    QTest::qWait(200);
    QVERIFY(savePng(dir, QStringLiteral("math-no-sandbox.png"), dv.view->grab().toImage()));
}

// 6: Preferences > Markdown, scrolled to the two newer rows.
void TestReleaseShots::preferencesMarkdown()
{
    NEED_DIR();
    PreferencesDialog::showPage(nullptr, QStringLiteral("markdown"));
    QWidget *prefs = nullptr;
    for (QWidget *w : QApplication::topLevelWidgets()) {
        if (w->objectName() == QLatin1String("PreferencesDialog") && w->isVisible())
            prefs = w;
    }
    QVERIFY(prefs);
    prefs->resize(900, 640);
    QVERIFY(QTest::qWaitForWindowExposed(prefs));
    const auto close = qScopeGuard([prefs] { prefs->close(); });
    auto *toggle = prefs->findChild<QWidget *>(QString::fromLatin1(key::mathWithoutSandbox));
    auto *rare = prefs->findChild<QComboBox *>(QString::fromLatin1(key::rareImages));
    QVERIFY(toggle);
    QVERIFY(rare);
    auto *stack = prefs->findChild<QStackedWidget *>();
    auto *scroll = qobject_cast<QScrollArea *>(stack->currentWidget());
    QVERIFY(scroll);
    // The two rows together on screen: the top of the toggle's row to the
    // bottom of the combo's.
    scroll->ensureWidgetVisible(rare, 0, 120);
    scroll->ensureWidgetVisible(toggle, 0, 20);
    QTest::qWait(150);
    const QPoint a = toggle->mapTo(scroll->viewport(), QPoint(0, 0));
    const QPoint b = rare->mapTo(scroll->viewport(), QPoint(0, rare->height()));
    qInfo("toggle row y=%d, rare combo bottom y=%d, viewport height %d", a.y(), b.y(), scroll->viewport()->height());

    // The ⓘ beside the toggle: its text in the little window it opens.
    QToolButton *info = nullptr;
    for (QToolButton *button : prefs->findChildren<QToolButton *>(QStringLiteral("PrefInfo"))) {
        if (button->parentWidget() == toggle->parentWidget())
            info = button;
    }
    QVERIFY(info);
    QTest::mouseClick(info, Qt::LeftButton);
    QWidget *popup = nullptr;
    QTRY_VERIFY((popup = QApplication::activePopupWidget()));
    QTest::qWait(150);
    QImage shot = prefs->grab().toImage();
    {
        QPainter painter(&shot);
        painter.drawImage(popup->geometry().topLeft() - prefs->mapToGlobal(QPoint(0, 0)), popup->grab().toImage());
    }
    QVERIFY(savePng(dir, QStringLiteral("prefs-markdown.png"), shot));
    popup->close();
    QTest::qWait(100);

    // The combo, opened.
    rare->showPopup();
    QWidget *list = rare->view()->window();
    QTRY_VERIFY(list->isVisible());
    QTest::qWait(150);
    QImage open = prefs->grab().toImage();
    {
        QPainter painter(&open);
        painter.drawImage(list->geometry().topLeft() - prefs->mapToGlobal(QPoint(0, 0)), list->grab().toImage());
    }
    QVERIFY(savePng(dir, QStringLiteral("prefs-rare-choices.png"), open));
    rare->hidePopup();
}

// 7: a TIFF in the default mode: the bar and the placeholder, then loaded.
void TestReleaseShots::rarePictureBar()
{
    NEED_DIR();
    QImage picture(320, 200, QImage::Format_RGB32);
    picture.fill(QColor(0xf4efe0));
    {
        QPainter p(&picture);
        p.setRenderHint(QPainter::Antialiasing);
        p.setBrush(QColor(0x2f6db5));
        p.setPen(Qt::NoPen);
        p.drawEllipse(QRect(30, 30, 140, 140));
        p.setBrush(QColor(0xd9822b));
        p.drawRect(QRect(190, 60, 100, 100));
        p.setPen(Qt::black);
        p.drawText(QRect(0, 4, 320, 24), Qt::AlignCenter, QStringLiteral("Field scan"));
    }
    const QString file = m_dir.filePath(QStringLiteral("scan.tif"));
    if (!picture.save(file, "TIFF"))
        QSKIP("No TIFF writer");
    Settings::instance().setValue(key::rareImages, QStringLiteral("ask"));
    DocView dv(QStringLiteral("# Field notes\n\nThe original scan is attached below.\n\n![Scan of the field](%1)\n\nEnd of notes.\n")
                   .arg(file),
               1000, 560);
    dv.view->grab();
    QCoreApplication::processEvents();
    const auto banner = [&] { return dv.view->findChild<QFrame *>(QStringLiteral("RareImageBanner")); };
    QTRY_VERIFY(banner() && banner()->isVisible());
    QTest::qWait(200);
    QVERIFY(savePng(dir, QStringLiteral("rare-bar.png"), dv.view->grab().toImage()));
    QPushButton *load = nullptr;
    for (QPushButton *button : banner()->findChildren<QPushButton *>()) {
        if (button->text() == QLatin1String("Load for this document"))
            load = button;
    }
    QVERIFY(load);
    QTest::mouseClick(load, Qt::LeftButton);
    QTRY_VERIFY(!banner() || !banner()->isVisible());
    QTest::qWait(300);
    QVERIFY(savePng(dir, QStringLiteral("rare-loaded.png"), dv.view->grab().toImage()));
}

// 8: the web link prompt, for an address with invisible characters.
void TestReleaseShots::linkPromptControls()
{
    NEED_DIR();
    MainWindow window;
    window.resize(1000, 700);
    QVERIFY(window.openFile(write(QStringLiteral("links.md"), "# Links\n\nA link.\n")));
    window.show();
    QVERIFY(QTest::qWaitForWindowExposed(&window));
    DocumentTab *tab = window.currentTab();
    const QString url = QStringLiteral("https://example.com/download/\u202Efdp.exe/\u200B") + QString(300, u'a')
                        + QString(490, u'b') + QStringLiteral("/end\u200B.html");
    QCOMPARE(url.size() >= 800, true);
    shootNextModal(&window, QDir(dir).filePath(QStringLiteral("link-prompt-controls.png")));
    Q_EMIT tab->linkActivated(url);
}

// 9: a link to a folder named like an installer bundle asks; "v1.2" does not.
void TestReleaseShots::linkFolderPrompt()
{
    NEED_DIR();
    QVERIFY(QDir().mkpath(m_dir.filePath(QStringLiteral("docs/Thing.prefPane"))));
    QVERIFY(QDir().mkpath(m_dir.filePath(QStringLiteral("docs/v1.2"))));
    MainWindow window;
    window.resize(1000, 700);
    const QString doc = write(QStringLiteral("docs/index.md"), "# Index\n\nLinks.\n");
    QVERIFY(window.openFile(doc));
    window.show();
    QVERIFY(QTest::qWaitForWindowExposed(&window));
    DocumentTab *tab = window.currentTab();
    QList<QUrl> opened;
    MainWindow::setUrlOpener([&opened](const QUrl &url) { opened.append(url); });
    const auto restore = qScopeGuard([] { MainWindow::setUrlOpener([](const QUrl &) {}); });
    shootNextModal(&window, QDir(dir).filePath(QStringLiteral("link-folder-prompt.png")));
    Q_EMIT tab->linkActivated(QStringLiteral("Thing.prefPane"));
    QVERIFY(opened.isEmpty());
    // The plain folder goes straight to the OS, with no question.
    bool asked = false;
    auto *probe = new QTimer(&window);
    connect(probe, &QTimer::timeout, probe, [&asked] {
        if (QApplication::activeModalWidget()) {
            asked = true;
            QApplication::activeModalWidget()->close();
        }
    });
    probe->start(10);
    Q_EMIT tab->linkActivated(QStringLiteral("v1.2"));
    QTest::qWait(200);
    probe->stop();
    qInfo("plain folder v1.2: asked=%d, opened=%lld", int(asked), qint64(opened.size()));
    QVERIFY(!asked);
    QCOMPARE(opened.size(), 1);
}

// 10: a file replaced by a link since it was opened.
void TestReleaseShots::saveConflictLink()
{
#ifdef Q_OS_UNIX
    NEED_DIR();
    const QString victim = write(QStringLiteral("victim-a.txt"), "someone else's file\n");
    const QString path = write(QStringLiteral("report-a.txt"), "Quarterly notes\n");
    MainWindow window;
    window.resize(1000, 700);
    QVERIFY(window.openFile(path));
    window.show();
    QVERIFY(QTest::qWaitForWindowExposed(&window));
    DocumentTab *tab = window.currentTab();
    TextView *view = tab->sourceView();
    QTextCursor end(tab->document());
    end.movePosition(QTextCursor::End);
    view->setTextCursor(end);
    QTest::keyClicks(view, QStringLiteral("An unsaved line."));
    QVERIFY(QFile::remove(path));
    QVERIFY(QFile::link(victim, path));
    shootNextModal(&window, QDir(dir).filePath(QStringLiteral("save-conflict-link.png")));
    window.activateWindow();
    QVERIFY(QTest::qWaitForWindowActive(&window));
    QTest::keySequence(view, QKeySequence::Save);
    qInfo("conflict text: %s", qPrintable(tab->file()->errorString()));
#else
    QSKIP("Symbolic links: Unix only here");
#endif
}

// 10b: the same, found by auto save: a line in the status bar.
void TestReleaseShots::autosaveLinkStatus()
{
#ifdef Q_OS_UNIX
    NEED_DIR();
    Settings::instance().setValue(key::autoSave, QStringLiteral("afterDelay"));
    const QString victim = write(QStringLiteral("victim-b.txt"), "someone else's file\n");
    const QString path = write(QStringLiteral("report-b.txt"), "Quarterly notes\n");
    MainWindow window;
    window.resize(1000, 700);
    QVERIFY(window.openFile(path));
    window.show();
    QVERIFY(QTest::qWaitForWindowExposed(&window));
    DocumentTab *tab = window.currentTab();
    TextView *view = tab->sourceView();
    QTextCursor end(tab->document());
    end.movePosition(QTextCursor::End);
    view->setTextCursor(end);
    QTest::keyClicks(view, QStringLiteral("An unsaved line."));
    QVERIFY(QFile::remove(path));
    QVERIFY(QFile::link(victim, path));
    QTRY_VERIFY_WITH_TIMEOUT(window.statusBar()->currentMessage().contains(QLatin1String("Auto save")), 5000);
    QTest::qWait(150);
    qInfo("status: %s", qPrintable(window.statusBar()->currentMessage()));
    QVERIFY(savePng(dir, QStringLiteral("autosave-link-status.png"), window.grab().toImage()));
#else
    QSKIP("Symbolic links: Unix only here");
#endif
}

// 16: the tab of a large file while it is written in the background.
void TestReleaseShots::savingLargeFile()
{
    NEED_DIR();
    TextFile::setSaveThresholdForTests(testSaveThreshold);
    const auto restore = qScopeGuard([] { TextFile::setSaveThresholdForTests(0); });
    QByteArray big;
    for (int i = 0; big.size() < testSaveThreshold + 4096; ++i)
        big += "Line " + QByteArray::number(i) + " of a large log file that is saved in the background.\n";
    const QString path = write(QStringLiteral("large-log.txt"), big);
    MainWindow window;
    window.resize(1000, 700);
    QVERIFY(window.openFile(path));
    window.show();
    QVERIFY(QTest::qWaitForWindowExposed(&window));
    QTRY_VERIFY(window.currentTab() && !window.currentTab()->file()->isLoading());
    DocumentTab *tab = window.currentTab();
    QTRY_VERIFY(tab->sourceView());
    QTest::keyClicks(tab->sourceView(), QStringLiteral("Edited. "));
    SaveGate gate;
    QVERIFY(tab->file()->saveInBackground(tab));
    QVERIFY(gate.entered());
    // The window stays usable while the write runs: typed during it.
    QTest::keyClicks(tab->sourceView(), QStringLiteral("Typed while saving. "));
    QTest::qWait(150);
    QVERIFY(savePng(dir, QStringLiteral("saving-large.png"), window.grab().toImage()));
    gate.release();
    QTRY_VERIFY(!tab->file()->isSaving());
    QTest::qWait(150);
    QVERIFY(savePng(dir, QStringLiteral("saving-large-done.png"), window.grab().toImage()));
    tab->file()->document()->setModified(false);
}

// 11: the print window while equations are on their way.
void TestReleaseShots::printStatusEquations()
{
    NEED_DIR();
    qputenv("VN_FAKE_WORKER_DELAY_MS", "6000");
    math::stopWorker();
    math::setWorkerProgram(fakeWorker());
    math::forgetWorkerFailures();
    print::PrintDocument document;
    document.markdown = true;
    document.info.name = QStringLiteral("equations.md");
    document.text = QStringLiteral("# Equations\n\nFirst $pr_1 + 1$ and second $pr_2 + 2$.\n\n$$ pr_3 = 3 $$\n\n$$ pr_4 = 4 $$\n\n"
                                   "$$ pr_5 = 5 $$\n\nEnd.\n");
    auto *dialog = new print::PrintDialog(document);
    dialog->setAttribute(Qt::WA_DeleteOnClose);
    dialog->resize(1000, 700);
    dialog->show();
    QVERIFY(QTest::qWaitForWindowExposed(dialog));
    auto *status = dialog->findChild<QLabel *>(QStringLiteral("PrintStatus"));
    QVERIFY(status);
    QTRY_VERIFY_WITH_TIMEOUT(status->text().contains(QLatin1String("equation")), 5000);
    QTest::qWait(100);
    qInfo("print status: %s", qPrintable(status->text()));
    QVERIFY(savePng(dir, QStringLiteral("print-status-equations.png"), dialog->grab().toImage()));
    math::cancelAll();
    dialog->close();
}

// 12: the outline keeps what was collapsed and selected through an edit.
void TestReleaseShots::outlineEdit()
{
    NEED_DIR();
    Settings::instance().setValue(key::outline, true);
    MainWindow window;
    window.resize(1000, 700);
    QVERIFY(window.openFile(write(QStringLiteral("guide.md"),
                                  "# Guide\n\nIntro.\n\n## Install\n\nSteps.\n\n## Use\n\nHow.\n\n"
                                  "# Reference\n\nFacts.\n\n## Options\n\nList.\n\n## API\n\nCalls.\n\n## FAQ\n\nQuestions.\n")));
    window.show();
    QVERIFY(QTest::qWaitForWindowExposed(&window));
    auto *outline = window.findChild<QTreeWidget *>();
    QVERIFY(outline);
    QTRY_COMPARE(outline->topLevelItemCount(), 2);
    outline->topLevelItem(0)->setExpanded(false);
    outline->topLevelItem(1)->setExpanded(true);
    QTreeWidgetItem *api = outline->topLevelItem(1)->child(1);
    QCOMPARE(api->text(0), QStringLiteral("API"));
    outline->setCurrentItem(api);
    QTest::qWait(200);
    QVERIFY(savePng(dir, QStringLiteral("outline-edit-before.png"), window.grab().toImage()));
    DocumentTab *tab = window.currentTab();
    QTextCursor edit(tab->document());
    const QTextBlock faq = tab->document()->findBlockByNumber(tab->text().left(tab->text().indexOf(QLatin1String("## FAQ"))).count(u'\n'));
    edit.setPosition(faq.position() + faq.text().size());
    edit.insertText(QStringLiteral(" and answers"));
    QTRY_COMPARE(outline->topLevelItem(1)->child(2)->text(0), QStringLiteral("FAQ and answers"));
    QTest::qWait(200);
    QVERIFY(!outline->topLevelItem(0)->isExpanded());
    QVERIFY(outline->currentItem());
    QCOMPARE(outline->currentItem()->text(0), QStringLiteral("API"));
    QVERIFY(savePng(dir, QStringLiteral("outline-edit-after.png"), window.grab().toImage()));
}

// 13: a text file with no syntax, as a code file's plain words are.
void TestReleaseShots::plainText()
{
    NEED_DIR();
    for (const bool dark : {false, true}) {
        setDark(dark);
        MainWindow window;
        window.resize(1000, 700);
        // The same words in both files: in C++ every one is a plain name.
        const QByteArray words = "bread butter with two litres of milk\ncall sam about the weekend\nfinish the report by friday\n";
        const QByteArray text = "Shopping list\n\n" + words;
        QVERIFY(window.openFile(write(QStringLiteral("notes-%1.txt").arg(dark), text)));
        window.show();
        QVERIFY(QTest::qWaitForWindowExposed(&window));
        QTest::qWait(300);
        QVERIFY(savePng(dir, dark ? QStringLiteral("plain-text-dark.png") : QStringLiteral("plain-text.png"),
                        window.grab().toImage()));
        const QImage plain = window.currentTab()->sourceView()->grab().toImage();
        const InkColours plainInk = measureInk(plain, dark);

        QVERIFY(window.openFile(write(QStringLiteral("code-%1.cpp").arg(dark), text)));
        QTest::qWait(300);
        const QImage code = window.currentTab()->sourceView()->grab().toImage();
        // Default text of the .cpp: the same kind of glyphs, same colour?
        QVERIFY(savePng(dir, dark ? QStringLiteral("plain-text-cpp-dark.png") : QStringLiteral("plain-text-cpp.png"),
                        window.grab().toImage()));
        const InkColours codeInk = measureInk(code, dark);
        qInfo("%s: .txt extreme %s common %s | .cpp extreme %s common %s", dark ? "dark" : "light",
              qPrintable(plainInk.extreme.name()), qPrintable(plainInk.common.name()), qPrintable(codeInk.extreme.name()),
              qPrintable(codeInk.common.name()));
    }
}

// 14: side by side: typing in a table of the source shows in the preview.
void TestReleaseShots::sideBySideTyping()
{
    NEED_DIR();
    MainWindow window;
    window.resize(1200, 700);
    const QByteArray text = "# Prices\n\n| Item | Price |\n|------|-------|\n| Apple | 1.20 |\n| Pear | 1.50 |\n\nAfter the table.\n";
    QVERIFY(window.openFile(write(QStringLiteral("table.md"), text)));
    DocumentTab *tab = window.currentTab();
    tab->setViewMode(DocumentTab::ViewMode::SourceVisual);
    window.show();
    QVERIFY(QTest::qWaitForWindowExposed(&window));
    QTest::qWait(400);
    TextView *view = tab->sourceView();
    view->setFocus();
    const QString source = tab->text();
    const int at = source.indexOf(QLatin1String("Pear")) + 4;
    QTextCursor cursor(tab->document());
    cursor.setPosition(at);
    view->setTextCursor(cursor);
    QTest::keyClicks(view, QStringLiteral("s and plums"));
    QTRY_VERIFY(tab->text().contains(QLatin1String("Pears and plums")));
    QTest::qWait(1200); // The reparse.
    QVERIFY(savePng(dir, QStringLiteral("sidebyside-typing.png"), window.grab().toImage()));
}

// 15: diagrams and a formula, painted from the bitmap cache, light and dark,
// and at 150 %.
void TestReleaseShots::diagramsCached()
{
    NEED_DIR();
    const QByteArray text =
        "# Diagrams\n\n```mermaid\nflowchart LR\n  A[Write notes] --> B{Review}\n  B -->|good| C[Publish]\n  B -->|needs work| A\n```\n\n"
        "```dot\ndigraph G {\n  rankdir=LR;\n  source -> parse -> layout -> paint;\n  parse -> errors;\n}\n```\n\n"
        "$$ \\int_0^1 x^2\\,dx = \\frac{1}{3} $$\n\nText below.\n";
    for (const bool dark : {false, true}) {
        setDark(dark);
        MainWindow window;
        window.resize(1000, 800);
        QVERIFY(window.openFile(write(QStringLiteral("diagrams-%1.md").arg(dark), text)));
        DocumentTab *tab = window.currentTab();
        tab->setViewMode(DocumentTab::ViewMode::Visual);
        window.show();
        QVERIFY(QTest::qWaitForWindowExposed(&window));
        VisualView *visual = tab->visualView();
        QVERIFY(visual);
        QTRY_VERIFY_WITH_TIMEOUT(!visual->hasPendingDiagrams(), 60000);
        QVERIFY(visual->waitForMath(30'000));
        QTest::qWait(500);
        const int hits = DiagramDrawing::bitmapCacheHits();
        const int misses = DiagramDrawing::bitmapCacheMisses();
        window.grab(); // A second paint: from the cache.
        qInfo("%s: diagram bitmap cache hits %d (+%d on a repaint), misses %d", dark ? "dark" : "light", hits,
              DiagramDrawing::bitmapCacheHits() - hits, misses);
        QVERIFY(savePng(dir, dark ? QStringLiteral("diagram-cached-dark.png") : QStringLiteral("diagram-cached.png"),
                        window.grab().toImage()));
        if (!dark) {
            tab->setZoom(150);
            QTest::qWait(500);
            QTRY_VERIFY_WITH_TIMEOUT(!visual->hasPendingDiagrams(), 60000);
            QVERIFY(visual->waitForMath(30'000));
            QTest::qWait(500);
            QVERIFY(savePng(dir, QStringLiteral("diagram-zoom-150.png"), window.grab().toImage()));
        }
    }
}

// The toolbar over a table whose cell is edited: in Scroll, and within its
// column where the text is in two and in three.
void TestReleaseShots::tableToolbar()
{
    NEED_DIR();
    QString text = QStringLiteral("# Shopping\n\nWhat is still missing.\n\n| Fruit | Quantity |\n|---|---|\n| Apples | 3 |\n| Plums | 5 |\n\n");
    for (int i = 0; i < 40; ++i)
        text += QStringLiteral("The market opens at eight, and the stall by the gate has the ripe ones until about noon.\n\n");
    for (const bool dark : {false, true}) {
        setDark(dark);
        for (const int columns : {0, 2, 3}) {
            DocView dv(text, 1000, 460);
            VisualView *view = dv.view.get();
            view->setReadOnly(false);
            view->setMarkdownEditing(true);
            if (columns > 0) {
                view->setReadChars(columns == 2 ? 50 : 30);
                view->setReadMode(true);
                view->grab();
                QCOMPARE(view->readColumnCount(), columns);
            }
            view->activateWindow();
            view->setFocus();
            view->grab();
            QTest::mouseClick(view->viewport(), Qt::LeftButton, {}, view->tableCellViewRect(4, 1, 0).center());
            QTest::qWait(100);
            const auto *bar = view->viewport()->findChild<QWidget *>(QStringLiteral("TableToolbar"));
            QVERIFY(bar && bar->isVisible());
            QVERIFY(savePng(dir, QStringLiteral("table-toolbar-%1%2.png")
                                     .arg(columns == 0 ? QStringLiteral("scroll") : QStringLiteral("%1-columns").arg(columns),
                                          dark ? QStringLiteral("-dark") : QString()),
                            view->grab().toImage()));
            QTest::keyClick(QApplication::focusWidget(), Qt::Key_Escape); // (Ends the cell's box.)
        }
    }
}

QTEST_MAIN(TestReleaseShots)
#include "test_release_shots.moc"
