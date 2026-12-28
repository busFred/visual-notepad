#include "print/PrintDialog.h"
#include "print/PagePreview.h"
#include "print/PrintDialogParts.h"
#include "print/PrintSetCards.h"
#include "print/ReplacingFile.h"

#include "PlainText.h"
#include "PrefWidgets.h"
#include "Settings.h"
#include "Theme.h"
#include "TouchScrollArea.h"
#include "layouts/LayoutMenu.h"
#include "markdown/BlockRenderer.h"
#include "markdown/MathRenderer.h"
#include "markdown/RemoteImages.h"

#include <QAbstractSpinBox>
#include <QApplication>
#include <QCloseEvent>
#include <QCheckBox>
#include <QComboBox>
#include <QDir>
#include <QElapsedTimer>
#include <QEventLoop>
#include <QFileDialog>
#include <QFileInfo>
#include <QFrame>
#include <QGraphicsOpacityEffect>
#include <QHeaderView>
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
#include <QScopeGuard>
#include <QScopedValueRollback>
#include <QScreen>
#include <QScrollArea>
#include <QScrollBar>
#include <QShortcut>
#include <QSignalBlocker>
#include <QStandardItemModel>
#include <QStyledItemDelegate>
#include <QStandardPaths>
#include <QTabBar>
#include <QTabWidget>
#include <QTextCursor>
#include <QTimer>
#include <QToolButton>
#include <QTreeWidget>
#include <QTreeWidgetItemIterator>
#include <QVBoxLayout>
#include <QWheelEvent>

#include <cmath>
#include <tuple>


namespace vn::print {

namespace {

// The preview's zoom levels: 0 fits the page in the pane.
constexpr qreal zoomLevels[] = {0, 1, 1.5, 2};
constexpr int zoomLevelCount = int(std::size(zoomLevels));

} // namespace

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

// A message box whose text (a file's name, a reason from the system) is
// shown as it is, not as HTML. On the heap: were the window deleted
// meanwhile (by its parent), the box would go with it. The button clicked,
// or NoButton.
QMessageBox::StandardButton plainBox(QWidget *parent, QMessageBox::Icon icon, const QString &title, const QString &text,
                                     QMessageBox::StandardButtons buttons = QMessageBox::Ok,
                                     QMessageBox::StandardButton defaultButton = QMessageBox::NoButton)
{
    QPointer<QMessageBox> box = new QMessageBox(icon, title, text, buttons, parent);
    if (defaultButton != QMessageBox::NoButton)
        box->setDefaultButton(defaultButton);
    makePlainText(*box);
    const int answer = box->exec();
    if (!box)
        return QMessageBox::NoButton;
    delete box;
    return QMessageBox::StandardButton(answer);
}

// A page of choices in a scroll area as wide as the options pane.
constexpr int optionsWidth = 390;
constexpr int previewWidth = 356;

QScrollArea *optionsPane(const std::function<void(QVBoxLayout *)> &fill)
{
    auto *pageWidget = new QWidget;
    pageWidget->setObjectName(QStringLiteral("PrefPage"));
    auto *page = new QVBoxLayout(pageWidget);
    page->setContentsMargins(14, 4, 14, 12);
    page->setSpacing(2);
    fill(page);
    page->addStretch(1);
    pref::assignMnemonics(pageWidget, {});
    auto *scroll = new QScrollArea;
    scroll->setObjectName(QStringLiteral("PrefScroll"));
    scroll->setFrameShape(QFrame::NoFrame);
    scroll->setWidgetResizable(true);
    scroll->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    scroll->setWidget(pageWidget);
    scroll->setFixedWidth(optionsWidth);
    touch::enableKineticScrolling(scroll);
    return scroll;
}

// Point sizes: "10 pt", "10.5 pt".
QString pointsText(qreal points)
{
    return QObject::tr("%1 pt").arg(QLocale().toString(points, 'g', 3));
}

qreal halfPoints(qreal points)
{
    return std::round(points * 2) / 2;
}

// Selects `points` (to half a point) in a list of sizes, adding it where it
// goes if it is not there.
void selectPoints(QComboBox *combo, qreal points)
{
    points = halfPoints(points);
    int at = 0;
    for (; at < combo->count(); ++at) {
        const qreal value = combo->itemData(at).toDouble();
        if (value <= 0)
            continue; // (The Visual view's size.)
        if (qFuzzyCompare(value, points)) {
            combo->setCurrentIndex(at);
            return;
        }
        if (value > points)
            break;
    }
    combo->insertItem(at, pointsText(points), points);
    combo->setCurrentIndex(at);
}

enum StartKind { StartPrint, StartDefaults, StartOpen };
constexpr int kindRole = Qt::UserRole + 1;
constexpr int detailRole = Qt::UserRole + 2;

// The Printed before list: at the right of each print, muted, its pages.
class PrintsDelegate : public QStyledItemDelegate
{
public:
    explicit PrintsDelegate(QComboBox *combo)
        : QStyledItemDelegate(combo)
        , m_combo(combo)
    {
    }
    void paint(QPainter *painter, const QStyleOptionViewItem &option, const QModelIndex &index) const override
    {
        if (isSeparator(index)) {
            // As a list has them (QComboBoxDelegate, qcombobox_p.h).
            QStyleOption line;
            line.rect = option.rect;
            m_combo->style()->drawPrimitive(QStyle::PE_IndicatorToolBarSeparator, &line, painter, m_combo);
            return;
        }
        const QString detail = index.data(detailRole).toString();
        const int room = detail.isEmpty() ? 0 : option.fontMetrics.horizontalAdvance(detail) + gap;
        QStyleOptionViewItem opt(option);
        initStyleOption(&opt, index);
        // (The text ends before it; the row's background goes under both.)
        const QString text = opt.text;
        opt.text.clear();
        QStyle *style = m_combo->style();
        style->drawControl(QStyle::CE_ItemViewItem, &opt, painter, opt.widget);
        const bool chosen = opt.state & (QStyle::State_Selected | QStyle::State_MouseOver);
        const QRect rect = option.rect.adjusted(edge, 0, -edge, 0);
        painter->save();
        painter->setFont(opt.font);
        painter->setPen(theme::color(chosen ? theme::Role::menuHoverText : theme::Role::text));
        painter->drawText(rect, Qt::AlignLeft | Qt::AlignVCenter,
                          opt.fontMetrics.elidedText(text, Qt::ElideRight, rect.width() - room));
        if (!chosen)
            painter->setPen(theme::color(theme::Role::mutedText));
        painter->drawText(rect, Qt::AlignRight | Qt::AlignVCenter, detail);
        painter->restore();
    }
    QSize sizeHint(const QStyleOptionViewItem &option, const QModelIndex &index) const override
    {
        if (isSeparator(index)) {
            const int width = m_combo->style()->pixelMetric(QStyle::PM_DefaultFrameWidth, nullptr, m_combo) + 4;
            return {width, width};
        }
        QSize size = QStyledItemDelegate::sizeHint(option, index);
        if (const QString detail = index.data(detailRole).toString(); !detail.isEmpty())
            size.rwidth() += option.fontMetrics.horizontalAdvance(detail) + gap;
        return size;
    }

private:
    static bool isSeparator(const QModelIndex &index)
    {
        return index.data(Qt::AccessibleDescriptionRole).toString() == QLatin1String("separator");
    }
    static constexpr int edge = 8; // As the style sheet has the other lists' rows
    static constexpr int gap = 24;
    QComboBox *m_combo;
};

// "2026-12-28 03:15" as the user's system writes it; `seconds` where two
// prints would read the same.
QString printTimeText(const QDateTime &time, bool seconds = false)
{
    const QLocale locale;
    const QDateTime local = time.toLocalTime();
    if (!seconds)
        return locale.toString(local, QLocale::ShortFormat);
    QString format = locale.timeFormat(QLocale::ShortFormat);
    if (!format.contains(u's'))
        format.replace(QLatin1String("mm"), QLatin1String("mm:ss"));
    return locale.toString(local.date(), QLocale::ShortFormat) + u' ' + locale.toString(local.time(), format);
}

} // namespace

PrintDialog::PrintDialog(const PrintDocument &document, QWidget *parent)
    : QDialog(parent, Qt::Window)
    , m_document(document)
{
    setObjectName(QStringLiteral("PrintDialog"));
    setWindowTitle(tr("Save as PDF / Print"));

    // A Markdown file's title (its first heading), for the header.
    if (m_document.markdown && m_document.diagram == folding::DiagramLanguage::None && m_document.info.title.isEmpty())
        m_document.info.title = MarkdownSource::titleOf(m_document.text);
    if (m_document.markdown && !m_document.baseDirectory.isEmpty())
        m_baseDirectory = m_document.baseDirectory;
    else if (m_document.markdown && !m_document.info.path.isEmpty())
        m_baseDirectory = QFileInfo(m_document.info.path).absolutePath();

    auto *outer = new QVBoxLayout(this);
    outer->setContentsMargins(12, 12, 12, 12);
    outer->setSpacing(10);

    // The choices on the left, the preview on the right: for a Markdown file
    // in each tab (the preview goes with the tab shown).
    m_previewPane = buildPreviewPane();
    if (m_document.markdown) {
        m_tabs = new QTabWidget(this);
        m_tabs->setObjectName(QStringLiteral("PrintTabs"));
        m_tabs->setDocumentMode(false);
        m_tabs->tabBar()->setExpanding(false);
        m_tabs->tabBar()->setDrawBase(false);
        const auto addTab = [this](const QString &title, const QString &name,
                                   void (PrintDialog::*build)(QVBoxLayout *)) {
            auto *tab = new QWidget;
            tab->setObjectName(name);
            auto *row = new QHBoxLayout(tab);
            row->setContentsMargins(0, 0, 0, 0);
            row->setSpacing(0);
            row->addWidget(optionsPane([this, build](QVBoxLayout *page) { (this->*build)(page); }));
            m_tabs->addTab(tab, title);
        };
        addTab(tr("Page and Text"), QStringLiteral("pageTab"), &PrintDialog::buildPageOptions);
        addTab(tr("Figures and Tables"), QStringLiteral("figuresTab"), &PrintDialog::buildFiguresOptions);
        // The list of figures and tables before their choices.
        static_cast<QHBoxLayout *>(m_tabs->widget(1)->layout())->insertWidget(0, m_itemList);
        addTab(tr("Code and More"), QStringLiteral("codeTab"), &PrintDialog::buildCodeOptions);
        tabChanged(0);
        connect(m_tabs, &QTabWidget::currentChanged, this, &PrintDialog::tabChanged);
        m_frame = m_tabs;
        outer->addWidget(m_tabs, 1);
    } else {
        auto *frame = new QFrame(this);
        m_frame = frame;
        frame->setObjectName(QStringLiteral("PrefFrame"));
        auto *frameLayout = new QHBoxLayout(frame);
        frameLayout->setContentsMargins(1, 1, 1, 1);
        frameLayout->setSpacing(0);
        frameLayout->addWidget(optionsPane([this](QVBoxLayout *page) { buildPageOptions(page); }));
        frameLayout->addWidget(m_previewPane, 1);
        outer->addWidget(frame, 1);
    }

    auto *buttons = new QHBoxLayout;
    m_pdfButton = pref::textButton(tr("Save as PDF…"), QStringLiteral("pdf"), this);
    auto *cancel = pref::textButton(tr("Cancel"), QStringLiteral("cancel"), this);
    m_cancelButton = cancel;
    m_nextButton = pref::textButton(tr("Next"), QStringLiteral("next"), this);
    m_nextButton->setToolTip(tr("Choose the printer in the system print window"));
    m_nextButton->setDefault(true);
    m_restoreButton = pref::textButton(tr("Restore all defaults"), QStringLiteral("restoreDefaults"), this);
    m_restoreButton->setToolTip(tr("Set every choice back to the app's defaults"));
    buttons->addWidget(m_pdfButton);
    buttons->addWidget(m_restoreButton);
    buttons->addStretch(1);
    buttons->addWidget(cancel);
    buttons->addWidget(m_nextButton);
    outer->addLayout(buttons);

    // The choices to start from: the document's last print, else the last used.
    if (keepsPrints())
        m_records = records().list();
    if (!m_records.isEmpty())
        startFrom(m_records.constFirst().settings, idOf(m_records.constFirst()));
    else
        startFrom(PrintSettings::lastUsed(m_document.markdown), {});
    // All pages at first: a range left from the last print would be missed
    // easily. It comes back when that print is chosen (m_started has it).
    if (m_started.range != QLatin1String("all")) {
        PrintSettings whole = m_started;
        whole.range = QStringLiteral("all");
        whole.customPages.clear();
        applySettings(whole);
    }
    m_state = state();

    // (An item's own choices change only it: see buildFiguresOptions.)
    const auto itemControl = [](const QWidget *widget) { return widget->property(itemControlProperty).toBool(); };
    const QList<QComboBox *> combos = findChildren<QComboBox *>();
    for (QComboBox *combo : combos) {
        if (combo != m_printedBefore && combo != m_zoom && combo != m_markdownMode && !itemControl(combo))
            connect(combo, &QComboBox::currentIndexChanged, this, &PrintDialog::choicesChanged);
    }
    for (QAbstractButton *button : findChildren<QAbstractButton *>()) {
        if (dynamic_cast<pref::Switch *>(button) && !itemControl(button))
            connect(button, &QAbstractButton::toggled, this, &PrintDialog::choicesChanged);
    }
    if (m_markdownMode) {
        connect(m_markdownMode, &QComboBox::currentIndexChanged, this, [this] {
            if (m_applying)
                return;
            makeSources();
            updateSections();
            refreshResets();
            endStep(m_markdownMode);
            refresh();
        });
    }
    if (m_printedBefore) {
        connect(m_printedBefore, &QComboBox::currentIndexChanged, this, &PrintDialog::printedBeforeChosen);
        // The one it started from again: changes are taken back, and its pages
        // are chosen, which the window left out when it opened.
        connect(m_printedBefore, &QComboBox::activated, this, [this](int index) {
            if (m_printedBefore->itemData(index, kindRole).toInt() != StartOpen && settings() != m_started)
                printedBeforeChosen(index);
        });
        connect(m_renameButton, &QPushButton::clicked, this, &PrintDialog::renameRecord);
        connect(m_deleteButton, &QPushButton::clicked, this, &PrintDialog::deleteRecord);
    }
    // Undo and Redo by key. A field being typed into has them first
    // (eventFilter lets them through once it has nothing to undo).
    const auto shortcut = [this](QKeySequence::StandardKey key, const QKeySequence &also, void (PrintDialog::*run)()) {
        QList<QKeySequence> keys = QKeySequence::keyBindings(key);
        if (!keys.contains(also))
            keys.append(also);
        auto *made = new QShortcut(this);
        made->setKeys(keys);
        connect(made, &QShortcut::activated, this, run);
    };
    shortcut(QKeySequence::Undo, QKeySequence(Qt::CTRL | Qt::Key_Z), &PrintDialog::undo);
    shortcut(QKeySequence::Redo, QKeySequence(Qt::CTRL | Qt::SHIFT | Qt::Key_Z), &PrintDialog::redo);
    connect(m_undoButton, &QPushButton::clicked, this, &PrintDialog::undo);
    connect(m_redoButton, &QPushButton::clicked, this, &PrintDialog::redo);
    m_custom->installEventFilter(this);
    // Typed and left (or Enter): what is typed next is another step, and the
    // field's own undo starts again.
    connect(m_custom, &QLineEdit::editingFinished, this, [this] {
        m_typing = nullptr;
        m_custom->setText(m_custom->text());
    });
    if (m_itemCaption) {
        m_itemCaption->installEventFilter(this);
        connect(m_itemCaption, &QLineEdit::textChanged, this, &PrintDialog::updateUndo);
    }
    connect(qApp, &QApplication::focusChanged, this, [this](const QWidget *old) {
        if (old && old == m_typing)
            m_typing = nullptr;
        updateUndo();
    });
    updateUndo();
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
        else if (m_previewWaits && !m_busy)
            updatePreview(true);
    };
    connect(&DiagramNotifier::instance(), &DiagramNotifier::ready, this, arrived);
    connect(&math::Notifier::instance(), &math::Notifier::ready, this, arrived);
    if (m_document.remoteImages)
        connect(&RemoteImages::instance(), &RemoteImages::ready, this, arrived);
    m_setsTimer = new QTimer(this);
    connect(m_setsTimer, &QTimer::timeout, this, &PrintDialog::setCardsStep);
    m_layoutTimer = new QTimer(this);
    m_layoutTimer->setInterval(0);
    connect(m_layoutTimer, &QTimer::timeout, this, &PrintDialog::layOutStep);
    connect(m_custom, &QLineEdit::textChanged, this, &PrintDialog::choicesChanged);
    connect(m_previous, &QToolButton::clicked, this, [this] { stepPage(-1); });
    connect(m_next, &QToolButton::clicked, this, [this] { stepPage(1); });
    connect(m_pdfButton, &QPushButton::clicked, this, &PrintDialog::saveAsPdf);
    connect(m_restoreButton, &QPushButton::clicked, this, &PrintDialog::restoreDefaults);
    connect(cancel, &QPushButton::clicked, this, &QDialog::reject);
    connect(m_nextButton, &QPushButton::clicked, this, &PrintDialog::next);

    // Room where a row has no reset button (Printed before, Page numbers), so that
    // all the controls keep one right edge, as in Preferences.
    for (QWidget *row : findChildren<QWidget *>(QStringLiteral("PrefRow"))) {
        const auto *layout = qobject_cast<QHBoxLayout *>(row->layout());
        if (layout && layout->count() == 2)
            pref::addResetRoom(row);
    }

    updateSections();
    refreshResets();
    refresh();

    // About 80% of the screen, within reason; the choices scroll on a small one.
    setMinimumSize(optionsWidth + previewWidth / 2 + 40, 320);
    QSize size(1000, 760);
    if (const QScreen *screen = parent ? parent->screen() : this->screen()) {
        const QRect available = screen->availableGeometry();
        size = QSize(qBound(optionsWidth + previewWidth + 30, int(available.width() * 0.8), 1280),
                     qBound(480, int(available.height() * 0.8), 1000))
                   .boundedTo(available.size());
    }
    resize(size.expandedTo(minimumSize()));
}

