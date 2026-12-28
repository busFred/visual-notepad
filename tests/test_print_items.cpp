// The Print window's Figures and Tables tab: the list of the document's
// figures and tables (its rows, icons, numbers, order), the preview going to
// the chosen one and outlining it, each one's own choices reaching the
// pages, captions kept in the print settings, and a picture's caption
// written back to the document as its description. Set VN_SCREENSHOT_DIR
// to also save the tab with a figure, a table and a diagram chosen, and the
// question about a caption.
#include "Settings.h"
#include "Theme.h"
#include "PrefWidgets.h"
#include "print/MarkdownPrint.h"
#include "layouts/PrintRecords.h"
#include "print/PrintDialog.h"
#include "print/PrintLayout.h"
#include "print/PrintSettings.h"
#include "ThreadCpuTime.h"

#include <QAbstractButton>
#include <QApplication>
#include <QCheckBox>
#include <QComboBox>
#include <QCryptographicHash>
#include <QDir>
#include <QElapsedTimer>
#include <QHeaderView>
#include <QImage>
#include <QLabel>
#include <QLineEdit>
#include <QMessageBox>
#include <QPainter>
#include <QPointer>
#include <QPushButton>
#include <QScrollBar>
#include <QTabWidget>
#include <QTemporaryDir>
#include <QTest>
#include <QTextCursor>
#include <QTextDocument>
#include <QToolButton>
#include <QFileInfo>
#include <QTimer>
#include <QTreeWidget>

using namespace vn;
using namespace vn::print;

namespace {

void makePicture(const QString &dir, const QString &name, int width, int height)
{
    QImage image(width, height, QImage::Format_RGB32);
    QPainter painter(&image);
    QLinearGradient gradient(0, 0, width, height);
    gradient.setColorAt(0, QColor(0x2f, 0x6f, 0xb8));
    gradient.setColorAt(1, QColor(0xe8, 0xa0, 0x3c));
    painter.fillRect(image.rect(), gradient);
    painter.end();
    QVERIFY(image.save(QDir(dir).filePath(name)));
}

QString paragraph(int n, int words = 60)
{
    QStringList list;
    for (int i = 0; i < words; ++i)
        list.append(i % 9 == 0 ? QStringLiteral("p%1w%2").arg(n).arg(i) : QStringLiteral("lorem"));
    return list.join(u' ');
}

QString paragraphs(int count, int words = 60)
{
    QString text;
    for (int i = 0; i < count; ++i)
        text += paragraph(i, words) + QStringLiteral("\n\n");
    return text;
}

QString table(int columns, int rows, const QString &first = QStringLiteral("Run"))
{
    QString text = QStringLiteral("| ") + first + QStringLiteral(" |");
    for (int c = 1; c < columns; ++c)
        text += QStringLiteral(" Metric %1 |").arg(c);
    text += QStringLiteral("\n|") + QStringLiteral("---|").repeated(columns) + u'\n';
    for (int r = 0; r < rows; ++r) {
        text += QStringLiteral("| Run %1 |").arg(r + 1);
        for (int c = 1; c < columns; ++c)
            text += QStringLiteral(" %1.%2 |").arg(r + 1).arg(c);
        text += u'\n';
    }
    return text;
}

// A Mermaid diagram with a title.
QString diagram(const QString &title)
{
    return QStringLiteral("```mermaid\n---\ntitle: %1\n---\nflowchart LR\n  Hut --> Ridge --> Summit\n```\n").arg(title);
}

// Answers each message box that comes up with `answer`, until it returns false.
void answerBoxes(QObject *context, std::function<bool(QMessageBox *)> answer)
{
    auto *timer = new QTimer(context);
    timer->setInterval(20);
    auto last = std::make_shared<QPointer<QMessageBox>>();
    QObject::connect(timer, &QTimer::timeout, timer, [timer, answer, last] {
        auto *box = qobject_cast<QMessageBox *>(QApplication::activeModalWidget());
        if (!box || box == *last || !box->isVisible())
            return;
        *last = box;
        if (!answer(box)) {
            timer->stop();
            timer->deleteLater();
        }
    });
    timer->start();
}

QAbstractButton *buttonNamed(QMessageBox *box, const QString &text)
{
    for (QAbstractButton *button : box->buttons()) {
        if (button->text() == text)
            return button;
    }
    return nullptr;
}

// How many pixels of `image` are (about) `color`.
int pixelsOf(const QImage &image, const QColor &color)
{
    int count = 0;
    for (int y = 0; y < image.height(); ++y) {
        for (int x = 0; x < image.width(); ++x) {
            const QColor c = image.pixelColor(x, y);
            if (qAbs(c.red() - color.red()) < 12 && qAbs(c.green() - color.green()) < 12 && qAbs(c.blue() - color.blue()) < 12)
                ++count;
        }
    }
    return count;
}

int opaquePixels(const QIcon &icon)
{
    const QImage image = icon.pixmap(16, 16).toImage();
    int count = 0;
    for (int y = 0; y < image.height(); ++y) {
        for (int x = 0; x < image.width(); ++x)
            count += qAlpha(image.pixel(x, y)) > 0;
    }
    return count;
}

template<typename T>
T *child(QObject *parent, const char *name)
{
    T *found = parent->findChild<T *>(QLatin1String(name));
    if (!found)
        qWarning("no %s", name);
    return found;
}

// A muted note of the Figures and Tables tab.
QLabel *note(QObject *parent, const char *name)
{
    for (QLabel *label : parent->findChildren<QLabel *>()) {
        if (label->property("printNote").toString() == QLatin1String(name)) {
            if (label->objectName() != QLatin1String("PrefMuted"))
                qWarning("%s is not muted", name);
            return label;
        }
    }
    qWarning("no %s", name);
    return nullptr;
}

// Selects the entry of `combo` labelled `text`.
bool choose(QComboBox *combo, const QString &text)
{
    const int index = combo->findText(text);
    if (index < 0)
        return false;
    combo->setCurrentIndex(index);
    return true;
}

} // namespace

class TestPrintItems : public QObject
{
    Q_OBJECT

private Q_SLOTS:
    void initTestCase();
    void cleanup();

    void listRows();
    void listShowsDocumentTextAsText();
    void selectionShowsAndOutlines();
    void sidewaysOutline();
    void pictureChoices();
    void alignmentWhileWrapping();
    void diagramChoices();
    void graphvizDiagramsHaveNoColours();
    void tableChoices();
    void captionKeptInSettings();
    void describePicture();
    void captionToFile();
    void captionToFileOfASecondPicture();
    void captionOnlyForPrinting();
    void captionDontAskAgain();
    void captionPictureGone();
    void captionWindowGone();
    void settingsChangedDetection();
    void captionKeepsSavedChoices();
    void selectionUsesItsOwnChoices();
    void manyItemChoicesAreFast();
    void screenshots();

private:
    // A folder of its own with the pictures, and the dialog for `text` as
    // notes.md there (Letter paper, the Figures and Tables tab shown).
    PrintDialog *open(const QString &text, QTextDocument *document = nullptr, bool show = true, bool readOnly = false);
    QString folder();
    // Waits until the pages are laid out and the diagrams drawn.
    bool settle(PrintDialog *dialog);
    QTemporaryDir m_dir;
    QString m_folder;
    int m_folders = 0;
};

void TestPrintItems::initTestCase()
{
    QVERIFY(m_dir.isValid());
    Settings::instance().useFile(m_dir.filePath(QStringLiteral("settings.ini")));
    theme::apply(*qApp);
}

void TestPrintItems::cleanup()
{
    QList<QPointer<PrintDialog>> dialogs;
    for (QWidget *widget : QApplication::topLevelWidgets()) {
        if (auto *dialog = qobject_cast<PrintDialog *>(widget))
            dialogs.append(dialog);
    }
    for (const QPointer<PrintDialog> &dialog : dialogs)
        delete dialog.data();
}

QString TestPrintItems::folder()
{
    m_folder = m_dir.filePath(QStringLiteral("f%1").arg(++m_folders));
    QDir().mkpath(m_folder);
    makePicture(m_folder, QStringLiteral("profile.png"), 240, 600);
    makePicture(m_folder, QStringLiteral("wide.png"), 1600, 800);
    makePicture(m_folder, QStringLiteral("small.png"), 300, 200);
    return m_folder;
}

PrintDialog *TestPrintItems::open(const QString &text, QTextDocument *document, bool show, bool readOnly)
{
    if (m_folder.isEmpty())
        folder();
    PrintDocument d;
    d.text = text;
    d.markdown = true;
    d.info.name = QStringLiteral("notes.md");
    d.info.path = QDir(m_folder).filePath(QStringLiteral("notes.md"));
    d.textDocument = document;
    d.readOnly = readOnly;
    auto *dialog = new PrintDialog(d);
    auto *paper = dialog->findChild<QComboBox *>(QStringLiteral("paper"));
    paper->setCurrentIndex(paper->findData(int(QPageSize::Letter)));
    if (show) {
        dialog->resize(1100, 760);
        dialog->show();
        if (!QTest::qWaitForWindowExposed(dialog))
            qWarning("not exposed");
    }
    dialog->findChild<QTabWidget *>(QStringLiteral("PrintTabs"))->setCurrentIndex(1);
    return dialog;
}

bool TestPrintItems::settle(PrintDialog *dialog)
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

