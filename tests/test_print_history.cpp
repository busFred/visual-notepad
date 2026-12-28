// The Print window's memory: each print kept beside the document and listed
// under "Printed before" (chosen, named, deleted), the steps of Undo and
// Redo, and the choice "Justified text". Set VN_SCREENSHOT_DIR to also save
// the window.
#include "Settings.h"
#include "Theme.h"
#include "layouts/LayoutFolder.h"
#include "layouts/PrintRecords.h"
#include "print/MarkdownPrint.h"
#include "print/PrintDialog.h"
#include "print/PrintSettings.h"

#include <QAbstractButton>
#include <QAbstractItemView>
#include <QComboBox>
#include <QDialogButtonBox>
#include <QDir>
#include <QElapsedTimer>
#include <QImage>
#include <QJsonDocument>
#include <QLineEdit>
#include <QListView>
#include <QMessageBox>
#include <QPushButton>
#include <QScrollArea>
#include <QSignalSpy>
#include <QTabWidget>
#include <QTemporaryDir>
#include <QTest>
#include <QTimer>
#include <QToolButton>

using namespace vn;
using namespace vn::print;

namespace {

constexpr int detailRole = Qt::UserRole + 2;

template<typename T>
T *child(const QObject *parent, const char *name)
{
    return parent->findChild<T *>(QString::fromLatin1(name));
}

void pick(QComboBox *combo, const QVariant &data)
{
    const int index = combo->findData(data);
    QVERIFY2(index >= 0, qPrintable(combo->objectName()));
    combo->setCurrentIndex(index);
}

QString words(int n, int count)
{
    QStringList list;
    for (int i = 0; i < count; ++i)
        list.append(i % 7 == 0 ? QStringLiteral("p%1w%2").arg(n).arg(i) : QStringLiteral("considerable"));
    return list.join(u' ') + QStringLiteral("\n\n");
}

// What to do with the next dialog that comes up.
void withDialog(QObject *context, const std::function<void(QDialog *)> &act)
{
    auto *timer = new QTimer(context);
    timer->setInterval(20);
    QObject::connect(timer, &QTimer::timeout, timer, [timer, act] {
        auto *dialog = qobject_cast<QDialog *>(QApplication::activeModalWidget());
        if (!dialog || !dialog->isVisible() || qobject_cast<PrintDialog *>(dialog))
            return;
        timer->stop();
        timer->deleteLater();
        act(dialog);
    });
    timer->start();
}

void clickIn(QDialog *dialog, const QString &text)
{
    for (QAbstractButton *button : dialog->findChildren<QAbstractButton *>()) {
        if (button->text().remove(u'&') == text) {
            button->click();
            return;
        }
    }
    qWarning("no button %s", qPrintable(text));
    dialog->reject();
}

} // namespace

class TestPrintHistory : public QObject
{
    Q_OBJECT

private Q_SLOTS:
    void initTestCase();
    void init();
    void cleanup();

    void aPrintIsKept();
    void whatTheSystemWindowChangedIsKept();
    void aFailedPrintIsNotKept();
    void otherDocumentsKeepNoPrints();
    void aFolderThatCannotBeWritten();
    void startsFromTheLastPrint();
    void listOfPrints();
    void choosingAPrint();
    void renamingAPrint();
    void deletingAPrint();
    void twoWindowsLoseNothing();

    void undoAndRedo();
    void undoOfEveryKindOfChange();
    void typingIsOneStep();
    void keysInAField();
    void undoOfACaption();
    void undoShowsWhatItChanged();
    void aDragIsOneStep();
    void undoOfAChosenPrint();
    void undoInPlainText();

    void justifiedText();
    void screenshots();

private:
    PrintDialog *open(bool show = false, bool saved = true);
    bool settle(PrintDialog *dialog);
    QString path() const { return QDir(m_folder).filePath(QStringLiteral("notes.md")); }
    QString pdf() const { return QDir(m_folder).filePath(QStringLiteral("out.pdf")); }
    QTemporaryDir m_dir;
    QString m_folder;
    int m_folders = 0;
};

void TestPrintHistory::initTestCase()
{
    QVERIFY(m_dir.isValid());
    Settings::instance().useFile(m_dir.filePath(QStringLiteral("settings.ini")));
    theme::apply(*qApp);
}

void TestPrintHistory::init()
{
    for (const char *k : {key::printHeader, key::printFooter, key::printLineNumbers, key::printWrap, key::printFontSize,
                          key::printMargins, key::printOrientation, key::printMarkdownHeader, key::printMarkdown,
                          key::printColumns, key::printLinkAddresses, key::printTextSize, key::printPaper,
                          key::printMore})
        Settings::instance().reset(k);
    Settings::instance().setValue(key::printPaper, QStringLiteral("Letter")); // Whatever the locale's
    m_folder = m_dir.filePath(QStringLiteral("f%1").arg(++m_folders));
    QVERIFY(QDir().mkpath(m_folder));
    QImage image(200, 120, QImage::Format_RGB32);
    image.fill(Qt::darkCyan);
    QVERIFY(image.save(QDir(m_folder).filePath(QStringLiteral("profile.png"))));
}

void TestPrintHistory::cleanup()
{
    QList<QPointer<QWidget>> windows;
    for (QWidget *w : QApplication::topLevelWidgets()) {
        if (qobject_cast<PrintDialog *>(w))
            windows.append(w);
    }
    qDeleteAll(windows);
}