PrintDialog::~PrintDialog()
{
    // (The focus leaves its widgets as they are deleted, when it is no
    // PrintDialog any more.)
    disconnect(qApp, &QApplication::focusChanged, this, nullptr);
    m_custom->disconnect(this);
    if (m_itemCaption)
        m_itemCaption->disconnect(this);
}

QWidget *PrintDialog::buildPreviewPane()
{
    auto *pane = new QFrame;
    pane->setObjectName(QStringLiteral("PrintPreviewPane"));
    pane->setMinimumWidth(previewWidth);
    auto *paneLayout = new QVBoxLayout(pane);
    paneLayout->setContentsMargins(0, 0, 0, 10);
    paneLayout->setSpacing(6);
    // Above the page: Undo and Redo. (They leave the focus in a field being
    // typed into: what is typed there is undone first.)
    auto *steps = new QHBoxLayout;
    steps->setContentsMargins(10, 10, 10, 0);
    steps->setSpacing(8);
    m_undoButton = pref::textButton(tr("Undo"), QStringLiteral("undo"));
    m_redoButton = pref::textButton(tr("Redo"), QStringLiteral("redo"));
    for (QPushButton *button : {m_undoButton, m_redoButton})
        button->setFocusPolicy(Qt::TabFocus);
    m_undoButton->setToolTip(tr("Undo the last change of a choice (%1)")
                                 .arg(QKeySequence(Qt::CTRL | Qt::Key_Z).toString(QKeySequence::NativeText)));
    m_redoButton->setToolTip(tr("Redo the change undone last (%1)")
                                 .arg(QKeySequence(Qt::CTRL | Qt::SHIFT | Qt::Key_Z).toString(QKeySequence::NativeText)));
    steps->addStretch(1);
    steps->addWidget(m_undoButton);
    steps->addWidget(m_redoButton);
    steps->addStretch(1);
    paneLayout->addLayout(steps);
    m_previewScroll = new QScrollArea(pane);
    m_previewScroll->setObjectName(QStringLiteral("PrintPreviewScroll"));
    m_previewScroll->setFrameShape(QFrame::NoFrame);
    m_previewScroll->setWidgetResizable(true);
    m_preview = new PagePreview(m_previewScroll);
    m_preview->render = [this](int width) {
        // (A page that waits for a diagram drawn again shows it as its
        // source meanwhile; drawn again when it comes in.)
        const auto *markdown = dynamic_cast<const MarkdownSource *>(&source());
        m_previewWaits = markdown && markdown->pageWaits(m_previewPage);
        QImage image = renderPage(m_setup, m_document.info, source(), m_previewPage, width);
        // The item chosen in the Figures and Tables tab, outlined.
        if (const std::optional<QRectF> outline = itemOutline()) {
            const qreal scale = image.width() / pagePaper(m_setup, source(), m_previewPage).width();
            const qreal ratio = m_preview->devicePixelRatioF() * image.width() / width;
            QPainter painter(&image);
            painter.setRenderHint(QPainter::Antialiasing);
            QPen pen(theme::color(theme::Role::switchOn), 2.5 * ratio);
            pen.setJoinStyle(Qt::MiterJoin);
            painter.setPen(pen);
            painter.setBrush(Qt::NoBrush);
            const qreal gap = 3 * ratio;
            // (A picture being dragged is drawn from the page: no outline in it.)
            if (!m_drag)
                painter.drawRect(QRectF(outline->topLeft() * scale, outline->size() * scale).adjusted(-gap, -gap, gap, gap));
        }
        return image;
    };
    m_preview->zoomed = [this](int steps) { zoomBy(steps); };
    if (m_document.markdown) {
        m_preview->setFocusPolicy(Qt::StrongFocus);
        m_preview->pointer = [this](QEvent::Type type, const QPointF &at) { pagePointer(type, at); };
        m_preview->key = [this](QKeyEvent *event) { return pageKey(event); };
        m_preview->over = [this](QPainter &painter) { paintOverPage(painter); };
    }
    m_previewScroll->setWidget(m_preview);
    touch::enableKineticScrolling(m_previewScroll);
    paneLayout->addWidget(m_previewScroll, 1);

    // Under it: the page shown, and the zoom.
    auto *nav = new QHBoxLayout;
    nav->setContentsMargins(10, 0, 10, 0);
    nav->setSpacing(8);
    m_previous = pref::smallButton(QStringLiteral("‹"), QStringLiteral("previousPage"));
    m_previous->setToolTip(tr("Previous page"));
    m_next = pref::smallButton(QStringLiteral("›"), QStringLiteral("nextPage"));
    m_next->setToolTip(tr("Next page"));
    m_pageLabel = new QLabel;
    m_pageLabel->setObjectName(QStringLiteral("PrintPageLabel"));
    m_pageLabel->setAlignment(Qt::AlignCenter);
    m_zoomOut = pref::smallButton(QStringLiteral("−"), QStringLiteral("zoomOut"));
    m_zoomOut->setToolTip(tr("Zoom out"));
    m_zoomIn = pref::smallButton(QStringLiteral("+"), QStringLiteral("zoomIn"));
    m_zoomIn->setToolTip(tr("Zoom in"));
    m_zoom = pref::comboBox(96);
    m_zoom->setObjectName(QStringLiteral("zoom"));
    m_zoom->setToolTip(tr("Zoom (Ctrl + the mouse wheel over the page)"));
    for (const qreal level : zoomLevels)
        m_zoom->addItem(level == 0 ? tr("Fit page") : tr("%1%").arg(qRound(level * 100)), level);
    nav->addStretch(1);
    nav->addWidget(m_previous);
    nav->addWidget(m_pageLabel);
    nav->addWidget(m_next);
    nav->addSpacing(10);
    nav->addWidget(m_zoomOut);
    nav->addWidget(m_zoom);
    nav->addWidget(m_zoomIn);
    nav->addStretch(1);
    paneLayout->addLayout(nav);
    connect(m_zoom, &QComboBox::currentIndexChanged, this, [this](int index) {
        if (index >= 0)
            setZoom(m_zoom->itemData(index).toReal());
    });
    connect(m_zoomOut, &QToolButton::clicked, this, [this] { zoomBy(-1); });
    connect(m_zoomIn, &QToolButton::clicked, this, [this] { zoomBy(1); });
    setZoom(0);

    // Under that: what is not on the pages yet. Its room is kept when it is
    // hidden, so that the page does not move.
    m_status = new QLabel;
    m_status->setObjectName(QStringLiteral("PrintStatus"));
    m_status->setAlignment(Qt::AlignCenter);
    QSizePolicy policy = m_status->sizePolicy();
    policy.setRetainSizeWhenHidden(m_document.markdown);
    m_status->setSizePolicy(policy);
    m_status->hide();
    paneLayout->addWidget(m_status);
    return pane;
}

void PrintDialog::tabChanged(int index)
{
    QWidget *tab = m_tabs ? m_tabs->widget(index) : nullptr;
    if (!tab)
        return;
    auto *row = static_cast<QHBoxLayout *>(tab->layout());
    if (m_previewPane->parentWidget() != tab) {
        row->addWidget(m_previewPane, 1);
        m_previewPane->show(); // (Hidden by the move.)
    }
    // The chosen figure or table outlined, in its tab only.
    if (m_itemList && m_source) {
        if (index == 1)
            updateItemList();
        m_preview->invalidate();
    }
}

qreal PrintDialog::zoom() const
{
    return m_preview->zoom();
}

void PrintDialog::setZoom(qreal zoom)
{
    int level = 0;
    for (int i = 0; i < zoomLevelCount; ++i) {
        if (qFuzzyCompare(1 + zoomLevels[i], 1 + zoom))
            level = i;
    }
    {
        const QSignalBlocker blocker(m_zoom);
        m_zoom->setCurrentIndex(level);
    }
    // The middle of what shows stays in the middle.
    QScrollBar *h = m_previewScroll->horizontalScrollBar();
    QScrollBar *v = m_previewScroll->verticalScrollBar();
    const auto share = [](const QScrollBar *bar) {
        return bar->maximum() > 0 ? (bar->value() + bar->pageStep() / 2.0) / (bar->maximum() + bar->pageStep()) : 0.5;
    };
    // (From the fitted page: its top left, where the text starts.)
    const bool fitted = m_preview->zoom() <= 0;
    const qreal x = fitted ? 0 : share(h);
    const qreal y = fitted ? 0 : share(v);
    m_preview->setZoom(zoomLevels[level]);
    m_zoomOut->setEnabled(level > 0);
    m_zoomIn->setEnabled(level + 1 < zoomLevelCount);
    // (Now, not when the scroll area next lays itself out: the scroll bars too.)
    m_preview->resize(m_preview->minimumSize().expandedTo(m_previewScroll->viewport()->size()));
    if (zoomLevels[level] > 0 && fitted) {
        const qreal pixels = zoomLevels[level] * m_preview->logicalDpiX() / 72.0;
        h->setValue(qRound(m_setup.contentRect().left() * pixels - PagePreview::margin));
        v->setValue(0);
    } else if (zoomLevels[level] > 0) {
        h->setValue(qRound(x * (h->maximum() + h->pageStep()) - h->pageStep() / 2.0));
        v->setValue(qRound(y * (v->maximum() + v->pageStep()) - v->pageStep() / 2.0));
    }
}

void PrintDialog::zoomBy(int steps)
{
    int level = m_zoom->currentIndex();
    level = qBound(0, level + steps, zoomLevelCount - 1);
    setZoom(zoomLevels[level]);
}

QWidget *PrintDialog::previewWidget() const
{
    return m_preview;
}

std::unique_ptr<PageSource> PrintDialog::makeSource(const QString &text, int firstLineNumber) const
{
    if (printsRendered())
        return std::make_unique<MarkdownSource>(text, markdownOptions());
    return std::make_unique<PlainTextSource>(text, textOptions(firstLineNumber));
}

