#include "print/PrintDialog.h"

#include "PlainText.h"
#include "PrefWidgets.h"
#include "Settings.h"
#include "Theme.h"
#include "TouchScrollArea.h"
#include "markdown/BlockRenderer.h"
#include "markdown/RemoteImages.h"

#include <QCloseEvent>
#include <QComboBox>
#include <QDir>
#include <QElapsedTimer>
#include <QEventLoop>
#include <QFileDialog>
#include <QFileInfo>
#include <QFrame>
#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QMessageBox>
#include <QPageRanges>
#include <QPainter>
#include <QPdfWriter>
#include <QPointer>
#include <QPrintDialog>
#include <QPrintEngine>
#include <QPrinter>
#include <QPushButton>
#include <QSaveFile>
#include <QScreen>
#include <QScrollArea>
#include <QSignalBlocker>
#include <QStandardItemModel>
#include <QStandardPaths>
#include <QTimer>
#include <QToolButton>
#include <QVBoxLayout>

namespace vn::print {

// The page in the preview, scaled to fit, on white paper with a thin border.
class PagePreview : public QWidget
{
public:
    explicit PagePreview(QWidget *parent)
        : QWidget(parent)
    {
        setObjectName(QStringLiteral("PrintPreview"));
        setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Expanding);
        setMinimumSize(200, 240);
    }

    // Draws a page `width` device pixels wide.
    std::function<QImage(int width)> render;

    // Shown centred just below the page (the page number and its buttons).
    void setFooter(QWidget *footer)
    {
        m_footer = footer;
        m_footer->setParent(this);
        placeFooter();
    }
    void setPaper(const QSizeF &paper)
    {
        if (paper != m_paper) {
            m_paper = paper;
            invalidate();
        }
        placeFooter(); // Also after the page number changed width
    }
    void invalidate()
    {
        m_image = QImage();
        update();
    }
    // Where the page is drawn, in widget coordinates.
    QRect pageRect() const
    {
        const int footer = m_footer ? m_footer->sizeHint().height() + 8 : 0;
        const QRectF area = QRectF(rect()).adjusted(20, 16, -20, -8 - footer);
        if (m_paper.isEmpty() || area.isEmpty())
            return {};
        const qreal scale = qMin(area.width() / m_paper.width(), area.height() / m_paper.height());
        const QSize size(qMax(1, qRound(m_paper.width() * scale)), qMax(1, qRound(m_paper.height() * scale)));
        return QRect(QPoint(int(area.left() + (area.width() - size.width()) / 2), int(area.top())), size);
    }

protected:
    void resizeEvent(QResizeEvent *) override { placeFooter(); }

    void paintEvent(QPaintEvent *) override
    {
        const QRect page = pageRect();
        if (page.isEmpty() || !render)
            return;
        const qreal ratio = devicePixelRatioF();
        const int width = qRound(page.width() * ratio);
        if (m_image.isNull() || m_image.width() != width) {
            m_image = render(width);
            m_image.setDevicePixelRatio(ratio);
        }
        QPainter painter(this);
        painter.drawImage(page.topLeft(), m_image);
        painter.setPen(theme::color(theme::Role::divider));
        painter.drawRect(page.adjusted(-1, -1, 0, 0));
    }

private:
    void placeFooter()
    {
        if (!m_footer)
            return;
        const QSize size = m_footer->sizeHint();
        const QRect page = pageRect();
        const int top = page.isEmpty() ? height() - size.height() - 8 : page.bottom() + 9;
        m_footer->setGeometry((width() - size.width()) / 2, top, size.width(), size.height());
    }

    QSizeF m_paper;
    QImage m_image;
    QWidget *m_footer = nullptr;
};

namespace {

QPageRanges toRanges(const QList<int> &pages)
{
    QPageRanges ranges;
    for (int i = 0; i < pages.size();) {
        int j = i;
        while (j + 1 < pages.size() && pages.at(j + 1) == pages.at(j) + 1)
            ++j;
        ranges.addRange(pages.at(i) + 1, pages.at(j) + 1);
        i = j + 1;
    }
    return ranges;
}

// How long a step of laying out pages takes at most, about: when the window
// opens or a choice changes (the first pages), and then each step between
// the window's events.
constexpr int firstLayoutStep = 40;
constexpr int layoutStep = 25;
// How long printing waits for diagrams.
constexpr int diagramWait = 20000;

QList<int> allPages(const PageSource &source)
{
    QList<int> pages;
    for (int i = 0; i < source.pageCount(); ++i)
        pages.append(i);
    return pages;
}

void setItemEnabled(QComboBox *combo, int index, bool enabled)
{
    if (auto *model = qobject_cast<QStandardItemModel *>(combo->model()))
        model->item(index)->setEnabled(enabled);
}

// The paper a QPageSize::key() names ("A4", "Letter"), else Custom.
QPageSize paperFromKey(const QString &key)
{
    for (int id = 0; id <= int(QPageSize::LastPageSize); ++id) {
        if (QPageSize::key(QPageSize::PageSizeId(id)) == key)
            return QPageSize(QPageSize::PageSizeId(id));
    }
    return {};
}

void selectData(QComboBox *combo, const QVariant &value)
{
    const int index = combo->findData(value);
    if (index >= 0)
        combo->setCurrentIndex(index);
}

} // namespace