// The rows: in the document's order, "Figure 1  profile.png" when numbered
// (else the kind), the page and how it is laid out in muted columns, a
// thumbnail (a grid for a table); no horizontal scroll bar.
void TestPrintItems::listRows()
{
    folder();
    const QString text = QStringLiteral("# Field notes\n\n![Elevation profile.](profile.png)\n\n") + paragraph(1, 30)
                         + QStringLiteral("\n\n") + table(3, 2, QStringLiteral("Results")) + QStringLiteral("\n")
                         + diagram(QStringLiteral("Route plan")) + QStringLiteral("\n![](small.png)\n");
    PrintDialog *dialog = open(text);
    QVERIFY(settle(dialog));
    QTest::qWait(50);
    auto *list = child<QTreeWidget>(dialog, "PrintItems");
    QVERIFY(list);
    QCOMPARE(list->columnCount(), 3);
    QCOMPARE(list->headerItem()->text(0), QStringLiteral("Item"));
    QCOMPARE(list->headerItem()->text(1), QStringLiteral("Page"));
    QCOMPARE(list->headerItem()->text(2), QStringLiteral("Layout"));
    QCOMPARE(list->horizontalScrollBarPolicy(), Qt::ScrollBarAlwaysOff);
    QVERIFY(list->width() <= 330);
    QCOMPARE(list->topLevelItemCount(), 4);
    QCOMPARE(list->topLevelItem(0)->text(0), QStringLiteral("Picture  profile.png"));
    QCOMPARE(list->topLevelItem(1)->text(0), QStringLiteral("Table  Results"));
    QCOMPARE(list->topLevelItem(2)->text(0), QStringLiteral("Diagram  Route plan"));
    QCOMPARE(list->topLevelItem(3)->text(0), QStringLiteral("Picture  small.png"));
    const QList<MarkdownSource::Item> items = dialog->items();
    for (int i = 0; i < 4; ++i) {
        QTreeWidgetItem *row = list->topLevelItem(i);
        QCOMPARE(row->text(1), QStringLiteral("p. %1").arg(items.at(i).page + 1));
        QCOMPARE(row->text(2), items.at(i).summary);
        QVERIFY(!row->text(2).isEmpty());
        QCOMPARE(row->foreground(1).color(), theme::color(theme::Role::mutedText));
        QCOMPARE(row->foreground(2).color(), theme::color(theme::Role::mutedText));
        // A thumbnail, or the table's grid.
        QVERIFY2(opaquePixels(row->icon(0)) > 20, qPrintable(row->text(0)));
    }
    // The picture's thumbnail is the picture (blue to orange), the table's a grey grid.
    const QImage picture = list->topLevelItem(0)->icon(0).pixmap(16, 16).toImage();
    QVERIFY(picture.pixelColor(picture.width() / 2, picture.height() / 4).blue() > 100);
    const QImage grid = list->topLevelItem(1)->icon(0).pixmap(16, 16).toImage();
    int coloured = 0;
    for (int y = 0; y < grid.height(); ++y) {
        for (int x = 0; x < grid.width(); ++x) {
            const QColor c = grid.pixelColor(x, y);
            coloured += c.alpha() > 0 && qAbs(c.red() - c.blue()) > 30;
        }
    }
    QCOMPARE(coloured, 0);
    // The Page and Layout columns are drawn muted (no darker than the muted
    // colour), the Item column in the text's colour.
    {
        const QImage shot = list->viewport()->grab().toImage();
        const qreal ratio = shot.devicePixelRatio();
        const QRect rowRect = list->visualItemRect(list->topLevelItem(2));
        const auto darkest = [&](int column) {
            const int left = list->header()->sectionViewportPosition(column);
            const QRect r(QPoint(qRound((left + 2) * ratio), qRound(rowRect.top() * ratio)),
                          QPoint(qRound((left + list->header()->sectionSize(column) - 2) * ratio), qRound(rowRect.bottom() * ratio)));
            int least = 255;
            for (int y = r.top(); y <= r.bottom(); ++y) {
                for (int x = r.left(); x <= r.right(); ++x)
                    least = qMin(least, qGray(shot.pixel(x, y)));
            }
            return least;
        };
        const int muted = qGray(theme::color(theme::Role::mutedText).rgb());
        QVERIFY2(darkest(1) >= muted - 12, qPrintable(QStringLiteral("%1 %2").arg(darkest(1)).arg(muted)));
        QVERIFY2(darkest(2) >= muted - 12, qPrintable(QStringLiteral("%1 %2").arg(darkest(2)).arg(muted)));
        QVERIFY(darkest(2) < 200); // (Something is drawn there.)
        QVERIFY(darkest(0) < muted - 20);
    }
    // Numbered: "Figure 1", "Table 1", the diagram "Figure 2".
    dialog->findChild<QAbstractButton *>(QStringLiteral("numberFigures"))->setChecked(true);
    QVERIFY(settle(dialog));
    QTRY_COMPARE(list->topLevelItem(0)->text(0), QStringLiteral("Figure 1  profile.png"));
    QCOMPARE(list->topLevelItem(1)->text(0), QStringLiteral("Table 1  Results"));
    QCOMPARE(list->topLevelItem(2)->text(0), QStringLiteral("Figure 2  Route plan"));
    QCOMPARE(list->topLevelItem(3)->text(0), QStringLiteral("Figure 3  small.png"));
    // The first is chosen to begin with.
    QCOMPARE(dialog->selectedItem(), dialog->items().constFirst().id);
    QCOMPARE(list->currentItem(), list->topLevelItem(0));
    // No figures or tables: a note says so.
    PrintDialog *empty = open(QStringLiteral("# Nothing\n\nText.\n"));
    QVERIFY(settle(empty));
    QTRY_VERIFY(note(empty, "noItems")->isVisible());
    QVERIFY(!child<QWidget>(empty, "captionSection")->isVisible());
    QCOMPARE(child<QTreeWidget>(empty, "PrintItems")->topLevelItemCount(), 0);
}

// A table's first header cell and a diagram's title are the document's
// text: their rows' tooltips show it as it is, not as HTML (an <img> in it
// would load the file). (In code in the cell: else it is a picture.)
void TestPrintItems::listShowsDocumentTextAsText()
{
    folder();
    const QString tag = QStringLiteral("<img src=\"tip.png\">");
    const QString text = QStringLiteral("# Field notes\n\n") + table(3, 2, u'`' + tag + u'`') + QStringLiteral("\n") + diagram(tag);
    PrintDialog *dialog = open(text);
    QVERIFY(settle(dialog));
    QTest::qWait(50);
    auto *list = child<QTreeWidget>(dialog, "PrintItems");
    QVERIFY(list);
    QCOMPARE(list->topLevelItemCount(), 2);
    // As a tooltip shows it: as HTML if it may be.
    const auto shown = [](const QString &tip) {
        QTextDocument document;
        if (Qt::mightBeRichText(tip))
            document.setHtml(tip);
        else
            document.setPlainText(tip);
        return document.toPlainText();
    };
    for (int i = 0; i < 2; ++i) {
        QTreeWidgetItem *row = list->topLevelItem(i);
        QVERIFY2(row->text(0).contains(tag), qPrintable(row->text(0)));
        QCOMPARE(shown(row->toolTip(0)), row->text(0));
        QVERIFY(!row->text(2).isEmpty());
        QCOMPARE(shown(row->toolTip(2)), row->text(2));
    }
}

// Choosing a row shows its page with the item outlined in the accent
// colour, in this tab only; the choice is kept by id when the pages are
// laid out again.
void TestPrintItems::selectionShowsAndOutlines()
{
    folder();
    const QString text = QStringLiteral("![First](small.png)\n\n") + paragraphs(16) + QStringLiteral("![Second](wide.png)\n\n")
                         + paragraph(99, 20) + QStringLiteral("\n");
    PrintDialog *dialog = open(text);
    QVERIFY(settle(dialog));
    const QList<MarkdownSource::Item> items = dialog->items();
    QCOMPARE(items.size(), 2);
    QCOMPARE(items[0].page, 0);
    QVERIFY(items[1].page > 0);
    auto *list = child<QTreeWidget>(dialog, "PrintItems");
    QCOMPARE(dialog->previewPage(), 0);
    list->setCurrentItem(list->topLevelItem(1));
    QCOMPARE(dialog->selectedItem(), items[1].id);
    QCOMPARE(dialog->previewPage(), items[1].page);
    const QRectF content = PageSetup{QPageSize(QPageSize::Letter)}.contentRect();
    QCOMPARE(dialog->itemOutline(), std::optional<QRectF>(items[1].rect.translated(content.topLeft())));
    const QColor accent = theme::color(theme::Role::switchOn);
    QTest::qWait(50);
    QVERIFY(pixelsOf(dialog->previewWidget()->grab().toImage(), accent) > 100);
    // Not in the other tabs.
    auto *tabs = dialog->findChild<QTabWidget *>(QStringLiteral("PrintTabs"));
    tabs->setCurrentIndex(0);
    QVERIFY(!dialog->itemOutline());
    QTest::qWait(50);
    QCOMPARE(pixelsOf(dialog->previewWidget()->grab().toImage(), accent), 0);
    tabs->setCurrentIndex(1);
    QVERIFY(dialog->itemOutline());
    // Another page shown: no outline there.
    dialog->findChild<QToolButton *>(QStringLiteral("previousPage"))->click();
    QVERIFY(!dialog->itemOutline());
    dialog->findChild<QToolButton *>(QStringLiteral("nextPage"))->click();
    QVERIFY(dialog->itemOutline());
    // Laid out again (other margins): still the same item, its page shown.
    auto *margins = dialog->findChild<QComboBox *>(QStringLiteral("margins"));
    margins->setCurrentIndex(margins->findData(QStringLiteral("narrow")));
    QVERIFY(settle(dialog));
    QCOMPARE(dialog->selectedItem(), items[1].id);
    QCOMPARE(list->currentItem(), list->topLevelItem(1));
    QCOMPARE(dialog->previewPage(), dialog->items()[1].page);
    QVERIFY(dialog->itemOutline());
    // The item moved by its own choice: the preview follows it.
    ItemChoices c = dialog->itemChoices(items[1].id);
    c.where = FigurePlace::OwnPage;
    dialog->setItemChoices(c);
    QVERIFY(settle(dialog));
    QCOMPARE(dialog->previewPage(), dialog->items()[1].page);
    QCOMPARE(dialog->items()[1].summary.left(8), QStringLiteral("own page"));
}

