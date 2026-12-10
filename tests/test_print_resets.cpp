// The Print window's reset buttons: one on each row, shown only while the
// choice is not the app's default (the tooltip names the default), going back
// to it as a change by hand (so that the preview follows); room kept where a
// row has none, so that every control has one right edge; and Restore all
// defaults. Set VN_SCREENSHOT_DIR to also save the three tabs with some rows
// changed.
#include "PrefWidgets.h"
#include "Settings.h"
#include "Theme.h"
#include "print/MarkdownPrint.h"
#include "print/PrintDialog.h"
#include "print/PrintLayout.h"
#include "print/PrintSettings.h"

#include <QAbstractButton>
#include <QComboBox>
#include <QDir>
#include <QElapsedTimer>
#include <QHBoxLayout>
#include <QImage>
#include <QLabel>
#include <QPainter>
#include <QPushButton>
#include <QSignalSpy>
#include <QTabWidget>
#include <QTemporaryDir>
#include <QTest>
#include <QToolButton>

using namespace vn;
using namespace vn::print;

namespace {

template<typename T>
T *child(const QObject *parent, const char *name)
{
    return parent->findChild<T *>(QString::fromLatin1(name));
}

QToolButton *resetOf(const QObject *dialog, const char *control)
{
    return child<QToolButton>(dialog, (QByteArray(control) + "Reset").constData());
}

void pick(QComboBox *combo, const QVariant &data)
{
    const int index = combo->findData(data);
    QVERIFY2(index >= 0, qPrintable(combo->objectName()));
    combo->setCurrentIndex(index);
}

} // namespace

class TestPrintResets : public QObject
{
    Q_OBJECT

private Q_SLOTS:
    void initTestCase();
    void init();
    void cleanup();
    void builtInDefaultsAreWhatNothingRememberedGives();
    void listRowButton();
    void switchRowButton();
    void everyRowOfThePageAndCodeTabs();
    void otherSizesFollowTheBodyText();
    void roomForEveryRow();
    void figureAndTableRows();
    void restoreAllDefaults();
    void restoreAllDefaultsKeepsStartFrom();
    void screenshots();

private:
    PrintDialog *open(bool withPath = false, bool show = false);
    bool settle(PrintDialog *dialog);
    void changeSomeRows(PrintDialog *dialog);
    QTemporaryDir m_dir;
    int m_files = 0;
};

void TestPrintResets::initTestCase()
{
    QVERIFY(m_dir.isValid());
    Settings::instance().useFile(m_dir.filePath(QStringLiteral("settings.ini")));
    theme::apply(*qApp);
}

void TestPrintResets::init()
{
    for (const char *k : {key::printHeader, key::printFooter, key::printLineNumbers, key::printWrap, key::printFontSize,
                          key::printMargins, key::printOrientation, key::printMarkdownHeader, key::printMarkdown,
                          key::printColumns, key::printLinkAddresses, key::printTextSize, key::printPaper,
                          key::printMore})
        Settings::instance().reset(k);
}

void TestPrintResets::cleanup()
{
    QList<QPointer<QWidget>> windows;
    for (QWidget *w : QApplication::topLevelWidgets()) {
        if (qobject_cast<PrintDialog *>(w))
            windows.append(w);
    }
    qDeleteAll(windows);
}

PrintDialog *TestPrintResets::open(bool withPath, bool show)
{
    PrintDocument d;
    d.text = QStringLiteral("# Field notes\n\nSome text before the picture.\n\n![Profile.](profile.png)\n\n"
                            "| Run | Metric |\n|---|---|\n| a | 1 |\n| b | 2 |\n\nMore text.\n");
    d.markdown = true;
    d.info.name = QStringLiteral("notes.md");
    if (withPath) {
        const QString folder = m_dir.filePath(QStringLiteral("f%1").arg(++m_files));
        QDir().mkpath(folder);
        QImage image(200, 120, QImage::Format_RGB32);
        image.fill(Qt::darkCyan);
        image.save(QDir(folder).filePath(QStringLiteral("profile.png")));
        d.info.path = QDir(folder).filePath(QStringLiteral("notes.md"));
    }
    auto *dialog = new PrintDialog(d);
    if (show) {
        dialog->resize(1100, 760);
        dialog->show();
        QTest::qWaitForWindowExposed(dialog);
    }
    return dialog;
}