PrintDialog::PrintDialog(const PrintDocument &document, QWidget *parent)
    : QDialog(parent, Qt::Window)
    , m_document(document)
{
    setObjectName(QStringLiteral("PrintDialog"));
    setWindowTitle(tr("Print"));

    // A Markdown file's title (its first heading), for the header.
    if (m_document.markdown && m_document.info.title.isEmpty())
        m_document.info.title = MarkdownSource::titleOf(m_document.text);
    if (m_document.markdown && !m_document.info.path.isEmpty())
        m_baseDirectory = QFileInfo(m_document.info.path).absolutePath();
    makeSources();

    auto *outer = new QVBoxLayout(this);
    outer->setContentsMargins(12, 12, 12, 12);
    outer->setSpacing(10);

    auto *frame = new QFrame(this);
    m_frame = frame;
    frame->setObjectName(QStringLiteral("PrefFrame"));
    auto *frameLayout = new QHBoxLayout(frame);
    frameLayout->setContentsMargins(1, 1, 1, 1);
    frameLayout->setSpacing(0);

    // Left: the preview, and the page shown.
    auto *pane = new QFrame(frame);
    pane->setObjectName(QStringLiteral("PrintPreviewPane"));
    pane->setFixedWidth(380);
    auto *paneLayout = new QVBoxLayout(pane);
    paneLayout->setContentsMargins(0, 0, 0, 10);
    paneLayout->setSpacing(6);
    m_preview = new PagePreview(pane);
    m_preview->render = [this](int width) {
        return renderPage(m_setup, m_document.info, source(), m_previewPage, width);
    };
    paneLayout->addWidget(m_preview, 1);
    auto *navBox = new QWidget;
    auto *nav = new QHBoxLayout(navBox);
    nav->setContentsMargins(0, 0, 0, 0);
    nav->setSpacing(8);
    m_previous = pref::smallButton(QStringLiteral("‹"), QStringLiteral("previousPage"));
    m_previous->setToolTip(tr("Previous page"));
    m_next = pref::smallButton(QStringLiteral("›"), QStringLiteral("nextPage"));
    m_next->setToolTip(tr("Next page"));
    m_pageLabel = new QLabel;
    m_pageLabel->setObjectName(QStringLiteral("PrintPageLabel"));
    m_pageLabel->setAlignment(Qt::AlignCenter);
    nav->addWidget(m_previous);
    nav->addWidget(m_pageLabel);
    nav->addWidget(m_next);
    m_preview->setFooter(navBox);
    // Under the preview: what is not on the pages yet. Its room is kept
    // when it is hidden, so that the page does not move.
    m_status = new QLabel;
    m_status->setObjectName(QStringLiteral("PrintStatus"));
    m_status->setAlignment(Qt::AlignCenter);
    QSizePolicy policy = m_status->sizePolicy();
    policy.setRetainSizeWhenHidden(m_document.markdown);
    m_status->setSizePolicy(policy);
    m_status->hide();
    paneLayout->addWidget(m_status);
    frameLayout->addWidget(pane);

    // Right: the choices, as a Preferences page.
    auto *pageWidget = new QWidget;
    pageWidget->setObjectName(QStringLiteral("PrefPage"));
    auto *page = new QVBoxLayout(pageWidget);
    page->setContentsMargins(14, 4, 14, 12);
    page->setSpacing(2);
    buildOptions(page);
    page->addStretch(1);
    pref::assignMnemonics(pageWidget, {});
    auto *scroll = new QScrollArea;
    scroll->setObjectName(QStringLiteral("PrefScroll"));
    scroll->setFrameShape(QFrame::NoFrame);
    scroll->setWidgetResizable(true);
    scroll->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    scroll->setWidget(pageWidget);
    touch::enableKineticScrolling(scroll);
    frameLayout->addWidget(scroll, 1);
    outer->addWidget(frame, 1);

    auto *buttons = new QHBoxLayout;
    m_pdfButton = pref::textButton(tr("Save as PDF…"), QStringLiteral("pdf"), this);
    auto *cancel = pref::textButton(tr("Cancel"), QStringLiteral("cancel"), this);
    m_cancelButton = cancel;
    m_nextButton = pref::textButton(tr("Next"), QStringLiteral("next"), this);
    m_nextButton->setToolTip(tr("Choose the printer in the system print window"));
    m_nextButton->setDefault(true);
    buttons->addWidget(m_pdfButton);
    buttons->addStretch(1);
    buttons->addWidget(cancel);
    buttons->addWidget(m_nextButton);
    outer->addLayout(buttons);

    loadSettings();

    for (QComboBox *combo : {m_range, m_paper, m_orientation, m_margins, m_header, m_footer, m_fontSize})
        connect(combo, &QComboBox::currentIndexChanged, this, &PrintDialog::refresh);
    for (pref::Switch *toggle : {m_lineNumbers, m_wrap})
        connect(toggle, &QAbstractButton::toggled, this, &PrintDialog::refresh);
    if (m_markdownMode) {
        connect(m_columns, &QComboBox::currentIndexChanged, this, &PrintDialog::refresh);
        connect(m_textSize, &QComboBox::currentIndexChanged, this, &PrintDialog::refresh);
        connect(m_linkAddresses, &QAbstractButton::toggled, this, &PrintDialog::refresh);
        connect(m_markdownMode, &QComboBox::currentIndexChanged, this, [this] {
            makeSources();
            updateSections();
            refresh();
        });
    }
    // A diagram drawn or a picture downloaded: the pages that show it as
    // its source or as missing for now change. (While printing waits for
    // them, layOutForPrinting lays out the pages being printed, for their
    // paper: the preview follows when it is done.)
    const auto arrived = [this] {
        bool pending = false;
        for (PageSource *source : {m_source.get(), m_selectionSource.get()}) {
            if (auto *markdown = dynamic_cast<MarkdownSource *>(source); markdown && markdown->isPending()) {
                markdown->picturesArrived();
                pending = true;
            }
        }
        if (pending && !m_busy)
            refresh();
    };
    connect(&DiagramNotifier::instance(), &DiagramNotifier::ready, this, arrived);
    if (m_document.remoteImages)
        connect(&RemoteImages::instance(), &RemoteImages::ready, this, arrived);
    m_layoutTimer = new QTimer(this);
    m_layoutTimer->setInterval(0);
    connect(m_layoutTimer, &QTimer::timeout, this, &PrintDialog::layOutStep);
    connect(m_custom, &QLineEdit::textChanged, this, &PrintDialog::refresh);
    connect(m_previous, &QToolButton::clicked, this, [this] { stepPage(-1); });
    connect(m_next, &QToolButton::clicked, this, [this] { stepPage(1); });
    connect(m_pdfButton, &QPushButton::clicked, this, &PrintDialog::saveAsPdf);
    connect(cancel, &QPushButton::clicked, this, &QDialog::reject);
    connect(m_nextButton, &QPushButton::clicked, this, &PrintDialog::next);

    updateSections();
    refresh();

    if (const QScreen *screen = this->screen()) {
        const QRect available = screen->availableGeometry();
        resize(qMin(880, available.width()), qMin(620, available.height() - 120));
    } else {
        resize(880, 620);
    }
}

PrintDialog::~PrintDialog() = default;