// On a sideways page of its own, the outline is on that page's content area.
void TestPrintItems::sidewaysOutline()
{
    folder();
    PrintDialog *dialog = open(QStringLiteral("# Wide\n\nBefore.\n\n") + table(9, 6) + QStringLiteral("\nAfter.\n"));
    QVERIFY(settle(dialog));
    ItemChoices c = dialog->itemChoices(dialog->items()[0].id);
    c.fit = TableFit::Sideways;
    dialog->setItemChoices(c);
    QVERIFY(settle(dialog));
    const MarkdownSource::Item item = dialog->items()[0];
    QVERIFY(item.sideways);
    QCOMPARE(dialog->previewPage(), item.page);
    const std::optional<QMarginsF> margins = dialog->source().sidewaysMargins(item.page);
    QVERIFY(margins);
    QCOMPARE(dialog->itemOutline(), std::optional<QRectF>(item.rect.translated(margins->left(), margins->top())));
    QTest::qWait(50);
    QVERIFY(pixelsOf(dialog->previewWidget()->grab().toImage(), theme::color(theme::Role::switchOn)) > 100);
}

// A picture's choices: each one is the item's own, and changes the pages.
void TestPrintItems::pictureChoices()
{
    folder();
    PrintDialog *dialog = open(QStringLiteral("![Profile](profile.png)\n\n") + paragraphs(3)
                               + QStringLiteral("![Wide](wide.png)\n\n") + paragraphs(2));
    QVERIFY(settle(dialog));
    const QString id = dialog->items()[1].id;
    dialog->selectItem(id);
    QVERIFY(child<QWidget>(dialog, "placeSection")->isVisible());
    QVERIFY(!child<QWidget>(dialog, "diagramSection")->isVisible());
    QVERIFY(!child<QWidget>(dialog, "fitSection")->isVisible());
    QCOMPARE(note(dialog, "captionNote")->text(),
             QStringLiteral("Fetched automatically from the picture's description in the Markdown."));
    auto *caption = child<QLineEdit>(dialog, "itemCaption");
    QCOMPARE(caption->text(), QStringLiteral("Wide"));
    QCOMPARE(caption->placeholderText(), QStringLiteral("Wide"));
    auto *width = child<QComboBox>(dialog, "itemWidth");
    auto *where = child<QComboBox>(dialog, "itemWhere");
    auto *number = child<QComboBox>(dialog, "itemNumber");
    auto *align = child<QComboBox>(dialog, "itemAlign");
    // Width.
    QCOMPARE(width->currentIndex(), 0);
    QCOMPARE(width->currentText(), QStringLiteral("Automatic (full line)"));
    QStringList widths;
    for (int i = 0; i < width->count(); ++i)
        widths.append(width->itemText(i));
    QCOMPARE(widths.mid(1), QStringList({QStringLiteral("25% of the line"), QStringLiteral("30% of the line"),
                                         QStringLiteral("40% of the line"), QStringLiteral("50% of the line"),
                                         QStringLiteral("75% of the line"), QStringLiteral("Full line")}));
    QVERIFY(choose(width, QStringLiteral("40% of the line")));
    QCOMPARE(dialog->itemChoices(id).width, FigureWidth::Percent);
    QCOMPARE(dialog->itemChoices(id).widthPercent, 40);
    QVERIFY(settle(dialog));
    QCOMPARE(dialog->items()[1].widthPercent, 40);
    QVERIFY(dialog->items()[1].summary.endsWith(QStringLiteral("40%")));
    // The list says so too.
    QCOMPARE(child<QTreeWidget>(dialog, "PrintItems")->topLevelItem(1)->text(2), dialog->items()[1].summary);
    QVERIFY(choose(width, QStringLiteral("Full line")));
    QCOMPARE(dialog->itemChoices(id).width, FigureWidth::Full);
    // Where.
    QVERIFY(choose(where, QStringLiteral("Top of the page")));
    QCOMPARE(dialog->itemChoices(id).where, FigurePlace::Top);
    QVERIFY(settle(dialog));
    QVERIFY(dialog->items()[1].summary.startsWith(QStringLiteral("top")));
    QVERIFY(choose(where, QStringLiteral("Bottom of the page")));
    QCOMPARE(dialog->itemChoices(id).where, FigurePlace::Bottom);
    QVERIFY(choose(where, QStringLiteral("On its own page")));
    QCOMPARE(dialog->itemChoices(id).where, FigurePlace::OwnPage);
    QVERIFY(choose(where, QStringLiteral("Where it is in the text")));
    QCOMPARE(dialog->itemChoices(id).where, FigurePlace::InText);
    // Alignment: a picture is on the left by itself (Automatic).
    QVERIFY(settle(dialog));
    QCOMPARE(align->currentText(), QStringLiteral("Left"));
    QVERIFY(choose(align, QStringLiteral("Centre")));
    QCOMPARE(dialog->itemChoices(id).align, ItemAlign::Centre);
    QVERIFY(settle(dialog));
    QCOMPARE(dialog->items()[1].align, ItemAlign::Centre);
    QVERIFY(choose(align, QStringLiteral("Right")));
    QCOMPARE(dialog->itemChoices(id).align, ItemAlign::Right);
    QVERIFY(choose(align, QStringLiteral("Left")));
    QCOMPARE(dialog->itemChoices(id).align, ItemAlign::Automatic);
    // Number: as for all (off here), on, off.
    QCOMPARE(number->itemText(0), QStringLiteral("As set for all (off)"));
    QVERIFY(choose(number, QStringLiteral("On")));
    QCOMPARE(dialog->itemChoices(id).number, std::optional<bool>(true));
    QVERIFY(settle(dialog));
    QCOMPARE(dialog->items()[1].number, 1);
    QCOMPARE(child<QTreeWidget>(dialog, "PrintItems")->topLevelItem(1)->text(0), QStringLiteral("Figure 1  wide.png"));
    dialog->findChild<QAbstractButton *>(QStringLiteral("numberFigures"))->setChecked(true);
    QVERIFY(settle(dialog));
    QCOMPARE(number->itemText(0), QStringLiteral("As set for all (on)"));
    QVERIFY(choose(number, QStringLiteral("Off")));
    QCOMPARE(dialog->itemChoices(id).number, std::optional<bool>(false));
    QVERIFY(settle(dialog));
    QCOMPARE(dialog->items()[1].number, 0);
    QCOMPARE(dialog->items()[0].number, 1);
    QVERIFY(choose(number, QStringLiteral("As set for all (on)")));
    QCOMPARE(dialog->itemChoices(id).number, std::nullopt);
    // Kept with the settings.
    QCOMPARE(dialog->settings().itemChoices().size(), 1);
    QCOMPARE(dialog->settings().itemChoices().constFirst().width, FigureWidth::Full);
}