PrintDialog *TestPrintHistory::open(bool show, bool saved)
{
    PrintDocument d;
    d.text = QStringLiteral("# Field notes\n\n![Profile.](profile.png)\n\n") + words(1, 300) + words(2, 300) + words(3, 300)
             + QStringLiteral("| Run | Metric |\n|---|---|\n| a | 1 |\n| b | 2 |\n\nMore text.\n");
    d.markdown = true;
    d.info.name = QStringLiteral("notes.md");
    if (saved)
        d.info.path = path();
    auto *dialog = new PrintDialog(d);
    if (show) {
        dialog->resize(1100, 760);
        dialog->show();
        dialog->activateWindow();
        if (!QTest::qWaitForWindowActive(dialog))
            qWarning("not active");
    }
    return dialog;
}

bool TestPrintHistory::settle(PrintDialog *dialog)
{
    QElapsedTimer timer;
    timer.start();
    while (timer.elapsed() < 30000) {
        const auto *markdown = dynamic_cast<const MarkdownSource *>(&dialog->source());
        if (dialog->source().isComplete() && (!markdown || !markdown->isPending()))
            return true;
        QTest::qWait(10);
    }
    return false;
}

// ---------------------------------------------------------------------------
// Printed before

void TestPrintHistory::aPrintIsKept()
{
    PrintDialog *dialog = open();
    QSignalSpy failed(dialog, &PrintDialog::printNotKept);
    pick(child<QComboBox>(dialog, "margins"), QStringLiteral("narrow"));
    // (Nothing is made before a print.)
    QVERIFY(!QFileInfo::exists(layouts::folderFor(path())));
    QString error;
    QVERIFY2(dialog->writePdf(pdf(), &error), qPrintable(error));
    QList<PrintRecord> records = PrintRecords(path()).list();
    QCOMPARE(records.size(), 1);
    QCOMPARE(records.constFirst().settings, dialog->settings());
    QCOMPARE(records.constFirst().pages, dialog->source().pageCount());
    QVERIFY(records.constFirst().pages > 1);
    QCOMPARE(dialog->startedFrom(), records.constFirst().file);
    QCOMPARE(child<QComboBox>(dialog, "printedBefore")->currentIndex(), 0);
    // The same again is the same record; other choices are another's.
    QVERIFY(dialog->writePdf(pdf()));
    QCOMPARE(PrintRecords(path()).list().size(), 1);
    child<QAbstractButton>(dialog, "numberFigures")->click();
    QVERIFY(dialog->writePdf(pdf()));
    QCOMPARE(PrintRecords(path()).list().size(), 2);
    QCOMPARE(failed.size(), 0);
    // No print settings file.
    QVERIFY(settingsFiles(path()).isEmpty());
}

void TestPrintHistory::whatTheSystemWindowChangedIsKept()
{
    PrintDialog *dialog = open();
    QVERIFY(settle(dialog));
    QPrinter printer(QPrinter::HighResolution);
    printer.setOutputFormat(QPrinter::PdfFormat);
    printer.setOutputFileName(pdf());
    printer.setPageSize(QPageSize(QPageSize::A4));
    printer.setPageOrientation(QPageLayout::Landscape);
    printer.setPrintRange(QPrinter::PageRange);
    printer.setPageRanges(QPageRanges::fromString(QStringLiteral("1,3")));
    QVERIFY(dialog->printWithSystemChoices(printer));
    QList<PrintRecord> records = PrintRecords(path()).list();
    QCOMPARE(records.size(), 1);
    QCOMPARE(records.constFirst().settings.paper, QStringLiteral("A4"));
    QCOMPARE(records.constFirst().settings.orientation, QStringLiteral("landscape"));
    QCOMPARE(records.constFirst().settings.range, QStringLiteral("custom"));
    QCOMPARE(records.constFirst().settings.customPages, QStringLiteral("1,3"));
    QCOMPARE(records.constFirst().pages, 2);
    // Pages chosen here and left as they were stay as they were typed.
    delete dialog;
    dialog = open();
    pick(child<QComboBox>(dialog, "paper"), int(QPageSize::Letter));
    pick(child<QComboBox>(dialog, "orientation"), QStringLiteral("portrait"));
    pick(child<QComboBox>(dialog, "pages"), int(PrintDialog::Range::Custom)); // (It opens with all.)
    child<QLineEdit>(dialog, "customPages")->setText(QStringLiteral("2 - 3"));
    QVERIFY(settle(dialog));
    printer.setPageSize(QPageSize(QPageSize::Letter));
    printer.setPageOrientation(QPageLayout::Portrait);
    printer.setPageRanges(QPageRanges::fromString(QStringLiteral("2-3")));
    QVERIFY(dialog->printWithSystemChoices(printer));
    records = PrintRecords(path()).list();
    QCOMPARE(records.size(), 2);
    QCOMPARE(PrintRecords(path()).read(dialog->startedFrom())->settings.customPages, QStringLiteral("2 - 3"));
    // All of it there: all.
    printer.setPrintRange(QPrinter::AllPages);
    QVERIFY(dialog->printWithSystemChoices(printer));
    QCOMPARE(PrintRecords(path()).read(dialog->startedFrom())->settings.range, QStringLiteral("all"));
}