std::unique_ptr<PageSource> PrintDialog::makeSource(const QString &text, int firstLineNumber) const
{
    if (printsRendered())
        return std::make_unique<MarkdownSource>(text, markdownOptions());
    return std::make_unique<PlainTextSource>(text, textOptions(firstLineNumber));
}

void PrintDialog::makeSources()
{
    m_source = makeSource(m_document.text, 1);
    m_selectionSource.reset();
    if (m_document.selectionEnd > m_document.selectionStart) {
        const int start = qBound(0, m_document.selectionStart, int(m_document.text.size()));
        const int end = qBound(start, m_document.selectionEnd, int(m_document.text.size()));
        m_selectionFirstLine = int(QStringView(m_document.text).left(start).count(u'\n')) + 1;
        if (printsRendered()) {
            // With the link and footnote definitions it needs.
            if (!m_selectionMade) {
                m_selectionText = MarkdownSource::selectionText(m_document.text, start, end, &m_selectionAdded);
                m_selectionMade = true;
            }
            m_selectionSource = std::make_unique<MarkdownSource>(m_selectionText, markdownOptions(), m_selectionAdded);
        } else {
            m_selectionSource = makeSource(m_document.text.mid(start, end - start), m_selectionFirstLine);
        }
    }
}

bool PrintDialog::printsRendered() const
{
    if (!m_document.markdown)
        return false;
    const QString mode = m_markdownMode ? m_markdownMode->currentData().toString()
                                        : Settings::instance().text(key::printMarkdown);
    return mode != QLatin1String("source");
}

MarkdownSource::Options PrintDialog::markdownOptions() const
{
    MarkdownSource::Options options;
    options.columns = m_columns ? m_columns->currentData().toInt() : 1;
    options.linkAddresses = m_linkAddresses && m_linkAddresses->isChecked();
    options.textPercent = m_textSize ? m_textSize->currentData().toInt() : 100;
    options.baseDirectory = m_baseDirectory;
    options.remoteImages = m_document.remoteImages;
    return options;
}

void PrintDialog::beginPaginate(PageSource &source, int firstLine, const QSizeF &content) const
{
    if (auto *text = dynamic_cast<PlainTextSource *>(&source))
        text->setOptions(textOptions(firstLine));
    else if (auto *markdown = dynamic_cast<MarkdownSource *>(&source))
        markdown->setOptions(markdownOptions());
    source.beginPaginate(content);
}

void PrintDialog::updateSections()
{
    if (!m_markdownMode)
        return;
    const bool rendered = printsRendered();
    m_textSection->setVisible(!rendered);
    m_renderedRows->setVisible(rendered);
}

// The window while printing waits for diagrams: no input (so neither a
// second Save nor a change of the pages being printed), and no closing (it
// would be deleted inside the wait's event loop: WA_DeleteOnClose).
class PrintDialog::Busy
{
public:
    explicit Busy(PrintDialog *dialog)
        : m_dialog(dialog)
    {
        dialog->setBusy(true);
    }
    ~Busy()
    {
        if (m_dialog)
            m_dialog->setBusy(false);
    }
    Busy(const Busy &) = delete;
    Busy &operator=(const Busy &) = delete;

private:
    QPointer<PrintDialog> m_dialog;
};

void PrintDialog::setBusy(bool busy)
{
    m_busy = busy;
    m_frame->setEnabled(!busy);
    m_cancelButton->setEnabled(!busy);
    updateButtons();
    // (Printing lays the pages out itself, perhaps for another paper.)
    if (busy)
        m_layoutTimer->stop();
    else if (!laidOut())
        m_layoutTimer->start();
}

void PrintDialog::updateButtons()
{
    // Pages still being laid out are laid out first.
    const bool can = !m_busy && (!m_pages.isEmpty() || !laidOut());
    m_pdfButton->setEnabled(can);
    m_nextButton->setEnabled(can);
}

void PrintDialog::done(int result)
{
    if (!m_busy)
        QDialog::done(result);
}

void PrintDialog::closeEvent(QCloseEvent *event)
{
    if (m_busy) {
        event->ignore();
        return;
    }
    QDialog::closeEvent(event);
}

int PrintDialog::firstLineOf(const PageSource &source) const
{
    return &source == m_selectionSource.get() ? m_selectionFirstLine : 1;
}

int PrintDialog::caretPage(const PageSource &source) const
{
    int position = m_document.caretPosition;
    if (&source == m_selectionSource.get())
        position = qBound(0, position - m_document.selectionStart, m_document.selectionEnd - m_document.selectionStart);
    return source.pageAt(position);
}

PrintDialog::Wait PrintDialog::layOutForPrinting(PageSource &source, const QSizeF &content)
{
    beginPaginate(source, firstLineOf(source), content);
    auto *markdown = dynamic_cast<MarkdownSource *>(&source);
    if (!markdown || (markdown->paginateMore(firstLayoutStep) && !markdown->isPending())) {
        source.paginateMore(-1);
        return Wait::Ready;
    }
    QPointer<PrintDialog> self(this);
    const Busy busy(this);
    QElapsedTimer timer;
    timer.start();
    qint64 deadline = m_downloadWait;
    while (true) {
        // The rest of the pages, a part at a time between the window's events.
        if (!markdown->isComplete()) {
            markdown->paginateMore(layoutStep);
            QCoreApplication::processEvents();
            if (!self)
                return Wait::Gone;
            continue;
        }
        updateStatus();
        if (!markdown->isPending())
            break;
        if (const QList<QUrl> loading = markdown->downloading(); loading.isEmpty()) {
            if (timer.elapsed() >= diagramWait)
                break; // Diagrams print as their source.
        } else if (timer.elapsed() >= deadline) {
            const Answer answer = askAboutDownloads(loading, timer.elapsed());
            if (answer == Answer::Gone || !self)
                return Wait::Gone;
            if (answer == Answer::Cancel)
                return Wait::Cancelled;
            if (answer == Answer::PrintWithout) {
                // What came in meanwhile prints; the rest as missing.
                markdown->picturesArrived();
                beginPaginate(source, firstLineOf(source), content);
                source.paginateMore(-1);
                break;
            }
            deadline = timer.elapsed() + m_downloadWait;
        }
        QEventLoop loop;
        connect(&DiagramNotifier::instance(), &DiagramNotifier::ready, &loop, &QEventLoop::quit, Qt::QueuedConnection);
        connect(&RemoteImages::instance(), &RemoteImages::ready, &loop, &QEventLoop::quit, Qt::QueuedConnection);
        QTimer::singleShot(200, &loop, &QEventLoop::quit);
        loop.exec();
        if (!self)
            return Wait::Gone;
        // (The window's handler marked the arrivals of its own sources.)
        markdown->picturesArrived();
        beginPaginate(source, firstLineOf(source), content);
    }
    return Wait::Ready;
}

