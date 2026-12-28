// Pictures that stand together in the rendered view: which rows show a group
// of them and how, what the user chooses for a group, the viewer that goes
// through its pictures, and the picture shown large while the pointer rests
// on it. (Which pictures are a group: figures::pictureGroups; where each of
// them goes: together::layOut; drawing them: RenderedBlock.)
#include "VisualView.h"

#include "../Settings.h"
#include "../Theme.h"
#include "BlockSpacing.h"
#include "FigureBar.h"
#include "ImageViewer.h"
#include "MarkdownModel.h"

#include <QActionGroup>
#include <QApplication>
#include <QMenu>
#include <QMouseEvent>
#include <QPainter>
#include <QPainterPath>
#include <QPointingDevice>
#include <QTimer>

#include <algorithm>

namespace vn {

namespace {

// The space between two pictures of a row that is made of paragraphs shown
// as text after all (a line of badges in each): that between two rows.
constexpr qreal contentGap = 4; // Under a block's content, in its row.

// Pointing at a picture shows it large after this long, if that makes it at
// least so much wider.
constexpr int peekDelay = 500;
constexpr qreal peekGain = 1.25;
// Its frame, the shadow around that, and what stays free at the window's edges.
constexpr int peekPadding = 7;
constexpr int peekShadow = 8;
constexpr int peekMargin = 6;
// About what the arrow covers around the point it shows at.
constexpr QMargins pointerRoom(10, 10, 22, 26);

} // namespace

const figures::PictureGroup *VisualView::groupOfBlock(int block)
{
    if (m_pictureGroupsGeneration != m_model->parseGeneration()) {
        m_pictureGroupsGeneration = m_model->parseGeneration();
        m_pictureGroups = figures::pictureGroups(m_model->parsedBlocks());
        m_groupOfBlock.clear();
        if (!m_pictureGroups.isEmpty())
            m_groupOfBlock.assign(m_model->parsedBlockCount(), -1);
        for (int i = 0; i < int(m_pictureGroups.size()); ++i)
            std::fill(m_groupOfBlock.begin() + m_pictureGroups[i].firstBlock,
                      m_groupOfBlock.begin() + m_pictureGroups[i].lastBlock + 1, i);
    }
    if (block < 0 || block >= int(m_groupOfBlock.size()) || m_groupOfBlock[block] < 0)
        return nullptr;
    return &m_pictureGroups.at(m_groupOfBlock[block]);
}

VisualView::PictureKeys VisualView::pictureKeys(const QList<figures::GroupPicture> &pictures,
                                                std::optional<FigureIndex::Place> edited)
{
    PictureKeys keys;
    QHash<QString, int> counts;
    for (const figures::GroupPicture &picture : pictures) {
        const int before = edited ? figureIndex().before(picture.id, *edited) + counts[picture.id]++
                                  : figureIndex().before(picture.id, {picture.block, picture.offset});
        keys.append({picture.id, before + 1});
    }
    // One the index does not count (a picture carried in the text) is not
    // found again for certain: the others go first.
    std::stable_partition(keys.begin(), keys.end(), [this](const auto &key) { return figureIndex().count(key.first) > 0; });
    return keys;
}

GroupChoice VisualView::groupChoice(const QList<figures::GroupPicture> &pictures,
                                    std::optional<FigureIndex::Place> edited)
{
    if (m_groupChoices.isEmpty())
        return {};
    // It is kept by the picture that was the first: one put before it since
    // does not lose it.
    for (const auto &[id, nth] : pictureKeys(pictures, edited)) {
        if (const auto of = m_groupChoices.constFind(id); of != m_groupChoices.cend()) {
            if (const auto choice = of->constFind(nth); choice != of->cend())
                return *choice;
        }
    }
    return {};
}

std::optional<VisualView::PictureRun> VisualView::pictureRun(const Row &r)
{
    const int index = rowOfLine(r.firstLine);
    const auto &spans = m_model->spans();
    if (index < 0 || index >= int(m_rows.size()))
        return std::nullopt;
    const RowInfo &info = m_rows[index];
    if (!info.row.rendered || info.item >= 0 || info.span < 0 || info.span >= int(spans.size()))
        return std::nullopt;
    const MarkdownModel::Span &span = spans[info.span];

    PictureRun run;
    const auto take = [&run](const figures::PictureGroup &group, std::span<const core::Block> blocks, int from, int to) {
        const int top = int(blocks[from].first_line);
        for (int i = 0; i < int(group.pictures.size()); ++i) {
            const figures::GroupPicture &picture = group.pictures[i];
            if (picture.block < from || picture.block > to)
                continue;
            if (run.count++ == 0)
                run.first = i;
            // (A line of the paragraph is one of its HTML too.)
            const core::Block &block = blocks[picture.block];
            const auto breaks = std::count(block.html.data(), block.html.data() + picture.offset, '\n');
            run.lines.push_back(qMin(int(block.first_line) + int(breaks), int(block.last_line)) - top);
        }
        run.pictures = group.pictures;
    };

    int liveFirst = -1;
    int liveLast = -2;
    if (!info.chip && span.block < 0 && liveLines(&liveFirst, &liveLast) && span.first <= liveLast && span.last >= liveFirst) {
        // Lines edited in rendered text: the blocks of their own parse.
        const rust::Vec<core::Block> &blocks = liveBlocks(m_model->sourceText(span.first, span.last));
        const std::span<const core::Block> all(blocks.data(), blocks.size());
        int from = -1;
        int to = -1;
        for (int i = 0; i < int(all.size()); ++i) {
            const int line = span.first + int(all[i].first_line);
            if (line < r.firstLine || line > r.lastLine)
                continue;
            from = from < 0 ? i : from;
            to = i;
        }
        if (from < 0)
            return std::nullopt;
        for (const figures::PictureGroup &group : figures::pictureGroups(all)) {
            if (group.firstBlock <= from && from <= group.lastBlock)
                take(group, all, from, to);
        }
        run.edited = placeOfSpan(info.span);
    } else {
        const int block = span.block >= 0 ? span.block : span.previous;
        const figures::PictureGroup *group = groupOfBlock(block);
        if (!group)
            return std::nullopt;
        take(*group, m_model->parsedBlocks(), block, block + (info.lastSpan > info.span ? info.lastSpan - info.span : 0));
    }
    if (run.count == 0)
        return std::nullopt;
    run.choice = groupChoice(run.pictures, run.edited);
    return run;
}

core::Block VisualView::joinedBlock(std::span<const core::Block> blocks)
{
    core::Block joined = blocks.front();
    QByteArray html;
    for (const core::Block &block : blocks) {
        html.append(block.html.data(), qsizetype(block.html.size()));
        joined.last_line = block.last_line;
        joined.has_remote_image = joined.has_remote_image || block.has_remote_image;
    }
    joined.html = rust::String(html.constData(), html.size());
    return joined;
}

const RenderContext &VisualView::blockContext(const RenderContext &ctx, const core::Block &block, const Row &r)
{
    const RenderContext &sized = m_figureScales.isEmpty() ? ctx : contextWith(ctx, figures::find(block), figurePlace(r));
    const std::optional<PictureRun> run = pictureRun(r);
    // (One that a caret or an edit parted from the others is alone.)
    if (!run || run->count < 2 || howShown(run->choice) == PicturesTogether::OneBelowTheOther)
        return sized;
    if (&sized != &m_contextWithFigures)
        m_contextWithFigures = sized;
    RenderContext::Together &together = m_contextWithFigures.together.emplace();
    together.how = howShown(run->choice);
    together.size = run->choice.size;
    together.large = qBound(0, run->choice.large - 1 - run->first, run->count - 1);
    for (int i = run->first; i < run->first + run->count; ++i)
        together.descriptions.append(run->pictures[i].description);
    together.lines = run->lines;
    together.paragraphGap = contentGap + spacing::betweenBlocks(bodyLineHeight());
    return m_contextWithFigures;
}

// ---------------------------------------------------------------------------
// The user's choices

void VisualView::setGroupChoice(const PictureRun &run, const GroupChoice &choice)
{
    // (That lays out this view again, and the others showing the layout: see
    // figureScalesChanged.)
    m_layouts->setGroupChoice(layoutView(), pictureKeys(run.pictures, run.edited), choice);
}

bool VisualView::groupsRegroup() const
{
    if (!m_layouts)
        return false;
    const GroupChoices now = m_layouts->groupChoices(layoutView());
    if (now == m_groupChoices)
        return false;
    const auto ways = [](const GroupChoices &choices) {
        QHash<QString, QMap<int, PicturesTogether>> result;
        for (auto id = choices.cbegin(); id != choices.cend(); ++id) {
            for (auto it = id->cbegin(); it != id->cend(); ++it) {
                if (it->together)
                    result[id.key()].insert(it.key(), *it->together);
            }
        }
        return result;
    };
    return ways(now) != ways(m_groupChoices);
}

void VisualView::togetherChanged()
{
    const PicturesTogether together
        = togetherFrom(Settings::instance().value(key::picturesTogether).toString()).value_or(PicturesTogether::SideBySide);
    if (together == m_together)
        return;
    // The top of the view stays at the same source line.
    std::optional<Place> kept;
    if (isVisible())
        kept = place();
    m_together = together;
    ++m_figureRevision;
    m_rowsStale = true;
    hideFigureBar();
    hidePeek();
    if (!kept)
        return;
    relayout();
    restorePlace(*kept);
}

void VisualView::addPicturesMenu(QMenu *menu, int index, const QPointF &point, bool atCaret)
{
    if (index < 0 || index >= int(m_rows.size()) || !row(index).rendered)
        return;
    const Row r = row(index);
    const Render *render = rendered(r);
    if (!render || !render->block || render->block->kind() == RenderedBlock::Kind::Chip)
        return;
    const std::vector<RenderedBlock::Figure> figures = render->block->figures();
    // (The caret stands before or after a picture, not in it.)
    const qreal beside = atCaret ? 4 : 0;
    if (std::none_of(figures.begin(), figures.end(), [&](const auto &figure) {
            return figure.rect.adjusted(-beside, 0, beside, 0).contains(point);
        }))
        return;
    const std::optional<PictureRun> run = pictureRun(r);
    if (!run || run->pictures.size() < 2)
        return;
    // A line of badges is shown as text, whatever is chosen.
    if (!render->block->isPictureGroup()
        && std::none_of(figures.begin(), figures.end(),
                        [this](const auto &figure) { return figure.rect.height() >= 2 * bodyLineHeight(); }))
        return;

    menu->addSeparator();
    QMenu *ways = menu->addMenu(tr("Pictures Together"));
    ways->setObjectName(QStringLiteral("PicturesTogether"));
    auto *group = new QActionGroup(ways);
    const auto add = [&](const QString &text, std::optional<PicturesTogether> together) {
        QAction *action = ways->addAction(text, this, [this, run = *run, together] {
            GroupChoice choice = run.choice;
            choice.together = together;
            setGroupChoice(run, choice);
        });
        action->setCheckable(true);
        action->setChecked(run->choice.together == together);
        group->addAction(action);
    };
    add(tr("Side by Side"), PicturesTogether::SideBySide);
    add(tr("One Large, the Rest Small"), PicturesTogether::OneLarge);
    add(tr("Equal Tiles"), PicturesTogether::EqualTiles);
    add(tr("One Below the Other"), PicturesTogether::OneBelowTheOther);
    ways->addSeparator();
    add(tr("As in Preferences"), std::nullopt);
}

bool VisualView::smallPicturePressed(const Row &r, const RenderedBlock *block, const QPointF &point, const QMouseEvent *event)
{
    if ((event->modifiers() & ~Qt::KeypadModifier) != Qt::NoModifier)
        return false;
    bool small = false;
    const int picture = block->groupPictureAt(point, &small);
    const std::optional<PictureRun> run = small ? pictureRun(r) : std::nullopt;
    // (The one shown large opens in the viewer, as that does.)
    if (!run || qBound(0, run->choice.large - 1 - run->first, run->count - 1) == picture)
        return false;
    GroupChoice choice = run->choice;
    choice.large = run->first + picture + 1;
    setGroupChoice(*run, choice);
    return true;
}

// ---------------------------------------------------------------------------
// The viewer

ImageViewer::Entry VisualView::pictureEntry(const std::shared_ptr<const RenderedBlock> &block,
                                            const RenderedBlock::Picture &picture, bool later)
{
    ImageViewer::Entry entry;
    entry.title = picture.title;
    entry.version = RenderedBlock::pictureVersion(picture);
    if (later)
        entry.load = [block, picture] { return block->pictureImage(picture); };
    else
        entry.image = block->pictureImage(picture);
    return entry;
}

bool VisualView::openGroup(const Row &r, int index)
{
    const Render *render = rendered(r);
    if (!render || index < 0)
        return false;
    const std::shared_ptr<const RenderedBlock> block = render->block;
    auto entries = std::make_shared<std::vector<ImageViewer::Entry>>();
    int shown = -1;
    for (int i = 0; i < block->groupCount(); ++i) {
        const std::optional<RenderedBlock::Picture> picture = block->groupPicture(i);
        if (!picture || block->pictureOwnSize(*picture).isEmpty())
            continue;
        if (i == index)
            shown = int(entries->size());
        entries->push_back(pictureEntry(block, *picture, true));
    }
    if (shown < 0)
        return false;
    ItemRequest request;
    request.kind = ItemRequest::Kind::Figure;
    request.firstLine = r.firstLine;
    request.lastLine = r.lastLine;
    request.set = true;
    request.index = shown;
    request.make = [entries, shown](QWidget *parent) -> QDialog * { return new ImageViewer(*entries, shown, parent); };
    request.refresh = [self = QPointer<VisualView>(this)](QDialog *viewer, const QString &, int first, int last) {
        return self ? self->refreshItem(viewer, ItemRequest::Kind::Figure, QString(), true, first, last) : ItemRefresh();
    };
    showItem(request);
    return true;
}

// ---------------------------------------------------------------------------
// Pointing at a picture

// The picture, in a frame over the window: a child of the window, which takes
// neither the pointer nor the focus. It is there from when the pointer comes
// to a picture, hidden until it has rested on it.
class VisualView::PicturePeek : public QWidget
{
public:
    explicit PicturePeek(QWidget *window)
        : QWidget(window)
    {
        setObjectName(QStringLiteral("PicturePeek"));
        setAttribute(Qt::WA_TransparentForMouseEvents);
        setAttribute(Qt::WA_NoSystemBackground);
        setFocusPolicy(Qt::NoFocus);
        rest.setSingleShot(true);
        rest.setInterval(peekDelay);
        hide();
    }