// A narrow picture has the text beside it (as set for all): the list shows
// the side; the alignment follows it, greyed with a note.
void TestPrintItems::alignmentWhileWrapping()
{
    folder();
    PrintDialog *dialog = open(QStringLiteral("![Profile](profile.png)\n\n") + paragraphs(4));
    QVERIFY(settle(dialog));
    const QString id = dialog->items()[0].id;
    QCOMPARE(dialog->selectedItem(), id);
    auto *around = child<QComboBox>(dialog, "itemAround");
    auto *align = child<QComboBox>(dialog, "itemAlign");
    QLabel *alignNote = note(dialog, "alignNote");
    QCOMPARE(dialog->items()[0].around, TextAround::WrapRight);
    QCOMPARE(around->currentText(), QStringLiteral("Wrap, picture on the right"));
    QCOMPARE(dialog->itemChoices(id).around, TextAround::Automatic);
    QVERIFY(!align->isEnabled());
    QCOMPARE(align->currentText(), QStringLiteral("Right"));
    QVERIFY(alignNote->isVisible());
    // Not wrapped: the alignment is its own again.
    QVERIFY(choose(around, QStringLiteral("No wrapping")));
    QCOMPARE(dialog->itemChoices(id).around, TextAround::None);
    QVERIFY(settle(dialog));
    QCOMPARE(dialog->items()[0].around, TextAround::None);
    QVERIFY(align->isEnabled());
    QVERIFY(!alignNote->isVisible());
    QCOMPARE(align->currentText(), QStringLiteral("Left"));
    // On the left.
    QVERIFY(choose(around, QStringLiteral("Wrap, picture on the left")));
    QCOMPARE(dialog->itemChoices(id).around, TextAround::WrapLeft);
    QVERIFY(settle(dialog));
    QCOMPARE(dialog->items()[0].around, TextAround::WrapLeft);
    QVERIFY(dialog->items()[0].summary.startsWith(QStringLiteral("wrap left")));
    QVERIFY(!align->isEnabled());
    QCOMPARE(align->currentText(), QStringLiteral("Left"));
    // Back to what it had by itself: as set for all again (nothing of its own).
    QVERIFY(choose(around, QStringLiteral("Wrap, picture on the right")));
    QCOMPARE(dialog->itemChoices(id).around, TextAround::Automatic);
    QVERIFY(dialog->settings().itemChoices().isEmpty());
    // Wrap text around narrow pictures off: it is not wrapped by itself, so
    // "Wrap, picture on the right" is its own choice.
    dialog->findChild<QAbstractButton *>(QStringLiteral("wrapNarrow"))->setChecked(false);
    QVERIFY(settle(dialog));
    QCOMPARE(around->currentText(), QStringLiteral("No wrapping"));
    QVERIFY(choose(around, QStringLiteral("Wrap, picture on the right")));
    QCOMPARE(dialog->itemChoices(id).around, TextAround::WrapRight);
    QVERIFY(settle(dialog));
    QCOMPARE(dialog->items()[0].around, TextAround::WrapRight);
    // Not in the text: no text around it to choose.
    QVERIFY(choose(child<QComboBox>(dialog, "itemWhere"), QStringLiteral("Top of the page")));
    QVERIFY(settle(dialog));
    QVERIFY(!around->isEnabled());
}

// A diagram: the figure's choices, its caption from its title, and its colours.
void TestPrintItems::diagramChoices()
{
    folder();
    PrintDialog *dialog = open(QStringLiteral("# Plan\n\n") + diagram(QStringLiteral("Route plan")) + QStringLiteral("\nText.\n"));
    QVERIFY(settle(dialog));
    const MarkdownSource::Item item = dialog->items()[0];
    QCOMPARE(item.kind, MarkdownSource::Item::Kind::Diagram);
    QVERIFY(item.themed);
    QCOMPARE(dialog->selectedItem(), item.id);
    QVERIFY(child<QWidget>(dialog, "placeSection")->isVisible());
    QVERIFY(child<QWidget>(dialog, "diagramSection")->isVisible());
    QVERIFY(!child<QWidget>(dialog, "fitSection")->isVisible());
    QCOMPARE(note(dialog, "captionNote")->text(),
             QStringLiteral("Fetched automatically from the diagram's title in the Markdown."));
    QCOMPARE(child<QLineEdit>(dialog, "itemCaption")->text(), QStringLiteral("Route plan"));
    // Centred by itself.
    QCOMPARE(child<QComboBox>(dialog, "itemAlign")->currentText(), QStringLiteral("Centre"));
    auto *colours = child<QComboBox>(dialog, "itemColours");
    QCOMPARE(colours->count(), 2);
    QCOMPARE(colours->currentText(), QStringLiteral("Light, for paper"));
    const auto *before = dynamic_cast<const MarkdownSource *>(&dialog->source());
    const int rendered = before->renderCount();
    QVERIFY(choose(colours, QStringLiteral("As in the Visual view")));
    QCOMPARE(dialog->itemChoices(item.id).colours, DiagramColours::Visual);
    QVERIFY(settle(dialog));
    const auto *markdown = dynamic_cast<const MarkdownSource *>(&dialog->source());
    QCOMPARE(markdown->choicesFor(0).colours, DiagramColours::Visual);
    QVERIFY(markdown->renderCount() > rendered); // (Drawn again.)
    QVERIFY(choose(colours, QStringLiteral("Light, for paper")));
    QVERIFY(dialog->settings().itemChoices().isEmpty());
}

// A Graphviz diagram is a figure too, but has no theme to choose colours of.
void TestPrintItems::graphvizDiagramsHaveNoColours()
{
    folder();
    PrintDialog *dialog = open(QStringLiteral("# Plan\n\n```dot\ndigraph { Hut -> Ridge }\n```\n\nText.\n"));
    QVERIFY(settle(dialog));
    const MarkdownSource::Item item = dialog->items()[0];
    QCOMPARE(item.kind, MarkdownSource::Item::Kind::Diagram);
    QVERIFY(!item.themed);
    QCOMPARE(dialog->selectedItem(), item.id);
    QVERIFY(child<QWidget>(dialog, "placeSection")->isVisible());
    QVERIFY(!child<QWidget>(dialog, "diagramSection")->isVisible());
}

// A table's choices: how it fits, the margins, its smallest text, where it
// sits, its columns' widths, its header on each page.
void TestPrintItems::tableChoices()
{
    folder();
    PrintDialog *dialog = open(QStringLiteral("# Results\n\nBefore.\n\n") + table(16, 30) + QStringLiteral("\nAfter.\n"));
    QVERIFY(settle(dialog));
    const QString id = dialog->items()[0].id;
    QCOMPARE(dialog->selectedItem(), id);
    QVERIFY(!child<QWidget>(dialog, "placeSection")->isVisible());
    QVERIFY(child<QWidget>(dialog, "fitSection")->isVisible());
    QVERIFY(child<QWidget>(dialog, "tableLayoutSection")->isVisible());
    QCOMPARE(note(dialog, "captionNote")->text(),
             QStringLiteral("Markdown has no table captions: this one is only for printing."));
    QCOMPARE(child<QLineEdit>(dialog, "itemCaption")->text(), QString());
    auto *fit = child<QComboBox>(dialog, "tableFit");
    auto *grow = child<QAbstractButton>(dialog, "tableGrow");
    auto *limit = child<QComboBox>(dialog, "tableLimit");
    auto *smallest = child<QComboBox>(dialog, "tableSmallest");
    auto *align = child<QComboBox>(dialog, "tableAlign");
    auto *columns = child<QComboBox>(dialog, "tableColumns");
    auto *repeat = child<QAbstractButton>(dialog, "tableRepeatHeader");
    // Wider than the line: into the margins, centred on the page by itself.
    const MarkdownSource::Item first = dialog->items()[0];
    QVERIFY2(first.summary.contains(QStringLiteral("margins")), qPrintable(first.summary));
    QCOMPARE(align->currentText(), QStringLiteral("Centre on the page"));
    QCOMPARE(smallest->itemText(0), QStringLiteral("7 pt (document setting)"));
    QCOMPARE(limit->currentText(), QStringLiteral("1 cm from the edge"));
    QVERIFY(grow->isChecked());
    QVERIFY(repeat->isChecked());
    // How.
    QVERIFY(choose(fit, QStringLiteral("Own sideways page")));
    QCOMPARE(dialog->itemChoices(id).fit, TableFit::Sideways);
    QVERIFY(settle(dialog));
    QVERIFY(dialog->items()[0].sideways);
    QVERIFY(choose(fit, QStringLiteral("Split columns over pages")));
    QCOMPARE(dialog->itemChoices(id).fit, TableFit::Split);
    QVERIFY(settle(dialog));
    QVERIFY(dialog->items()[0].summary.startsWith(QStringLiteral("split")));
    QVERIFY(choose(fit, QStringLiteral("Shrink to fit")));
    QCOMPARE(dialog->itemChoices(id).fit, TableFit::Shrink);
    QVERIFY(choose(fit, QStringLiteral("Automatic")));
    QCOMPARE(dialog->itemChoices(id).fit, TableFit::Automatic);
    // Up to 2 cm from the edge: less room in the margins than up to 1 cm,
    // too little at its smallest text: sideways.
    QVERIFY(settle(dialog));
    QCOMPARE(dialog->items()[0].summary, first.summary);
    QVERIFY(!dialog->items()[0].sideways);
    QVERIFY(choose(limit, QStringLiteral("2 cm from the edge")));
    QCOMPARE(dialog->itemChoices(id).marginLimit, 20.0);
    QVERIFY(settle(dialog));
    QVERIFY(dialog->items()[0].sideways);
    QVERIFY(choose(limit, QStringLiteral("1 cm from the edge")));
    QCOMPARE(dialog->itemChoices(id).marginLimit, 10.0);
    // Smallest text 9 pt: too large for the margins, so sideways too.
    QVERIFY(choose(smallest, QStringLiteral("9 pt")));
    QCOMPARE(dialog->itemChoices(id).smallestText, 9.0);
    QVERIFY(settle(dialog));
    QVERIFY(dialog->items()[0].sideways);
    QVERIFY(choose(smallest, QStringLiteral("7 pt (document setting)")));
    QCOMPARE(dialog->itemChoices(id).smallestText, 0.0);
    QVERIFY(settle(dialog));
    QCOMPARE(dialog->items()[0].summary, first.summary);
    // Not into the margins (and no limit to choose).
    grow->setChecked(false);
    QCOMPARE(dialog->itemChoices(id).growIntoMargins, false);
    QVERIFY(settle(dialog));
    QVERIFY(!limit->isEnabled());
    QVERIFY(!dialog->items()[0].summary.contains(QStringLiteral("margins")));
    grow->setChecked(true);
    QVERIFY(limit->isEnabled());
    // Left, as in the text.
    QVERIFY(choose(align, QStringLiteral("Left, as in the text")));
    QCOMPARE(dialog->itemChoices(id).align, ItemAlign::Left);
    QVERIFY(settle(dialog));
    QCOMPARE(dialog->items()[0].align, ItemAlign::Left);
    QVERIFY(choose(align, QStringLiteral("Centre on the page")));
    QCOMPARE(dialog->itemChoices(id).align, ItemAlign::Automatic);
    // Equal columns, no repeated header.
    QVERIFY(choose(columns, QStringLiteral("Equal")));
    QCOMPARE(dialog->itemChoices(id).columnWidths, ColumnWidths::Equal);
    repeat->setChecked(false);
    QCOMPARE(dialog->itemChoices(id).repeatHeader, false);
    QVERIFY(settle(dialog));
    const auto *markdown = dynamic_cast<const MarkdownSource *>(&dialog->source());
    QCOMPARE(markdown->choicesFor(0).columnWidths, ColumnWidths::Equal);
    QCOMPARE(markdown->choicesFor(0).repeatHeader, false);
}