void TestPrintHistory::aFailedPrintIsNotKept()
{
    PrintDialog *dialog = open();
    QString error;
    QVERIFY(!dialog->writePdf(QDir(m_folder).filePath(QStringLiteral("none/out.pdf")), &error));
    QVERIFY(!error.isEmpty());
    QVERIFY(!QFileInfo::exists(layouts::folderFor(path())));
}

void TestPrintHistory::otherDocumentsKeepNoPrints()
{
    PrintDialog *dialog = open(false, false);
    QSignalSpy failed(dialog, &PrintDialog::printNotKept);
    QVERIFY(!dialog->keepsPrints());
    QVERIFY(!child<QComboBox>(dialog, "printedBefore"));
    QVERIFY(dialog->writePdf(pdf()));
    QCOMPARE(failed.size(), 0);
    delete dialog;
    PrintDocument text;
    text.text = QStringLiteral("a\nb\n");
    text.info.name = QStringLiteral("lines.txt");
    text.info.path = QDir(m_folder).filePath(QStringLiteral("lines.txt"));
    PrintDialog plain(text);
    QVERIFY(plain.writePdf(pdf()));
    QCOMPARE(QDir(m_folder).entryList({QStringLiteral("*.layout")}, QDir::Dirs).size(), 0);
}

// The print is not held up: it is made, and why it was not kept is told.
void TestPrintHistory::aFolderThatCannotBeWritten()
{
    // (A file where the folder would be: as unwritable for everyone.)
    QFile inTheWay(layouts::folderFor(path()));
    QVERIFY(inTheWay.open(QIODevice::WriteOnly));
    inTheWay.close();
    PrintDialog *dialog = open(true);
    QSignalSpy failed(dialog, &PrintDialog::printNotKept);
    QVERIFY(dialog->saveAsPdfTo(pdf()));
    QVERIFY(QFileInfo(pdf()).size() > 0);
    QVERIFY(!QApplication::activeModalWidget() || QApplication::activeModalWidget() == dialog);
    QCOMPARE(failed.size(), 1);
    QVERIFY(!failed.at(0).at(0).toString().isEmpty());
    QCOMPARE(dialog->startedFrom(), QString());
    QVERIFY(QFileInfo(inTheWay.fileName()).isFile());
}

void TestPrintHistory::startsFromTheLastPrint()
{
    const QDateTime day(QDate(2026, 12, 20), QTime(18, 40));
    PrintSettings s;
    s.paper = QStringLiteral("A5");
    s.columns = 2;
    const PrintRecords records(path());
    const QString file = records.add(s, day);
    s.columns = 1;
    s.range = QStringLiteral("custom");
    s.customPages = QStringLiteral("2");
    QVERIFY(!records.add(s, day.addDays(-1)).isEmpty());
    PrintDialog *dialog = open();
    QCOMPARE(dialog->startedFrom(), file);
    QCOMPARE(dialog->settings().columns, 2);
    QCOMPARE(dialog->settings().paper, QStringLiteral("A5"));
    QVERIFY(!dialog->canUndo());
    delete dialog;
    // Printed last with the other: its choices, but all pages.
    const QString last = records.add(s, day.addDays(1));
    dialog = open();
    auto *list = child<QComboBox>(dialog, "printedBefore");
    QCOMPARE(dialog->startedFrom(), last);
    QCOMPARE(list->currentIndex(), 0);
    QCOMPARE(dialog->settings().columns, 1);
    QCOMPARE(dialog->range(), PrintDialog::Range::All);
    QCOMPARE(dialog->settings().customPages, QString());
    QVERIFY(!dialog->canUndo());
    // Its pages when it is chosen, though the list shows it already: a step.
    Q_EMIT list->activated(0);
    QCOMPARE(dialog->settings(), s);
    QVERIFY(dialog->canUndo());
    // Once more: there is nothing to do.
    Q_EMIT list->activated(0);
    dialog->undo();
    QVERIFY(!dialog->canUndo());
    QCOMPARE(dialog->range(), PrintDialog::Range::All);
    QCOMPARE(dialog->startedFrom(), last);
    // And again after that.
    Q_EMIT list->activated(0);
    QCOMPARE(dialog->settings(), s);
    // From another print back to it, too.
    list->setCurrentIndex(1);
    QCOMPARE(dialog->range(), PrintDialog::Range::All);
    list->setCurrentIndex(0);
    QCOMPARE(dialog->settings(), s);
    delete dialog;
    // An old settings file as well.
    QVERIFY(writeSettingsFile(settingsFilePath(path(), 1), s));
    dialog = open();
    QVERIFY(QFileInfo(dialog->startedFrom()).isAbsolute());
    QCOMPARE(dialog->range(), PrintDialog::Range::All);
    Q_EMIT child<QComboBox>(dialog, "printedBefore")->activated(0);
    QCOMPARE(dialog->settings(), s);
}