    // What is pointed at.
    QTimer rest; // Runs while the pointer rests on it.
    std::shared_ptr<const RenderedBlock> block;
    RenderedBlock::Picture picture;
    QRectF source; // Where it is, in the viewport.
    QPoint pointer; // In the viewport.
    bool waiting = false; // The picture is read on a worker.
    QImage image;
    std::function<void()> dismiss;

    void arm()
    {
        // Any key, press or turn of the wheel ends it, wherever it goes.
        if (!m_armed)
            qApp->installEventFilter(this);
        m_armed = true;
        rest.start();
    }

    void disarm()
    {
        if (m_armed)
            qApp->removeEventFilter(this);
        m_armed = false;
        rest.stop();
        waiting = false;
        block.reset();
        image = {};
        source = {};
        hide();
    }

    bool isArmed() const { return m_armed; }

protected:
    bool eventFilter(QObject *watched, QEvent *event) override
    {
        switch (event->type()) {
        case QEvent::KeyPress:
        case QEvent::MouseButtonPress:
        case QEvent::MouseButtonDblClick:
        case QEvent::Wheel:
        case QEvent::TouchBegin:
        case QEvent::WindowDeactivate:
            dismiss();
            break;
        case QEvent::Resize:
            if (watched == parentWidget())
                dismiss();
            break;
        default:
            break;
        }
        return false;
    }