bool TestPrintResets::settle(PrintDialog *dialog)
{
    QElapsedTimer timer;
    timer.start();
    while (timer.elapsed() < 30000) {
        const auto *markdown = dynamic_cast<const MarkdownSource *>(&dialog->source());
        if (dialog->source().isComplete() && markdown && !markdown->isPending())
            return true;
        QTest::qWait(20);
    }
    return false;
}

// What the window starts from, with nothing remembered, is the same as
// the built-in defaults Restore all defaults and the reset buttons go back to.
void TestPrintResets::builtInDefaultsAreWhatNothingRememberedGives()
{
    QCOMPARE(PrintSettings::lastUsed(true), PrintSettings::builtInDefaults(true));
    QCOMPARE(PrintSettings::lastUsed(false), PrintSettings::builtInDefaults(false));
}

void TestPrintResets::listRowButton()
{
    PrintDialog *dialog = open();
    auto *margins = child<QComboBox>(dialog, "margins");
    QToolButton *reset = resetOf(dialog, "margins");
    QVERIFY(reset);
    // At the default (Normal): its room is kept, the button is not shown.
    QCOMPARE(margins->currentData().toString(), QStringLiteral("normal"));
    QVERIFY(reset->isHidden());
    QVERIFY(reset->sizePolicy().retainSizeWhenHidden());

    pick(margins, QStringLiteral("wide"));
    QVERIFY(!reset->isHidden());
    QCOMPARE(reset->toolTip(), QStringLiteral("Reset to default (Normal)"));
    QCOMPARE(dialog->pageSetup().margins, Margins::Wide);

    QSignalSpy changed(dialog, &PrintDialog::previewChanged);
    reset->click();
    QCOMPARE(margins->currentData().toString(), QStringLiteral("normal"));
    QVERIFY(reset->isHidden());
    // The preview follows, as for a change by hand.
    QCOMPARE(dialog->pageSetup().margins, Margins::Normal);
    QVERIFY(changed.wait(10000) || !changed.isEmpty());
}

void TestPrintResets::switchRowButton()
{
    PrintDialog *dialog = open();
    auto *wrapNarrow = child<QAbstractButton>(dialog, "wrapNarrow");
    QToolButton *reset = resetOf(dialog, "wrapNarrow");
    QVERIFY(reset);
    QVERIFY(wrapNarrow->isChecked());
    QVERIFY(reset->isHidden());
    wrapNarrow->click();
    QVERIFY(!reset->isHidden());
    QCOMPARE(reset->toolTip(), QStringLiteral("Reset to default (On)"));
    reset->click();
    QVERIFY(wrapNarrow->isChecked());
    QVERIFY(reset->isHidden());

    auto *shading = child<QAbstractButton>(dialog, "codeShading");
    shading->click();
    QCOMPARE(resetOf(dialog, "codeShading")->toolTip(), QStringLiteral("Reset to default (On)"));
    auto *numbers = child<QAbstractButton>(dialog, "numberFigures");
    numbers->click();
    QCOMPARE(resetOf(dialog, "numberFigures")->toolTip(), QStringLiteral("Reset to default (Off)"));
}