void TestPrintHistory::listOfPrints()
{
    const QDateTime day(QDate(2026, 12, 20), QTime(18, 40, 5));
    const PrintRecords records(path());
    PrintSettings s;
    s.fontSize = 11;
    const QString named = records.add(s, day.addDays(-5), nullptr, 2);
    QVERIFY(!records.rename(named, QStringLiteral("For the course")).isEmpty());
    s.fontSize = 12;
    records.add(s, day, nullptr, 1);
    s.fontSize = 13;
    records.add(s, day.addDays(1), nullptr, 4);
    s.fontSize = 14;
    records.add(s, day.addDays(1).addSecs(10));
    const QString old = settingsFilePath(path(), 3);
    QVERIFY(writeSettingsFile(old, PrintSettings()));
    {
        QFile file(old);
        QVERIFY(file.open(QIODevice::ReadWrite));
        QVERIFY(file.setFileTime(day.addDays(-1), QFileDevice::FileModificationTime));
    }
    PrintDialog *dialog = open();
    auto *list = child<QComboBox>(dialog, "printedBefore");
    // Newest first, by date and time as the system writes them: with the
    // seconds where two would read the same.
    QCOMPARE(list->count(), 8);
    QVERIFY2(list->itemText(0).contains(QStringLiteral("40:15")), qPrintable(list->itemText(0)));
    QVERIFY2(list->itemText(1).contains(QStringLiteral("40:05")), qPrintable(list->itemText(1)));
    QCOMPARE(list->itemText(2), QLocale().toString(day, QLocale::ShortFormat));
    QCOMPARE(list->itemText(3), QLocale().toString(day.addDays(-1), QLocale::ShortFormat));
    QCOMPARE(list->itemText(4), QStringLiteral("For the course"));
    QCOMPARE(list->itemText(5), QStringLiteral("Defaults"));
    QCOMPARE(list->itemText(7), QStringLiteral("Open Settings File…"));
    const QStringList details{QString(), QStringLiteral("4 pages"), QStringLiteral("1 page"), QStringLiteral("settings file v3"),
                              QStringLiteral("2 pages")};
    for (int i = 0; i < details.size(); ++i)
        QCOMPARE(list->itemData(i, detailRole).toString(), details.at(i));
    QVERIFY(list->itemData(3, Qt::ToolTipRole).toString().contains(QStringLiteral("notes.md.v3.vnprint")));
    QVERIFY(list->itemData(4, Qt::ToolTipRole).toString().contains(QStringLiteral("2 pages")));
}

void TestPrintHistory::choosingAPrint()
{
    const QDateTime day(QDate(2026, 12, 20), QTime(18, 40));
    const PrintRecords records(path());
    PrintSettings s;
    s.paper = QStringLiteral("A4");
    s.columns = 2;
    s.justifyText = true;
    s.sizes.body = 12;
    s.items = QJsonArray{QJsonObject{{QStringLiteral("id"), QStringLiteral("table:1")}, {QStringLiteral("new"), 1}}};
    const QString file = records.add(s, day);
    PrintSettings last;
    last.paper = QStringLiteral("Letter");
    records.add(last, day.addDays(1));
    PrintDialog *dialog = open();
    auto *list = child<QComboBox>(dialog, "printedBefore");
    list->setCurrentIndex(1);
    QCOMPARE(dialog->startedFrom(), file);
    // The whole window. (A Markdown file's title is its header, for one it
    // has none of.)
    QCOMPARE(dialog->settings(), s);
    // The same again after a change takes the change back.
    pick(child<QComboBox>(dialog, "columns"), 1);
    Q_EMIT list->activated(1);
    QCOMPARE(dialog->settings(), s);
    // One deleted in another window meanwhile: said so, nothing changes.
    list->setCurrentIndex(0);
    QVERIFY(records.remove(file));
    const PrintSettings before = dialog->settings();
    QString text;
    withDialog(dialog, [&](QDialog *box) {
        text = qobject_cast<QMessageBox *>(box) ? static_cast<QMessageBox *>(box)->text() : QString();
        box->reject();
    });
    list->setCurrentIndex(1);
    QVERIFY(text.contains(QStringLiteral("cannot be read any more")));
    QCOMPARE(dialog->settings(), before);
    QCOMPARE(list->currentIndex(), 0);
    QCOMPARE(list->count(), 4);
}

void TestPrintHistory::renamingAPrint()
{
    const QDateTime day(QDate(2026, 12, 20), QTime(18, 40));
    const PrintRecords records(path());
    PrintSettings s;
    const QString other = records.add(s, day);
    QVERIFY(!records.rename(other, QStringLiteral("Taken")).isEmpty());
    s.columns = 2;
    records.add(s, day.addDays(1));
    PrintDialog *dialog = open(true);
    auto *list = child<QComboBox>(dialog, "printedBefore");
    auto *rename = child<QPushButton>(dialog, "renamePrint");
    QVERIFY(rename->isEnabled());
    // A step that knows the record by its file.
    list->setCurrentIndex(1);
    list->setCurrentIndex(0);
    withDialog(dialog, [&](QDialog *ask) {
        auto *name = child<QLineEdit>(ask, "LayoutName");
        auto *ok = ask->findChild<QDialogButtonBox *>()->button(QDialogButtonBox::Ok);
        name->setText(QStringLiteral("taken"));
        QVERIFY(!ok->isEnabled());
        name->setText(QStringLiteral("For the course"));
        QVERIFY(ok->isEnabled());
        ok->click();
    });
    rename->click();
    QCOMPARE(list->currentText(), QStringLiteral("For the course"));
    QCOMPARE(dialog->startedFrom(), QStringLiteral("For the course.json"));
    QVERIFY(records.read(QStringLiteral("For the course.json")));
    dialog->undo();
    QCOMPARE(list->currentText(), QStringLiteral("Taken"));
    dialog->redo();
    QCOMPARE(list->currentText(), QStringLiteral("For the course"));
    // Not for the last choices used.
    list->setCurrentIndex(list->findText(QStringLiteral("Defaults")));
    QVERIFY(!rename->isEnabled());
    QVERIFY(!child<QPushButton>(dialog, "deletePrint")->isEnabled());
}