PrintDialog::Answer PrintDialog::askAboutDownloads(const QList<QUrl> &loading, qint64 waited)
{
    const int count = int(loading.size());
    const QUrl &first = loading.constFirst();
    QString name = first.fileName();
    if (name.isEmpty())
        name = first.toDisplayString();
    const int seconds = qMax(1, int((waited + 500) / 1000));
    const QString time = seconds == 1 ? tr("1 second") : tr("%1 seconds").arg(seconds);
    // (One arg() for all: a name with "%2" in it stays as it is.)
    const QString detail = count == 1
                               ? tr("Waited %1 for %2 from %3.").arg(time, name, first.host())
                               : tr("Waited %1 for %2 from %3 and %4 more.").arg(time, name, first.host(), QString::number(count - 1));
    // On the heap: were this window deleted meanwhile (by its parent), the
    // box would go with it.
    QPointer<QMessageBox> box = new QMessageBox(QMessageBox::Question, windowTitle(),
                                                count == 1 ? tr("1 picture from the web is still downloading.")
                                                           : tr("%1 pictures from the web are still downloading.").arg(count),
                                                QMessageBox::NoButton, this);
    box->setInformativeText(detail);
    makePlainText(*box);
    box->setWindowModality(Qt::WindowModal);
    QPushButton *keep = box->addButton(tr("Keep Waiting"), QMessageBox::AcceptRole);
    QPushButton *without = box->addButton(count == 1 ? tr("Print Without It") : tr("Print Without Them"),
                                          QMessageBox::DestructiveRole);
    QPushButton *cancel = box->addButton(tr("Cancel"), QMessageBox::RejectRole);
    box->setDefaultButton(keep);
    box->setEscapeButton(cancel);
    // All in while it asks: no need to ask.
    connect(&RemoteImages::instance(), &RemoteImages::ready, box, [box, keep, loading] {
        const RemoteImages &remote = RemoteImages::instance();
        if (std::none_of(loading.begin(), loading.end(),
                         [&remote](const QUrl &url) { return remote.state(url) == RemoteImages::State::Loading; }))
            keep->click();
    });
    QPointer<PrintDialog> self(this);
    box->exec();
    if (!self || !box)
        return Answer::Gone;
    const QAbstractButton *clicked = box->clickedButton();
    delete box;
    if (clicked == keep)
        return Answer::KeepWaiting;
    if (clicked == without)
        return Answer::PrintWithout;
    return Answer::Cancel;
}

PlainTextSource::Options PrintDialog::textOptions(int firstLineNumber) const
{
    PlainTextSource::Options options;
    options.font = theme::editorFont();
    options.pointSize = m_fontSize ? m_fontSize->currentData().toReal() : 10;
    options.tabSize = m_document.tabSize;
    options.lineNumbers = m_lineNumbers ? m_lineNumbers->isChecked() : true;
    options.wrap = m_wrap ? m_wrap->isChecked() : true;
    options.firstLineNumber = firstLineNumber;
    return options;
}