// A table's caption (Markdown has none) is the item's own, kept with the
// print and shown again from it.
void TestPrintItems::captionKeptInSettings()
{
    folder();
    const QString text = QStringLiteral("# Results\n\n") + table(3, 3) + QStringLiteral("\nAfter.\n");
    PrintDialog *dialog = open(text);
    QVERIFY(settle(dialog));
    const QString id = dialog->items()[0].id;
    auto *caption = child<QLineEdit>(dialog, "itemCaption");
    int asked = 0;
    answerBoxes(dialog, [&](QMessageBox *box) {
        ++asked;
        box->reject();
        return true;
    });
    caption->setText(QStringLiteral("All runs."));
    Q_EMIT caption->editingFinished();
    QCOMPARE(dialog->itemChoices(id).caption, std::optional<QString>(QStringLiteral("All runs.")));
    QVERIFY(settle(dialog));
    QCOMPARE(dialog->items()[0].caption, QStringLiteral("All runs."));
    QCOMPARE(asked, 0); // (Not asked about the file: a table's.)
    QVERIFY(dialog->writePdf(QDir(m_folder).filePath(QStringLiteral("out.pdf"))));
    QCOMPARE(asked, 0);
    const QList<PrintRecord> records = PrintRecords(QDir(m_folder).filePath(QStringLiteral("notes.md"))).list();
    QCOMPARE(records.size(), 1);
    const QString saved = records.constFirst().file;
    const PrintSettings read = records.constFirst().settings;
    QCOMPARE(read.itemChoices().size(), 1);
    QCOMPARE(read.itemChoices().constFirst().caption, std::optional<QString>(QStringLiteral("All runs.")));
    delete dialog;
    // Opened again: it starts from that print.
    dialog = open(text);
    QVERIFY(settle(dialog));
    QCOMPARE(dialog->startedFrom(), saved);
    QCOMPARE(child<QLineEdit>(dialog, "itemCaption")->text(), QStringLiteral("All runs."));
    QCOMPARE(dialog->items()[0].caption, QStringLiteral("All runs."));
    // Cleared: none again (and nothing of its own).
    caption = child<QLineEdit>(dialog, "itemCaption");
    caption->clear();
    Q_EMIT caption->editingFinished();
    QCOMPARE(dialog->itemChoices(id).caption, std::nullopt);
}

// The description written into the Markdown: only it changes, escaped so
// that it reads as typed; references and HTML pictures too.
void TestPrintItems::describePicture()
{
    const auto apply = [](const QString &block, const QString &caption) {
        const std::optional<MarkdownSource::Replacement> r = MarkdownSource::describePicture(block, caption);
        if (!r)
            return QStringLiteral("<none>");
        QString out = block;
        return out.replace(r->from, r->to - r->from, r->text);
    };
    QCOMPARE(apply(QStringLiteral("![old](p.png)"), QStringLiteral("New")), QStringLiteral("![New](p.png)"));
    QCOMPARE(apply(QStringLiteral("![old *alt*](p.png \"Title\" ){width=50%}"), QStringLiteral("New")),
             QStringLiteral("![New](p.png \"Title\" ){width=50%}"));
    QCOMPARE(apply(QStringLiteral("[![old](p.png)](https://x.org)"), QStringLiteral("New")),
             QStringLiteral("[![New](p.png)](https://x.org)"));
    QCOMPARE(apply(QStringLiteral("![a [nested] b](p.png)"), QStringLiteral("New")), QStringLiteral("![New](p.png)"));
    QCOMPARE(apply(QStringLiteral("![a \\] b](p.png)"), QStringLiteral("New")), QStringLiteral("![New](p.png)"));
    QCOMPARE(apply(QStringLiteral("![a `]` b](p.png)"), QStringLiteral("New")), QStringLiteral("![New](p.png)"));
    QCOMPARE(apply(QStringLiteral("\\![not](x) ![old](p.png)"), QStringLiteral("New")),
             QStringLiteral("\\![not](x) ![New](p.png)"));
    // References: the label stays.
    const QString definition = QStringLiteral("\n\n[pic]: p.png");
    QCOMPARE(apply(QStringLiteral("![old][pic]") + definition, QStringLiteral("New")), QStringLiteral("![New][pic]") + definition);
    QCOMPARE(apply(QStringLiteral("![pic][]") + definition, QStringLiteral("New")), QStringLiteral("![New][pic]") + definition);
    QCOMPARE(apply(QStringLiteral("![pic]") + definition, QStringLiteral("New")), QStringLiteral("![New][pic]") + definition);
    // HTML.
    QCOMPARE(apply(QStringLiteral("<img src=\"p.png\" alt=\"old\" width=\"40\">"), QStringLiteral("A & \"B\"")),
             QStringLiteral("<img src=\"p.png\" alt=\"A &amp; &quot;B&quot;\" width=\"40\">"));
    QCOMPARE(apply(QStringLiteral("<img src=\"p.png\">"), QStringLiteral("New")),
             QStringLiteral("<img alt=\"New\" src=\"p.png\">"));
    QCOMPARE(apply(QStringLiteral("No picture here."), QStringLiteral("New")), QStringLiteral("<none>"));
    // An HTML picture is read as HTML: Markdown in an attribute is not a
    // picture, and a quoted value may hold ">".
    QCOMPARE(apply(QStringLiteral("<img title=\"![sample](x)\" src=\"p.png\" alt=\"old\">"), QStringLiteral("New")),
             QStringLiteral("<img title=\"![sample](x)\" src=\"p.png\" alt=\"New\">"));
    QCOMPARE(apply(QStringLiteral("<img src=\"p.png\" alt=\"a>b\" width=\"40\">"), QStringLiteral("New")),
             QStringLiteral("<img src=\"p.png\" alt=\"New\" width=\"40\">"));
    QCOMPARE(apply(QStringLiteral("<img title=\"a>b\" src=\"p.png\" alt='old'>"), QStringLiteral("New")),
             QStringLiteral("<img title=\"a>b\" src=\"p.png\" alt=\"New\">"));
    QCOMPARE(apply(QStringLiteral("<img title=\"a>b\" src=\"p.png\">"), QStringLiteral("New")),
             QStringLiteral("<img alt=\"New\" title=\"a>b\" src=\"p.png\">"));
    // An alt with no value is the description too: it gets the value.
    QCOMPARE(apply(QStringLiteral("<img alt src=\"p.png\">"), QStringLiteral("New")),
             QStringLiteral("<img alt=\"New\" src=\"p.png\">"));
    QCOMPARE(apply(QStringLiteral("<img src=p.png ALT>"), QStringLiteral("New")), QStringLiteral("<img src=p.png alt=\"New\">"));
    // Only what the parser reads as a picture: not one in code.
    QCOMPARE(apply(QStringLiteral("`![old](p.png)`"), QStringLiteral("New")), QStringLiteral("<none>"));
    // Escaped: read back, the description is what was typed.
    QCOMPARE(apply(QStringLiteral("![old](p.png)"), QStringLiteral("A [b] \\ *c* _d_")),
             QStringLiteral("![A \\[b\\] \\\\ \\*c\\* \\_d\\_](p.png)"));
    QCOMPARE(apply(QStringLiteral("![old](p.png)"), QStringLiteral("Tom & Jerry!")), QStringLiteral("![Tom & Jerry!](p.png)"));
    const QStringList captions = {QStringLiteral("A [b] c"),       QStringLiteral("back\\slash \\[x"),
                                  QStringLiteral("star *x* _y_"),  QStringLiteral("`code` here"),
                                  QStringLiteral("$x^2$ and $y$"), QStringLiteral("<b>tag</b> <http://x.org>"),
                                  QStringLiteral("&amp; &#35; &"), QStringLiteral("~~struck~~"),
                                  QStringLiteral("a]b[c"),         QStringLiteral("![inner](q.png)"),
                                  QStringLiteral("[^1] note"),     QStringLiteral("Tom & Jerry!")};
    for (const QString &caption : captions) {
        for (const QString &block : {QStringLiteral("![old](p.png)"), QStringLiteral("![old][pic]\n\n[pic]: p.png"),
                                     QStringLiteral("<img src=\"p.png\" alt=\"old\">")}) {
            QString text = apply(block, caption);
            MarkdownSource source(text, MarkdownSource::Options());
            source.paginate(QSizeF(468, 648));
            QVERIFY2(!source.items().isEmpty(), qPrintable(text));
            QCOMPARE(source.items().constFirst().documentCaption, caption);
        }
    }
}