void TestPrintHistory::deletingAPrint()
{
    const QDateTime day(QDate(2026, 12, 20), QTime(18, 40));
    const PrintRecords records(path());
    PrintSettings s;
    s.paper = QStringLiteral("Letter");
    records.add(s, day);
    s.columns = 2;
    const QString file = records.add(s, day.addDays(1));
    PrintDialog *dialog = open(true);
    auto *list = child<QComboBox>(dialog, "printedBefore");
    auto *remove = child<QPushButton>(dialog, "deletePrint");
    const PrintSettings shown = dialog->settings();
    withDialog(dialog, [](QDialog *box) { clickIn(box, QStringLiteral("Cancel")); });
    remove->click();
    QVERIFY(records.read(file));
    withDialog(dialog, [](QDialog *box) { clickIn(box, QStringLiteral("Delete")); });
    remove->click();
    QVERIFY(!records.read(file));
    // The choices stay; none is chosen in the list.
    QCOMPARE(dialog->settings(), shown);
    QCOMPARE(list->count(), 4);
    QCOMPARE(list->currentIndex(), -1);
    QVERIFY(!remove->isEnabled());
    list->setCurrentIndex(0);
    QCOMPARE(dialog->settings().columns, 1);
    QVERIFY(remove->isEnabled());
}

// Two windows on one document each keep their prints, and see the other's
// when they are active again.
void TestPrintHistory::twoWindowsLoseNothing()
{
    PrintDialog *one = open(true);
    PrintDialog *two = open(true);
    pick(child<QComboBox>(one, "columns"), 2);
    QVERIFY(one->writePdf(pdf()));
    QVERIFY(two->writePdf(pdf()));
    QCOMPARE(PrintRecords(path()).list().size(), 2);
    // Renamed in one, printed again from the other: it is that record still.
    const PrintRecords records(path());
    const QString renamed = records.rename(one->startedFrom(), QStringLiteral("Mine"));
    QVERIFY(one->writePdf(pdf()));
    QCOMPARE(records.list().size(), 2);
    QCOMPARE(one->startedFrom(), renamed);
    QVERIFY(records.read(renamed));
    auto *list = child<QComboBox>(two, "printedBefore");
    one->activateWindow();
    QVERIFY(QTest::qWaitForWindowActive(one));
    two->activateWindow();
    QVERIFY(QTest::qWaitForWindowActive(two));
    QTRY_VERIFY(list->findText(QStringLiteral("Mine")) >= 0);
    QCOMPARE(list->currentData().toString(), two->startedFrom());
}

// ---------------------------------------------------------------------------
// Undo and Redo

void TestPrintHistory::undoAndRedo()
{
    PrintDialog *dialog = open(true);
    auto *undo = child<QPushButton>(dialog, "undo");
    auto *redo = child<QPushButton>(dialog, "redo");
    auto *margins = child<QComboBox>(dialog, "margins");
    auto *columns = child<QComboBox>(dialog, "columns");
    QVERIFY(undo->isVisible() && !undo->isEnabled() && !redo->isEnabled());
    // Rename and Delete end where the list does.
    const auto rightOf = [&](const char *name) {
        auto *widget = child<QWidget>(dialog, name);
        return widget->mapTo(dialog, QPoint(widget->width(), 0)).x();
    };
    QCOMPARE(rightOf("deletePrint"), rightOf("printedBefore"));
    // Above the page.
    QVERIFY(undo->mapTo(dialog, QPoint(0, undo->height())).y() <= dialog->previewWidget()->mapTo(dialog, QPoint()).y());
    pick(margins, QStringLiteral("wide"));
    pick(columns, 2);
    QVERIFY(undo->isEnabled() && !redo->isEnabled());
    undo->click();
    QCOMPARE(columns->currentData().toInt(), 1);
    QCOMPARE(dialog->pageSetup().margins, Margins::Wide);
    QVERIFY(redo->isEnabled());
    undo->click();
    QCOMPARE(dialog->pageSetup().margins, Margins::Normal);
    QVERIFY(!undo->isEnabled());
    redo->click();
    redo->click();
    QCOMPARE(dialog->pageSetup().margins, Margins::Wide);
    QCOMPARE(columns->currentData().toInt(), 2);
    QVERIFY(!redo->isEnabled());
    const auto *markdown = dynamic_cast<const MarkdownSource *>(&dialog->source());
    QCOMPARE(markdown->options().columns, 2); // The pages follow.
    // By key.
    margins->setFocus();
    QTest::keyClick(margins, Qt::Key_Z, Qt::ControlModifier);
    QCOMPARE(columns->currentData().toInt(), 1);
    QTest::keyClick(margins, Qt::Key_Z, Qt::ControlModifier | Qt::ShiftModifier);
    QCOMPARE(columns->currentData().toInt(), 2);
    // A change after Undo: nothing to redo.
    undo->click();
    pick(margins, QStringLiteral("narrow"));
    QVERIFY(!redo->isEnabled());
    undo->click();
    QCOMPARE(dialog->pageSetup().margins, Margins::Wide);
}