// Each choice of the Page and Text and the Code and More tabs: changed, its
// button shows and goes back to what the window started with (a fresh one:
// the defaults); then hides.
void TestPrintResets::everyRowOfThePageAndCodeTabs()
{
    PrintDialog *dialog = open();
    const QStringList combos = {"pages", "paper", "orientation", "margins", "header", "footer", "columns",
                                "linkAddresses", "captions", "bodySize", "smallestTableSize", "fontSize", "codeLines",
                                "codeColors", "wideEquations", "footnotes", "frontMatter", "taskBoxes", "markdownMode"};
    const QStringList switches = {"numberFigures", "mentionMoved", "wrapNarrow", "scaleSizes", "lineNumbers", "wrap",
                                  "codeLineNumbers", "codeShading", "numberEquations", "breakBeforeHeading",
                                  "breakAtRules", "avoidSingleLines"};
    for (const QString &name : combos) {
        auto *combo = child<QComboBox>(dialog, name.toLatin1().constData());
        QVERIFY2(combo, qPrintable(name));
        QToolButton *reset = resetOf(dialog, name.toLatin1().constData());
        QVERIFY2(reset, qPrintable(name));
        const QVariant start = combo->currentData();
        QVERIFY2(reset->isHidden(), qPrintable(name));
        // Another entry that can be chosen.
        int other = -1;
        for (int i = 0; i < combo->count() && other < 0; ++i) {
            if (i != combo->currentIndex() && (combo->model()->flags(combo->model()->index(i, 0)) & Qt::ItemIsEnabled))
                other = i;
        }
        QVERIFY2(other >= 0, qPrintable(name));
        combo->setCurrentIndex(other);
        QVERIFY2(!reset->isHidden(), qPrintable(name));
        QVERIFY2(reset->toolTip().startsWith(QStringLiteral("Reset to default (")), qPrintable(name));
        reset->click();
        QCOMPARE(combo->currentData(), start);
        QVERIFY2(reset->isHidden(), qPrintable(name));
    }
    for (const QString &name : switches) {
        auto *toggle = child<QAbstractButton>(dialog, name.toLatin1().constData());
        QVERIFY2(toggle, qPrintable(name));
        QToolButton *reset = resetOf(dialog, name.toLatin1().constData());
        QVERIFY2(reset, qPrintable(name));
        const bool start = toggle->isChecked();
        QVERIFY2(reset->isHidden(), qPrintable(name));
        toggle->setChecked(!start);
        QVERIFY2(!reset->isHidden(), qPrintable(name));
        reset->click();
        QCOMPARE(toggle->isChecked(), start);
        QVERIFY2(reset->isHidden(), qPrintable(name));
    }
    // Header: a document with a title starts with it.
    QCOMPARE(child<QComboBox>(dialog, "header")->currentData().toString(), QStringLiteral("documentTitle"));
}

// The Other sizes rows follow the body text while they are scaled; their
// default is that size.
void TestPrintResets::otherSizesFollowTheBodyText()
{
    PrintDialog *dialog = open();
    auto *scale = child<QAbstractButton>(dialog, "scaleSizes");
    auto *heading = child<QComboBox>(dialog, "heading1Size");
    QToolButton *reset = resetOf(dialog, "heading1Size");
    QVERIFY(reset);
    QVERIFY(reset->isHidden());
    scale->setChecked(false);
    QVERIFY(reset->isHidden()); // (Not changed yet.)
    const qreal scaled = heading->currentData().toReal();
    pick(heading, scaled == 32.0 ? 6.0 : 32.0);
    QVERIFY(!reset->isHidden());
    QVERIFY(reset->toolTip().startsWith(QStringLiteral("Reset to default (")));
    reset->click();
    QCOMPARE(heading->currentData().toReal(), scaled);
    QVERIFY(reset->isHidden());
}

// A row without a reset button keeps its room, as the rows with one: all the
// controls of a tab end at one edge.
void TestPrintResets::roomForEveryRow()
{
    PrintDialog *dialog = open(true, true);
    auto *tabs = child<QTabWidget>(dialog, "PrintTabs");
    for (int tab = 0; tab < tabs->count(); ++tab) {
        tabs->setCurrentIndex(tab);
        if (!settle(dialog))
            QFAIL("not laid out");
        QApplication::processEvents();
        int edge = -1;
        int rows = 0;
        for (QWidget *row : tabs->widget(tab)->findChildren<QWidget *>(QStringLiteral("PrefRow"))) {
            auto *layout = qobject_cast<QHBoxLayout *>(row->layout());
            if (!layout || !row->isVisibleTo(tabs->widget(tab)) || layout->count() < 3)
                continue;
            QWidget *last = layout->itemAt(layout->count() - 1)->widget();
            if (!last)
                continue; // (The Other sizes toggle: no control.)
            QVERIFY(qobject_cast<QToolButton *>(last));
            QCOMPARE(last->size(), QSize(26, 26));
            const int right = last->mapTo(dialog, QPoint(last->width(), 0)).x();
            if (edge < 0)
                edge = right;
            QCOMPARE(right, edge);
            ++rows;
        }
        QVERIFY(rows > 0);
    }
    // Start from and Page numbers have none: their room is there.
    tabs->setCurrentIndex(0);
    for (const char *name : {"startFrom", "customPages"}) {
        QWidget *control = dialog->findChild<QWidget *>(QString::fromLatin1(name));
        QVERIFY(control);
        auto *layout = qobject_cast<QHBoxLayout *>(control->parentWidget()->layout());
        QVERIFY(layout);
        QCOMPARE(layout->count(), 3);
    }
}