void PrintDialog::buildOptions(QVBoxLayout *page)
{
    bool firstHeading = true;
    const auto heading = [&](const QString &text) {
        if (!firstHeading)
            page->addSpacing(10);
        firstHeading = false;
        page->addWidget(pref::heading(text));
    };
    const auto combo = [](const QString &name) {
        QComboBox *box = pref::comboBox(170);
        box->setObjectName(name);
        return box;
    };
    const auto toggle = [](const QString &name) {
        auto *box = new pref::Switch;
        box->setObjectName(name);
        return box;
    };

    heading(tr("Pages"));
    m_range = combo(QStringLiteral("pages"));
    m_range->addItem(tr("All"), int(Range::All));
    m_range->addItem(tr("Current page"), int(Range::CurrentPage));
    m_range->addItem(tr("Selection"), int(Range::Selection));
    m_range->addItem(tr("Custom…"), int(Range::Custom));
    setItemEnabled(m_range, 2, m_selectionSource != nullptr);
    page->addWidget(pref::row(tr("Pages"), m_range));

    m_custom = new QLineEdit;
    m_custom->setObjectName(QStringLiteral("customPages"));
    m_custom->setPlaceholderText(tr("For example 1-3, 5"));
    m_custom->setFixedHeight(26);
    m_custom->setMinimumWidth(170);
    m_customRow = pref::row(tr("Page numbers"), m_custom);
    page->addWidget(m_customRow);
    m_customError = new QLabel;
    m_customError->setObjectName(QStringLiteral("customPagesError"));
    m_customError->setProperty("warning", true);
    m_customError->setWordWrap(true);
    m_customError->setContentsMargins(pref::rowIndent, 0, 0, 4);
    page->addWidget(m_customError);

    m_paper = combo(QStringLiteral("paper"));
    const QList<std::pair<QPageSize::PageSizeId, QString>> papers = {
        {QPageSize::Letter, tr("Letter")}, {QPageSize::Legal, tr("Legal")},
        {QPageSize::Executive, tr("Executive")}, {QPageSize::Tabloid, tr("Tabloid")},
        {QPageSize::A3, tr("A3")}, {QPageSize::A4, tr("A4")}, {QPageSize::A5, tr("A5")},
        {QPageSize::B5, tr("B5")}};
    for (const auto &[id, name] : papers)
        m_paper->addItem(name, int(id));
    page->addWidget(pref::row(tr("Paper"), m_paper));

    m_orientation = combo(QStringLiteral("orientation"));
    m_orientation->addItem(tr("Portrait"), QStringLiteral("portrait"));
    m_orientation->addItem(tr("Landscape"), QStringLiteral("landscape"));
    page->addWidget(pref::row(tr("Orientation"), m_orientation));

    m_margins = combo(QStringLiteral("margins"));
    m_margins->addItem(tr("Normal"), marginsId(Margins::Normal));
    m_margins->addItem(tr("Narrow"), marginsId(Margins::Narrow));
    m_margins->addItem(tr("Wide"), marginsId(Margins::Wide));
    m_margins->setItemData(0, tr("1 inch all round"), Qt::ToolTipRole);
    m_margins->setItemData(1, tr("Half an inch all round"), Qt::ToolTipRole);
    m_margins->setItemData(2, tr("1 inch at the top and bottom, 2 inches at the sides"), Qt::ToolTipRole);
    page->addWidget(pref::row(tr("Margins"), m_margins));

    heading(tr("Header and footer"));
    m_header = combo(QStringLiteral("header"));
    m_header->addItem(tr("None"), headerId(Header::None));
    if (!m_document.info.title.isEmpty())
        m_header->addItem(tr("Document title"), headerId(Header::DocumentTitle));
    m_header->addItem(tr("File name"), headerId(Header::FileName));
    m_header->addItem(tr("File name and date"), headerId(Header::FileNameAndDate));
    m_header->addItem(tr("File path"), headerId(Header::FilePath));
    m_header->addItem(tr("Date"), headerId(Header::Date));
    page->addWidget(pref::row(tr("Header"), m_header));

    m_footer = combo(QStringLiteral("footer"));
    m_footer->addItem(tr("None"), footerId(Footer::None));
    m_footer->addItem(tr("Page number"), footerId(Footer::PageNumber));
    m_footer->addItem(tr("Page 1 of %1").arg(1), footerId(Footer::PageOfTotal));
    m_footer->addItem(tr("File name and page"), footerId(Footer::FileNameAndPage));
    page->addWidget(pref::row(tr("Footer"), m_footer));

    // A section that can be hidden: its heading and rows in a box of their own.
    const auto section = [&](const QString &name) {
        auto *box = new QWidget;
        box->setObjectName(name);
        auto *layout = new QVBoxLayout(box);
        layout->setContentsMargins(0, 0, 0, 0);
        layout->setSpacing(2);
        layout->addSpacing(10);
        page->addWidget(box);
        return layout;
    };

    if (m_document.markdown) {
        QVBoxLayout *markdown = section(QStringLiteral("markdownSection"));
        markdown->addWidget(pref::heading(tr("Markdown")));
        m_markdownMode = combo(QStringLiteral("markdownMode"));
        m_markdownMode->addItem(tr("As shown in Visual"), QStringLiteral("visual"));
        m_markdownMode->addItem(tr("Source text"), QStringLiteral("source"));
        markdown->addWidget(pref::row(tr("Print"), m_markdownMode));
        m_renderedRows = new QWidget;
        auto *rows = new QVBoxLayout(m_renderedRows);
        rows->setContentsMargins(0, 0, 0, 0);
        rows->setSpacing(2);
        m_columns = combo(QStringLiteral("columns"));
        m_columns->addItem(tr("One"), 1);
        m_columns->addItem(tr("Two"), 2);
        rows->addWidget(pref::row(tr("Columns"), m_columns));
        m_linkAddresses = toggle(QStringLiteral("linkAddresses"));
        m_linkAddresses->setToolTip(tr("Print the address of each link after its text"));
        rows->addWidget(pref::row(tr("Show link addresses"), m_linkAddresses));
        m_textSize = combo(QStringLiteral("textSize"));
        for (const int percent : {90, 100, 110})
            m_textSize->addItem(tr("%1%").arg(percent), percent);
        m_textSize->setToolTip(tr("Of the text size in Visual mode"));
        rows->addWidget(pref::row(tr("Text size"), m_textSize));
        markdown->addWidget(m_renderedRows);
    }

    QVBoxLayout *text = section(QStringLiteral("textSection"));
    m_textSection = text->parentWidget();
    text->addWidget(pref::heading(tr("Text")));
    m_lineNumbers = toggle(QStringLiteral("lineNumbers"));
    text->addWidget(pref::row(tr("Line numbers"), m_lineNumbers));
    m_wrap = toggle(QStringLiteral("wrap"));
    text->addWidget(pref::row(tr("Wrap long lines"), m_wrap));
    m_fontSize = combo(QStringLiteral("fontSize"));
    for (const int size : {7, 8, 9, 10, 11, 12, 14, 16, 18})
        m_fontSize->addItem(tr("%1 pt").arg(size), size);
    text->addWidget(pref::row(tr("Font size"), m_fontSize));
}

void PrintDialog::loadSettings()
{
    const Settings &settings = Settings::instance();
    const QSignalBlocker blockers[] = {QSignalBlocker(m_paper), QSignalBlocker(m_orientation),
                                       QSignalBlocker(m_margins), QSignalBlocker(m_header),
                                       QSignalBlocker(m_footer), QSignalBlocker(m_fontSize),
                                       QSignalBlocker(m_lineNumbers), QSignalBlocker(m_wrap),
                                       QSignalBlocker(m_markdownMode), QSignalBlocker(m_columns),
                                       QSignalBlocker(m_linkAddresses), QSignalBlocker(m_textSize)};
    // The paper chosen last time, else the printer's or the locale's.
    QPageSize paper = paperFromKey(settings.text(key::printPaper));
    if (!paper.isValid() || paper.id() == QPageSize::Custom)
        paper = defaultPaper();
    if (paper.id() == QPageSize::Custom)
        paper = paperForLocale(QLocale::system());
    if (m_paper->findData(int(paper.id())) < 0)
        m_paper->addItem(paper.name(), int(paper.id()));
    selectData(m_paper, int(paper.id()));
    selectData(m_orientation, settings.text(key::printOrientation));
    selectData(m_margins, marginsId(marginsFromId(settings.text(key::printMargins))));
    // Markdown files have a header choice of their own: their title by default.
    const QString header = settings.text(m_document.markdown ? key::printMarkdownHeader : key::printHeader);
    if (m_header->findData(header) >= 0)
        selectData(m_header, header);
    else if (m_document.markdown && !m_document.info.title.isEmpty())
        selectData(m_header, headerId(Header::DocumentTitle));
    else
        selectData(m_header, headerId(Header::FileNameAndDate));
    selectData(m_footer, footerId(footerFromId(settings.text(key::printFooter))));
    const int size = settings.number(key::printFontSize);
    if (size > 0 && m_fontSize->findData(size) < 0) {
        int at = 0;
        while (at < m_fontSize->count() && m_fontSize->itemData(at).toInt() < size)
            ++at;
        m_fontSize->insertItem(at, tr("%1 pt").arg(size), size);
    }
    selectData(m_fontSize, size > 0 ? size : 10);
    m_lineNumbers->setChecked(settings.flag(key::printLineNumbers));
    m_wrap->setChecked(settings.flag(key::printWrap));
    if (m_markdownMode) {
        selectData(m_markdownMode, settings.text(key::printMarkdown));
        selectData(m_columns, qBound(1, settings.number(key::printColumns), 2));
        m_linkAddresses->setChecked(settings.flag(key::printLinkAddresses));
        selectData(m_textSize, settings.number(key::printTextSize));
        if (m_textSize->currentIndex() < 0)
            selectData(m_textSize, 100);
        // The sources were made from the settings before these were read.
        makeSources();
    }
}