void TestPrintHistory::undoOfEveryKindOfChange()
{
    PrintDialog *dialog = open(true);
    QVERIFY(settle(dialog));
    const QString table = dialog->items().constLast().id;
    QList<PrintSettings> states{dialog->settings()};
    const auto changed = [&] {
        QVERIFY(dialog->settings() != states.constLast());
        states.append(dialog->settings());
    };
    pick(child<QComboBox>(dialog, "pages"), int(PrintDialog::Range::CurrentPage));
    changed();
    pick(child<QComboBox>(dialog, "bodySize"), 12.0);
    changed();
    child<QAbstractButton>(dialog, "scaleSizes")->click();
    changed();
    pick(child<QComboBox>(dialog, "heading1Size"), 32.0);
    changed();
    child<QAbstractButton>(dialog, "justifyText")->click();
    changed();
    child<QAbstractButton>(dialog, "codeShading")->click();
    changed();
    pick(child<QComboBox>(dialog, "markdownMode"), QStringLiteral("source"));
    changed();
    pick(child<QComboBox>(dialog, "fontSize"), 14);
    changed();
    pick(child<QComboBox>(dialog, "markdownMode"), QStringLiteral("visual"));
    changed();
    child<QTabWidget>(dialog, "PrintTabs")->setCurrentIndex(1);
    dialog->selectItem(table);
    child<QAbstractButton>(dialog, "tableGrow")->click();
    changed();
    child<QToolButton>(dialog, "tableGrowReset")->click();
    changed();
    child<QToolButton>(dialog, "bodySizeReset")->click();
    changed();
    child<QPushButton>(dialog, "restoreDefaults")->click();
    changed();
    for (qsizetype i = states.size() - 2; i >= 0; --i) {
        QVERIFY(dialog->canUndo());
        dialog->undo();
        QVERIFY2(dialog->settings() == states.at(i), qPrintable(QString::number(i)));
        QCOMPARE(dynamic_cast<const MarkdownSource *>(&dialog->source()) == nullptr, states.at(i).sourceText);
    }
    QVERIFY(!dialog->canUndo());
    for (qsizetype i = 1; i < states.size(); ++i) {
        dialog->redo();
        QVERIFY2(dialog->settings() == states.at(i), qPrintable(QString::number(i)));
    }
    QVERIFY(!dialog->canRedo());
}

void TestPrintHistory::typingIsOneStep()
{
    PrintDialog *dialog = open(true);
    QVERIFY(settle(dialog));
    auto *range = child<QComboBox>(dialog, "pages");
    auto *pages = child<QLineEdit>(dialog, "customPages");
    pick(range, int(PrintDialog::Range::Custom));
    pages->setFocus();
    QTest::keyClicks(pages, QStringLiteral("1-2"));
    QCOMPARE(dialog->pagesToPrint(), (QList<int>{0, 1}));
    child<QPushButton>(dialog, "undo")->click();
    QCOMPARE(pages->text(), QString());
    QCOMPARE(dialog->range(), PrintDialog::Range::Custom);
    child<QPushButton>(dialog, "redo")->click();
    QCOMPARE(pages->text(), QStringLiteral("1-2"));
    // Left, and typed into again: another step.
    pages->setFocus();
    QTest::keyClicks(pages, QStringLiteral(",3"));
    range->setFocus();
    pages->setFocus();
    pages->end(false);
    QTest::keyClicks(pages, QStringLiteral(",4"));
    dialog->undo();
    QCOMPARE(pages->text(), QStringLiteral("1-2,3"));
    dialog->undo();
    QCOMPARE(pages->text(), QStringLiteral("1-2"));
    dialog->undo();
    dialog->undo();
    QCOMPARE(dialog->range(), PrintDialog::Range::All);
    QVERIFY(!dialog->canUndo());
}

void TestPrintHistory::keysInAField()
{
    PrintDialog *dialog = open(true);
    pick(child<QComboBox>(dialog, "margins"), QStringLiteral("wide"));
    pick(child<QComboBox>(dialog, "pages"), int(PrintDialog::Range::Custom));
    auto *pages = child<QLineEdit>(dialog, "customPages");
    pages->setFocus();
    QTest::keyClicks(pages, QStringLiteral("12"));
    // The typing first...
    int presses = 0;
    while (!pages->text().isEmpty() && presses++ < 5)
        QTest::keyClick(pages, Qt::Key_Z, Qt::ControlModifier);
    QCOMPARE(pages->text(), QString());
    QCOMPARE(dialog->range(), PrintDialog::Range::Custom);
    // ... then the choices before it.
    QTest::keyClick(pages, Qt::Key_Z, Qt::ControlModifier);
    QCOMPARE(dialog->range(), PrintDialog::Range::All);
    QCOMPARE(dialog->pageSetup().margins, Margins::Wide);
    dialog->undo();
    QCOMPARE(dialog->pageSetup().margins, Margins::Normal);
}