void TestPrintResets::figureAndTableRows()
{
    PrintDialog *dialog = open(true, true);
    dialog->findChild<QTabWidget *>(QStringLiteral("PrintTabs"))->setCurrentIndex(1);
    QVERIFY(settle(dialog));
    const QList<MarkdownSource::Item> items = dialog->items();
    QCOMPARE(items.size(), 2);
    using Kind = MarkdownSource::Item::Kind;
    QString figure, table;
    for (const MarkdownSource::Item &item : items)
        (item.kind == Kind::Table ? table : figure) = item.id;
    QVERIFY(!figure.isEmpty() && !table.isEmpty());

    // A picture: where, width, text around it, number.
    dialog->selectItem(figure);
    auto *where = child<QComboBox>(dialog, "itemWhere");
    QToolButton *whereReset = resetOf(dialog, "itemWhere");
    QVERIFY(whereReset->isHidden());
    pick(where, int(FigurePlace::Top));
    QVERIFY(!whereReset->isHidden());
    QCOMPARE(whereReset->toolTip(), QStringLiteral("Reset to default (Where it is in the text)"));
    // It belongs to the item: another item shows none.
    dialog->selectItem(table);
    QVERIFY(whereReset->isHidden());
    dialog->selectItem(figure);
    QVERIFY(!whereReset->isHidden());
    whereReset->click();
    QCOMPARE(dialog->itemChoices(figure).where, FigurePlace::InText);
    QCOMPARE(where->currentData().toInt(), int(FigurePlace::InText));
    QVERIFY(whereReset->isHidden());

    auto *width = child<QComboBox>(dialog, "itemWidth");
    pick(width, 25);
    QVERIFY(!resetOf(dialog, "itemWidth")->isHidden());
    resetOf(dialog, "itemWidth")->click();
    QCOMPARE(width->currentData().toInt(), 0);
    QVERIFY(dialog->itemChoices(figure).width == FigureWidth::Automatic);
    QVERIFY(resetOf(dialog, "itemWidth")->isHidden());

    auto *number = child<QComboBox>(dialog, "itemNumber");
    pick(number, 1);
    QVERIFY(!resetOf(dialog, "itemNumber")->isHidden());
    QVERIFY(resetOf(dialog, "itemNumber")->toolTip().startsWith(QStringLiteral("Reset to default (As set for all")));
    resetOf(dialog, "itemNumber")->click();
    QVERIFY(!dialog->itemChoices(figure).number);

    // A table: a switch, a list.
    dialog->selectItem(table);
    auto *grow = child<QAbstractButton>(dialog, "tableGrow");
    QVERIFY(resetOf(dialog, "tableGrow")->isHidden());
    grow->click();
    QVERIFY(!resetOf(dialog, "tableGrow")->isHidden());
    QCOMPARE(resetOf(dialog, "tableGrow")->toolTip(), QStringLiteral("Reset to default (On)"));
    resetOf(dialog, "tableGrow")->click();
    QVERIFY(grow->isChecked());
    QVERIFY(dialog->itemChoices(table).growIntoMargins);
    auto *fit = child<QComboBox>(dialog, "tableFit");
    pick(fit, int(TableFit::Shrink));
    QVERIFY(!resetOf(dialog, "tableFit")->isHidden());
    resetOf(dialog, "tableFit")->click();
    QCOMPARE(fit->currentData().toInt(), int(TableFit::Automatic));
    QVERIFY(dialog->itemChoices(table).isDefault());
}

void TestPrintResets::changeSomeRows(PrintDialog *dialog)
{
    pick(child<QComboBox>(dialog, "margins"), QStringLiteral("wide"));
    pick(child<QComboBox>(dialog, "orientation"), QStringLiteral("landscape"));
    pick(child<QComboBox>(dialog, "columns"), 2);
    pick(child<QComboBox>(dialog, "header"), QStringLiteral("date"));
    child<QAbstractButton>(dialog, "numberFigures")->click();
    child<QAbstractButton>(dialog, "codeShading")->click();
    pick(child<QComboBox>(dialog, "codeLines"), codeLinesId(CodeLines::Cut));
    pick(child<QComboBox>(dialog, "bodySize"), 12.0);
}