    void paintEvent(QPaintEvent *) override
    {
        QPainter painter(this);
        painter.setRenderHint(QPainter::Antialiasing);
        painter.setRenderHint(QPainter::SmoothPixmapTransform);
        const QRectF frame = QRectF(rect()).adjusted(peekShadow, peekShadow, -peekShadow, -peekShadow);
        // The soft shadow of the lightbox's card.
        for (int i = 1; i <= peekShadow - 2; ++i) {
            QPainterPath path;
            path.addRoundedRect(frame.adjusted(-i, -i + 2, i, i + 2), 4 + i, 4 + i);
            painter.fillPath(path, QColor(0, 0, 0, 12));
        }
        QPainterPath card;
        card.addRoundedRect(frame.adjusted(0.5, 0.5, -0.5, -0.5), 4, 4);
        painter.fillPath(card, theme::color(theme::Role::editor));
        painter.setPen(theme::color(theme::Role::divider));
        painter.drawPath(card);
        painter.drawImage(frame.adjusted(peekPadding, peekPadding, -peekPadding, -peekPadding), image);
    }

private:
    bool m_armed = false;
};

void VisualView::hidePeek()
{
    auto *peek = static_cast<PicturePeek *>(m_peek.data());
    if (!peek || !peek->isArmed())
        return;
    const QRectF mark = peek->isVisible() ? peek->source : QRectF();
    peek->disarm();
    if (!mark.isEmpty())
        viewport()->update(mark.adjusted(-3, -3, 3, 3).toAlignedRect());
}

void VisualView::updatePeek(const QMouseEvent *event)
{
    const QPoint point = event->position().toPoint();
    const auto target = [&]() -> std::optional<std::tuple<std::shared_ptr<const RenderedBlock>, RenderedBlock::Picture, QRectF>> {
        if (event->buttons() != Qt::NoButton
            || event->pointingDevice()->type() == QInputDevice::DeviceType::TouchScreen
            || !Settings::instance().flag(key::enlargePictures) || !viewport()->rect().contains(point))
            return std::nullopt;
        QPointF origin;
        const int index = rowAtPoint(point, &origin);
        const Render *render = index >= 0 && row(index).rendered ? memoized(row(index)) : nullptr;
        if (!render || !render->block || render->block->kind() != RenderedBlock::Kind::Rich)
            return std::nullopt;
        const QPointF at = point - origin;
        const std::optional<RenderedBlock::Picture> picture = render->block->pictureAt(at);
        const QRectF rect = picture ? render->block->pictureRectAt(at) : QRectF();
        if (rect.isEmpty())
            return std::nullopt;
        return std::tuple(std::shared_ptr<const RenderedBlock>(render->block), *picture, rect.translated(origin));
    }();
    auto *peek = static_cast<PicturePeek *>(m_peek.data());
    if (!target)
        return hidePeek();
    const auto &[block, picture, rect] = *target;
    if (peek && peek->isArmed() && peek->block == block && peek->source == rect) {
        // On the same one still: it waits for the pointer to rest, and then
        // stays as it is.
        peek->pointer = point;
        if (peek->rest.isActive())
            peek->rest.start();
        return;
    }
    hidePeek();
    if (block->pictureOwnSize(picture).width() < peekGain * rect.width())
        return;
    if (peek && peek->parentWidget() != window()) {
        delete peek; // (The tab went to another window.)
        peek = nullptr;
    }
    if (!peek) {
        m_peek = peek = new PicturePeek(window());
        peek->dismiss = [self = QPointer<VisualView>(this)] {
            if (self)
                self->hidePeek();
        };
        connect(&peek->rest, &QTimer::timeout, this, &VisualView::showPeek);
    }
    peek->block = block;
    peek->picture = picture;
    peek->source = rect;
    peek->pointer = point;
    peek->arm();
}

void VisualView::showPeek()
{
    auto *peek = static_cast<PicturePeek *>(m_peek.data());
    if (!peek || !peek->isArmed() || !peek->block)
        return;
    if (!isVisible() || QApplication::activePopupWidget() || QApplication::activeModalWidget()
        || QApplication::mouseButtons() != Qt::NoButton)
        return hidePeek();
    // In the window, beside the picture where there is most room for it; if
    // there is too little (a picture as wide as the column), beside the pointer.
    const QPoint toWindow = viewport()->mapTo(window(), QPoint(0, 0));
    const int around = peekMargin + peekPadding + peekShadow;
    const QRect area = window()->rect().adjusted(around, around, -around, -around);
    const QRect source = peek->source.intersected(QRectF(viewport()->rect())).toAlignedRect().translated(toWindow);
    const QRect pointer = QRect(peek->pointer + toWindow, QSize(1, 1)).marginsAdded(pointerRoom);
    const QRect bar = m_figureBar && m_figureBar->isVisible() ? m_figureBar->geometry().translated(toWindow) : QRect();
    const QSizeF own = peek->block->pictureOwnSize(peek->picture);
    const auto placed = [&](const QRect &beside, const QRect &clear) {
        const int gap = peekPadding + peekShadow;
        const QRect free = beside.adjusted(-gap, -gap, gap, gap);
        QRect best;
        for (const QRect &room : {QRect(QPoint(free.right() + 1, area.top()), area.bottomRight()),
                                  QRect(area.topLeft(), QPoint(free.left() - 1, area.bottom())),
                                  QRect(QPoint(area.left(), free.bottom() + 1), area.bottomRight()),
                                  QRect(area.topLeft(), QPoint(area.right(), free.top() - 1))}) {
            if (room.width() < 1 || room.height() < 1)
                continue;
            const QSize size = own.width() <= room.width() && own.height() <= room.height()
                                   ? own.toSize()
                                   : own.scaled(QSizeF(room.size()), Qt::KeepAspectRatio).toSize();
            if (size.isEmpty() || size.width() <= best.width())
                continue;
            // As near the middle of the picture as the room lets it.
            QRect box(QPoint(0, 0), size);
            box.moveCenter(beside.center());
            box.moveLeft(qBound(room.left(), box.left(), room.right() + 1 - size.width()));
            box.moveTop(qBound(room.top(), box.top(), room.bottom() + 1 - size.height()));
            if (clear.isEmpty() || !box.adjusted(-peekPadding, -peekPadding, peekPadding, peekPadding).intersects(clear))
                best = box;
        }
        return best;
    };
    const qreal least = peekGain * peek->source.width();
    QRect box = placed(source, QRect());
    if (box.width() < least)
        box = placed(pointer, bar);
    if (box.width() < least)
        return hidePeek();
    bool waiting = false;
    peek->image = peek->block->pictureFitted(peek->picture, box.width(), devicePixelRatioF(), &waiting);
    // (A big file is read on a worker: pictureReady() comes here again.)
    peek->waiting = waiting;
    if (waiting)
        return;
    if (peek->image.isNull())
        return hidePeek();
    const int edge = peekPadding + peekShadow;
    peek->setGeometry(box.adjusted(-edge, -edge, edge, edge));
    peek->show();
    peek->raise();
    viewport()->update(peek->source.adjusted(-3, -3, 3, 3).toAlignedRect());
}

void VisualView::pictureReady()
{
    if (auto *peek = static_cast<PicturePeek *>(m_peek.data()); peek && peek->waiting)
        showPeek();
}

void VisualView::paintPeekMark()
{
    const auto *peek = static_cast<const PicturePeek *>(m_peek.data());
    if (!peek || !peek->isVisible() || peek->source.isEmpty())
        return;
    QPainter painter(viewport());
    painter.setRenderHint(QPainter::Antialiasing);
    // (Not through the label over the picture's corner.)
    if (!m_paintedStrip.isEmpty())
        painter.setClipRegion(QRegion(viewport()->rect()) - m_paintedStrip.toAlignedRect());
    painter.setPen(QPen(theme::color(theme::Role::accent), 2));
    painter.drawRect(peek->source.adjusted(-1, -1, 1, 1));
}

} // namespace vn
