// A picture, diagram, table or equation clicked in a document, shown over
// the window it was clicked in with the rest of the window dimmed: the
// floating view (key::figureClick). It holds an ItemTab, which keeps it in
// step with the document as a tab would; Open as Tab and Open in New Window
// hand that same ItemTab over (zoom and all). Escape, a click outside the
// figure's card, or × closes it, and the figure with it.
#pragma once

#include <QElapsedTimer>
#include <QPointer>
#include <QWidget>

class QFrame;
class QLabel;
class QPushButton;
class QToolButton;

namespace vn {

class ItemTab;

class FigureLightbox : public QWidget
{
    Q_OBJECT

public:
    // Shows `item` (a new one, of no window yet) over `window`, which it
    // covers and follows in size; the item gets the focus.
    FigureLightbox(ItemTab *item, QWidget *window);
    ~FigureLightbox() override;

    // The lightbox `item` is shown in, if any.
    static FigureLightbox *of(const ItemTab *item);

    ItemTab *item() const { return m_item; }
    // The panel the figure and its buttons are on.
    QFrame *card() const { return m_card; }
    QPushButton *tabButton() const { return m_toTab; }
    QPushButton *windowButton() const { return m_toWindow; }
    QToolButton *closeButton() const { return m_close; }
    // Closed, and going (deleted later).
    bool isClosing() const { return m_closing; }

    // Takes the item out to be shown elsewhere (it is then of no window, and
    // hidden), and closes.
    ItemTab *takeItem();
    // Closes: the focus goes back to where it was before, and the lightbox
    // and the item still in it are deleted later.
    void dismiss();

Q_SIGNALS:
    void openAsTabRequested();
    void openInWindowRequested();
    // dismiss() (it is hidden, and deleted later).
    void closed();

protected:
    bool event(QEvent *event) override;
    bool eventFilter(QObject *watched, QEvent *event) override;
    void paintEvent(QPaintEvent *event) override;
    void mousePressEvent(QMouseEvent *event) override;
    void mouseReleaseEvent(QMouseEvent *event) override;
    void mouseDoubleClickEvent(QMouseEvent *event) override;
    void keyPressEvent(QKeyEvent *event) override;
    bool focusNextPrevChild(bool next) override;

private:
    void place();
    void updateTitle();

    QPointer<ItemTab> m_item;
    QFrame *m_card;
    QLabel *m_title;
    QPushButton *m_toTab;
    QPushButton *m_toWindow;
    QToolButton *m_close;
    // Where the focus was when it opened.
    QPointer<QWidget> m_returnFocus;
    // How big the item would like to be (ItemTab::preferredSize).
    QSize m_wanted;
    // Where the last press was, and whether its release outside the card
    // closes it.
    QPoint m_pressAt;
    bool m_pressCloses = false;
    // Since it opened.
    QElapsedTimer m_shown;
    bool m_closing = false;
};

} // namespace vn