void PrintDialog::makeSources()
{
    m_source = makeSource(m_document.text, 1);
    m_documentItems.reset();
    m_algorithmStyle.reset();
    m_selectionSource.reset();
    if (m_document.selectionEnd > m_document.selectionStart) {
        const int start = qBound(0, m_document.selectionStart, int(m_document.text.size()));
        const int end = qBound(start, m_document.selectionEnd, int(m_document.text.size()));
        m_selectionFirstLine = int(QStringView(m_document.text).left(start).count(u'\n')) + 1;
        if (printsRendered() && m_document.diagram != folding::DiagramLanguage::None) {
            // (Part of a diagram is none: all of it.)
            m_selectionFirstLine = 1;
            m_selectionSource = makeSource(m_document.text, 1);
        } else if (printsRendered()) {
            // With the link and footnote definitions it needs.
            if (!m_selectionMade) {
                m_selectionText = MarkdownSource::selectionText(m_document.text, start, end, &m_selectionAdded);
                m_selectionMade = true;
            }
            m_selectionSource = std::make_unique<MarkdownSource>(m_selectionText, selectionOptions(), m_selectionAdded);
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
    if (!m_columns)
        return markdownOptions({}, m_setup);
    return markdownOptions(settings(), m_printing ? *m_printing : m_setup);
}

MarkdownSource::Options PrintDialog::markdownOptions(const PrintSettings &s, const PageSetup &page) const
{
    MarkdownSource::Options options;
    options.baseDirectory = m_baseDirectory;
    options.rareImages = m_document.rareImages;
    options.remoteImages = m_document.remoteImages;
    options.diagram = m_document.diagram;
    if (!m_columns)
        return options;
    options.columns = s.columns;
    options.linkAddresses = s.linkAddresses == LinkAddresses::After;
    options.linkFootnotes = s.linkAddresses == LinkAddresses::Footnotes;
    options.justifyText = s.justifyText;
    options.sizes = s.sizes;
    options.codeLines = s.codeLines;
    options.codeLineNumbers = s.codeLineNumbers;
    options.codeColors = s.codeColors;
    options.codeShading = s.codeShading;
    options.numberEquations = s.numberEquations;
    options.breakBeforeTopHeading = s.breakBeforeTopHeading;
    options.breakAtRules = s.breakAtRules;
    options.frontMatter = s.frontMatter;
    options.taskBoxes = s.taskBoxes;
    options.numberFigures = s.numberFigures;
    options.captions = s.captions == Captions::Description;
    options.mentionMoved = s.mentionMoved && s.numberFigures;
    options.picturesTogether = s.picturesTogether;
    options.wrapNarrow = s.wrapNarrow && m_document.diagram == folding::DiagramLanguage::None; // (No text to go around it: centred.)
    options.items = s.itemChoices();
    options.figureScales = m_document.figureScales;
    options.paper = page.paperSize();
    options.margins = page.margin();
    options.printerMargins = m_printing ? m_printerMargins : QMarginsF();
    options.sidewaysEquations = s.wideEquations == WideEquations::Sideways;
    options.footnotesAtPageBottom = s.footnotes == FootnotePlace::PageBottom;
    options.avoidSingleLines = s.avoidSingleLines;
    options.fitPages = s.fitPages;
    return options;
}

MarkdownSource::Options PrintDialog::selectionOptions() const
{
    MarkdownSource::Options options = markdownOptions();
    if (!m_documentItems || m_documentItemsFrontMatter != options.frontMatter) {
        m_documentItems = MarkdownSource::documentItems(m_document.text, options);
        m_documentItemsFrontMatter = options.frontMatter;
    }
    options.documentLine = m_selectionFirstLine - 1;
    options.documentItems = m_documentItems;
    if (m_document.diagram == folding::DiagramLanguage::None) {
        if (!m_algorithmStyle) {
            const QByteArray utf8 = m_document.text.toUtf8();
            m_algorithmStyle = core::algorithm_style(rust::Str(utf8.constData(), utf8.size()));
        }
        options.algorithmStyle = *m_algorithmStyle;
    }
    return options;
}

QList<MarkdownSource::Item> PrintDialog::items() const
{
    const auto *markdown = dynamic_cast<const MarkdownSource *>(m_source.get());
    return markdown ? markdown->items() : QList<MarkdownSource::Item>();
}

ItemChoices PrintDialog::itemChoices(const QString &id) const
{
    const auto *markdown = dynamic_cast<const MarkdownSource *>(m_source.get());
    if (markdown) {
        const QList<MarkdownSource::Item> &all = markdown->items();
        for (int i = 0; i < all.size(); ++i) {
            if (all.at(i).id == id)
                return markdown->choicesFor(i);
        }
        for (int g = 0; g < markdown->groups().size(); ++g) {
            if (markdown->groups().at(g).id == id)
                return markdown->groupChoicesFor(g);
        }
    }
    ItemChoices none;
    none.id = id;
    return none;
}

void PrintDialog::setItemChoices(const ItemChoices &choices, bool step)
{
    setItemsChoices({choices}, step);
}

void PrintDialog::setItemsChoices(const QList<ItemChoices> &choices, bool step)
{
    const QJsonArray before = m_items;
    for (const ItemChoices &c : choices)
        storeItemChoices(c);
    if (m_items == before)
        return;
    if (step)
        endStep(qobject_cast<QWidget *>(sender()));
    refreshResets();
    refresh();
}

void PrintDialog::beginPaginate(PageSource &source, int firstLine, const QSizeF &content) const
{
    if (auto *text = dynamic_cast<PlainTextSource *>(&source))
        text->setOptions(textOptions(firstLine));
    else if (auto *markdown = dynamic_cast<MarkdownSource *>(&source))
        markdown->setOptions(&source == m_selectionSource.get() ? selectionOptions() : markdownOptions());
    source.beginPaginate(content);
}

void PrintDialog::updateSections()
{
    if (!m_markdownMode)
        return;
    const bool rendered = printsRendered();
    m_textSection->setVisible(!rendered);
    m_renderedRows->setVisible(rendered);
    m_figuresSection->setVisible(rendered);
    m_sizesSection->setVisible(rendered);
    // The other tabs are for printing as the Visual view shows it.
    m_tabs->setTabEnabled(1, rendered);
    m_tabs->setTabEnabled(2, rendered);
    const QString why = rendered ? QString() : tr("For printing as shown in Visual");
    m_tabs->setTabToolTip(1, why);
    m_tabs->setTabToolTip(2, why);
}

void PrintDialog::choicesChanged()
{
    if (m_applying)
        return;
    updateSizes();
    refreshResets();
    endStep(qobject_cast<QWidget *>(sender()));
    refresh();
}

const PrintSettings &PrintDialog::defaults() const
{
    if (!m_defaults) {
        PrintSettings d = PrintSettings::builtInDefaults(m_document.markdown);
        // A Markdown file has its title for the header if it has one (as applySettings shows it).
        if (m_document.markdown && m_document.info.title.isEmpty())
            d.header = headerId(Header::FileNameAndDate);
        // The paper the window shows for no choice of paper.
        QPageSize paper = defaultPaper();
        if (paper.id() == QPageSize::Custom)
            paper = paperForLocale(QLocale::system());
        if (m_paper->findData(int(paper.id())) < 0)
            m_paper->addItem(paper.name(), int(paper.id()));
        d.paper = QPageSize::key(paper.id());
        m_defaults = d;
    }
    return *m_defaults;
}

MarkdownSource::Item PrintDialog::selectedItemInfo() const
{
    const int index = selectedIndex();
    return index < 0 ? MarkdownSource::Item() : items().at(index);
}

QToolButton *PrintDialog::addReset(QWidget *row, const QString &name, const std::function<bool()> &changed,
                                   const std::function<QString()> &defaultText, const std::function<void()> &restore)
{
    QToolButton *button = pref::addResetButton(row, name);
    m_resets.append({button, changed, defaultText});
    connect(button, &QToolButton::clicked, this, restore);
    return button;
}

QWidget *PrintDialog::withReset(QWidget *row, QWidget *control, const std::function<QVariant(const PrintSettings &)> &defaultOf)
{
    auto *combo = qobject_cast<QComboBox *>(control);
    auto *toggle = qobject_cast<QAbstractButton *>(control);
    const auto value = [combo, toggle]() -> QVariant { return combo ? combo->currentData() : QVariant(toggle->isChecked()); };
    const auto defaultValue = [this, defaultOf] { return defaultOf(defaults()); };
    addReset(
        row, control->objectName() + QStringLiteral("Reset"), [=] { return value() != defaultValue(); },
        [=] {
            if (!combo)
                return defaultValue().toBool() ? tr("On") : tr("Off");
            const int index = combo->findData(defaultValue());
            return index >= 0 ? combo->itemText(index) : QString();
        },
        [=] {
            if (combo)
                selectData(combo, defaultValue());
            else
                toggle->setChecked(defaultValue().toBool());
        });
    return row;
}

QWidget *PrintDialog::withSizeReset(QWidget *row, QComboBox *combo, qreal TextSizes::*size)
{
    // Default: following the body text (Scale the other sizes with it).
    const auto scaled = [this, size] {
        TextSizes sizes;
        sizes.body = m_bodySize->currentData().toDouble();
        return halfPoints(sizes.resolved().*size); // (As the list shows it.)
    };
    addReset(
        row, combo->objectName() + QStringLiteral("Reset"),
        [=] { return !m_scaleSizes->isChecked() && !qFuzzyCompare(combo->currentData().toDouble(), scaled()); },
        [=] { return pointsText(scaled()); }, [=] { selectPoints(combo, scaled()); });
    return row;
}

QWidget *PrintDialog::withItemReset(QWidget *row, QWidget *control, const ItemReset &reset)
{
    auto *combo = qobject_cast<QComboBox *>(control);
    addReset(
        row, control->objectName() + QStringLiteral("Reset"),
        [=] { return !m_selectedItem.isEmpty() && reset.changed(itemChoices(m_selectedItem)); },
        [=] {
            if (!combo)
                return reset.defaultData().toBool() ? tr("On") : tr("Off");
            const int index = combo->findData(reset.defaultData());
            return index >= 0 ? combo->itemText(index) : QString();
        },
        [=] { editItem(reset.restore); });
    return row;
}

void PrintDialog::refreshResets()
{
    for (const Reset &reset : std::as_const(m_resets)) {
        const bool changed = reset.changed();
        reset.button->setVisible(changed);
        if (changed)
            reset.button->setToolTip(tr("Reset to default (%1)").arg(reset.defaultText()));
    }
}

void PrintDialog::restoreDefaults()
{
    // Every choice, those of single figures and tables too. (Printed before
    // stays as it is, as for any change.)
    applySettings(defaults());
    endStep();
}

void PrintDialog::updateSizes()
{
    if (!m_scaleSizes)
        return;
    const bool scale = m_scaleSizes->isChecked();
    if (scale) {
        // The sizes they take with the body text's.
        TextSizes sizes;
        sizes.body = m_bodySize->currentData().toDouble();
        sizes = sizes.resolved();
        for (const SizeRow &row : std::as_const(m_sizeRows)) {
            const QSignalBlocker blocker(row.combo);
            selectPoints(row.combo, sizes.*row.size);
        }
    }
    for (const SizeRow &row : std::as_const(m_sizeRows))
        row.combo->setEnabled(!scale);
}

// The window while printing waits for diagrams: no input (so neither a
// second Save nor a change of the pages being printed), and no closing (it
// would be deleted inside the wait's event loop: WA_DeleteOnClose); Cancel,
// or closing it, stops the wait and closes it after (stopWaiting).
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
    m_restoreButton->setEnabled(!busy);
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
    else if (m_printWaiting)
        stopWaiting(result);
}

void PrintDialog::closeEvent(QCloseEvent *event)
{
    if (m_busy) {
        if (m_printWaiting)
            stopWaiting(QDialog::Rejected);
        event->ignore();
        return;
    }
    QDialog::closeEvent(event);
}

void PrintDialog::stopWaiting(int result)
{
    m_stopWaiting = true;
    m_doneAfterWait = result;
    if (m_waitLoop)
        m_waitLoop->quit();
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

// Printing waiting for diagrams or pictures: the window busy; Cancel, or
// closing it, stops the wait (stopWaiting) and closes it after.
class PrintDialog::Waiting
{
public:
    explicit Waiting(PrintDialog *dialog)
        : m_dialog(dialog)
        , m_busy(dialog)
    {
        dialog->m_printWaiting = true;
        dialog->m_stopWaiting = false;
        dialog->m_cancelButton->setEnabled(true);
    }
    ~Waiting()
    {
        if (m_dialog)
            m_dialog->m_printWaiting = false;
    }
    Waiting(const Waiting &) = delete;
    Waiting &operator=(const Waiting &) = delete;
    // Gone if the window was deleted (by its parent), Cancelled if it is to
    // close (once no longer busy), else Ready.
    Wait state() const
    {
        if (!m_dialog)
            return Wait::Gone;
        if (!m_dialog->m_stopWaiting)
            return Wait::Ready;
        QTimer::singleShot(0, m_dialog, [dialog = m_dialog, result = m_dialog->m_doneAfterWait] {
            if (dialog)
                dialog->done(result);
        });
        return Wait::Cancelled;
    }
    // Until a diagram or picture comes in, or 200 ms; then state().
    Wait next()
    {
        QEventLoop loop;
        connect(&DiagramNotifier::instance(), &DiagramNotifier::ready, &loop, &QEventLoop::quit, Qt::QueuedConnection);
        connect(&math::Notifier::instance(), &math::Notifier::ready, &loop, &QEventLoop::quit, Qt::QueuedConnection);
        connect(&RemoteImages::instance(), &RemoteImages::ready, &loop, &QEventLoop::quit, Qt::QueuedConnection);
        QTimer::singleShot(200, &loop, &QEventLoop::quit);
        m_dialog->m_waitLoop = &loop;
        loop.exec();
        if (m_dialog)
            m_dialog->m_waitLoop = nullptr;
        return state();
    }

private:
    QPointer<PrintDialog> m_dialog;
    Busy m_busy;
};

PrintDialog::Wait PrintDialog::layOutForPrinting(PageSource &source, const QSizeF &content)
{
    beginPaginate(source, firstLineOf(source), content);
    auto *markdown = dynamic_cast<MarkdownSource *>(&source);
    if (!markdown || (markdown->paginateMore(firstLayoutStep) && !markdown->isPending())) {
        source.paginateMore(-1);
        return Wait::Ready;
    }
    // Waiting for diagrams has no time limit of its own. Most renders end
    // soon (merman's stop at a deadline it checks as it goes; Graphviz and
    // the legacy Mermaid renderer refuse diagrams whose estimated work is too
    // large), but none is bounded in time: Graphviz cannot be called off,
    // and the legacy renderer is only after its layout. Cancel and closing
    // the window end the wait whatever a worker does (and then close the
    // window, once it is no longer busy).
    Waiting waiting(this);
    QElapsedTimer timer;
    timer.start();
    qint64 deadline = m_downloadWait;
    bool withoutDownloads = false; // "Print Without It": diagrams only
    int laidOutForPictures = 0;
    while (true) {
        // The rest of the pages, a part at a time between the window's events.
        if (!markdown->isComplete()) {
            markdown->paginateMore(layoutStep);
            QCoreApplication::processEvents();
            if (const Wait state = waiting.state(); state != Wait::Ready)
                return state;
            continue;
        }
        updateStatus();
        if (!markdown->isPending())
            break;
        // Nothing left that would end the wait: no diagram being drawn, no
        // picture downloading. A picture in, not announced yet (it is, a
        // little later): laid out again for it, now. Else (not expected)
        // the pages print as they are.
        if (markdown->diagramsDrawing() == 0 && markdown->mathDrawing() == 0
            && (withoutDownloads || markdown->downloading().isEmpty())) {
            if (!withoutDownloads && markdown->picturesIn() && laidOutForPictures++ < 2) {
                markdown->picturesArrived();
                beginPaginate(source, firstLineOf(source), content);
                continue;
            }
            break;
        }
        if (const QList<QUrl> loading = withoutDownloads ? QList<QUrl>() : markdown->downloading();
            !loading.isEmpty() && timer.elapsed() >= deadline) {
            QPointer<PrintDialog> self(this);
            const Answer answer = askAboutDownloads(loading, timer.elapsed());
            if (answer == Answer::Gone || !self)
                return Wait::Gone;
            if (answer == Answer::Cancel)
                return Wait::Cancelled;
            if (answer == Answer::PrintWithout) {
                // What came in meanwhile prints, the rest as missing; the
                // diagrams are still waited for, laid out as before.
                withoutDownloads = true;
                markdown->picturesArrived();
                beginPaginate(source, firstLineOf(source), content);
                continue;
            }
            deadline = timer.elapsed() + m_downloadWait;
        }
        if (const Wait state = waiting.next(); state != Wait::Ready)
            return state;
        // Laid out again only if something came in: the window's handler
        // marked the arrivals of its own sources (marking them here as well
        // laid all out again every 200 ms whether or not one did).
        beginPaginate(source, firstLineOf(source), content);
    }
    return Wait::Ready;
}

PrintDialog::Wait PrintDialog::waitToPaint(const PageSource &source, int page, Waiting &waiting)
{
    const auto *markdown = dynamic_cast<const MarkdownSource *>(&source);
    if (!markdown || !markdown->pageWaits(page))
        return Wait::Ready;
    while (true) {
        if (const Wait state = waiting.next(); state != Wait::Ready)
            return state;
        if (!markdown->pageWaits(page))
            return Wait::Ready;
    }
}

std::function<bool(int)> PrintDialog::paintWhenReady(const PageSource &source, Waiting &waiting, Wait *result)
{
    *result = Wait::Ready;
    return [this, &source, &waiting, result](int page) {
        QCoreApplication::processEvents();
        *result = waiting.state();
        if (*result == Wait::Ready)
            *result = waitToPaint(source, page, waiting);
        return *result == Wait::Ready;
    };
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

namespace {

// A switch that can be off limits: greyed (a switch has no look of its own
// for that, so it is faded).
void setSwitchEnabled(pref::Switch *widget, bool enabled)
{
    widget->setEnabled(enabled);
    if (enabled) {
        widget->setGraphicsEffect(nullptr);
    } else if (!widget->graphicsEffect()) {
        auto *fade = new QGraphicsOpacityEffect(widget);
        fade->setOpacity(0.45);
        widget->setGraphicsEffect(fade);
    }
}

// A section that can be hidden: its heading and rows in a box of their own.
QVBoxLayout *section(QVBoxLayout *page, const QString &name, const QString &title)
{
    auto *box = new QWidget;
    box->setObjectName(name);
    auto *layout = new QVBoxLayout(box);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(2);
    layout->addSpacing(10);
    layout->addWidget(pref::heading(title));
    page->addWidget(box);
    return layout;
}

} // namespace

void PrintDialog::buildPageOptions(QVBoxLayout *page)
{
    bool firstHeading = true;
    const auto heading = [&](const QString &text) {
        if (!firstHeading)
            page->addSpacing(10);
        firstHeading = false;
        page->addWidget(pref::heading(text));
    };
    const auto combo = namedCombo;
    const auto toggle = namedSwitch;

    if (m_document.markdown) {
        // The ready-made sets, for a document with pictures that stand
        // together (without any the first two would print the same): see
        // updateSets.
        m_setsSection = new QWidget;
        m_setsSection->setObjectName(QStringLiteral("setsSection"));
        auto *sets = new QVBoxLayout(m_setsSection);
        sets->setContentsMargins(0, 0, 0, 10);
        sets->setSpacing(4);
        sets->addWidget(pref::heading(tr("How should it print?")));
        auto *cards = new QHBoxLayout;
        cards->setContentsMargins(0, 0, 0, 0);
        cards->setSpacing(8);
        for (const PrintSet set : printSets) {
            auto *card = new PrintSetCard(set);
            cards->addWidget(card);
            m_setCards.append({card, {}, {}, false, false});
            connect(card, &QAbstractButton::clicked, this, [this, card] {
                // (Clicked again it stays chosen: it is no switch.)
                applySettings(withSet(settings(), card->set()));
                endStep(card);
            });
        }
        cards->addStretch(1);
        sets->addLayout(cards);
        m_setsSection->hide();
        page->addWidget(m_setsSection);
    }
    if (keepsPrints()) {
        // The prints of the document, and the last choices used.
        m_savedSection = new QWidget;
        m_savedSection->setObjectName(QStringLiteral("savedSection"));
        auto *saved = new QVBoxLayout(m_savedSection);
        saved->setContentsMargins(0, 0, 0, 0);
        saved->setSpacing(2);
        saved->addWidget(pref::heading(tr("Saved settings")));
        m_printedBefore = combo(QStringLiteral("printedBefore"));
        m_printedBefore->setToolTip(tr("Sets every choice as it was for an earlier print of this document"));
        m_printedBefore->setPlaceholderText(tr("Choose a print…"));
        // (As wide as the others, however long a name is.)
        m_printedBefore->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
        m_printedBefore->view()->setItemDelegate(new PrintsDelegate(m_printedBefore));
        saved->addWidget(pref::row(tr("Printed before"), m_printedBefore));
        auto *actions = new QWidget;
        auto *actionsLayout = new QHBoxLayout(actions);
        actionsLayout->setContentsMargins(pref::rowIndent, 0, 0, 4);
        actionsLayout->setSpacing(12); // (As a row has: one right edge.)
        m_renameButton = pref::textButton(tr("Rename…"), QStringLiteral("renamePrint"));
        m_renameButton->setToolTip(tr("Give the chosen print a name"));
        m_deleteButton = pref::textButton(tr("Delete…"), QStringLiteral("deletePrint"));
        m_deleteButton->setToolTip(tr("Take the chosen print out of the list"));
        actionsLayout->addStretch(1);
        actionsLayout->addWidget(m_renameButton);
        actionsLayout->addWidget(m_deleteButton);
        pref::addResetRoom(actions);
        saved->addWidget(actions);
        page->addWidget(m_savedSection);
        firstHeading = false;
        page->addSpacing(10);
        page->addWidget(pref::heading(tr("Pages")));
    } else {
        heading(tr("Pages"));
    }
    m_range = combo(QStringLiteral("pages"));
    m_range->addItem(tr("All"), int(Range::All));
    m_range->addItem(tr("Current page"), int(Range::CurrentPage));
    m_range->addItem(tr("Selection"), int(Range::Selection));
    m_range->addItem(tr("Custom…"), int(Range::Custom));
    setItemEnabled(m_range, 2, m_document.selectionEnd > m_document.selectionStart);
    page->addWidget(withReset(pref::row(tr("Pages"), m_range), m_range,
        [](const PrintSettings &d) { return int(Range::All); }));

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
    m_customError->setTextFormat(Qt::PlainText); // (It quotes what was typed.)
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
    page->addWidget(withReset(pref::row(tr("Paper"), m_paper), m_paper,
        [](const PrintSettings &d) { return int(paperFromKey(d.paper).id()); }));

    m_orientation = combo(QStringLiteral("orientation"));
    m_orientation->addItem(tr("Portrait"), QStringLiteral("portrait"));
    m_orientation->addItem(tr("Landscape"), QStringLiteral("landscape"));
    page->addWidget(withReset(pref::row(tr("Orientation"), m_orientation), m_orientation,
        [](const PrintSettings &d) { return d.orientation; }));

    m_margins = combo(QStringLiteral("margins"));
    m_margins->addItem(tr("Normal"), marginsId(Margins::Normal));
    m_margins->addItem(tr("Narrow"), marginsId(Margins::Narrow));
    m_margins->addItem(tr("Wide"), marginsId(Margins::Wide));
    m_margins->setItemData(0, tr("1 inch all round"), Qt::ToolTipRole);
    m_margins->setItemData(1, tr("Half an inch all round"), Qt::ToolTipRole);
    m_margins->setItemData(2, tr("1 inch at the top and bottom, 2 inches at the sides"), Qt::ToolTipRole);
    page->addWidget(withReset(pref::row(tr("Margins"), m_margins), m_margins,
        [](const PrintSettings &d) { return marginsId(marginsFromId(d.margins)); }));

    heading(tr("Header and footer"));
    m_header = combo(QStringLiteral("header"));
    m_header->addItem(tr("None"), headerId(Header::None));
    if (!m_document.info.title.isEmpty())
        m_header->addItem(tr("Document title"), headerId(Header::DocumentTitle));
    m_header->addItem(tr("File name"), headerId(Header::FileName));
    m_header->addItem(tr("File name and date"), headerId(Header::FileNameAndDate));
    m_header->addItem(tr("File path"), headerId(Header::FilePath));
    m_header->addItem(tr("Date"), headerId(Header::Date));
    page->addWidget(withReset(pref::row(tr("Header"), m_header), m_header,
        [](const PrintSettings &d) { return d.header; }));

    m_footer = combo(QStringLiteral("footer"));
    m_footer->addItem(tr("None"), footerId(Footer::None));
    m_footer->addItem(tr("Page number"), footerId(Footer::PageNumber));
    m_footer->addItem(tr("Page 1 of %1").arg(1), footerId(Footer::PageOfTotal));
    m_footer->addItem(tr("File name and page"), footerId(Footer::FileNameAndPage));
    page->addWidget(withReset(pref::row(tr("Footer"), m_footer), m_footer,
        [](const PrintSettings &d) { return footerId(footerFromId(d.footer)); }));

    if (m_document.markdown) {
        QVBoxLayout *markdown = section(page, QStringLiteral("markdownSection"), tr("Markdown"));
        m_markdownMode = combo(QStringLiteral("markdownMode"));
        m_markdownMode->addItem(tr("As shown in Visual"), QStringLiteral("visual"));
        m_markdownMode->addItem(tr("Source text"), QStringLiteral("source"));
        markdown->addWidget(withReset(pref::row(tr("Print"), m_markdownMode), m_markdownMode,
        [](const PrintSettings &d) { return d.sourceText ? QStringLiteral("source") : QStringLiteral("visual"); }));
        m_renderedRows = new QWidget;
        auto *rows = new QVBoxLayout(m_renderedRows);
        rows->setContentsMargins(0, 0, 0, 0);
        rows->setSpacing(2);
        m_columns = combo(QStringLiteral("columns"));
        m_columns->addItem(tr("One"), 1);
        m_columns->addItem(tr("Two"), 2);
        rows->addWidget(withReset(pref::row(tr("Columns"), m_columns), m_columns,
        [](const PrintSettings &d) { return d.columns; }));
        m_linkAddresses = combo(QStringLiteral("linkAddresses"));
        m_linkAddresses->setToolTip(tr("Where the address of each link is printed"));
        m_linkAddresses->addItem(tr("Not shown"), linkAddressesId(LinkAddresses::None));
        m_linkAddresses->addItem(tr("After the link text"), linkAddressesId(LinkAddresses::After));
        m_linkAddresses->addItem(tr("As footnotes"), linkAddressesId(LinkAddresses::Footnotes));
        rows->addWidget(withReset(pref::row(tr("Link addresses"), m_linkAddresses), m_linkAddresses,
        [](const PrintSettings &d) { return linkAddressesId(d.linkAddresses); }));
        markdown->addWidget(m_renderedRows);

        // Figures and tables (each one's own choices: the Figures and Tables tab).
        QVBoxLayout *figures = section(page, QStringLiteral("figuresSection"), tr("Figures and tables"));
        m_figuresSection = figures->parentWidget();
        m_numberFigures = toggle(QStringLiteral("numberFigures"));
        figures->addWidget(withReset(pref::row(tr("Number them (Figure 1, Table 1)"), m_numberFigures), m_numberFigures,
        [](const PrintSettings &d) { return d.numberFigures; }));
        m_captions = combo(QStringLiteral("captions"));
        m_captions->addItem(tr("From each picture's description"), QStringLiteral("description"));
        m_captions->addItem(tr("None"), QStringLiteral("none"));
        // Wide enough for its longest choice.
        m_captions->setSizeAdjustPolicy(QComboBox::AdjustToContents);
        figures->addWidget(withReset(pref::row(tr("Captions"), m_captions), m_captions,
        [](const PrintSettings &d) { return d.captions == Captions::None ? QStringLiteral("none") : QStringLiteral("description"); }));
        // (Its name over it: its choices are long.)
        m_together = combo(QStringLiteral("picturesTogether"));
        m_together->addItem(tr("Full size, one below the other"), picturesTogetherId(PicturesOnPaper::FullSize));
        m_together->addItem(tr("Side by side while large enough"), picturesTogetherId(PicturesOnPaper::LargeEnough));
        m_together->addItem(tr("Side by side"), picturesTogetherId(PicturesOnPaper::SideBySide));
        m_together->setItemData(1, tr("No smaller than about 6 cm wide, so that small print in a chart can still be read"),
                                Qt::ToolTipRole);
        m_together->setSizeAdjustPolicy(QComboBox::AdjustToContents);
        m_togetherRow = new QWidget;
        auto *together = new QVBoxLayout(m_togetherRow);
        together->setContentsMargins(0, 4, 0, 0);
        together->setSpacing(0);
        auto *togetherLabel = new QLabel(tr("Pictures that stand together"));
        togetherLabel->setContentsMargins(pref::rowIndent, 0, 0, 0);
        togetherLabel->setBuddy(m_together);
        together->addWidget(togetherLabel);
        together->addWidget(withReset(pref::row(QString(), m_together), m_together,
        [](const PrintSettings &d) { return picturesTogetherId(d.picturesTogether); }));
        figures->addWidget(m_togetherRow);
        m_mentionMoved = toggle(QStringLiteral("mentionMoved"));
        figures->addWidget(withReset(pref::row(tr("Where a figure moved, mention it"), m_mentionMoved), m_mentionMoved,
        [](const PrintSettings &d) { return d.mentionMoved; }));
        m_wrapNarrow = toggle(QStringLiteral("wrapNarrow"));
        figures->addWidget(withReset(pref::row(tr("Wrap text around narrow pictures"), m_wrapNarrow), m_wrapNarrow,
        [](const PrintSettings &d) { return d.wrapNarrow; }));
        m_mentionMoved->setToolTip(tr("“(Figure 2)” after the paragraph before a numbered figure or table that is "
                                      "printed elsewhere"));
        // (Only numbered figures can be mentioned.)
        connect(m_numberFigures, &pref::Switch::toggled, m_mentionMoved,
                [this](bool on) { setSwitchEnabled(m_mentionMoved, on); });

        // Text size.
        QVBoxLayout *sizes = section(page, QStringLiteral("sizesSection"), tr("Text size"));
        m_sizesSection = sizes->parentWidget();
        const auto sizeCombo = [&](const QString &name, std::initializer_list<qreal> points) {
            QComboBox *box = combo(name);
            for (const qreal p : points)
                box->addItem(pointsText(p), p);
            return box;
        };
        m_bodySize = sizeCombo(QStringLiteral("bodySize"), {8, 9, 10, 10.5, 11, 12, 13, 14, 16, 18});
        m_bodySize->insertItem(0, tr("As in Visual (%1)").arg(pointsText(halfPoints(TextSizes::visualBody()))), 0.0);
        m_bodySize->setToolTip(tr("The size of the body text"));
        sizes->addWidget(withReset(pref::row(tr("Body text"), m_bodySize), m_bodySize,
        [](const PrintSettings &d) { return d.sizes.body; }));
        m_scaleSizes = toggle(QStringLiteral("scaleSizes"));
        m_scaleSizes->setToolTip(tr("Headings, code, tables, footnotes and the header and footer follow the body text"));
        sizes->addWidget(withReset(pref::row(tr("Scale the other sizes with it"), m_scaleSizes), m_scaleSizes,
        [](const PrintSettings &d) { return d.sizes.scale; }));
        m_fitPages = toggle(QStringLiteral("fitPages"));
        QWidget *fitPagesRow = pref::row(tr("Fit pages like LaTeX"), m_fitPages);
        pref::addInfo(fitPagesRow, tr("The space between paragraphs and headings stretches or shrinks a little, so a "
                                      "paragraph can stay on a page instead of moving to the next one, and pages "
                                      "end level."));
        sizes->addWidget(withReset(fitPagesRow, m_fitPages, [](const PrintSettings &d) { return d.fitPages; }));
        m_justifyText = toggle(QStringLiteral("justifyText"));
        QWidget *justifyRow = pref::row(tr("Justified text"), m_justifyText);
        pref::addInfo(justifyRow, tr("Both edges of each paragraph are straight. Long words may be divided at the end "
                                     "of a line."));
        sizes->addWidget(withReset(justifyRow, m_justifyText, [](const PrintSettings &d) { return d.justifyText; }));
        // Other sizes: shown on demand.
        auto *toggleRow = new QWidget;
        toggleRow->setObjectName(QStringLiteral("PrefRow"));
        auto *toggleLayout = new QHBoxLayout(toggleRow);
        toggleLayout->setContentsMargins(pref::rowIndent - 22, 4, 0, 4);
        toggleLayout->setSpacing(4);
        m_otherSizesButton = new QToolButton;
        m_otherSizesButton->setObjectName(QStringLiteral("otherSizesButton"));
        m_otherSizesButton->setAutoRaise(true);
        m_otherSizesButton->setCheckable(true);
        m_otherSizesButton->setIcon(QIcon(QStringLiteral(":/vn/icons/chevron-right.svg")));
        m_otherSizesButton->setIconSize(QSize(10, 10));
        m_otherSizesButton->setFixedSize(18, 18);
        m_otherSizesButton->setToolTip(tr("Show the other sizes"));
        auto *otherLabel = new QLabel(tr("Other sizes"));
        QFont bold = otherLabel->font();
        bold.setBold(true);
        otherLabel->setFont(bold);
        otherLabel->setBuddy(m_otherSizesButton);
        toggleLayout->addWidget(m_otherSizesButton);
        toggleLayout->addWidget(otherLabel);
        toggleLayout->addStretch(1);
        sizes->addWidget(toggleRow);
        m_otherSizes = new QWidget;
        m_otherSizes->setObjectName(QStringLiteral("otherSizes"));
        auto *others = new QVBoxLayout(m_otherSizes);
        others->setContentsMargins(0, 0, 0, 0);
        others->setSpacing(2);
        const std::initializer_list<qreal> points = {6, 7, 8, 9, 10, 10.5, 11, 12, 13, 14, 16, 18, 20, 24, 28, 32};
        const QList<std::tuple<qreal TextSizes::*, QString, QString>> rowsOfSizes = {
            {&TextSizes::heading1, QStringLiteral("heading1Size"), tr("Heading 1")},
            {&TextSizes::heading2, QStringLiteral("heading2Size"), tr("Heading 2")},
            {&TextSizes::heading3, QStringLiteral("heading3Size"), tr("Heading 3")},
            {&TextSizes::heading4, QStringLiteral("heading4Size"), tr("Headings 4 to 6")},
            {&TextSizes::code, QStringLiteral("codeSize"), tr("Code")},
            {&TextSizes::table, QStringLiteral("tableSize"), tr("Table text")},
        };
        for (const auto &[member, name, label] : rowsOfSizes) {
            QComboBox *box = sizeCombo(name, points);
            m_sizeRows.append({member, box});
            others->addWidget(withSizeReset(pref::row(label, box), box, member));
        }
        // Not scaled: the least a wide table is shrunk to.
        m_smallestTable = sizeCombo(QStringLiteral("smallestTableSize"), {5, 6, 6.5, 7, 7.5, 8, 9, 10});
        m_smallestTable->setToolTip(tr("A table too wide for the page is made no smaller than this (not scaled)"));
        others->addWidget(withReset(pref::row(tr("Smallest table text"), m_smallestTable), m_smallestTable,
        [](const PrintSettings &d) { return d.sizes.smallestTable; }));
        for (const auto &[member, name, label] :
             QList<std::tuple<qreal TextSizes::*, QString, QString>>{
                 {&TextSizes::footnote, QStringLiteral("footnoteSize"), tr("Footnotes and captions")},
                 {&TextSizes::headerFooter, QStringLiteral("headerFooterSize"), tr("Header and footer")}}) {
            QComboBox *box = sizeCombo(name, points);
            m_sizeRows.append({member, box});
            others->addWidget(withSizeReset(pref::row(label, box), box, member));
        }
        m_otherSizes->hide();
        sizes->addWidget(m_otherSizes);
        connect(m_otherSizesButton, &QToolButton::toggled, this, [this](bool open) {
            m_otherSizes->setVisible(open);
            m_otherSizesButton->setIcon(QIcon(open ? QStringLiteral(":/vn/icons/chevron-down.svg")
                                                   : QStringLiteral(":/vn/icons/chevron-right.svg")));
            m_otherSizesButton->setToolTip(open ? tr("Hide the other sizes") : tr("Show the other sizes"));
        });
    }

    // Text printed as text (a plain-text file, or Markdown as its source).
    QVBoxLayout *text = section(page, QStringLiteral("textSection"), tr("Text"));
    m_textSection = text->parentWidget();
    m_lineNumbers = toggle(QStringLiteral("lineNumbers"));
    text->addWidget(withReset(pref::row(tr("Line numbers"), m_lineNumbers), m_lineNumbers,
        [](const PrintSettings &d) { return d.lineNumbers; }));
    m_wrap = toggle(QStringLiteral("wrap"));
    text->addWidget(withReset(pref::row(tr("Wrap long lines"), m_wrap), m_wrap,
        [](const PrintSettings &d) { return d.wrap; }));
    m_fontSize = combo(QStringLiteral("fontSize"));
    for (const int size : {7, 8, 9, 10, 11, 12, 14, 16, 18})
        m_fontSize->addItem(tr("%1 pt").arg(size), size);
    text->addWidget(withReset(pref::row(tr("Font size"), m_fontSize), m_fontSize,
        [](const PrintSettings &d) { return d.fontSize; }));
}

namespace {

// The Figures and Tables tab's list: as wide as its columns need, within reason.
class ItemList : public QTreeWidget
{
public:
    QSize sizeHint() const override { return {330, QTreeWidget::sizeHint().height()}; }
};

// The list's Page and Layout columns in their own (muted) colour: the style
// sheet gives every item's text one colour.
class MutedColumns : public QStyledItemDelegate
{
public:
    using QStyledItemDelegate::QStyledItemDelegate;
    void paint(QPainter *painter, const QStyleOptionViewItem &option, const QModelIndex &index) const override
    {
        const QVariant foreground = index.data(Qt::ForegroundRole);
        if (index.column() == 0 || !foreground.canConvert<QBrush>()) {
            QStyledItemDelegate::paint(painter, option, index);
            return;
        }
        QStyleOptionViewItem opt(option);
        initStyleOption(&opt, index);
        const QWidget *widget = opt.widget;
        QStyle *style = widget ? widget->style() : QApplication::style();
        const QRect textRect = style->subElementRect(QStyle::SE_ItemViewItemText, &opt, widget);
        const QString text = opt.text;
        opt.text.clear();
        style->drawControl(QStyle::CE_ItemViewItem, &opt, painter, widget);
        painter->save();
        painter->setFont(opt.font);
        painter->setPen(foreground.value<QBrush>().color());
        painter->drawText(textRect, Qt::AlignLeft | Qt::AlignVCenter,
                          opt.fontMetrics.elidedText(text, Qt::ElideRight, textRect.width()));
        painter->restore();
    }
};

QString kindName(MarkdownSource::Item::Kind kind)
{
    switch (kind) {
    case MarkdownSource::Item::Kind::Picture:
        return PrintDialog::tr("Picture");
    case MarkdownSource::Item::Kind::Diagram:
        return PrintDialog::tr("Diagram");
    case MarkdownSource::Item::Kind::Table:
        return PrintDialog::tr("Table");
    }
    return {};
}

// "Figure 1  profile.png", "Table 2  Results"; unnumbered: "Picture  map.png".
QString itemLabel(const MarkdownSource::Item &item)
{
    const QString kind = kindName(item.kind);
    const QString label = item.number <= 0 ? kind
                          : item.kind == MarkdownSource::Item::Kind::Table
                              ? PrintDialog::tr("Table %1").arg(item.number)
                              : PrintDialog::tr("Figure %1").arg(item.number);
    return item.name.isEmpty() || item.name == kind ? label : label + QStringLiteral("  ") + item.name;
}

// The icon of a table in the list: a small grid.
QIcon tableIcon(qreal ratio)
{
    QPixmap pixmap(QSize(16, 16) * ratio);
    pixmap.setDevicePixelRatio(ratio);
    pixmap.fill(Qt::transparent);
    QPainter painter(&pixmap);
    painter.setRenderHint(QPainter::Antialiasing);
    painter.setPen(QPen(theme::color(theme::Role::mutedText), 1));
    const QRectF r(1.5, 3.5, 13, 9);
    painter.drawRect(r);
    painter.drawLine(QPointF(r.left(), 6.5), QPointF(r.right(), 6.5));
    painter.drawLine(QPointF(r.left(), 9.5), QPointF(r.right(), 9.5));
    painter.drawLine(QPointF(5.5, r.top()), QPointF(5.5, r.bottom()));
    return QIcon(pixmap);
}

// A picture fitted in the list's 16 px icon (empty: room kept for it).
QIcon pictureIcon(const QImage &picture, qreal ratio)
{
    QPixmap pixmap(QSize(16, 16) * ratio);
    pixmap.setDevicePixelRatio(ratio);
    pixmap.fill(Qt::transparent);
    if (!picture.isNull()) {
        QImage fitted = picture.scaled(QSize(16, 16) * ratio, Qt::KeepAspectRatio, Qt::SmoothTransformation);
        fitted.setDevicePixelRatio(ratio);
        QPainter painter(&pixmap);
        const QSizeF size = fitted.deviceIndependentSize();
        painter.drawImage(QPointF((16 - size.width()) / 2, (16 - size.height()) / 2), fitted);
    }
    return QIcon(pixmap);
}

} // namespace

void PrintDialog::buildFiguresOptions(QVBoxLayout *page)
{
    // The list, beside the choices (see the constructor).
    m_itemList = new ItemList;
    m_itemList->setObjectName(QStringLiteral("PrintItems"));
    m_itemList->setFrameShape(QFrame::NoFrame);
    m_itemList->setRootIsDecorated(false);
    m_itemList->setItemsExpandable(false); // (A group's pictures always show.)
    m_itemList->setIndentation(16);
    m_itemList->setUniformRowHeights(true);
    m_itemList->setIconSize(QSize(16, 16));
    m_itemList->setColumnCount(3);
    m_itemList->setHeaderLabels({tr("Item"), tr("Page"), tr("Layout")});
    m_itemList->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    m_itemList->setTextElideMode(Qt::ElideRight);
    m_itemList->setMinimumWidth(180);
    m_itemList->setMaximumWidth(330);
    m_itemList->setItemDelegate(new MutedColumns(m_itemList));
    QHeaderView *header = m_itemList->header();
    header->setStretchLastSection(false);
    header->setSectionResizeMode(0, QHeaderView::Stretch);
    header->setSectionResizeMode(1, QHeaderView::ResizeToContents);
    header->setSectionResizeMode(2, QHeaderView::ResizeToContents);
    header->setSectionsMovable(false);
    touch::enableKineticScrolling(m_itemList);
    connect(m_itemList, &QTreeWidget::currentItemChanged, this, [this](QTreeWidgetItem *current) {
        if (!current)
            return;
        selectItem(current->data(0, itemIdRole).toString());
    });

    const auto combo = [](const QString &name) { return itemControl(namedCombo(name)); };
    const auto toggle = [](const QString &name) { return itemControl(namedSwitch(name)); };

    m_noItems = note(tr("This document has no figures or tables."));
    m_noItems->setProperty("printNote", QStringLiteral("noItems")); // (Its object name is its look.)
    m_noItems->setContentsMargins(0, 8, 0, 4);
    m_noItems->hide();
    page->addWidget(m_noItems);

    buildGroupOptions(page);
    buildPictureOptions(page);

    // Caption and number.
    QVBoxLayout *caption = itemSection(page, QStringLiteral("captionSection"), tr("Caption"), false, &m_captionSection);
    auto *textRow = new QWidget;
    textRow->setObjectName(QStringLiteral("PrefRow"));
    auto *textLayout = new QVBoxLayout(textRow);
    textLayout->setContentsMargins(pref::rowIndent, 4, 0, 4);
    textLayout->setSpacing(4);
    auto *textLabel = new QLabel(tr("Text"));
    textLayout->addWidget(textLabel);
    m_itemCaption = itemControl(new QLineEdit);
    m_itemCaption->setObjectName(QStringLiteral("itemCaption"));
    m_itemCaption->setFixedHeight(26);
    textLabel->setBuddy(m_itemCaption);
    textLayout->addWidget(m_itemCaption);
    caption->addWidget(textRow);
    m_captionNote = note(QString());
    m_captionNote->setProperty("printNote", QStringLiteral("captionNote")); // (Its object name is its look.)
    caption->addWidget(m_captionNote);
    m_itemNumber = combo(QStringLiteral("itemNumber"));
    m_itemNumber->addItem(QString(), -1); // As set for all (see showItemOptions)
    m_itemNumber->addItem(tr("On"), 1);
    m_itemNumber->addItem(tr("Off"), 0);
    m_numberRow = pref::row(tr("Number"), m_itemNumber);
    caption->addWidget(withItemReset(m_numberRow, m_itemNumber,
                                     {[](const ItemChoices &c) { return c.number.has_value(); },
                                      [](ItemChoices &c) { c.number = std::nullopt; }, [] { return -1; }}));
    connect(m_itemCaption, &QLineEdit::editingFinished, this, &PrintDialog::captionEdited);
    connect(m_itemNumber, &QComboBox::currentIndexChanged, this, [this] {
        const int value = m_itemNumber->currentData().toInt();
        editItem([value](ItemChoices &c) {
            c.number = value < 0 ? std::nullopt : std::optional<bool>(value == 1);
        });
    });

    // Figures: size and place.
    QVBoxLayout *place = itemSection(page, QStringLiteral("placeSection"), tr("Size and place"), false, &m_placeSection);
    m_itemWidth = combo(QStringLiteral("itemWidth"));
    m_itemWidth->addItem(tr("Automatic"), 0);
    for (const int percent : {25, 30, 40, 50, 75})
        m_itemWidth->addItem(tr("%1% of the line").arg(percent), percent);
    m_itemWidth->addItem(tr("Full line"), -1);
    m_itemWidth->setItemData(0, tr("As sized in the Visual view, else fitted to the line"), Qt::ToolTipRole);
    place->addWidget(withItemReset(pref::row(tr("Width"), m_itemWidth), m_itemWidth,
                                   {[](const ItemChoices &c) { return c.width != FigureWidth::Automatic; },
                                    [](ItemChoices &c) { c.width = FigureWidth::Automatic; }, [] { return 0; }}));
    m_itemWhere = combo(QStringLiteral("itemWhere"));
    m_itemWhere->addItem(tr("Where it is in the text"), int(FigurePlace::InText));
    m_itemWhere->addItem(tr("Top of the page"), int(FigurePlace::Top));
    m_itemWhere->addItem(tr("Bottom of the page"), int(FigurePlace::Bottom));
    m_itemWhere->addItem(tr("On its own page"), int(FigurePlace::OwnPage));
    m_whereRow = pref::row(tr("Where"), m_itemWhere);
    place->addWidget(withItemReset(m_whereRow, m_itemWhere, fieldReset(&ItemChoices::where)));
    m_itemAround = combo(QStringLiteral("itemAround"));
    m_itemAround->addItem(tr("No wrapping"), int(TextAround::None));
    m_itemAround->addItem(tr("Wrap, picture on the right"), int(TextAround::WrapRight));
    m_itemAround->addItem(tr("Wrap, picture on the left"), int(TextAround::WrapLeft));
    m_aroundRow = pref::row(tr("Text around it"), m_itemAround);
    place->addWidget(withItemReset(m_aroundRow, m_itemAround,
                                   {[](const ItemChoices &c) { return c.around != TextAround::Automatic; },
                                    [](ItemChoices &c) { c.around = TextAround::Automatic; },
                                    [this] { return int(selectedItemInfo().automaticAround); }}));
    m_itemAlign = combo(QStringLiteral("itemAlign"));
    m_itemAlign->addItem(tr("Left"), int(ItemAlign::Left));
    m_itemAlign->addItem(tr("Centre"), int(ItemAlign::Centre));
    m_itemAlign->addItem(tr("Right"), int(ItemAlign::Right));
    m_alignRow = pref::row(tr("Alignment"), m_itemAlign);
    place->addWidget(withItemReset(m_alignRow, m_itemAlign,
                                   {[](const ItemChoices &c) { return c.align != ItemAlign::Automatic; },
                                    [](ItemChoices &c) { c.align = ItemAlign::Automatic; },
                                    [this] { return int(selectedItemInfo().automaticAlign); }}));
    m_alignNote = note(tr("While the text wraps around it, it keeps to its side."));
    m_alignNote->setProperty("printNote", QStringLiteral("alignNote")); // (Its object name is its look.)
    place->addWidget(m_alignNote);
    connect(m_itemWidth, &QComboBox::currentIndexChanged, this, [this] {
        const int value = m_itemWidth->currentData().toInt();
        editItem([value](ItemChoices &c) {
            c.width = value == 0 ? FigureWidth::Automatic : value < 0 ? FigureWidth::Full : FigureWidth::Percent;
            if (value > 0)
                c.widthPercent = value;
        });
    });
    connect(m_itemWhere, &QComboBox::currentIndexChanged, this, [this] {
        const auto value = FigurePlace(m_itemWhere->currentData().toInt());
        editItem([value](ItemChoices &c) { c.where = value; });
    });
    // What the item would have anyway (Automatic) is kept as that.
    connect(m_itemAround, &QComboBox::currentIndexChanged, this, [this] {
        const int index = selectedIndex();
        if (index < 0)
            return;
        const auto value = TextAround(m_itemAround->currentData().toInt());
        const TextAround automatic = items().at(index).automaticAround;
        editItem([&](ItemChoices &c) { c.around = value == automatic ? TextAround::Automatic : value; });
    });
    connect(m_itemAlign, &QComboBox::currentIndexChanged, this, [this] {
        const auto value = ItemAlign(m_itemAlign->currentData().toInt());
        const ItemAlign automatic = selectedItemInfo().automaticAlign; // (A group's: left.)
        editItem([&](ItemChoices &c) { c.align = value == automatic ? ItemAlign::Automatic : value; });
    });

    // Diagrams.
    QVBoxLayout *diagram = itemSection(page, QStringLiteral("diagramSection"), tr("Diagram"), false, &m_diagramSection);
    m_itemColours = combo(QStringLiteral("itemColours"));
    m_itemColours->addItem(tr("Light, for paper"), int(DiagramColours::Automatic));
    m_itemColours->addItem(tr("As in the Visual view"), int(DiagramColours::Visual));
    diagram->addWidget(withItemReset(pref::row(tr("Colours"), m_itemColours), m_itemColours, fieldReset(&ItemChoices::colours)));
    connect(m_itemColours, &QComboBox::currentIndexChanged, this, [this] {
        const auto value = DiagramColours(m_itemColours->currentData().toInt());
        editItem([value](ItemChoices &c) { c.colours = value; });
    });

    // Tables: fit and layout.
    QVBoxLayout *fit = itemSection(page, QStringLiteral("fitSection"), tr("Fit"), false, &m_fitSection);
    m_tableFit = combo(QStringLiteral("tableFit"));
    m_tableFit->addItem(tr("Automatic"), int(TableFit::Automatic));
    m_tableFit->addItem(tr("Shrink to fit"), int(TableFit::Shrink));
    m_tableFit->addItem(tr("Own sideways page"), int(TableFit::Sideways));
    m_tableFit->addItem(tr("Split columns over pages"), int(TableFit::Split));
    m_tableFit->setItemData(0, tr("As it is if it fits, else into the margins, else smaller, else sideways, else split"),
                            Qt::ToolTipRole);
    fit->addWidget(withItemReset(pref::row(tr("How"), m_tableFit), m_tableFit, fieldReset(&ItemChoices::fit)));
    m_tableGrow = toggle(QStringLiteral("tableGrow"));
    fit->addWidget(withItemReset(pref::row(tr("Grow into the side margins"), m_tableGrow), m_tableGrow,
                                 fieldReset(&ItemChoices::growIntoMargins)));
    m_tableLimit = combo(QStringLiteral("tableLimit"));
    for (const int mm : {10, 15, 20})
        m_tableLimit->addItem(tr("%1 cm from the edge").arg(QLocale().toString(mm / 10.0)), mm);
    fit->addWidget(withItemReset(pref::row(tr("Up to"), m_tableLimit), m_tableLimit, fieldReset(&ItemChoices::marginLimit)));
    m_tableSmallest = combo(QStringLiteral("tableSmallest"));
    m_tableSmallest->addItem(QString(), 0.0); // The document's (see showItemOptions)
    for (const qreal points : {6.0, 7.0, 8.0, 9.0})
        m_tableSmallest->addItem(pointsText(points), points);
    m_tableSmallest->setToolTip(tr("The table is made no smaller than this to fit"));
    fit->addWidget(withItemReset(pref::row(tr("Smallest text"), m_tableSmallest), m_tableSmallest,
                                 fieldReset(&ItemChoices::smallestText)));
    QVBoxLayout *layout = itemSection(page, QStringLiteral("tableLayoutSection"), tr("Layout"), false, &m_tableLayoutSection);
    m_tableAlign = combo(QStringLiteral("tableAlign"));
    m_tableAlign->addItem(tr("Centre on the page"), int(ItemAlign::Centre));
    m_tableAlign->addItem(tr("Left, as in the text"), int(ItemAlign::Left));
    layout->addWidget(withItemReset(pref::row(tr("Alignment"), m_tableAlign), m_tableAlign,
                                    {[](const ItemChoices &c) { return c.align != ItemAlign::Automatic; },
                                     [](ItemChoices &c) { c.align = ItemAlign::Automatic; },
                                     [this] { return int(selectedItemInfo().automaticAlign); }}));
    m_tableColumns = combo(QStringLiteral("tableColumns"));
    m_tableColumns->addItem(tr("Automatic"), int(ColumnWidths::Automatic));
    m_tableColumns->addItem(tr("Equal"), int(ColumnWidths::Equal));
    layout->addWidget(withItemReset(pref::row(tr("Column widths"), m_tableColumns), m_tableColumns,
                                    fieldReset(&ItemChoices::columnWidths)));
    m_tableRepeat = toggle(QStringLiteral("tableRepeatHeader"));
    layout->addWidget(withItemReset(pref::row(tr("Repeat the header row on each page"), m_tableRepeat), m_tableRepeat,
                                    fieldReset(&ItemChoices::repeatHeader)));
    connect(m_tableFit, &QComboBox::currentIndexChanged, this, [this] {
        const auto value = TableFit(m_tableFit->currentData().toInt());
        editItem([value](ItemChoices &c) { c.fit = value; });
    });
    connect(m_tableGrow, &QAbstractButton::toggled, this, [this](bool on) {
        editItem([on](ItemChoices &c) { c.growIntoMargins = on; });
    });
    connect(m_tableLimit, &QComboBox::currentIndexChanged, this, [this] {
        const qreal value = m_tableLimit->currentData().toReal();
        editItem([value](ItemChoices &c) { c.marginLimit = value; });
    });
    connect(m_tableSmallest, &QComboBox::currentIndexChanged, this, [this] {
        const qreal value = m_tableSmallest->currentData().toReal();
        editItem([value](ItemChoices &c) { c.smallestText = value; });
    });
    connect(m_tableAlign, &QComboBox::currentIndexChanged, this, [this] {
        const int index = selectedIndex();
        if (index < 0)
            return;
        const auto value = ItemAlign(m_tableAlign->currentData().toInt());
        const ItemAlign automatic = items().at(index).automaticAlign;
        editItem([&](ItemChoices &c) { c.align = value == automatic ? ItemAlign::Automatic : value; });
    });
    connect(m_tableColumns, &QComboBox::currentIndexChanged, this, [this] {
        const auto value = ColumnWidths(m_tableColumns->currentData().toInt());
        editItem([value](ItemChoices &c) { c.columnWidths = value; });
    });
    connect(m_tableRepeat, &QAbstractButton::toggled, this, [this](bool on) {
        editItem([on](ItemChoices &c) { c.repeatHeader = on; });
    });
}

int PrintDialog::selectedIndex() const
{
    if (m_selectedItem.isEmpty())
        return -1;
    const QList<MarkdownSource::Item> all = items();
    for (int i = 0; i < all.size(); ++i) {
        if (all.at(i).id == m_selectedItem)
            return i;
    }
    return -1;
}

void PrintDialog::selectItem(const QString &id)
{
    if (id == m_selectedItem)
        return;
    m_selectedItem = id;
    m_followedPage = -1;
    if (m_itemList) {
        const QSignalBlocker blocker(m_itemList);
        for (QTreeWidgetItemIterator it(m_itemList); *it; ++it) {
            if ((*it)->data(0, itemIdRole).toString() == id) {
                m_itemList->setCurrentItem(*it);
                m_itemList->scrollToItem(*it);
            }
        }
    }
    showItemOptions();
    followSelectedItem();
    m_preview->invalidate();
}

std::optional<QRectF> PrintDialog::itemOutline() const
{
    if (!m_tabs || m_tabs->currentIndex() != 1 || !m_source || &source() != m_source.get())
        return std::nullopt;
    QRectF rect;
    if (const int group = selectedGroup(); group >= 0) {
        // What of it is on the page (in two columns: a part in each).
        const MarkdownSource::Group shown = groups().at(group);
        for (const MarkdownSource::Group::Part &part : shown.parts)
            rect |= part.page == m_previewPage ? part.rect : QRectF();
        for (const int picture : shown.pictures) {
            if (!shown.sideBySide && items().at(picture).page == m_previewPage)
                rect |= items().at(picture).rect;
        }
    } else if (const int index = selectedIndex(); index >= 0 && items().at(index).page == m_previewPage) {
        rect = items().at(index).rect;
    }
    if (rect.isEmpty())
        return std::nullopt;
    return rect.translated(contentOrigin());
}

void PrintDialog::followSelectedItem()
{
    // While the tab is shown, the preview goes to the chosen item's page
    // when it is first known and when the item moves to another.
    if (!m_tabs || m_tabs->currentIndex() != 1 || &source() != m_source.get())
        return;
    const int index = selectedIndex();
    const int group = selectedGroup();
    if (index < 0 && group < 0)
        return;
    const int page = group >= 0 ? groups().at(group).page : items().at(index).page;
    if (page < 0 || page == m_followedPage || page >= source().pageCount())
        return;
    m_followedPage = page;
    if (page != m_previewPage)
        showPage(page);
}

void PrintDialog::updateItemList()
{
    if (!m_itemList || !m_source || !m_tabs || m_tabs->currentIndex() != 1)
        return;
    const QList<MarkdownSource::Item> all = items();
    const auto *markdown = dynamic_cast<const MarkdownSource *>(m_source.get());
    const QSignalBlocker blocker(m_itemList);
    fillItemList();
    const qreal ratio = m_itemList->devicePixelRatioF();
    for (int i = 0; i < all.size(); ++i) {
        const MarkdownSource::Item &item = all.at(i);
        QTreeWidgetItem *row = m_itemRows.at(i);
        const bool beside = item.placeInGroup >= 0;
        const QString label = beside && !item.letter.isEmpty() ? tr("(%1)  %2").arg(item.letter, item.name)
                              : beside || item.part > 0        ? item.name
                                                               : itemLabel(item);
        // (Of a group side by side, but not in it.)
        const bool out = item.group >= 0 && !beside && groups().at(item.group).sideBySide;
        const QString layout = out ? tr("on its own") : item.summary;
        const QString page = item.page >= 0 ? tr("p. %1").arg(item.page + 1) : QStringLiteral("…");
        if (row->text(0) != label) {
            row->setText(0, label);
            row->setToolTip(0, plainToolTip(label, 4096));
        }
        if (row->text(1) != page)
            row->setText(1, page);
        if (row->text(2) != layout) {
            row->setText(2, layout);
            row->setToolTip(2, plainToolTip(out ? layout + QStringLiteral(" · ") + item.summary : layout, 4096));
        }
        // A thumbnail of the picture once it is drawn; a grid for a table.
        auto icon = m_itemIcons.constFind(item.id);
        if (icon == m_itemIcons.constEnd()) {
            if (item.kind == MarkdownSource::Item::Kind::Table) {
                icon = m_itemIcons.insert(item.id, tableIcon(ratio));
            } else if (const QImage picture = markdown ? markdown->itemPicture(i) : QImage(); !picture.isNull()) {
                icon = m_itemIcons.insert(item.id, pictureIcon(picture, ratio));
            }
        }
        if (icon != m_itemIcons.constEnd()) {
            if (row->data(0, Qt::UserRole + 3).toString() != item.id) {
                row->setIcon(0, *icon);
                row->setData(0, Qt::UserRole + 3, item.id);
            }
        } else if (row->icon(0).isNull()) {
            row->setIcon(0, pictureIcon(QImage(), ratio));
        }
    }
    // The chosen one, kept by id (else the first).
    if (selectedIndex() < 0 && selectedGroup() < 0) {
        const QTreeWidgetItem *first = m_itemList->topLevelItem(0);
        m_selectedItem = first ? first->data(0, itemIdRole).toString() : QString();
        m_followedPage = -1;
    }
    QTreeWidgetItem *chosen = nullptr;
    for (QTreeWidgetItemIterator it(m_itemList); *it && !chosen; ++it) {
        if ((*it)->data(0, itemIdRole).toString() == m_selectedItem && !m_selectedItem.isEmpty())
            chosen = *it;
    }
    m_itemList->setCurrentItem(chosen);
    showItemOptions();
    followSelectedItem();
}

void PrintDialog::showItemOptions()
{
    if (!m_itemList)
        return;
    const int index = selectedIndex();
    const bool any = index >= 0;
    m_noItems->setVisible(!any && m_source && dynamic_cast<const MarkdownSource *>(m_source.get())
                          && items().isEmpty());
    using Kind = MarkdownSource::Item::Kind;
    showGroupOptions();
    if (selectedGroup() >= 0)
        return;
    const MarkdownSource::Item item = any ? items().at(index) : MarkdownSource::Item();
    // Side by side with others, it has no place, number or side of its own;
    // in a line of text with others, it has nothing of its own.
    const bool beside = any && item.placeInGroup >= 0;
    const bool inLine = any && isInLine(item);
    m_captionSection->setVisible(any && !inLine);
    m_numberRow->setVisible(!beside);
    m_whereRow->setVisible(!beside);
    m_aroundRow->setVisible(!beside);
    m_alignRow->setVisible(!beside);
    const bool figure = any && item.kind != Kind::Table && !inLine;
    m_placeSection->setVisible(figure);
    // (Its one choice, the colours, is of a theme: Graphviz's have none.)
    m_diagramSection->setVisible(any && item.kind == Kind::Diagram && item.themed);
    m_fitSection->setVisible(any && item.kind == Kind::Table);
    m_tableLayoutSection->setVisible(any && item.kind == Kind::Table);
    if (!any) {
        m_shownItem.clear();
        return;
    }
    const QScopedValueRollback<bool> showing(m_showingItem, true);
    const ItemChoices c = itemChoices(item.id);
    const QList<QWidget *> controls = {m_itemNumber, m_itemWidth, m_itemWhere, m_itemAround, m_itemAlign,
                                       m_itemColours, m_tableFit, m_tableGrow, m_tableLimit, m_tableSmallest,
                                       m_tableAlign, m_tableColumns, m_tableRepeat};
    std::vector<std::unique_ptr<QSignalBlocker>> blockers;
    for (QWidget *control : controls)
        blockers.push_back(std::make_unique<QSignalBlocker>(control));

    // The caption: as printed (its own, else the document's); the
    // document's shows when it is cleared. (Not while it is being typed.)
    const bool newItem = m_shownItem != item.id;
    m_shownItem = item.id;
    const bool captions = m_captions && m_captions->currentData().toString() != QLatin1String("none");
    m_itemCaption->setPlaceholderText(item.documentCaption);
    if (newItem || !m_itemCaption->hasFocus())
        m_itemCaption->setText(c.caption ? *c.caption : captions ? item.documentCaption : QString());
    m_captionNote->setText(item.kind == Kind::Picture
                               ? tr("Fetched automatically from the picture's description in the Markdown.")
                           : item.kind == Kind::Diagram
                               ? tr("Fetched automatically from the diagram's title in the Markdown.")
                               : tr("Markdown has no table captions: this one is only for printing."));
    const bool numbered = m_numberFigures && m_numberFigures->isChecked();
    m_itemNumber->setItemText(0, numbered ? tr("As set for all (on)") : tr("As set for all (off)"));
    m_itemNumber->setCurrentIndex(m_itemNumber->findData(c.number ? (*c.number ? 1 : 0) : -1));

    if (figure) {
        // (Beside others its width is a part of their row's.)
        const QString width = beside ? tr("%1% of the row") : tr("%1% of the line");
        for (int i = 1; i < m_itemWidth->count(); ++i) {
            if (const int percent = m_itemWidth->itemData(i).toInt(); percent > 0)
                m_itemWidth->setItemText(i, width.arg(percent));
            else
                m_itemWidth->setItemText(i, beside ? tr("Full line, in a row of its own") : tr("Full line"));
        }
        // Automatic: with the width it has.
        m_itemWidth->setItemText(0, c.width == FigureWidth::Automatic && item.widthPercent > 0
                                        ? (item.widthPercent >= 100 ? tr("Automatic (full line)")
                                                                    : tr("Automatic (%1%)").arg(item.widthPercent))
                                        : tr("Automatic"));
        switch (c.width) {
        case FigureWidth::Automatic:
            m_itemWidth->setCurrentIndex(0);
            break;
        case FigureWidth::Full:
            m_itemWidth->setCurrentIndex(m_itemWidth->findData(-1));
            break;
        case FigureWidth::Percent: {
            // Where it goes among the others, if it is not one of them.
            int at = 1;
            while (at < m_itemWidth->count() - 1 && m_itemWidth->itemData(at).toInt() < c.widthPercent)
                ++at;
            selectOrAdd(m_itemWidth, c.widthPercent, width.arg(c.widthPercent), at);
            break;
        }
        }
        selectData(m_itemWhere, int(c.where));
        // As laid out (Automatic included).
        selectData(m_itemAround, int(item.around));
        const bool oneColumn = !m_columns || m_columns->currentData().toInt() == 1;
        const bool canWrap = oneColumn && c.where == FigurePlace::InText;
        m_itemAround->setEnabled(canWrap);
        m_itemAround->setToolTip(canWrap ? QString() : tr("Only for a figure in the text, in one column"));
        selectData(m_itemAlign, int(item.align));
        const bool wrapped = item.around != TextAround::None;
        m_itemAlign->setEnabled(!wrapped);
        m_alignNote->setVisible(wrapped && !beside);
        selectData(m_itemColours, int(c.colours));
    } else {
        selectData(m_tableFit, int(c.fit));
        m_tableGrow->setChecked(c.growIntoMargins);
        const int limit = qRound(c.marginLimit);
        int at = 0;
        while (at < m_tableLimit->count() && m_tableLimit->itemData(at).toInt() < limit)
            ++at;
        selectOrAdd(m_tableLimit, limit, tr("%1 cm from the edge").arg(QLocale().toString(limit / 10.0)), at);
        m_tableLimit->setEnabled(c.growIntoMargins);
        const qreal documentSmallest = m_smallestTable ? m_smallestTable->currentData().toDouble() : TextSizes().smallestTable;
        m_tableSmallest->setItemText(0, tr("%1 (document setting)").arg(pointsText(documentSmallest)));
        if (c.smallestText > 0) {
            int place = 1;
            while (place < m_tableSmallest->count() && m_tableSmallest->itemData(place).toDouble() < c.smallestText)
                ++place;
            int found = -1;
            for (int i = 1; i < m_tableSmallest->count(); ++i) {
                if (qFuzzyCompare(m_tableSmallest->itemData(i).toDouble(), c.smallestText))
                    found = i;
            }
            if (found < 0) {
                m_tableSmallest->insertItem(place, pointsText(c.smallestText), c.smallestText);
                found = place;
            }
            m_tableSmallest->setCurrentIndex(found);
        } else {
            m_tableSmallest->setCurrentIndex(0);
        }
        selectData(m_tableAlign, int(item.align));
        selectData(m_tableColumns, int(c.columnWidths));
        m_tableRepeat->setChecked(c.repeatHeader);
    }
    refreshResets();
}

void PrintDialog::editItem(const std::function<void(ItemChoices &)> &change)
{
    if (m_showingItem || m_selectedItem.isEmpty())
        return;
    ItemChoices c = itemChoices(m_selectedItem);
    change(c);
    setItemChoices(c);
}

PrintDialog::CaptionAnswer PrintDialog::askAboutCaption()
{
    if (m_captionAnswer != CaptionAnswer::Ask)
        return m_captionAnswer;
    // On the heap, as the other questions here: were this window deleted
    // meanwhile (by its parent), the box would go with it.
    QPointer<PrintDialog> self(this);
    QPointer<QMessageBox> box = new QMessageBox(QMessageBox::Question, windowTitle(),
                                                tr("Save this caption to the Markdown file too?"), QMessageBox::NoButton, this);
    box->setObjectName(QStringLiteral("PrintCaptionQuestion"));
    makePlainText(*box);
    box->setWindowModality(Qt::WindowModal);
    QPushButton *toFile = box->addButton(tr("Save to File"), QMessageBox::AcceptRole);
    QPushButton *forPrinting = box->addButton(tr("Only for Printing"), QMessageBox::RejectRole);
    box->setDefaultButton(toFile);
    box->setEscapeButton(forPrinting);
    auto *again = new QCheckBox(tr("Don't ask again"));
    box->setCheckBox(again);
    box->exec();
    if (!self || !box)
        return CaptionAnswer::Ask; // Gone.
    const CaptionAnswer answer = box->clickedButton() == toFile ? CaptionAnswer::ToFile : CaptionAnswer::ForPrinting;
    if (again->isChecked())
        m_captionAnswer = answer;
    delete box;
    return answer;
}

void PrintDialog::captionEdited()
{
    if (m_showingItem || m_editingCaption)
        return;
    const int index = selectedIndex();
    if (selectedGroup() >= 0) {
        // (A group's caption is only for printing.)
        const QString typed = m_itemCaption->text().trimmed();
        m_itemCaption->setText(m_itemCaption->text());
        editItem([&typed](ItemChoices &c) { c.caption = typed.isEmpty() ? std::nullopt : std::optional(typed); });
        return;
    }
    if (index < 0)
        return;
    // (Reset only if the window is still there: its parent may delete it
    // while the question below is open.)
    QPointer<PrintDialog> self(this);
    m_editingCaption = true;
    const auto editing = qScopeGuard([self] {
        if (self)
            self->m_editingCaption = false;
    });
    const MarkdownSource::Item item = items().at(index);
    ItemChoices c = itemChoices(item.id);
    const QString text = m_itemCaption->text().trimmed();
    // (A choice from here on: the field's own undo starts again.)
    m_itemCaption->setText(m_itemCaption->text());
    const bool captions = m_captions && m_captions->currentData().toString() != QLatin1String("none");
    const QString fromDocument = captions ? item.documentCaption : QString();
    if (text == (c.caption ? *c.caption : fromDocument))
        return;
    // Cleared, or the document's again: the document's.
    if (text.isEmpty() || (captions && text == item.documentCaption)) {
        c.caption.reset();
        setItemChoices(c);
        return;
    }
    // A picture's: its description in the document too, if the user wants.
    if (item.kind == MarkdownSource::Item::Kind::Picture && text != item.documentCaption && m_document.textDocument
        && !m_document.readOnly) {
        const CaptionAnswer answer = askAboutCaption();
        if (!self || answer == CaptionAnswer::Ask)
            return;
        if (answer == CaptionAnswer::ToFile) {
            // (Printed without captions, it is kept for printing as well.)
            if (writeCaption(index, text, !captions))
                return;
            QMessageBox::warning(this, windowTitle(),
                                 tr("The picture is not where it was in the document any more, so the caption is "
                                    "kept only for printing."));
            if (!self)
                return;
        }
    }
    c.caption = text;
    setItemChoices(c);
}

namespace {

// Gives the choices under id `from` the id `to` (what else their object
// holds is kept), unless choices have that id already.
void rekeyItem(QJsonArray &items, const QString &from, const QString &to)
{
    int found = -1;
    for (int i = 0; i < items.size(); ++i) {
        const QString id = items.at(i).toObject().value(QStringLiteral("id")).toString();
        if (id == to)
            return;
        if (id == from)
            found = i;
    }
    if (found < 0)
        return;
    QJsonObject object = items.at(found).toObject();
    object.insert(QStringLiteral("id"), to);
    items.replace(found, object);
}

} // namespace

void PrintDialog::storeItemChoices(const ItemChoices &choices)
{
    m_items = withChoices(m_items, choices);
}

QJsonArray PrintDialog::withChoices(const QJsonArray &items, const ItemChoices &choices) const
{
    PrintSettings s;
    s.items = items;
    ItemChoices stored = choices;
    // Found under another id (one from before, or of where it was): moved
    // to its own, so that what is saved finds it as it is now.
    if (const auto *markdown = dynamic_cast<const MarkdownSource *>(m_source.get())) {
        const QList<MarkdownSource::Item> &all = markdown->items();
        for (int i = 0; i < all.size(); ++i) {
            QString found;
            if (all.at(i).id == choices.id && (markdown->choicesFor(i, &found), !found.isEmpty()) && found != choices.id)
                rekeyItem(s.items, found, choices.id);
        }
        for (int g = 0; g < markdown->groups().size(); ++g) {
            const MarkdownSource::Group &group = markdown->groups().at(g);
            if (group.id != choices.id)
                continue;
            QString found;
            if (markdown->groupChoicesFor(g, &found); !found.isEmpty() && found != choices.id)
                rekeyItem(s.items, found, choices.id);
            // (Its pictures, to find it by when it has others one day.)
            stored.members.clear();
            for (const int item : group.pictures)
                stored.members.append(all.at(item).id);
        }
    }
    s.setItemChoices(stored);
    return s.items;
}

bool PrintDialog::writeCaption(int index, const QString &caption, bool keepForPrinting)
{
    QTextDocument *document = m_document.textDocument;
    const QList<MarkdownSource::Item> all = items();
    if (!document || m_document.readOnly || index < 0 || index >= all.size())
        return false;
    const MarkdownSource::Item item = all.at(index);
    // The picture's block as the window printed it, found in the document
    // as it is now: where it was, else the one place it is.
    const QString &printed = m_document.text;
    const auto lineStart = [&printed](int line) {
        qsizetype at = 0;
        for (int l = 0; l < line; ++l) {
            const qsizetype end = printed.indexOf(u'\n', at);
            if (end < 0)
                return qsizetype(-1);
            at = end + 1;
        }
        return at;
    };
    const qsizetype from = lineStart(item.firstLine);
    if (from < 0)
        return false;
    const qsizetype next = lineStart(item.lastLine + 1);
    const QString block = printed.mid(from, (next < 0 ? printed.size() : next - 1) - from);
    // (Read in the whole document: a reference's definition may be anywhere.)
    std::optional<MarkdownSource::Replacement> replacement
        = MarkdownSource::describePicture(printed, caption, int(from), int(from + block.size()), item.part);
    if (block.isEmpty() || !replacement || replacement->to > from + block.size())
        return false;
    replacement->from -= int(from);
    replacement->to -= int(from);
    QString now = document->toRawText();
    now.replace(QChar::ParagraphSeparator, u'\n');
    int at = -1;
    if (QStringView(now).mid(from, block.size()) == block) {
        at = int(from);
    } else if (const qsizetype first = now.indexOf(block); first >= 0 && now.indexOf(block, first + 1) < 0) {
        at = int(first);
    }
    if (at < 0)
        return false;
    // Still that picture as the document reads now (its text could be in a
    // code block, a comment or a script by now, or a reference name another
    // picture): the same description in the same place, the same address.
    const std::optional<MarkdownSource::Replacement> live
        = MarkdownSource::describePicture(now, caption, at, int(at + block.size()), item.part);
    if (!live || live->from - at != replacement->from || live->to - at != replacement->to || live->text != replacement->text
        || live->address != replacement->address)
        return false;

    // One edit, of the description alone.
    const int start = at + replacement->from;
    const int end = at + replacement->to;
    QTextCursor cursor(document);
    cursor.beginEditBlock();
    cursor.setPosition(start);
    cursor.setPosition(end, QTextCursor::KeepAnchor);
    cursor.insertText(replacement->text);
    cursor.endEditBlock();

    // Its choices stay under its id, which its description is not part of
    // (a caption written to the file is no change to the print settings),
    // without a caption of their own unless it is kept for printing too.
    // Found under another id, they move to it.
    ItemChoices c = itemChoices(item.id);
    c.caption = keepForPrinting ? std::optional<QString>(caption) : std::nullopt;
    storeItemChoices(c);
    const int delta = int(replacement->text.size()) - (end - start);
    const auto shift = [&](int &position) {
        if (position >= end)
            position += delta;
        else if (position > start)
            position = start;
    };
    m_document.text = document->toRawText();
    m_document.text.replace(QChar::ParagraphSeparator, u'\n');
    shift(m_document.caretPosition);
    shift(m_document.selectionStart);
    shift(m_document.selectionEnd);
    m_selectionMade = false;
    m_selectedItem = item.id;
    m_shownItem.clear();
    makeSources();
    endStep(m_itemCaption); // (Its choices only: the document has its own undo.)
    refresh();
    return true;
}

void PrintDialog::buildCodeOptions(QVBoxLayout *page)
{
    bool first = true;
    const auto heading = [&](const QString &text) {
        if (!first)
            page->addSpacing(10);
        first = false;
        page->addWidget(pref::heading(text));
    };
    const auto combo = namedCombo;
    const auto toggle = namedSwitch;

    heading(tr("Code blocks"));
    m_codeLines = combo(QStringLiteral("codeLines"));
    m_codeLines->addItem(tr("Wrap"), codeLinesId(CodeLines::Wrap));
    m_codeLines->addItem(tr("Shrink to fit"), codeLinesId(CodeLines::Shrink));
    m_codeLines->addItem(tr("Cut off at the margin"), codeLinesId(CodeLines::Cut));
    m_codeLines->setItemData(1, tr("The whole block smaller, so that its longest line fits"), Qt::ToolTipRole);
    page->addWidget(withReset(pref::row(tr("Long lines"), m_codeLines), m_codeLines,
        [](const PrintSettings &d) { return codeLinesId(d.codeLines); }));
    m_codeLineNumbers = toggle(QStringLiteral("codeLineNumbers"));
    page->addWidget(withReset(pref::row(tr("Line numbers"), m_codeLineNumbers), m_codeLineNumbers,
        [](const PrintSettings &d) { return d.codeLineNumbers; }));
    m_codeColors = combo(QStringLiteral("codeColors"));
    m_codeColors->addItem(tr("As in the Visual view"), QStringLiteral("visual"));
    m_codeColors->addItem(tr("Black and white"), QStringLiteral("blackAndWhite"));
    page->addWidget(withReset(pref::row(tr("Colours"), m_codeColors), m_codeColors,
        [](const PrintSettings &d) { return d.codeColors ? QStringLiteral("visual") : QStringLiteral("blackAndWhite"); }));
    m_codeShading = toggle(QStringLiteral("codeShading"));
    page->addWidget(withReset(pref::row(tr("Shaded background"), m_codeShading), m_codeShading,
        [](const PrintSettings &d) { return d.codeShading; }));

    heading(tr("Equations"));
    m_numberEquations = toggle(QStringLiteral("numberEquations"));
    page->addWidget(withReset(pref::row(tr("Number display equations"), m_numberEquations), m_numberEquations,
        [](const PrintSettings &d) { return d.numberEquations; }));
    page->addWidget(note(tr("(1), (2), … at the right of each one.")));
    m_wideEquations = combo(QStringLiteral("wideEquations"));
    m_wideEquations->addItem(tr("Shrink to fit"), QStringLiteral("shrink"));
    m_wideEquations->addItem(tr("Own sideways page"), QStringLiteral("sideways"));
    page->addWidget(withReset(pref::row(tr("Too wide for the line"), m_wideEquations), m_wideEquations,
        [](const PrintSettings &d) { return d.wideEquations == WideEquations::Sideways ? QStringLiteral("sideways") : QStringLiteral("shrink"); }));

    heading(tr("Page breaks"));
    m_breakBeforeHeading = toggle(QStringLiteral("breakBeforeHeading"));
    m_breakBeforeHeading->setToolTip(tr("Before each heading of level 1 (# Heading)"));
    page->addWidget(withReset(pref::row(tr("New page before each top heading"), m_breakBeforeHeading), m_breakBeforeHeading,
        [](const PrintSettings &d) { return d.breakBeforeTopHeading; }));
    m_breakAtRules = toggle(QStringLiteral("breakAtRules"));
    m_breakAtRules->setToolTip(tr("A line of --- starts a new page instead of being printed"));
    page->addWidget(withReset(pref::row(tr("New page at each --- line"), m_breakAtRules), m_breakAtRules,
        [](const PrintSettings &d) { return d.breakAtRules; }));
    m_avoidSingleLines = toggle(QStringLiteral("avoidSingleLines"));
    page->addWidget(withReset(pref::row(tr("Avoid single lines at a page edge"), m_avoidSingleLines), m_avoidSingleLines,
        [](const PrintSettings &d) { return d.avoidSingleLines; }));
    page->addWidget(note(tr("No paragraph leaves one line alone at the foot or top of a page. A heading always "
                            "stays with what follows it.")));

    heading(tr("Footnotes"));
    m_footnotes = combo(QStringLiteral("footnotes"));
    m_footnotes->addItem(tr("Bottom of their page"), QStringLiteral("pageBottom"));
    m_footnotes->addItem(tr("End of the document"), QStringLiteral("end"));
    page->addWidget(withReset(pref::row(tr("Place"), m_footnotes), m_footnotes,
        [](const PrintSettings &d) { return d.footnotes == FootnotePlace::PageBottom ? QStringLiteral("pageBottom") : QStringLiteral("end"); }));

    heading(tr("Other"));
    m_frontMatter = combo(QStringLiteral("frontMatter"));
    m_frontMatter->addItem(tr("As in the Visual view"), frontMatterId(FrontMatter::Visual));
    m_frontMatter->addItem(tr("Hide"), frontMatterId(FrontMatter::Hide));
    m_frontMatter->addItem(tr("Table"), frontMatterId(FrontMatter::Table));
    m_frontMatter->setToolTip(tr("The block of --- lines at the top of the file"));
    page->addWidget(withReset(pref::row(tr("Front matter"), m_frontMatter), m_frontMatter,
        [](const PrintSettings &d) { return frontMatterId(d.frontMatter); }));
    m_taskBoxes = combo(QStringLiteral("taskBoxes"));
    m_taskBoxes->addItem(tr("Show ticks"), QStringLiteral("show"));
    m_taskBoxes->addItem(tr("Hide boxes"), QStringLiteral("hide"));
    page->addWidget(withReset(pref::row(tr("Task boxes"), m_taskBoxes), m_taskBoxes,
        [](const PrintSettings &d) { return d.taskBoxes ? QStringLiteral("show") : QStringLiteral("hide"); }));
}

PrintSettings PrintDialog::settings() const
{
    PrintSettings s;
    static const QHash<int, QString> ranges = {{int(Range::All), QStringLiteral("all")},
                                               {int(Range::CurrentPage), QStringLiteral("currentPage")},
                                               {int(Range::Selection), QStringLiteral("selection")},
                                               {int(Range::Custom), QStringLiteral("custom")}};
    s.range = ranges.value(int(range()), QStringLiteral("all"));
    s.customPages = range() == Range::Custom ? m_custom->text() : QString();
    s.paper = QPageSize::key(QPageSize::PageSizeId(m_paper->currentData().toInt()));
    s.orientation = m_orientation->currentData().toString();
    s.margins = m_margins->currentData().toString();
    s.header = m_header->currentData().toString();
    s.footer = m_footer->currentData().toString();
    s.lineNumbers = m_lineNumbers->isChecked();
    s.wrap = m_wrap->isChecked();
    s.fontSize = m_fontSize->currentData().toInt();
    s.items = m_items;
    if (!m_markdownMode)
        return s;
    s.sourceText = m_markdownMode->currentData().toString() == QLatin1String("source");
    s.columns = m_columns->currentData().toInt();
    const QString links = m_linkAddresses->currentData().toString();
    s.linkAddresses = links == linkAddressesId(LinkAddresses::After)       ? LinkAddresses::After
                      : links == linkAddressesId(LinkAddresses::Footnotes) ? LinkAddresses::Footnotes
                                                                           : LinkAddresses::None;
    s.numberFigures = m_numberFigures->isChecked();
    s.captions = m_captions->currentData().toString() == QLatin1String("none") ? Captions::None : Captions::Description;
    s.picturesTogether = picturesTogetherFrom(m_together->currentData().toString());
    s.mentionMoved = m_mentionMoved->isChecked();
    s.wrapNarrow = m_wrapNarrow->isChecked();
    s.sizes.body = m_bodySize->currentData().toDouble();
    s.sizes.scale = m_scaleSizes->isChecked();
    s.fitPages = m_fitPages->isChecked();
    s.justifyText = m_justifyText->isChecked();
    s.sizes.smallestTable = m_smallestTable->currentData().toDouble();
    if (!s.sizes.scale) {
        for (const SizeRow &row : m_sizeRows)
            s.sizes.*row.size = row.combo->currentData().toDouble();
    }
    const QString lines = m_codeLines->currentData().toString();
    s.codeLines = lines == codeLinesId(CodeLines::Shrink) ? CodeLines::Shrink
                  : lines == codeLinesId(CodeLines::Cut)  ? CodeLines::Cut
                                                          : CodeLines::Wrap;
    s.codeLineNumbers = m_codeLineNumbers->isChecked();
    s.codeColors = m_codeColors->currentData().toString() != QLatin1String("blackAndWhite");
    s.codeShading = m_codeShading->isChecked();
    s.numberEquations = m_numberEquations->isChecked();
    s.wideEquations = m_wideEquations->currentData().toString() == QLatin1String("sideways") ? WideEquations::Sideways
                                                                                             : WideEquations::Shrink;
    s.breakBeforeTopHeading = m_breakBeforeHeading->isChecked();
    s.breakAtRules = m_breakAtRules->isChecked();
    s.avoidSingleLines = m_avoidSingleLines->isChecked();
    s.footnotes = m_footnotes->currentData().toString() == QLatin1String("pageBottom") ? FootnotePlace::PageBottom
                                                                                       : FootnotePlace::End;
    const QString front = m_frontMatter->currentData().toString();
    s.frontMatter = front == frontMatterId(FrontMatter::Hide)    ? FrontMatter::Hide
                    : front == frontMatterId(FrontMatter::Table) ? FrontMatter::Table
                                                                 : FrontMatter::Visual;
    s.taskBoxes = m_taskBoxes->currentData().toString() != QLatin1String("hide");
    return s;
}

void PrintDialog::applySettings(const PrintSettings &s)
{
    m_items = s.items;
    {
        // One refresh for all of it, after.
        const QScopedValueRollback<bool> applying(m_applying, true);
        static const QHash<QString, int> ranges = {{QStringLiteral("all"), int(Range::All)},
                                                   {QStringLiteral("currentPage"), int(Range::CurrentPage)},
                                                   {QStringLiteral("selection"), int(Range::Selection)},
                                                   {QStringLiteral("custom"), int(Range::Custom)}};
        Range chosen = Range(ranges.value(s.range, int(Range::All)));
        if (chosen == Range::Selection && m_document.selectionEnd <= m_document.selectionStart)
            chosen = Range::All;
        selectData(m_range, int(chosen));
        m_custom->setText(chosen == Range::Custom ? s.customPages : QString());
        // The paper chosen, else the printer's or the locale's.
        QPageSize paper = paperFromKey(s.paper);
        if (!paper.isValid() || paper.id() == QPageSize::Custom)
            paper = defaultPaper();
        if (paper.id() == QPageSize::Custom)
            paper = paperForLocale(QLocale::system());
        if (m_paper->findData(int(paper.id())) < 0)
            m_paper->addItem(paper.name(), int(paper.id()));
        selectData(m_paper, int(paper.id()));
        selectData(m_orientation, s.orientation);
        selectData(m_margins, marginsId(marginsFromId(s.margins)));
        // A Markdown file's title by default, if it has one.
        if (m_header->findData(s.header) >= 0)
            selectData(m_header, s.header);
        else if (m_document.markdown && !m_document.info.title.isEmpty())
            selectData(m_header, headerId(Header::DocumentTitle));
        else
            selectData(m_header, headerId(Header::FileNameAndDate));
        selectData(m_footer, footerId(footerFromId(s.footer)));
        const int size = s.fontSize;
        if (size > 0 && m_fontSize->findData(size) < 0) {
            int at = 0;
            while (at < m_fontSize->count() && m_fontSize->itemData(at).toInt() < size)
                ++at;
            m_fontSize->insertItem(at, tr("%1 pt").arg(size), size);
        }
        selectData(m_fontSize, size > 0 ? size : 10);
        m_lineNumbers->setChecked(s.lineNumbers);
        m_wrap->setChecked(s.wrap);
        if (m_markdownMode) {
            selectData(m_markdownMode, s.sourceText ? QStringLiteral("source") : QStringLiteral("visual"));
            selectData(m_columns, qBound(1, s.columns, 2));
            selectData(m_linkAddresses, linkAddressesId(s.linkAddresses));
            m_numberFigures->setChecked(s.numberFigures);
            setSwitchEnabled(m_mentionMoved, s.numberFigures);
            selectData(m_captions, s.captions == Captions::None ? QStringLiteral("none") : QStringLiteral("description"));
            selectData(m_together, picturesTogetherId(s.picturesTogether));
            m_mentionMoved->setChecked(s.mentionMoved);
            m_wrapNarrow->setChecked(s.wrapNarrow);
            if (s.sizes.body > 0)
                selectPoints(m_bodySize, s.sizes.body);
            else
                m_bodySize->setCurrentIndex(0);
            m_scaleSizes->setChecked(s.sizes.scale);
            m_fitPages->setChecked(s.fitPages);
            m_justifyText->setChecked(s.justifyText);
            const TextSizes resolved = s.sizes.resolved();
            for (const SizeRow &row : std::as_const(m_sizeRows))
                selectPoints(row.combo, resolved.*row.size);
            selectPoints(m_smallestTable, resolved.smallestTable);
            selectData(m_codeLines, codeLinesId(s.codeLines));
            m_codeLineNumbers->setChecked(s.codeLineNumbers);
            selectData(m_codeColors, s.codeColors ? QStringLiteral("visual") : QStringLiteral("blackAndWhite"));
            m_codeShading->setChecked(s.codeShading);
            m_numberEquations->setChecked(s.numberEquations);
            selectData(m_wideEquations, s.wideEquations == WideEquations::Sideways ? QStringLiteral("sideways")
                                                                                   : QStringLiteral("shrink"));
            m_breakBeforeHeading->setChecked(s.breakBeforeTopHeading);
            m_breakAtRules->setChecked(s.breakAtRules);
            m_avoidSingleLines->setChecked(s.avoidSingleLines);
            selectData(m_footnotes, s.footnotes == FootnotePlace::PageBottom ? QStringLiteral("pageBottom")
                                                                             : QStringLiteral("end"));
            selectData(m_frontMatter, frontMatterId(s.frontMatter));
            selectData(m_taskBoxes, s.taskBoxes ? QStringLiteral("show") : QStringLiteral("hide"));
        }
    }
    updateSizes();
    // Printed as text or as the Visual view shows it: the sources for it.
    if (!m_source || (dynamic_cast<const MarkdownSource *>(m_source.get()) != nullptr) != printsRendered())
        makeSources();
    updateSections();
    refreshResets();
    if (m_layoutTimer)
        refresh();
}

bool PrintDialog::keepsPrints() const
{
    // (Never beside a pack that has no folder.)
    return m_document.markdown && !m_document.info.path.isEmpty()
           && (!m_document.layoutFolder || !m_document.layoutFolder().isEmpty());
}

void PrintDialog::startFrom(const PrintSettings &settings, const QString &id)
{
    applySettings(settings);
    // As the window shows them (a choice it does not have, as it shows instead).
    m_started = this->settings();
    m_startedFrom = id;
    fillPrintedBefore();
}

QString PrintDialog::idOf(const PrintRecord &record) const
{
    return record.old ? QFileInfo(m_document.info.path).absoluteDir().filePath(record.file) : record.file;
}

const PrintRecord *PrintDialog::chosenRecord() const
{
    const auto it = std::find_if(m_records.cbegin(), m_records.cend(),
                                 [this](const PrintRecord &record) { return idOf(record) == m_startedFrom; });
    return it == m_records.cend() ? nullptr : &*it;
}

void PrintDialog::fillPrintedBefore()
{
    if (!m_printedBefore)
        return;
    const QSignalBlocker blocker(m_printedBefore);
    m_printedBefore->clear();
    const auto add = [this](const QString &text, const QString &id, StartKind kind, const QString &detail, const QString &tip) {
        m_printedBefore->addItem(text, id);
        const int index = m_printedBefore->count() - 1;
        m_printedBefore->setItemData(index, kind, kindRole);
        m_printedBefore->setItemData(index, detail, detailRole);
        if (!tip.isEmpty())
            m_printedBefore->setItemData(index, plainToolTip(tip, 4096), Qt::ToolTipRole);
    };
    // By name, or by date and time: with the seconds for two of one minute.
    QHash<QString, int> minutes;
    for (const PrintRecord &record : std::as_const(m_records)) {
        if (record.alias.isEmpty())
            ++minutes[printTimeText(record.lastPrinted)];
    }
    int selected = -1;
    for (const PrintRecord &record : std::as_const(m_records)) {
        const QString time = printTimeText(record.lastPrinted);
        const QString id = idOf(record);
        if (id == m_startedFrom)
            selected = m_printedBefore->count();
        if (record.old) {
            add(minutes.value(time) > 1 ? printTimeText(record.lastPrinted, true) : time, id, StartPrint,
                tr("settings file %1").arg(QFileInfo(record.name).suffix()), record.file);
            continue;
        }
        const QString pages = record.pages > 0 ? pagesText(record.pages) : QString();
        const QString tip = tr("Printed %1").arg(time);
        add(!record.alias.isEmpty()      ? record.alias
            : minutes.value(time) > 1 ? printTimeText(record.lastPrinted, true)
                                      : time,
            id, StartPrint, pages, pages.isEmpty() ? tip : tip + QStringLiteral(" · ") + pages);
    }
    if (selected < 0 && QFileInfo(m_startedFrom).isAbsolute()) {
        // A file from elsewhere (Open Settings File…).
        selected = m_printedBefore->count();
        add(QFileInfo(m_startedFrom).fileName(), m_startedFrom, StartPrint, {}, QDir::toNativeSeparators(m_startedFrom));
    }
    if (m_startedFrom.isEmpty())
        selected = m_printedBefore->count();
    add(tr("Defaults"), QString(), StartDefaults, {}, tr("The choices last used for printing"));
    m_printedBefore->insertSeparator(m_printedBefore->count());
    add(tr("Open Settings File…"), QString(), StartOpen, {}, {});
    m_printedBefore->setCurrentIndex(selected);
    // The list as wide as its rows need, within reason.
    QAbstractItemView *view = m_printedBefore->view();
    view->setMinimumWidth(qBound(m_printedBefore->minimumWidth(), view->sizeHintForColumn(0) + 24, 420));
    const PrintRecord *record = chosenRecord();
    m_renameButton->setEnabled(record && !record->old);
    m_deleteButton->setEnabled(record && !record->old);
}

void PrintDialog::refreshRecords()
{
    if (!m_printedBefore || m_printedBefore->view()->isVisible())
        return;
    const QList<PrintRecord> now = records().list();
    if (std::equal(now.cbegin(), now.cend(), m_records.cbegin(), m_records.cend(), [](const PrintRecord &a, const PrintRecord &b) {
            return a.file == b.file && a.alias == b.alias && a.lastPrinted == b.lastPrinted && a.pages == b.pages;
        }))
        return;
    m_records = now;
    fillPrintedBefore();
}

void PrintDialog::changeEvent(QEvent *event)
{
    QDialog::changeEvent(event);
    // (Another window, or another copy of the app, may have printed it.)
    if (event->type() == QEvent::ActivationChange && isActiveWindow() && !m_busy)
        refreshRecords();
}

void PrintDialog::printedBeforeChosen(int index)
{
    if (index < 0)
        return;
    const int kind = m_printedBefore->itemData(index, kindRole).toInt();
    const QString id = m_printedBefore->itemData(index).toString();
    if (kind == StartDefaults) {
        startFrom(PrintSettings::lastUsed(true), {});
        endStep(m_printedBefore);
        return;
    }
    if (kind == StartOpen) {
        fillPrintedBefore(); // (Shown as it was while the file window is open.)
        QPointer<PrintDialog> self(this);
        const QString path = QFileDialog::getOpenFileName(this, tr("Open Print Settings"),
                                                          QFileInfo(m_document.info.path).absolutePath(),
                                                          tr("Print settings (*%1)").arg(QLatin1String(settingsSuffix)));
        if (self && !path.isEmpty())
            openSettingsFile(path);
        return;
    }
    if (QFileInfo(id).isAbsolute()) {
        openSettingsFile(id);
        return;
    }
    // (As it is now: it may have been printed, or deleted, elsewhere since.)
    if (const std::optional<PrintRecord> record = records().read(id)) {
        startFrom(record->settings, id);
        endStep(m_printedBefore);
        return;
    }
    const QString name = m_printedBefore->itemText(index);
    m_records = records().list();
    fillPrintedBefore();
    plainBox(this, QMessageBox::Warning, windowTitle(),
             tr("The print “%1” cannot be read any more: it may have been renamed or deleted in another window.").arg(name));
}

bool PrintDialog::openSettingsFile(const QString &path)
{
    QString error;
    const std::optional<PrintSettings> read = readSettingsFile(path, &error);
    if (!read) {
        fillPrintedBefore(); // (What it shows still.)
        plainBox(this, QMessageBox::Warning, windowTitle(),
                 tr("Could not read “%1”.").arg(QFileInfo(path).fileName()) + u' ' + error);
        return false;
    }
    startFrom(*read, QFileInfo(path).absoluteFilePath());
    endStep(m_printedBefore);
    return true;
}

void PrintDialog::renameRecord()
{
    const PrintRecord *chosen = chosenRecord();
    if (!chosen || chosen->old)
        return;
    const QString file = chosen->file;
    QString name = chosen->alias;
    const auto taken = [this, file](const QString &other) {
        return std::any_of(m_records.cbegin(), m_records.cend(), [&](const PrintRecord &record) {
            return record.file != file && record.alias.compare(other, Qt::CaseInsensitive) == 0;
        });
    };
    QPointer<PrintDialog> self(this);
    if (!askLayoutName(this, tr("Rename Print"), tr("A print with a name stays in the list until you delete it."), &name, taken,
                       tr("There is a print with this name already."))
        || !self)
        return;
    QString error;
    const QString renamed = records().rename(file, name, &error);
    if (!renamed.isEmpty()) {
        // (Its file goes by its name: the steps know it by that.)
        const auto follow = [&](QString &id) {
            if (id == file)
                id = renamed;
        };
        follow(m_startedFrom);
        follow(m_state.startedFrom);
        for (Step &step : m_steps) {
            follow(step.before.startedFrom);
            follow(step.after.startedFrom);
        }
    }
    m_records = records().list();
    fillPrintedBefore();
    if (renamed.isEmpty())
        plainBox(this, QMessageBox::Warning, tr("Rename Print"), tr("The print could not be renamed.") + u' ' + error);
}

void PrintDialog::deleteRecord()
{
    const PrintRecord *chosen = chosenRecord();
    if (!chosen || chosen->old)
        return;
    const QString file = chosen->file;
    QPointer<PrintDialog> self(this);
    QPointer<QMessageBox> box = new QMessageBox(QMessageBox::Warning, tr("Delete Print"),
                                                tr("Delete the print “%1” from the list?").arg(m_printedBefore->currentText()),
                                                QMessageBox::NoButton, this);
    box->setInformativeText(tr("Its settings are lost, and this cannot be undone. A PDF file made with them stays, and so do "
                               "the choices in this window."));
    makePlainText(*box); // Names the print.
    const QPushButton *remove = box->addButton(tr("&Delete"), QMessageBox::DestructiveRole);
    box->setDefaultButton(box->addButton(QMessageBox::Cancel));
    box->exec();
    if (!self || !box)
        return;
    const bool confirmed = box->clickedButton() == remove;
    delete box;
    if (!confirmed)
        return;
    QString error;
    const bool removed = records().remove(file, &error);
    m_records = records().list();
    fillPrintedBefore();
    // (Gone already, deleted in another window: as asked.)
    if (!removed && chosenRecord())
        plainBox(this, QMessageBox::Warning, tr("Delete Print"), tr("The print could not be deleted.") + u' ' + error);
}

void PrintDialog::keepPrint(const PrintSettings &used, int pages)
{
    if (!keepsPrints())
        return;
    QString error;
    const QString file = records().add(used, QDateTime::currentDateTime(), &error, pages);
    if (file.isEmpty()) {
        Q_EMIT printNotKept(error);
        return;
    }
    // (In the pack's folder, but it will not get into the pack.)
    if (const QFileInfo file(m_document.info.path); m_document.layoutFolder && file.exists() && !file.isWritable())
        Q_EMIT printNotKept(tr("%1 can only be read.").arg(m_document.info.name));
    // The window goes on from it, if it stays open.
    m_startedFrom = file;
    m_started = settings();
    m_state = state();
    m_records = records().list();
    fillPrintedBefore();
}

PrintSettings PrintDialog::usedSettings(const PageSetup &setup, const PageSource &source, const QList<int> &pages,
                                        QPrinter::PrintRange range, bool asHere) const
{
    PrintSettings used = settings();
    if (setup.paper.isValid() && setup.paper.id() != QPageSize::Custom)
        used.paper = QPageSize::key(setup.paper.id());
    used.orientation = setup.orientation == QPageLayout::Landscape ? QStringLiteral("landscape") : QStringLiteral("portrait");
    if (asHere)
        return used;
    used.customPages.clear();
    if (&source == m_selectionSource.get()) {
        used.range = QStringLiteral("selection"); // (All of it, or some: there is no choice for that.)
    } else if (range == QPrinter::CurrentPage) {
        used.range = QStringLiteral("currentPage");
    } else if (pages == allPages(source)) {
        used.range = QStringLiteral("all");
    } else {
        used.range = QStringLiteral("custom");
        used.customPages = toRanges(pages).toString();
    }
    return used;
}

// Undo and Redo ----------------------------------------------------------------

namespace {

// The figures, tables and groups whose choices differ.
QStringList changedItems(const PrintSettings &before, const PrintSettings &after)
{
    const auto byId = [](const QJsonArray &items) {
        QHash<QString, QJsonObject> objects;
        for (const QJsonValue &value : items)
            objects.insert(value.toObject().value(QStringLiteral("id")).toString(), value.toObject());
        return objects;
    };
    const QHash<QString, QJsonObject> from = byId(before.items);
    const QHash<QString, QJsonObject> to = byId(after.items);
    QStringList changed;
    for (auto it = to.cbegin(); it != to.cend(); ++it) {
        if (from.value(it.key()) != it.value())
            changed.append(it.key());
    }
    // (One taken out: all of its choices the defaults again. With another
    // changed, it is that one under the id it had before.)
    if (changed.isEmpty()) {
        for (auto it = from.cbegin(); it != from.cend(); ++it) {
            if (!to.contains(it.key()))
                changed.append(it.key());
        }
    }
    return changed;
}

} // namespace

void PrintDialog::endStep(QWidget *control)
{
    const State now = state();
    const State before = std::exchange(m_state, now);
    if (now.settings == before.settings)
        return;
    // Typed on (or a number held up or down): the same step, or none if it
    // is back to what it was.
    if (control && control == m_typing && m_done > 0 && m_done == m_steps.size()) {
        m_steps.last().after = now;
        if (m_steps.constLast().before.settings == now.settings) {
            m_steps.removeLast();
            --m_done;
            m_typing = nullptr;
        }
    } else {
        m_steps.resize(m_done);
        m_steps.append({before, now, control});
        ++m_done;
        m_typing = control && (control == m_custom || qobject_cast<QAbstractSpinBox *>(control)) ? control : nullptr;
    }
    updateUndo();
}

bool PrintDialog::isTypingCaption() const
{
    return m_itemCaption && m_itemCaption->hasFocus() && m_itemCaption->isUndoAvailable();
}

bool PrintDialog::canUndo() const
{
    return isTypingCaption() || m_done > 0;
}

bool PrintDialog::canRedo() const
{
    return (m_itemCaption && m_itemCaption->hasFocus() && m_itemCaption->isRedoAvailable())
           || (!isTypingCaption() && m_done < m_steps.size());
}

void PrintDialog::updateUndo()
{
    m_undoButton->setEnabled(canUndo());
    m_redoButton->setEnabled(canRedo());
}

void PrintDialog::undo()
{
    if (m_busy || !canUndo())
        return;
    if (isTypingCaption()) {
        m_itemCaption->undo();
        return;
    }
    const Step step = m_steps.at(--m_done);
    showStep(step, step.before);
}

void PrintDialog::redo()
{
    if (m_busy || !canRedo())
        return;
    if (m_itemCaption && m_itemCaption->hasFocus() && m_itemCaption->isRedoAvailable()) {
        m_itemCaption->redo();
        return;
    }
    const Step step = m_steps.at(m_done++);
    showStep(step, step.after);
}

void PrintDialog::showStep(const Step &step, const State &to)
{
    m_typing = nullptr;
    m_shownItem.clear(); // (Its caption is shown anew, with the focus in it too.)
    applySettings(to.settings);
    m_startedFrom = to.startedFrom;
    m_started = to.started;
    fillPrintedBefore();
    m_state = state();
    updateUndo();
    if (!m_tabs)
        return;

    // What it changed, on the screen: a figure's or table's choices in their
    // tab, with it chosen and its page shown; another choice in its tab.
    PrintSettings others = step.after.settings;
    others.items = step.before.settings.items;
    if (others == step.before.settings) {
        if (m_tabs->isTabEnabled(1))
            m_tabs->setCurrentIndex(1);
        // (Several, as pictures side by side: their group.)
        const QStringList changed = changedItems(step.before.settings, step.after.settings);
        const QList<MarkdownSource::Item> all = items();
        QSet<QString> shown;
        for (const QString &id : changed) {
            for (const MarkdownSource::Item &item : all) {
                if (item.id == id)
                    shown.insert(changed.size() > 1 && item.group >= 0 ? groups().at(item.group).id : id);
            }
            for (const MarkdownSource::Group &group : groups()) {
                if (group.id == id)
                    shown.insert(id);
            }
        }
        if (shown.size() == 1) {
            const QString id = *shown.cbegin();
            // (A picture of it that is chosen may stay so.)
            const int now = selectedIndex();
            if (now < 0 || all.at(now).group < 0 || groups().at(all.at(now).group).id != id)
                selectItem(id);
            m_followedPage = -1;
            followSelectedItem();
        }
    }
    QWidget *control = step.control;
    if (!control)
        return;
    for (int i = 0; i < m_tabs->count(); ++i) {
        if (m_tabs->widget(i)->isAncestorOf(control) && m_tabs->isTabEnabled(i))
            m_tabs->setCurrentIndex(i);
    }
    if (m_otherSizes->isAncestorOf(control))
        m_otherSizesButton->setChecked(true);
    for (QWidget *parent = control->parentWidget(); parent; parent = parent->parentWidget()) {
        if (auto *scroll = qobject_cast<QScrollArea *>(parent)) {
            scroll->widget()->layout()->activate();
            scroll->ensureWidgetVisible(control);
            break;
        }
    }
}

bool PrintDialog::eventFilter(QObject *watched, QEvent *event)
{
    // A field takes the Undo and Redo keys even with nothing to undo: then
    // they are the window's.
    if (event->type() == QEvent::ShortcutOverride) {
        const auto *key = static_cast<QKeyEvent *>(event);
        const auto *edit = qobject_cast<QLineEdit *>(watched);
        if (edit
            && ((key->matches(QKeySequence::Undo) && !edit->isUndoAvailable())
                || (key->matches(QKeySequence::Redo) && !edit->isRedoAvailable()))) {
            event->ignore();
            return true;
        }
    }
    return QDialog::eventFilter(watched, event);
}

void PrintDialog::saveSettings() const
{
    settings().remember(m_document.markdown);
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
    // Printed as the Visual view shows it, the header and footer have a size of their own.
    m_setup.headerPoints = printsRendered() && m_bodySize ? settings().sizes.resolved().headerFooter
                                                          : TextSizes::headerFooterPoints;

    // (The page under the pointer is another now.)
    stopDrag();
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

bool PrintDialog::finishLayout()
{
    // The whole document too for a selection: the system window counts its
    // pages there (Linux, Windows: prepareSystemPrint).
    const auto done = [this] { return laidOut() && m_source->isComplete(); };
    if (done())
        return true;
    QPointer<PrintDialog> self(this);
    {
        // (Busy: "Laying out pages…" shows, and no choice changes meanwhile.)
        const Busy busy(this);
        while (!layOutSome(layoutStep) || !m_source->isComplete()) {
            QCoreApplication::processEvents();
            if (!self)
                return false;
        }
    }
    updatePages(true);
    return true;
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
    updateItemList();
    updateSets();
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
    m_preview->setPaper(pagePaper(m_setup, source(), m_previewPage));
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
        if (const int count = markdown->diagramsDrawing(); count > 0)
            parts.append(count == 1 ? tr("Drawing 1 diagram…") : tr("Drawing %1 diagrams…").arg(count));
        if (const int count = markdown->mathDrawing(); count > 0)
            parts.append(count == 1 ? tr("Drawing 1 equation…") : tr("Drawing %1 equations…").arg(count));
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

    // Never through a link: that would write the file it leads to, which
    // may be another's (a link someone else put in the folder). Looked at
    // now, after any wait for pictures; written beside the file and put in
    // its place once complete, so a failure (a full disk) leaves an
    // existing file as it was (ReplacingFile).
    ReplacingFile file(fileName);
    QString reason;
    if (!file.open(&reason))
        return fail(reason);
    bool painted = false;
    Wait wait = Wait::Ready;
    {
        Waiting waiting(this);
        QPdfWriter writer(file.device());
        writer.setPageLayout(QPageLayout(m_setup.paper, m_setup.orientation, QMarginsF(), QPageLayout::Point));
        writer.setTitle(m_document.info.name);
        writer.setCreator(QStringLiteral("Visual Notepad"));
        painted = printPages(writer, m_setup, m_document.info, source(), m_pages, paintWhenReady(source(), waiting, &wait));
    }
    if (wait == Wait::Gone)
        return false; // The window is gone.
    if (wait == Wait::Cancelled) {
        m_cancelled = true;
        refresh();
        return false;
    }
    if (!painted)
        return fail({});
    if (!file.commit(&reason))
        return fail(reason);
    Q_EMIT pagesPrinted(m_pages);
    saveSettings();
    keepPrint(settings(), int(m_pages.size()));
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

bool PrintDialog::printWithSystemChoices(QPrinter &printer, QString *error)
{
    if (m_busy)
        return false;
    m_cancelled = false;
    PageSetup setup = m_setup;
    const QPageLayout layout = printer.pageLayout();
    if (layout.pageSize().isValid())
        setup.paper = layout.pageSize();
    setup.orientation = layout.orientation();
    // Laid out for this paper, and for what this printer can print (tables
    // grow into the margins no nearer the edge).
    m_printing = setup;
    m_printerMargins = layout.minimumMargins();
    if (layout.units() != QPageLayout::Point) {
        QPageLayout points = layout;
        points.setUnits(QPageLayout::Point);
        m_printerMargins = points.minimumMargins();
    }
    // (Only if the window is still there: its parent may delete it while
    // printing waits for diagrams and pictures.)
    QPointer<PrintDialog> self(this);
    const auto unset = qScopeGuard([self] {
        if (!self)
            return;
        self->m_printing.reset();
        self->m_printerMargins = {};
    });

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
    bool asHere = false; // The pages chosen in this window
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
            asHere = true;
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
        const QList<int> all = pages;
        pages = applyCupsPageChoices(
            pages, &options, printer.printRange() == QPrinter::PageRange && printer.fromPage() % 2 == 0);
        asHere = asHere && pages == all;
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
    bool printed = false;
    Wait wait = Wait::Ready;
    if (!order.isEmpty()) {
        Waiting waiting(this);
        // To a PDF file (Print to file, Linux): as Save as PDF, never through
        // a link at its name. (Qt's PDF engine would open the name for
        // writing, following a link: QPdfEngine::begin.)
        if (printer.outputFormat() == QPrinter::PdfFormat && !printer.outputFileName().isEmpty())
            printed = printToPdfFile(printer, setup, chosen, order, error, paintWhenReady(chosen, waiting, &wait));
        else
            printed = printPages(printer, setup, m_document.info, chosen, order, paintWhenReady(chosen, waiting, &wait));
    }
    if (wait == Wait::Gone)
        return false; // The window is gone (and its sources with it).
    if (wait == Wait::Cancelled) {
        // Stopped by the wait: printPages left the pages it kept to us.
        chosen.releaseKeptPages();
        m_cancelled = true;
        refresh();
        return false;
    }
    const PrintSettings used = usedSettings(setup, chosen, pages, printer.printRange(), asHere);
    if (printed)
        Q_EMIT pagesPrinted(order);
    refresh(); // Back to this window's paper, for the preview.
    if (printed) {
        saveSettings();
        keepPrint(used, int(pages.size()));
    }
    return printed;
}

bool PrintDialog::printToPdfFile(const QPrinter &printer, const PageSetup &setup, const PageSource &source,
                                 const QList<int> &pages, QString *error, const std::function<bool(int)> &ready) const
{
    ReplacingFile file(printer.outputFileName());
    if (!file.open(error))
        return false;
    bool painted = false;
    {
        // As the printer would have written it.
        QPdfWriter writer(file.device());
        writer.setResolution(printer.resolution());
        writer.setPdfVersion(printer.pdfVersion());
        if (printer.colorMode() == QPrinter::GrayScale)
            writer.setColorModel(QPdfWriter::ColorModel::Grayscale);
        writer.setPageLayout(QPageLayout(setup.paper, setup.orientation, QMarginsF(), QPageLayout::Point));
        writer.setTitle(printer.docName());
        writer.setCreator(printer.creator());
        painted = printPages(writer, setup, m_document.info, source, pages, ready);
    }
    return painted && file.commit(error);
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
            && plainBox(this, QMessageBox::Question, tr("Save as PDF"),
                        tr("“%1” already exists. Do you want to replace it?").arg(QFileInfo(path).fileName()),
                        QMessageBox::Yes | QMessageBox::No, QMessageBox::No)
                   != QMessageBox::Yes)
            return false;
    }
    QPointer<PrintDialog> self(this);
    QString error;
    if (!writePdf(path, &error)) {
        if (self && !error.isEmpty())
            plainBox(this, QMessageBox::Warning, tr("Save as PDF"), error);
        return false;
    }
    return true;
}

void PrintDialog::next()
{
    if (m_busy)
        return;
    QPointer<PrintDialog> self(this);
    // The system window's page count and range come from the pages chosen
    // here (prepareSystemPrint): all laid out first, or it would get the
    // count so far, and no pages while a range is past it.
    if (!finishLayout())
        return; // The window is gone.
    if (m_pages.isEmpty())
        return; // (A wrong custom range: said under it.)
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
    QString error;
    const bool printed = printWithSystemChoices(printer, &error);
    if (!self)
        return;
    if (!printed) {
        if (m_cancelled)
            return; // While it waited for pictures.
        QString text = tr("Could not print “%1”.").arg(m_document.info.name);
        if (!error.isEmpty())
            text = tr("Could not write “%1”.").arg(QDir::toNativeSeparators(printer.outputFileName())) + u' ' + error;
        plainBox(this, QMessageBox::Warning, tr("Save as PDF / Print"), text);
        return;
    }
    accept();
}

} // namespace vn::print