namespace {

// An open document as the editor holds it, nothing to undo yet.
void setText(QTextDocument &document, const QString &text)
{
    document.setPlainText(text);
    document.clearUndoRedoStacks();
    document.setModified(false);
}

} // namespace

// Save to File: the picture's description in the open document is the
// caption (one edit to undo, the document modified, nothing written to
// disk), the printed caption is the document's, and the item keeps its
// other choices.
void TestPrintItems::captionToFile()
{
    folder();
    const QString text = QStringLiteral("# Notes\n\nBefore.\n\n![Old *alt*](profile.png \"Title\")\n\nAfter.\n");
    QTextDocument document;
    setText(document, text);
    PrintDialog *dialog = open(text, &document);
    QVERIFY(settle(dialog));
    const QString id = dialog->items()[0].id;
    ItemChoices c = dialog->itemChoices(id);
    c.width = FigureWidth::Percent;
    c.widthPercent = 30;
    dialog->setItemChoices(c);
    QVERIFY(settle(dialog));
    QString question;
    QString checkBox;
    bool looks = false;
    int asked = 0;
    answerBoxes(dialog, [&](QMessageBox *box) {
        ++asked;
        question = box->text();
        checkBox = box->checkBox() ? box->checkBox()->text() : QString();
        looks = box->icon() == QMessageBox::Question && box->windowModality() == Qt::WindowModal
                && box->parentWidget() == dialog && box->defaultButton() == buttonNamed(box, QStringLiteral("Save to File"))
                && buttonNamed(box, QStringLiteral("Only for Printing"));
        buttonNamed(box, QStringLiteral("Save to File"))->click();
        return false;
    });
    auto *caption = child<QLineEdit>(dialog, "itemCaption");
    QCOMPARE(caption->text(), QStringLiteral("Old alt"));
    caption->setText(QStringLiteral("New [x] \\ y*"));
    Q_EMIT caption->editingFinished();
    QCOMPARE(asked, 1);
    QCOMPARE(question, QStringLiteral("Save this caption to the Markdown file too?"));
    QCOMPARE(checkBox, QStringLiteral("Don't ask again"));
    QVERIFY(looks);
    const QString written = QStringLiteral("# Notes\n\nBefore.\n\n![New \\[x\\] \\\\ y\\*](profile.png \"Title\")\n\nAfter.\n");
    QCOMPARE(document.toPlainText(), written);
    QVERIFY(document.isModified());
    QVERIFY(!QFileInfo::exists(QDir(m_folder).filePath(QStringLiteral("notes.md"))));
    QVERIFY(settle(dialog));
    const MarkdownSource::Item item = dialog->items()[0];
    QCOMPARE(item.documentCaption, QStringLiteral("New [x] \\ y*"));
    QCOMPARE(item.caption, QStringLiteral("New [x] \\ y*"));
    QCOMPARE(item.id, id); // (Its description is not part of it.)
    QCOMPARE(dialog->selectedItem(), item.id);
    // No caption of its own; its width kept.
    QCOMPARE(dialog->itemChoices(item.id).caption, std::nullopt);
    QCOMPARE(dialog->itemChoices(item.id).widthPercent, 30);
    QCOMPARE(dialog->settings().itemChoices().size(), 1);
    QCOMPARE(item.widthPercent, 30);
    QCOMPARE(caption->text(), QStringLiteral("New [x] \\ y*"));
    // One undo puts it back.
    document.undo();
    QCOMPARE(document.toPlainText(), text);
    QVERIFY(!document.isUndoAvailable());
    QVERIFY(!document.isModified());
}

// Two pictures in a paragraph, side by side: the caption goes to the one it is of.
void TestPrintItems::captionToFileOfASecondPicture()
{
    folder();
    const QString text = QStringLiteral("Before.\n\n![One](profile.png)\n![Two](wide.png)\n\nAfter.\n");
    QTextDocument document;
    setText(document, text);
    PrintDialog *dialog = open(text, &document);
    QVERIFY(settle(dialog));
    QCOMPARE(dialog->items().size(), 2);
    dialog->selectItem(dialog->items()[1].id);
    answerBoxes(dialog, [&](QMessageBox *box) {
        buttonNamed(box, QStringLiteral("Save to File"))->click();
        return false;
    });
    auto *caption = child<QLineEdit>(dialog, "itemCaption");
    QCOMPARE(caption->text(), QStringLiteral("Two"));
    caption->setText(QStringLiteral("Second"));
    Q_EMIT caption->editingFinished();
    QCOMPARE(document.toPlainText(), QStringLiteral("Before.\n\n![One](profile.png)\n![Second](wide.png)\n\nAfter.\n"));
    QVERIFY(settle(dialog));
    QCOMPARE(dialog->items()[0].documentCaption, QStringLiteral("One"));
    QCOMPARE(dialog->items()[1].documentCaption, QStringLiteral("Second"));
}

// Only for Printing: the document is left alone, the caption is the item's own.
void TestPrintItems::captionOnlyForPrinting()
{
    folder();
    const QString text = QStringLiteral("![Old](profile.png)\n\nAfter.\n");
    QTextDocument document;
    setText(document, text);
    PrintDialog *dialog = open(text, &document);
    QVERIFY(settle(dialog));
    const QString id = dialog->items()[0].id;
    int asked = 0;
    answerBoxes(dialog, [&](QMessageBox *box) {
        ++asked;
        buttonNamed(box, QStringLiteral("Only for Printing"))->click();
        return true;
    });
    auto *caption = child<QLineEdit>(dialog, "itemCaption");
    caption->setText(QStringLiteral("Printed only"));
    Q_EMIT caption->editingFinished();
    QCOMPARE(asked, 1);
    QCOMPARE(document.toPlainText(), text);
    QVERIFY(!document.isModified());
    QCOMPARE(dialog->itemChoices(id).caption, std::optional<QString>(QStringLiteral("Printed only")));
    QVERIFY(settle(dialog));
    QCOMPARE(dialog->items()[0].caption, QStringLiteral("Printed only"));
    QCOMPARE(dialog->items()[0].documentCaption, QStringLiteral("Old"));
    // The document's again: nothing of its own, not asked.
    caption->setText(QStringLiteral("Old"));
    Q_EMIT caption->editingFinished();
    QCOMPARE(asked, 1);
    QCOMPARE(dialog->itemChoices(id).caption, std::nullopt);
    // A diagram's or table's caption is not asked about.
    delete dialog;
    const QString other = QStringLiteral("# T\n\n") + diagram(QStringLiteral("Plan")) + QStringLiteral("\n") + table(3, 2);
    setText(document, other);
    dialog = open(other, &document);
    QVERIFY(settle(dialog));
    caption = child<QLineEdit>(dialog, "itemCaption");
    for (const MarkdownSource::Item &item : dialog->items()) {
        dialog->selectItem(item.id);
        caption->setText(QStringLiteral("Mine"));
        Q_EMIT caption->editingFinished();
        QCOMPARE(dialog->itemChoices(item.id).caption, std::optional<QString>(QStringLiteral("Mine")));
    }
    QCOMPARE(asked, 1);
    QCOMPARE(document.toPlainText(), other);
    // A read-only document (a View Only tab): not asked, for printing only.
    delete dialog;
    setText(document, text);
    dialog = open(text, &document, true, true);
    QVERIFY(settle(dialog));
    answerBoxes(dialog, [&](QMessageBox *box) {
        ++asked;
        if (QAbstractButton *toFile = buttonNamed(box, QStringLiteral("Save to File")))
            toFile->click();
        else
            box->accept();
        return true;
    });
    caption = child<QLineEdit>(dialog, "itemCaption");
    caption->setText(QStringLiteral("Printed only"));
    Q_EMIT caption->editingFinished();
    QTest::qWait(100);
    QCOMPARE(asked, 1);
    QCOMPARE(document.toPlainText(), text);
    QVERIFY(!document.isModified());
    QCOMPARE(dialog->itemChoices(dialog->items()[0].id).caption, std::optional<QString>(QStringLiteral("Printed only")));
}

// Don't ask again: later captions follow the first answer while the window is open.
void TestPrintItems::captionDontAskAgain()
{
    for (const QString &answer : {QStringLiteral("Save to File"), QStringLiteral("Only for Printing")}) {
        folder();
        const QString text = QStringLiteral("![One](profile.png)\n\nText.\n\n![Two](small.png)\n");
        QTextDocument document;
        setText(document, text);
        PrintDialog *dialog = open(text, &document);
        QVERIFY(settle(dialog));
        int asked = 0;
        answerBoxes(dialog, [&](QMessageBox *box) {
            ++asked;
            box->checkBox()->setChecked(true);
            buttonNamed(box, answer)->click();
            return true;
        });
        auto *caption = child<QLineEdit>(dialog, "itemCaption");
        caption->setText(QStringLiteral("First"));
        Q_EMIT caption->editingFinished();
        QVERIFY(settle(dialog));
        dialog->selectItem(dialog->items()[1].id);
        caption->setText(QStringLiteral("Second"));
        Q_EMIT caption->editingFinished();
        QTest::qWait(100);
        QCOMPARE(asked, 1);
        QVERIFY(settle(dialog));
        if (answer == QStringLiteral("Save to File")) {
            QCOMPARE(document.toPlainText(), QStringLiteral("![First](profile.png)\n\nText.\n\n![Second](small.png)\n"));
            QVERIFY(dialog->settings().itemChoices().isEmpty());
        } else {
            QCOMPARE(document.toPlainText(), text);
            QCOMPARE(dialog->settings().itemChoices().size(), 2);
        }
        // Not past this window.
        delete dialog;
        dialog = open(document.toPlainText(), &document);
        QVERIFY(settle(dialog));
        answerBoxes(dialog, [&](QMessageBox *box) {
            ++asked;
            buttonNamed(box, QStringLiteral("Only for Printing"))->click();
            return false;
        });
        caption = child<QLineEdit>(dialog, "itemCaption");
        caption->setText(QStringLiteral("Third"));
        Q_EMIT caption->editingFinished();
        QCOMPARE(asked, 2);
        delete dialog;
    }
}

