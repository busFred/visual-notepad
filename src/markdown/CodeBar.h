// The small Copy button in the corner of a code box in the visual view while
// the pointer is on it. As the bar over figures (FigureBar) it never takes
// the keyboard focus, and its clicks stay on it.
#pragma once

#include <QFrame>
#include <QTimer>

class QToolButton;

namespace vn {

class CodeBar : public QFrame
{
    Q_OBJECT

public:
    explicit CodeBar(QWidget *parent = nullptr);

    // Says for a moment that the code was copied, or (done false) at once
    // again what a click does. The bar keeps its size.
    void showCopied(bool done);
    QToolButton *button() const { return m_button; }

Q_SIGNALS:
    void copyRequested();
    // The pointer left the bar (it may be on the code still).
    void pointerLeft();

protected:
    void leaveEvent(QEvent *event) override;
    // A press or release on its edge would reach the view under the bar.
    void mousePressEvent(QMouseEvent *event) override;
    void mouseReleaseEvent(QMouseEvent *event) override;
    void mouseDoubleClickEvent(QMouseEvent *event) override;
    void changeEvent(QEvent *event) override;

private:
    void sizeButton();

    QToolButton *m_button = nullptr;
    QTimer m_copied;
};

} // namespace vn