void TestPrintResets::restoreAllDefaults()
{
    PrintDialog *dialog = open(false, true);
    auto *button = child<QPushButton>(dialog, "restoreDefaults");
    QVERIFY(button);
    QCOMPARE(button->text(), QStringLiteral("Restore all defaults"));
    // Next to Save as PDF…, the same kind of button.
    auto *pdf = child<QPushButton>(dialog, "pdf");
    QCOMPARE(button->parentWidget(), pdf->parentWidget());
    QVERIFY(button->geometry().left() > pdf->geometry().right());
    QCOMPARE(button->height(), pdf->height());

    const PrintSettings start = dialog->settings();
    QVERIFY(settle(dialog));
    changeSomeRows(dialog);
    dialog->findChild<QTabWidget *>(QStringLiteral("PrintTabs"))->setCurrentIndex(1);
    QVERIFY(settle(dialog));
    const QString figure = dialog->items().constFirst().id;
    dialog->selectItem(figure);
    pick(child<QComboBox>(dialog, "itemWhere"), int(FigurePlace::Top));
    QVERIFY(dialog->settings() != start);
    QVERIFY(!resetOf(dialog, "margins")->isHidden());

    QSignalSpy changed(dialog, &PrintDialog::previewChanged);
    button->click();
    QVERIFY(changed.wait(10000) || !changed.isEmpty());
    QCOMPARE(dialog->settings(), start);
    QCOMPARE(dialog->pageSetup().margins, Margins::Normal);
    QVERIFY(dialog->itemChoices(figure).isDefault());
    QCOMPARE(child<QComboBox>(dialog, "itemWhere")->currentData().toInt(), int(FigurePlace::InText));
    // No reset button shows.
    for (QToolButton *reset : dialog->findChildren<QToolButton *>()) {
        if (reset->objectName().endsWith(QStringLiteral("Reset")))
            QVERIFY2(reset->isHidden(), qPrintable(reset->objectName()));
    }
}

// Start from names the settings the window started from, which what is
// changed is compared with: it stays as it was, so that the changes are
// asked about before printing.
void TestPrintResets::restoreAllDefaultsKeepsStartFrom()
{
    PrintDialog *dialog = open(true, false);
    auto *startFrom = child<QComboBox>(dialog, "startFrom");
    QVERIFY(startFrom);
    const int index = startFrom->currentIndex();
    const PrintSettings started = dialog->settings();
    changeSomeRows(dialog);
    child<QPushButton>(dialog, "restoreDefaults")->click();
    QCOMPARE(startFrom->currentIndex(), index);
    QCOMPARE(dialog->settings(), started);
}

void TestPrintResets::screenshots()
{
    const QString dir = qEnvironmentVariable("VN_SCREENSHOT_DIR");
    if (dir.isEmpty())
        QSKIP("VN_SCREENSHOT_DIR is not set");
    QDir().mkpath(dir);
    PrintDialog *dialog = open(true, true);
    auto *tabs = child<QTabWidget>(dialog, "PrintTabs");
    QVERIFY(settle(dialog));
    changeSomeRows(dialog);
    QVERIFY(dialog->grab().save(dir + QStringLiteral("/print-reset-page.png")));
    tabs->setCurrentIndex(1);
    QVERIFY(settle(dialog));
    dialog->selectItem(dialog->items().constFirst().id);
    pick(child<QComboBox>(dialog, "itemWhere"), int(FigurePlace::Top));
    pick(child<QComboBox>(dialog, "itemWidth"), 40);
    QApplication::processEvents();
    QVERIFY(dialog->grab().save(dir + QStringLiteral("/print-reset-figures.png")));
    tabs->setCurrentIndex(2);
    QApplication::processEvents();
    QVERIFY(dialog->grab().save(dir + QStringLiteral("/print-reset-code.png")));
}

QTEST_MAIN(TestPrintResets)
#include "test_print_resets.moc"