// The document changed meanwhile: the picture is not found, so a warning
// says so and the caption is kept for printing.
void TestPrintItems::captionPictureGone()
{
    folder();
    const QString text = QStringLiteral("![Old](profile.png)\n\nAfter.\n");
    QTextDocument document;
    setText(document, text);
    PrintDialog *dialog = open(text, &document);
    QVERIFY(settle(dialog));
    const QString id = dialog->items()[0].id;
    QString warning;
    QMessageBox::Icon icon = QMessageBox::NoIcon;
    int boxes = 0;
    answerBoxes(dialog, [&](QMessageBox *box) {
        if (++boxes == 1) {
            setText(document, QStringLiteral("Something else entirely.\n"));
            buttonNamed(box, QStringLiteral("Save to File"))->click();
            return true;
        }
        warning = box->text();
        icon = box->icon();
        box->accept();
        return false;
    });
    auto *caption = child<QLineEdit>(dialog, "itemCaption");
    caption->setText(QStringLiteral("New"));
    Q_EMIT caption->editingFinished();
    QCOMPARE(boxes, 2);
    QCOMPARE(icon, QMessageBox::Warning);
    QCOMPARE(warning, QStringLiteral("The picture is not where it was in the document any more, so the caption is kept "
                                     "only for printing."));
    QCOMPARE(document.toPlainText(), QStringLiteral("Something else entirely.\n"));
    QCOMPARE(dialog->itemChoices(id).caption, std::optional<QString>(QStringLiteral("New")));
    // Moved (text added before it): found where it is now.
    delete dialog;
    setText(document, text);
    dialog = open(text, &document);
    QVERIFY(settle(dialog));
    answerBoxes(dialog, [&](QMessageBox *box) {
        QTextCursor(&document).insertText(QStringLiteral("Added.\n\n"));
        buttonNamed(box, QStringLiteral("Save to File"))->click();
        return false;
    });
    caption = child<QLineEdit>(dialog, "itemCaption");
    caption->setText(QStringLiteral("Moved"));
    Q_EMIT caption->editingFinished();
    QCOMPARE(document.toPlainText(), QStringLiteral("Added.\n\n![Moved](profile.png)\n\nAfter.\n"));
    QCOMPARE(dialog->itemChoices(dialog->selectedItem()).caption, std::nullopt);
    // Changed (reloaded, say) so that the picture's text is only in a code
    // block or a comment now: that is not the picture, and is left alone.
    for (const QString &now : {QStringLiteral("```\n![Old](profile.png)\n```\n"),
                               QStringLiteral("<!--\n![Old](profile.png)\n-->\n")}) {
        delete dialog;
        setText(document, text);
        dialog = open(text, &document);
        QVERIFY(settle(dialog));
        const QString first = dialog->items()[0].id;
        boxes = 0;
        warning.clear();
        answerBoxes(dialog, [&](QMessageBox *box) {
            if (++boxes == 1) {
                setText(document, now);
                buttonNamed(box, QStringLiteral("Save to File"))->click();
                return true;
            }
            warning = box->text();
            box->accept();
            return false;
        });
        caption = child<QLineEdit>(dialog, "itemCaption");
        caption->setText(QStringLiteral("New"));
        Q_EMIT caption->editingFinished();
        QCOMPARE(document.toPlainText(), now);
        QCOMPARE(boxes, 2);
        QVERIFY(warning.startsWith(QStringLiteral("The picture is not where it was")));
        QCOMPARE(dialog->itemChoices(first).caption, std::optional<QString>(QStringLiteral("New")));
    }
    // The same text, but its reference now names another picture: not it.
    delete dialog;
    const QString referenced = QStringLiteral("![Old][ref]\n\n[ref]: profile.png\n");
    setText(document, referenced);
    dialog = open(referenced, &document);
    QVERIFY(settle(dialog));
    boxes = 0;
    warning.clear();
    const QString other = QStringLiteral("![Old][ref]\n\n[ref]: small.png\n");
    answerBoxes(dialog, [&](QMessageBox *box) {
        if (++boxes == 1) {
            setText(document, other);
            buttonNamed(box, QStringLiteral("Save to File"))->click();
            return true;
        }
        warning = box->text();
        box->accept();
        return false;
    });
    caption = child<QLineEdit>(dialog, "itemCaption");
    caption->setText(QStringLiteral("New"));
    Q_EMIT caption->editingFinished();
    QCOMPARE(document.toPlainText(), other);
    QCOMPARE(boxes, 2);
    QVERIFY(warning.startsWith(QStringLiteral("The picture is not where it was")));
}

// The window's parent deletes it while it asks about a caption (the main
// window closing, say): nothing of it is touched afterwards, nothing written.
void TestPrintItems::captionWindowGone()
{
    folder();
    const QString text = QStringLiteral("![Old](profile.png)\n\nAfter.\n");
    QTextDocument document;
    setText(document, text);
    PrintDocument d;
    d.text = text;
    d.markdown = true;
    d.info.name = QStringLiteral("notes.md");
    d.info.path = QDir(m_folder).filePath(QStringLiteral("notes.md"));
    d.textDocument = &document;
    auto *parent = new QWidget;
    QPointer<PrintDialog> dialog = new PrintDialog(d, parent);
    dialog->findChild<QTabWidget *>(QStringLiteral("PrintTabs"))->setCurrentIndex(1);
    QVERIFY(settle(dialog));
    QObject answers;
    int asked = 0;
    answerBoxes(&answers, [&](QMessageBox *) {
        ++asked;
        delete parent;
        return false;
    });
    auto *caption = child<QLineEdit>(dialog, "itemCaption");
    caption->setText(QStringLiteral("New"));
    Q_EMIT caption->editingFinished();
    QCOMPARE(asked, 1);
    QVERIFY(!dialog);
    QCOMPARE(document.toPlainText(), text);
}

// Choices of an item are a change to the print settings (a step for Undo);
// a caption written to the document is not.
void TestPrintItems::settingsChangedDetection()
{
    folder();
    const QString text = QStringLiteral("![Old](profile.png)\n\nAfter.\n");
    // The window starts from a file that has the picture at 30%.
    MarkdownSource probe(text, MarkdownSource::Options());
    probe.paginate(QSizeF(468, 648));
    PrintSettings v0;
    v0.paper = QPageSize::key(QPageSize::Letter); // As open() sets it (else the locale's)
    ItemChoices c;
    c.id = probe.items().constFirst().id;
    c.width = FigureWidth::Percent;
    c.widthPercent = 30;
    v0.setItemChoices(c);
    const QString path = QDir(m_folder).filePath(QStringLiteral("notes.md"));
    QVERIFY(writeSettingsFile(settingsFilePath(path, 0), v0));
    QTextDocument document;
    setText(document, text);
    PrintDialog *dialog = open(text, &document);
    QVERIFY(settle(dialog));
    QCOMPARE(dialog->startedFrom(), settingsFilePath(path, 0));
    QCOMPARE(dialog->itemChoices(c.id).widthPercent, 30);
    QStringList asked;
    QString answer = QStringLiteral("Save to File");
    const auto answering = [&](QMessageBox *box) {
        asked.append(box->text());
        if (QAbstractButton *b = buttonNamed(box, answer))
            b->click();
        else
            box->reject();
        return true;
    };
    answerBoxes(dialog, answering);
    const QStringList captionQuestion{QStringLiteral("Save this caption to the Markdown file too?")};
    const PrintSettings before = dialog->settings();
    QVERIFY(!dialog->canUndo());
    // The caption to the file: not a change to the print settings.
    auto *caption = child<QLineEdit>(dialog, "itemCaption");
    caption->setText(QStringLiteral("New"));
    Q_EMIT caption->editingFinished();
    QCOMPARE(asked, captionQuestion);
    QVERIFY(settle(dialog));
    QCOMPARE(dialog->itemChoices(dialog->selectedItem()).widthPercent, 30);
    QCOMPARE(dialog->settings(), before);
    QVERIFY(!dialog->canUndo());
    // The item's own choice: a change.
    QVERIFY(choose(child<QComboBox>(dialog, "itemWhere"), QStringLiteral("Top of the page")));
    QVERIFY(dialog->settings() != before);
    QVERIFY(dialog->canUndo());
    dialog->undo();
    QCOMPARE(dialog->settings(), before);
    // A caption only for printing: a change too.
    delete dialog;
    setText(document, text);
    dialog = open(text, &document);
    QVERIFY(settle(dialog));
    asked.clear();
    answer = QStringLiteral("Only for Printing");
    answerBoxes(dialog, answering);
    caption = child<QLineEdit>(dialog, "itemCaption");
    caption->setText(QStringLiteral("Mine"));
    Q_EMIT caption->editingFinished();
    QCOMPARE(asked, captionQuestion);
    QVERIFY(dialog->canUndo());
    dialog->undo();
    QCOMPARE(dialog->settings(), before);
    QCOMPARE(caption->text(), QStringLiteral("Old"));
    QCOMPARE(document.toPlainText(), text);
}