void PrintDialog::saveSettings() const
{
    Settings &settings = Settings::instance();
    const Settings::ChangeBatch batch;
    settings.setValue(m_document.markdown ? key::printMarkdownHeader : key::printHeader, m_header->currentData());
    if (m_markdownMode) {
        settings.setValue(key::printMarkdown, m_markdownMode->currentData());
        settings.setValue(key::printColumns, m_columns->currentData());
        settings.setValue(key::printLinkAddresses, m_linkAddresses->isChecked());
        settings.setValue(key::printTextSize, m_textSize->currentData());
    }
    settings.setValue(key::printFooter, m_footer->currentData());
    settings.setValue(key::printLineNumbers, m_lineNumbers->isChecked());
    settings.setValue(key::printWrap, m_wrap->isChecked());
    settings.setValue(key::printFontSize, m_fontSize->currentData());
    settings.setValue(key::printMargins, m_margins->currentData());
    settings.setValue(key::printOrientation, m_orientation->currentData());
    settings.setValue(key::printPaper, QPageSize::key(QPageSize::PageSizeId(m_paper->currentData().toInt())));
}

const PageSource &PrintDialog::source() const
{
    return range() == Range::Selection && m_selectionSource ? *m_selectionSource : *m_source;
}

PrintDialog::Range PrintDialog::range() const
{
    return m_range ? Range(m_range->currentData().toInt()) : Range::All;
}

QList<int> PrintDialog::pagesToPrint() const
{
    return m_pages;
}

void PrintDialog::refresh()
{
    m_setup.paper = QPageSize(QPageSize::PageSizeId(m_paper->currentData().toInt()));
    m_setup.orientation = m_orientation->currentData().toString() == QLatin1String("landscape")
                              ? QPageLayout::Landscape : QPageLayout::Portrait;
    m_setup.margins = marginsFromId(m_margins->currentData().toString());
    m_setup.header = headerFromId(m_header->currentData().toString());
    m_setup.footer = footerFromId(m_footer->currentData().toString());

    const QSizeF content = m_setup.contentRect().size();
    beginPaginate(*m_source, 1, content);
    if (m_selectionSource && range() == Range::Selection)
        beginPaginate(*m_selectionSource, m_selectionFirstLine, content);
    // The first pages now, the rest between the window's events.
    if (layOutSome(firstLayoutStep) || m_busy)
        m_layoutTimer->stop();
    else
        m_layoutTimer->start();
    updatePages(true);
}

bool PrintDialog::laidOut() const
{
    // (Current page and custom ranges print from the whole document's pages.)
    return source().isComplete();
}

bool PrintDialog::layOutSome(int milliseconds)
{
    QElapsedTimer timer;
    timer.start();
    PageSource &shown = range() == Range::Selection && m_selectionSource ? *m_selectionSource : *m_source;
    if (shown.paginateMore(milliseconds) && &shown != m_source.get() && !m_source->isComplete())
        m_source->paginateMore(qMax<qint64>(0, milliseconds - timer.elapsed()));
    return laidOut();
}

void PrintDialog::layOutStep()
{
    if (m_busy) {
        m_layoutTimer->stop();
        return;
    }
    const int before = source().pageCount();
    const bool done = layOutSome(layoutStep);
    if (done)
        m_layoutTimer->stop();
    // The page shown was not laid out yet; or now its footer has the count.
    const bool arrived = m_previewPage >= before && m_previewPage < source().pageCount();
    updatePages(done || arrived);
}

void PrintDialog::updatePages(bool redraw)
{
    const bool complete = laidOut();
    const Range chosen = range();
    m_customRow->setVisible(chosen == Range::Custom);
    QString error;
    const int previewPage = m_previewPage;
    switch (chosen) {
    case Range::All:
    case Range::Selection:
        m_pages = allPages(source()); // (So far.)
        break;
    case Range::CurrentPage:
        m_pages.clear();
        if (m_source->hasPageAt(m_document.caretPosition))
            m_pages = {caretPage(*m_source)};
        break;
    case Range::Custom:
        // (Its page numbers are checked against the count once it is known.)
        m_pages.clear();
        if (complete) {
            m_pages = parsePageRanges(m_custom->text(), m_source->pageCount(), &error);
            // Nothing typed yet is not a mistake to point out.
            if (m_custom->text().trimmed().isEmpty())
                error.clear();
        }
        break;
    }
    m_customError->setText(error);
    m_customError->setVisible(chosen == Range::Custom && !error.isEmpty());
    updateButtons();
    m_footer->setItemText(m_footer->findData(footerId(Footer::PageOfTotal)),
                          tr("Page 1 of %1").arg(complete ? QString::number(source().pageCount()) : QStringLiteral("…")));

    if ((complete || chosen == Range::CurrentPage) && !m_pages.isEmpty() && !m_pages.contains(m_previewPage))
        m_previewPage = m_pages.constFirst();
    if (complete)
        m_previewPage = qBound(0, m_previewPage, source().pageCount() - 1);
    updatePreview(redraw || m_previewPage != previewPage);
    updateStatus();
}