void TestPrintHistory::undoOfACaption()
{
    PrintDialog *dialog = open(true);
    child<QTabWidget>(dialog, "PrintTabs")->setCurrentIndex(1);
    QVERIFY(settle(dialog));
    const QString table = dialog->items().constLast().id;
    dialog->selectItem(table);
    auto *caption = child<QLineEdit>(dialog, "itemCaption");
    auto *undo = child<QPushButton>(dialog, "undo");
    caption->setFocus();
    QTest::keyClicks(caption, QStringLiteral("All runs"));
    // Not a choice yet: Undo takes the typing back.
    QVERIFY(undo->isEnabled());
    undo->click();
    QCOMPARE(caption->text(), QString());
    QVERIFY(caption->hasFocus());
    QVERIFY(!undo->isEnabled());
    QTest::keyClicks(caption, QStringLiteral("All runs"));
    Q_EMIT caption->editingFinished();
    QCOMPARE(dialog->itemChoices(table).caption, std::optional<QString>(QStringLiteral("All runs")));
    // One now: with the focus in the field still, the field follows.
    QTest::keyClick(caption, Qt::Key_Z, Qt::ControlModifier);
    QCOMPARE(dialog->itemChoices(table).caption, std::nullopt);
    QCOMPARE(caption->text(), QString());
    QTest::keyClick(caption, Qt::Key_Z, Qt::ControlModifier | Qt::ShiftModifier);
    QCOMPARE(caption->text(), QStringLiteral("All runs"));
}

void TestPrintHistory::undoShowsWhatItChanged()
{
    PrintDialog *dialog = open(true);
    auto *tabs = child<QTabWidget>(dialog, "PrintTabs");
    tabs->setCurrentIndex(1);
    QVERIFY(settle(dialog));
    const QString picture = dialog->items().constFirst().id;
    const QString table = dialog->items().constLast().id;
    dialog->selectItem(table);
    const int page = dialog->items().constLast().page;
    QVERIFY(page > 0);
    pick(child<QComboBox>(dialog, "tableColumns"), int(ColumnWidths::Equal));
    // In the first tab, out of sight, on another page and another item.
    tabs->setCurrentIndex(0);
    auto *smallest = child<QComboBox>(dialog, "smallestTableSize");
    child<QToolButton>(dialog, "otherSizesButton")->setChecked(true);
    pick(smallest, 6.0);
    child<QToolButton>(dialog, "otherSizesButton")->setChecked(false);
    tabs->setCurrentIndex(1);
    dialog->selectItem(picture);
    QTRY_COMPARE(dialog->previewPage(), 0);
    tabs->setCurrentIndex(2);
    dialog->undo();
    QCOMPARE(tabs->currentIndex(), 0);
    QVERIFY(smallest->isVisible());
    QVERIFY(!smallest->visibleRegion().isEmpty());
    dialog->undo();
    QCOMPARE(tabs->currentIndex(), 1);
    QCOMPARE(dialog->selectedItem(), table);
    QTRY_COMPARE(dialog->previewPage(), page);
    // The same item, its page left: gone back to.
    dialog->selectItem(picture);
    dialog->redo();
    QCOMPARE(dialog->selectedItem(), table);
    QTRY_COMPARE(dialog->previewPage(), page);
}

// Choices changed as something is dragged are one step, made at its end.
void TestPrintHistory::aDragIsOneStep()
{
    PrintDialog *dialog = open();
    QVERIFY(settle(dialog));
    ItemChoices c = dialog->itemChoices(dialog->items().constFirst().id);
    c.width = FigureWidth::Percent;
    for (const int percent : {40, 45, 50}) {
        c.widthPercent = percent;
        dialog->setItemChoices(c, false);
        QVERIFY(!dialog->canUndo());
        QCOMPARE(dialog->itemChoices(c.id).widthPercent, percent);
    }
    dialog->endStep();
    QVERIFY(dialog->canUndo());
    dialog->undo();
    QVERIFY(dialog->itemChoices(c.id).isDefault());
    QVERIFY(!dialog->canUndo());
    dialog->redo();
    QCOMPARE(dialog->itemChoices(c.id).widthPercent, 50);
}

void TestPrintHistory::undoOfAChosenPrint()
{
    const PrintRecords records(path());
    PrintSettings s;
    s.paper = QStringLiteral("A4");
    s.columns = 2;
    const QDateTime day(QDate(2026, 12, 20), QTime(18, 40));
    const QString first = records.add(s, day);
    s.paper = QStringLiteral("A5");
    const QString last = records.add(s, day.addDays(1));
    PrintDialog *dialog = open();
    auto *list = child<QComboBox>(dialog, "printedBefore");
    pick(child<QComboBox>(dialog, "columns"), 1);
    const PrintSettings changed = dialog->settings();
    list->setCurrentIndex(1);
    QCOMPARE(dialog->startedFrom(), first);
    dialog->undo();
    QCOMPARE(dialog->settings(), changed);
    QCOMPARE(dialog->startedFrom(), last);
    QCOMPARE(list->currentIndex(), 0);
    dialog->redo();
    QCOMPARE(dialog->startedFrom(), first);
    QCOMPARE(list->currentIndex(), 1);
    // Its record deleted: the choices come back, none is chosen.
    list->setCurrentIndex(0);
    QVERIFY(records.remove(first));
    dialog->undo();
    QCOMPARE(dialog->settings().paper, QStringLiteral("A4"));
}

void TestPrintHistory::undoInPlainText()
{
    PrintDocument text;
    text.text = QStringLiteral("a\nb\n");
    text.info.name = QStringLiteral("lines.txt");
    PrintDialog dialog(text);
    const PrintSettings before = dialog.settings();
    pick(child<QComboBox>(&dialog, "fontSize"), 14);
    child<QAbstractButton>(&dialog, "lineNumbers")->click();
    dialog.undo();
    dialog.undo();
    QCOMPARE(dialog.settings(), before);
    QVERIFY(!dialog.canUndo() && dialog.canRedo());
    QVERIFY(!child<QAbstractButton>(&dialog, "justifyText"));
}

