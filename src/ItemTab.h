// A tab showing one picture, diagram, table or equation of a Markdown
// document on its own, beside the document (like an editor dragged to the
// side): the viewer that used to open as a window over the main one
// (ImageViewer, BlockViewer), with its zoom strip. It belongs to the document
// tab it came from: it closes with it, follows edits of its block, and keeps
// the last picture with a note when the block is gone. Move to New Window
// makes it an ordinary window of its own, not owned by the main window. A
// FigureLightbox (the floating view) holds one too, before it becomes a tab
// or a window.
// Item tabs are not part of the session.
#pragma once

#include "markdown/VisualView.h"

#include <QImage>
#include <QPointer>
#include <QTextCursor>
#include <QWidget>

#include <memory>
#include <optional>
#include <utility>

class QDialog;
class QFrame;

namespace vn {

class DocumentTab;

class ItemTab : public QWidget
{
    Q_OBJECT

public:
    // Shows `viewer` (made by request.make) for `document`'s item.
    ItemTab(DocumentTab *document, const ItemRequest &request, QDialog *viewer);
    ~ItemTab() override;

    // Every item tab and item window, in any window.
    static QList<ItemTab *> all();
    // The one of `document` showing what `request` asks for, if any.
    static ItemTab *find(const DocumentTab *document, const ItemRequest &request);

    DocumentTab *document() const { return m_document; }
    ItemRequest::Kind kind() const { return m_request.kind; }
    QDialog *viewer() const { return m_viewer; }
    // What its tab (or window) is called: "Diagram – notes.md".
    QString title() const;
    // What the viewer calls it: the picture's file, or the heading a table
    // is under (with its place in a set).
    QString description() const;
    // How big its viewer made itself to show the item (at 100 %, within the
    // screen): what a window or floating view of it starts at.
    QSize preferredSize() const { return m_preferredSize; }
    // The source lines (0-based, both included) it is at now.
    std::pair<int, int> lines() const;
    // Its block is gone: it shows how it last looked, with a note.
    bool isOrphaned() const { return m_orphaned; }
    // The picture, diagram, table or equation as shown, for the clipboard.
    QImage image() const;
    // A set of pictures: shows picture `index`.
    void showPicture(int index);
    // View > Zoom In, Zoom Out (`steps` of the viewer's − and +) and Reset
    // Zoom (0: Fit, how the viewer opens).
    void zoom(int steps);
    // Makes it an ordinary window of its own (no parent: it can go behind
    // the main window and be minimized), `size` big at `globalPos`. The
    // caller takes it off its tab strip first.
    void makeWindow(const QPoint &globalPos, const QSize &size);
    // Looks at the document again (an edit was parsed): the viewer shows the
    // block as it is now, or the note if it is gone; a diagram not drawn yet
    // once a worker has drawn it. Not shown, it waits until it is.
    void refresh();

Q_SIGNALS:
    // title() or description() changed.
    void titleChanged();
    // The document is gone: whatever holds the tab closes it (a window of its
    // own closes itself).
    void closeRequested();

protected:
    void keyPressEvent(QKeyEvent *event) override;
    void showEvent(QShowEvent *event) override;

private:
    // refresh() whether shown or not.
    void look();
    void setLines(int first, int last);
    // The text between m_start and m_end.
    QString source() const;
    void setOrphaned(bool orphaned);
    void documentGone();

    QPointer<DocumentTab> m_document;
    ItemRequest m_request;
    // A child of this tab, so it lives as long as the tab; guarded all the
    // same.
    QPointer<QDialog> m_viewer;
    QFrame *m_note;
    QSize m_preferredSize;
    // The start of its first line and the end of its last, following edits
    // around them; text typed at either end counts as its own, so that text
    // typed over all of it is its new text. m_source is the text between
    // them when last shown.
    QTextCursor m_start;
    QTextCursor m_end;
    QString m_source;
    bool m_orphaned = false;
    // Its block changed while it was not shown: refresh() when it is.
    bool m_stale = false;
    // Its block is being drawn on a worker (ItemRefresh::Pending).
    bool m_waiting = false;
    // While waiting: keeps what is drawn for it wanted (ItemRefresh::wanted).
    std::shared_ptr<void> m_wanted;
};

} // namespace vn