void PrintDialog::updatePreview(bool redraw)
{
    const bool complete = laidOut();
    const int total = source().pageCount();
    const QList<int> shown = m_pages.isEmpty() ? allPages(source()) : m_pages;
    const qsizetype at = shown.indexOf(m_previewPage);
    m_previous->setEnabled(at > 0);
    m_next->setEnabled(at >= 0 && at + 1 < shown.size());
    const QString count = complete ? QString::number(total) : QStringLiteral("…");
    const bool some = !m_pages.isEmpty()
                      && (complete ? m_pages.size() != total
                                   : range() == Range::CurrentPage || range() == Range::Custom);
    if (!some)
        m_pageLabel->setText(tr("Page %1 of %2").arg(QString::number(m_previewPage + 1), count));
    else
        m_pageLabel->setText(tr("Page %1 of %2 · %3 to print")
                                 .arg(QString::number(m_previewPage + 1), count, QString::number(m_pages.size())));
    m_preview->setPaper(m_setup.paperSize());
    if (redraw) {
        m_preview->invalidate();
        Q_EMIT previewChanged();
    }
}

void PrintDialog::updateStatus()
{
    QStringList parts;
    if (!laidOut())
        parts.append(tr("Laying out pages…"));
    if (const auto *markdown = dynamic_cast<const MarkdownSource *>(&source())) {
        if (const qsizetype count = markdown->downloading().size(); count > 0)
            parts.append(count == 1 ? tr("Downloading 1 picture…") : tr("Downloading %1 pictures…").arg(count));
    }
    m_status->setText(parts.join(QStringLiteral(" · ")));
    m_status->setVisible(!parts.isEmpty());
}

void PrintDialog::showPage(int page)
{
    m_previewPage = qBound(0, page, source().pageCount() - 1);
    updatePreview(true);
}

void PrintDialog::stepPage(int delta)
{
    const QList<int> shown = m_pages.isEmpty() ? allPages(source()) : m_pages;
    const qsizetype at = shown.indexOf(m_previewPage);
    if (at < 0)
        return;
    const qsizetype to = at + delta;
    if (to >= 0 && to < shown.size())
        showPage(shown.at(to));
}

QString PrintDialog::suggestedPdfPath() const
{
    const QString name = m_document.info.name.isEmpty() ? tr("Untitled") : m_document.info.name;
    if (m_document.info.path.isEmpty()) {
        const QString documents = QStandardPaths::writableLocation(QStandardPaths::DocumentsLocation);
        return QDir(documents.isEmpty() ? QDir::homePath() : documents).filePath(name + QStringLiteral(".pdf"));
    }
    const QFileInfo file(m_document.info.path);
    return file.dir().filePath(file.completeBaseName() + QStringLiteral(".pdf"));
}

bool PrintDialog::writePdf(const QString &fileName, QString *error)
{
    const auto fail = [&](const QString &reason) {
        if (error) {
            *error = tr("Could not write “%1”.").arg(QDir::toNativeSeparators(fileName));
            if (!reason.isEmpty())
                *error += u' ' + reason;
        }
        return false;
    };
    if (m_busy || (m_pages.isEmpty() && laidOut()))
        return fail({});
    m_cancelled = false;
    PageSource &chosen = range() == Range::Selection && m_selectionSource ? *m_selectionSource : *m_source;
    switch (layOutForPrinting(chosen, m_setup.contentRect().size())) {
    case Wait::Gone:
        return false; // The window is gone.
    case Wait::Cancelled:
        m_cancelled = true;
        refresh();
        return false;
    case Wait::Ready:
        break;
    }
    refresh(); // The pages again, if diagrams or pictures changed them.
    if (m_pages.isEmpty())
        return fail({});

    // Written beside the file and put in its place once complete: a failure
    // (a full disk) leaves an existing file as it was.
    QSaveFile file(fileName);
    if (!file.open(QIODevice::WriteOnly))
        return fail(file.errorString());
    bool painted = false;
    {
        QPdfWriter writer(&file);
        writer.setPageLayout(QPageLayout(m_setup.paper, m_setup.orientation, QMarginsF(), QPageLayout::Point));
        writer.setTitle(m_document.info.name);
        writer.setCreator(QStringLiteral("Visual Notepad"));
        painted = printPages(writer, m_setup, m_document.info, source(), m_pages);
    }
    if (!painted) {
        file.cancelWriting();
        return fail({});
    }
    if (!file.commit())
        return fail(file.errorString());
    Q_EMIT pagesPrinted(m_pages);
    saveSettings();
    return true;
}

void PrintDialog::prepareSystemPrint(QPrinter &printer, QPrintDialog &dialog) const
{
    printer.setPageSize(m_setup.paper);
    printer.setPageOrientation(m_setup.orientation);
    printer.setDocName(m_document.info.name);
    printer.setCreator(QStringLiteral("Visual Notepad"));
    QAbstractPrintDialog::PrintDialogOptions options =
        QAbstractPrintDialog::PrintPageRange | QAbstractPrintDialog::PrintShowPageSize;
    if (m_selectionSource)
        options |= QAbstractPrintDialog::PrintSelection;
    dialog.setOptions(options);
    // Selection chosen, on macOS: the job is the selection, its own pages
    // (the window gives no Selection back: see printWithSystemChoices).
    // Elsewhere the window has Selection of its own; its page numbers are
    // the whole document's.
    const bool selectionJob = range() == Range::Selection && !m_systemGivesSelection;
    dialog.setMinMax(1, (selectionJob ? source() : *m_source).pageCount());
    switch (range()) {
    case Range::All:
        printer.setPrintRange(QPrinter::AllPages);
        break;
    case Range::Selection:
        printer.setPrintRange(QPrinter::Selection);
        break;
    case Range::CurrentPage:
    case Range::Custom:
        printer.setPrintRange(QPrinter::PageRange);
        printer.setPageRanges(toRanges(m_pages));
        break;
    }
}