// A caption written to the document keeps the picture's id: the choices
// in the print settings file the window started from still apply when it
// opens again. Choices found under an id from before ids left out a
// picture's description move to its id, a step for Undo.
void TestPrintItems::captionKeepsSavedChoices()
{
    for (const bool before : {false, true}) {
        folder();
        const QString block = QStringLiteral("![Old](profile.png)");
        const QString text = QStringLiteral("Before.\n\n") + block + QStringLiteral("\n\nAfter.\n");
        MarkdownSource probe(text, MarkdownSource::Options());
        probe.paginate(QSizeF(468, 648));
        PrintSettings v0;
        v0.paper = QPageSize::key(QPageSize::Letter);
        ItemChoices c;
        c.id = before ? QStringLiteral("figure-1-")
                            + QString::fromLatin1(QCryptographicHash::hash(block.toUtf8(), QCryptographicHash::Sha1).toHex().left(8))
                      : probe.items().constFirst().id;
        c.width = FigureWidth::Percent;
        c.widthPercent = 30;
        v0.setItemChoices(c);
        const QString path = QDir(m_folder).filePath(QStringLiteral("notes.md"));
        QVERIFY(writeSettingsFile(settingsFilePath(path, 0), v0));
        QTextDocument document;
        setText(document, text);
        PrintDialog *dialog = open(text, &document);
        QVERIFY(settle(dialog));
        QCOMPARE(dialog->itemChoices(dialog->items()[0].id).widthPercent, 30);
        QStringList asked;
        answerBoxes(dialog, [&](QMessageBox *box) {
            asked.append(box->text());
            if (QAbstractButton *button = buttonNamed(box, QStringLiteral("Save to File")))
                button->click();
            else
                box->reject();
            return true;
        });
        auto *caption = child<QLineEdit>(dialog, "itemCaption");
        caption->setText(QStringLiteral("New"));
        Q_EMIT caption->editingFinished();
        QVERIFY(settle(dialog));
        const QString written = QStringLiteral("Before.\n\n![New](profile.png)\n\nAfter.\n");
        QCOMPARE(document.toPlainText(), written);
        QCOMPARE(dialog->itemChoices(dialog->selectedItem()).widthPercent, 30);
        QCOMPARE(dialog->canUndo(), before);
        QVERIFY(dialog->writePdf(QDir(m_folder).filePath(QStringLiteral("out.pdf"))));
        QCOMPARE(asked.size(), 1);
        delete dialog;
        // Opened again on the document as it is now: still 30%.
        dialog = open(written, &document);
        QVERIFY(settle(dialog));
        QCOMPARE(dialog->startedFrom(), PrintRecords(path).list().constFirst().file);
        QCOMPARE(dialog->itemChoices(dialog->items()[0].id).widthPercent, 30);
        QCOMPARE(dialog->items()[0].caption, QStringLiteral("New"));
        delete dialog;
    }
}

// A selection prints each figure with its own choices, as the whole
// document's: not with those of another figure of the same source that has
// the place in the document that it has in the selection.
void TestPrintItems::selectionUsesItsOwnChoices()
{
    folder();
    const QString block = QStringLiteral("![Same](profile.png)\n");
    const QString text = block + QStringLiteral("\nBetween.\n\n") + block;
    PrintDocument d;
    d.text = text;
    d.markdown = true;
    d.info.name = QStringLiteral("notes.md");
    d.info.path = QDir(m_folder).filePath(QStringLiteral("notes.md"));
    d.selectionStart = int(text.lastIndexOf(block));
    d.selectionEnd = int(text.size());
    auto *dialog = new PrintDialog(d);
    QVERIFY(settle(dialog));
    const QList<MarkdownSource::Item> all = dialog->items();
    QCOMPARE(all.size(), 2);
    for (int i = 0; i < 2; ++i) {
        ItemChoices c = dialog->itemChoices(all[i].id);
        c.caption = i == 0 ? QStringLiteral("First's") : QStringLiteral("Second's");
        dialog->setItemChoices(c);
    }
    auto *range = child<QComboBox>(dialog, "pages");
    range->setCurrentIndex(range->findData(int(PrintDialog::Range::Selection)));
    QVERIFY(dialog->selectionSource() && &dialog->source() == dialog->selectionSource());
    QVERIFY(settle(dialog));
    const auto *selection = dynamic_cast<const MarkdownSource *>(dialog->selectionSource());
    QVERIFY(selection);
    QCOMPARE(selection->items().size(), 1);
    QCOMPARE(selection->items()[0].caption, QStringLiteral("Second's"));
    // Only the second has choices: the selection's has none of the first's.
    ItemChoices second = dialog->itemChoices(all[1].id);
    second.caption.reset();
    dialog->setItemChoices(second);
    QVERIFY(settle(dialog));
    QCOMPARE(selection->items()[0].caption, QStringLiteral("Same"));
    delete dialog;
}

// Choices are found by id (and by kind and hash) in an index, not by going
// through all of them for each figure and table: thousands of both stay
// quick to lay out.
void TestPrintItems::manyItemChoicesAreFast()
{
    QString text;
    for (int i = 0; i < 1000; ++i)
        text += QStringLiteral("| T%1 |\n|---|\n| %1 |\n\n").arg(i);
    MarkdownSource::Options options;
    // Others' choices (items gone, or of another document), and one of
    // this document's own.
    for (int i = 0; i < 5000; ++i) {
        ItemChoices c;
        c.id = QStringLiteral("table-%1-%2").arg(i).arg(i, 8, 16, u'0');
        c.fit = TableFit::Shrink;
        options.items.append(c);
    }
    MarkdownSource probe(text, MarkdownSource::Options());
    probe.paginate(QSizeF(468, 648));
    QCOMPARE(probe.items().size(), 1000);
    ItemChoices own;
    own.id = probe.items().at(500).id;
    own.fit = TableFit::Sideways;
    options.items.append(own);

    MarkdownSource source(text, options);
    source.paginate(QSizeF(468, 648));
    ThreadCpuTimer timer; // (This thread's processor time: a busy machine does not stretch it.)
    int found = 0;
    for (int i = 0; i < source.items().size(); ++i) {
        QString foundId;
        if (source.choicesFor(i, &foundId).fit == TableFit::Sideways && foundId == own.id)
            ++found;
    }
    const qint64 took = timer.elapsed();
    QCOMPARE(found, 1);
    QCOMPARE(source.choicesFor(500).fit, TableFit::Sideways);
    QCOMPARE(source.choicesFor(499).fit, TableFit::Automatic);
    QVERIFY2(took < 100, qPrintable(QStringLiteral("%1 ms").arg(took)));
}

void TestPrintItems::screenshots()
{
    const QString dir = qEnvironmentVariable("VN_SCREENSHOT_DIR");
    if (dir.isEmpty())
        QSKIP("Set VN_SCREENSHOT_DIR to save the Figures and Tables tab and the caption question.");
    QVERIFY(QDir().mkpath(dir));
    folder();
    const QString text = QStringLiteral("# Field notes\n\nThe route, with the profile of the climb on the right.\n\n"
                                        "![Elevation profile of the climb.](profile.png)\n\n")
                         + paragraphs(5, 50) + QStringLiteral("## Results\n\n") + table(12, 8, QStringLiteral("Results"))
                         + QStringLiteral("\n![The summit](wide.png)\n\n") + paragraphs(2, 40) + QStringLiteral("## Plan\n\n")
                         + diagram(QStringLiteral("Route plan")) + QStringLiteral("\nThe east trail is longer.\n");
    QTextDocument document;
    setText(document, text);
    PrintDialog *dialog = open(text, &document);
    dialog->findChild<QAbstractButton *>(QStringLiteral("numberFigures"))->setChecked(true);
    QVERIFY(settle(dialog));
    QTest::qWait(100);
    const QList<MarkdownSource::Item> items = dialog->items();
    const QStringList names = {QStringLiteral("figure"), QStringLiteral("table"), QStringLiteral("picture"),
                               QStringLiteral("diagram")};
    for (int i = 0; i < items.size() && i < names.size(); ++i) {
        dialog->selectItem(items.at(i).id);
        QTest::qWait(150);
        QVERIFY(dialog->grab().save(dir + QStringLiteral("/print-window-tab2-%1.png").arg(names.at(i))));
    }
    // The question.
    dialog->selectItem(items.at(0).id);
    answerBoxes(dialog, [&](QMessageBox *box) {
        QTest::qWait(150);
        box->grab().save(dir + QStringLiteral("/print-window-ask-caption.png"));
        dialog->grab().save(dir + QStringLiteral("/print-window-ask-caption-window.png"));
        buttonNamed(box, QStringLiteral("Only for Printing"))->click();
        return false;
    });
    auto *caption = child<QLineEdit>(dialog, "itemCaption");
    caption->setText(QStringLiteral("Profile of the climb, from the hut."));
    Q_EMIT caption->editingFinished();
    QVERIFY(QFileInfo::exists(dir + QStringLiteral("/print-window-ask-caption.png")));
}

QTEST_MAIN(TestPrintItems)
#include "test_print_items.moc"