// ---------------------------------------------------------------------------

void TestPrintHistory::justifiedText()
{
    PrintDialog *dialog = open(true);
    auto *justify = child<QAbstractButton>(dialog, "justifyText");
    const auto options = [&] { return dynamic_cast<const MarkdownSource *>(&dialog->source())->options(); };
    // Off at first, and in what earlier versions kept.
    QVERIFY(!justify->isChecked());
    QVERIFY(!options().justifyText);
    QJsonObject older = PrintSettings().toJson();
    QJsonObject markdown = older.value(QStringLiteral("markdown")).toObject();
    markdown.remove(QStringLiteral("justifyText"));
    older.insert(QStringLiteral("markdown"), markdown);
    QVERIFY(!PrintSettings::fromJson(older)->justifyText);
    QVERIFY(settle(dialog));
    const QImage plain = dialog->previewWidget()->grab().toImage();
    justify->click();
    QVERIFY(options().justifyText);
    QVERIFY(settle(dialog));
    QVERIFY(dialog->previewWidget()->grab().toImage() != plain);
    QVERIFY(!child<QToolButton>(dialog, "justifyTextReset")->isHidden());
    // Remembered, with the print and for the next document.
    QVERIFY(dialog->writePdf(pdf()));
    QVERIFY(PrintRecords(path()).list().constFirst().settings.justifyText);
    QVERIFY(PrintSettings::lastUsed(true).justifyText);
    // Not for Markdown printed as its source.
    pick(child<QComboBox>(dialog, "markdownMode"), QStringLiteral("source"));
    QVERIFY(!justify->isVisible());
}

void TestPrintHistory::screenshots()
{
    const QString dir = qEnvironmentVariable("VN_SCREENSHOT_DIR");
    if (dir.isEmpty())
        QSKIP("VN_SCREENSHOT_DIR is not set");
    QVERIFY(QDir().mkpath(dir));
    const QDateTime day(QDate(2026, 12, 20), QTime(18, 40));
    const PrintRecords records(path());
    PrintSettings s;
    s.paper = QStringLiteral("Letter");
    records.add(s, day, nullptr, 1);
    s.justifyText = true;
    records.add(s, day.addDays(7), nullptr, 4);
    s.columns = 2;
    records.rename(records.add(s, day.addDays(8), nullptr, 2), QStringLiteral("For the course"));
    QVERIFY(writeSettingsFile(settingsFilePath(path(), 0), s));
    {
        QFile file(settingsFilePath(path(), 0));
        QVERIFY(file.open(QIODevice::ReadWrite));
        QVERIFY(file.setFileTime(day.addDays(-30), QFileDevice::FileModificationTime));
    }
    PrintDialog *dialog = open(true);
    QVERIFY(settle(dialog));
    QVERIFY(dialog->grab().save(dir + QStringLiteral("/1-window.png")));
    auto *list = child<QComboBox>(dialog, "printedBefore");
    list->showPopup();
    QTest::qWait(100);
    QVERIFY(list->view()->window()->grab().save(dir + QStringLiteral("/2-list.png")));
    list->hidePopup();
    pick(child<QComboBox>(dialog, "columns"), 1);
    pick(child<QComboBox>(dialog, "margins"), QStringLiteral("wide"));
    dialog->undo();
    auto *justify = child<QWidget>(dialog, "justifyText");
    for (QWidget *p = justify->parentWidget(); p; p = p->parentWidget()) {
        if (auto *scroll = qobject_cast<QScrollArea *>(p)) {
            scroll->ensureWidgetVisible(justify, 0, 120);
            break;
        }
    }
    QVERIFY(settle(dialog));
    QTest::qWait(100);
    QVERIFY(dialog->grab().save(dir + QStringLiteral("/3-undo-and-justified.png")));
    child<QTabWidget>(dialog, "PrintTabs")->setCurrentIndex(1);
    QTest::qWait(100);
    QVERIFY(dialog->grab().save(dir + QStringLiteral("/4-figures-tab.png")));
    child<QTabWidget>(dialog, "PrintTabs")->setCurrentIndex(0);
    withDialog(dialog, [&](QDialog *ask) {
        ask->grab().save(dir + QStringLiteral("/5-rename.png"));
        ask->reject();
    });
    child<QPushButton>(dialog, "renamePrint")->click();
    withDialog(dialog, [&](QDialog *ask) {
        ask->grab().save(dir + QStringLiteral("/6-delete.png"));
        clickIn(ask, QStringLiteral("Delete"));
    });
    child<QPushButton>(dialog, "deletePrint")->click();
    child<QPushButton>(dialog, "restoreDefaults")->click();
    for (QWidget *p = list->parentWidget(); p; p = p->parentWidget()) {
        if (auto *scroll = qobject_cast<QScrollArea *>(p)) {
            scroll->ensureWidgetVisible(list);
            break;
        }
    }
    QTest::qWait(100);
    QVERIFY(dialog->grab().save(dir + QStringLiteral("/7-after-delete.png")));
}

QTEST_MAIN(TestPrintHistory)
#include "test_print_history.moc"