bool PrintDialog::printWithSystemChoices(QPrinter &printer)
{
    if (m_busy)
        return false;
    m_cancelled = false;
    PageSetup setup = m_setup;
    const QPageLayout layout = printer.pageLayout();
    if (layout.pageSize().isValid())
        setup.paper = layout.pageSize();
    setup.orientation = layout.orientation();

    // The selection's pages: chosen there (Linux, Windows: All there is the
    // whole document), or on macOS chosen here, where the system window
    // then counted the selection's pages (it never gives Selection back,
    // only All or a page range: QCocoaPrintPanelDelegate's
    // printPanelDidEnd, qprintdialog_mac.mm).
    const bool selection = m_selectionSource
                           && (printer.printRange() == QPrinter::Selection
                               || (!m_systemGivesSelection && range() == Range::Selection));
    PageSource &chosen = selection ? *m_selectionSource : *m_source;
    switch (layOutForPrinting(chosen, setup.contentRect().size())) {
    case Wait::Gone:
        return false; // The window is gone.
    case Wait::Cancelled:
        m_cancelled = true;
        refresh();
        return false;
    case Wait::Ready:
        break;
    }

    QList<int> pages;
    switch (printer.printRange()) {
    case QPrinter::AllPages:
    case QPrinter::Selection:
        // (On Linux a list typed under "Pages" comes back as AllPages:
        // CUPS picks those pages from the whole document.)
        pages = allPages(chosen);
        break;
    case QPrinter::CurrentPage:
        pages = {caretPage(chosen)};
        break;
    case QPrinter::PageRange: {
        // The system windows show only the first and last of the pages
        // chosen here (Linux and Windows: a from and a to). Left as shown,
        // the pages chosen here stand: the same numbers (a gap kept) on the
        // system window's paper, or the caret's page laid out on it.
        const QPageRanges ranges = printer.pageRanges();
        const bool ours = !selection && (range() == Range::CurrentPage || range() == Range::Custom);
        if (ours && !m_pages.isEmpty() && ranges.firstPage() == m_pages.constFirst() + 1
            && ranges.lastPage() == m_pages.constLast() + 1) {
            if (range() == Range::CurrentPage) {
                pages = {caretPage(chosen)};
            } else {
                for (const int page : std::as_const(m_pages)) {
                    if (page < chosen.pageCount())
                        pages.append(page);
                }
            }
            break;
        }
        for (int page = 1; page <= chosen.pageCount(); ++page) {
            if (ranges.contains(page))
                pages.append(page - 1);
        }
        break;
    }
    }
#if defined(Q_OS_UNIX) && !defined(Q_OS_MACOS)
    // Linux's window leaves odd or even pages ("page-set") and page numbers
    // typed under "Pages" ("page-ranges") to CUPS, which counts the pages as
    // they come (QPrintDialogPrivate::setupPrinter, qprintdialog_unix.cpp):
    // last page first, or a gap kept here, it would pick the wrong ones. So
    // they are picked here, by the document's page numbers, and taken out of
    // the job's CUPS options (PPK_CupsOptions, qcups_p.h; Qt's own
    // clearCupsOption leaves the value behind, qcups.cpp). Qt stored the
    // other parity when the range starts on an even page.
    if (printer.outputFormat() == QPrinter::NativeFormat) {
        const auto cupsOptionsKey = QPrintEngine::PrintEnginePropertyKey(0xfe00);
        QStringList options = printer.printEngine()->property(cupsOptionsKey).toStringList();
        const qsizetype before = options.size();
        pages = applyCupsPageChoices(
            pages, &options, printer.printRange() == QPrinter::PageRange && printer.fromPage() % 2 == 0);
        if (options.size() != before)
            printer.printEngine()->setProperty(cupsOptionsKey, options);
    }
#endif
    // The order is the application's to follow (QPrinter::setPageOrder), and
    // the copies too where the printer makes none itself (a PDF file:
    // QPrinter::supportsMultipleCopies; CUPS, Windows and macOS make them).
    const QList<int> order = printOrder(pages, printer.pageOrder() == QPrinter::LastPageFirst,
                                        printer.supportsMultipleCopies() ? 1 : printer.copyCount(),
                                        printer.collateCopies());
    const bool printed = !order.isEmpty() && printPages(printer, setup, m_document.info, chosen, order);
    if (printed)
        Q_EMIT pagesPrinted(order);
    refresh(); // Back to this window's paper, for the preview.
    if (printed)
        saveSettings();
    return printed;
}

void PrintDialog::saveAsPdf()
{
    if (m_busy)
        return;
    QPointer<PrintDialog> self(this);
    const QString path = QFileDialog::getSaveFileName(this, tr("Save as PDF"), suggestedPdfPath(), tr("PDF files (*.pdf)"));
    if (self && !path.isEmpty() && saveAsPdfTo(path) && self)
        accept();
}

bool PrintDialog::saveAsPdfTo(const QString &chosen)
{
    QString path = chosen;
    if (QFileInfo(path).suffix().isEmpty()) {
        // The file window asked before replacing the name it gave, not this
        // one. (QFileDialog's defaultSuffix would not help: for a native
        // window Qt adds it only after the window closed,
        // QFileDialogPrivate::userSelectedFiles, qfiledialog.cpp.)
        path += QStringLiteral(".pdf");
        if (QFileInfo::exists(path)
            && QMessageBox::question(this, tr("Save as PDF"),
                                     tr("“%1” already exists. Do you want to replace it?").arg(QFileInfo(path).fileName()),
                                     QMessageBox::Yes | QMessageBox::No, QMessageBox::No)
                   != QMessageBox::Yes)
            return false;
    }
    QPointer<PrintDialog> self(this);
    QString error;
    if (!writePdf(path, &error)) {
        if (self && !error.isEmpty())
            QMessageBox::warning(this, tr("Save as PDF"), error);
        return false;
    }
    return true;
}

void PrintDialog::next()
{
    if (m_busy)
        return;
    QPointer<PrintDialog> self(this);
    QPrinter printer(QPrinter::HighResolution);
    {
        // On the heap: were this window deleted while the system one is open
        // (by its parent), the system one would go with it.
        QPointer<QPrintDialog> dialog = new QPrintDialog(&printer, this);
        prepareSystemPrint(printer, *dialog);
        const int result = dialog->exec();
        delete dialog;
        if (!self || result != QDialog::Accepted)
            return;
    }
    const bool printed = printWithSystemChoices(printer);
    if (!self)
        return;
    if (!printed) {
        if (m_cancelled)
            return; // While it waited for pictures.
        QMessageBox::warning(this, tr("Print"), tr("Could not print “%1”.").arg(m_document.info.name));
        return;
    }
    accept();
}

} // namespace vn::print
