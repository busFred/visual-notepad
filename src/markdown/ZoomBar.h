// The controls of a viewer window: Fit, −, a zoom slider, +, 1:1 and the zoom
// in per cent. It only asks; the viewer zooms and then sets what the bar shows
// (see setZoom). It sits in a ZoomStrip under the content.
#pragma once

#include <QWidget>

class QLabel;
class QSlider;
class QSizeF;

namespace vn {

class ZoomBar : public QWidget
{
    Q_OBJECT

public:
    explicit ZoomBar(QWidget *parent = nullptr);

    // The slider at `fraction` (0 to 1: how far the zoom is between the least
    // and the most, evenly in the logarithm) and the zoom's `percent`, without
    // sending sliderMoved.
    void setZoom(qreal fraction, int percent);

Q_SIGNALS:
    void fitRequested();
    void zoomOutRequested();
    void zoomInRequested();
    void actualSizeRequested();
    void sliderMoved(qreal fraction);

private:
    QSlider *m_slider;
    QLabel *m_percent;
};

// The strip along the bottom of a viewer window that holds the zoom bar, in the
// middle: a 1 px divider line on top, the rest the status bar's colour. It is
// under the content, never over it, and takes the mouse and touch that land on
// it (the picture is not panned from it). Its height does not change.
class ZoomStrip : public QWidget
{
    Q_OBJECT

public:
    explicit ZoomStrip(QWidget *parent = nullptr);
    ZoomBar *bar() const { return m_bar; }

protected:
    void paintEvent(QPaintEvent *event) override;

private:
    ZoomBar *m_bar;
};

// Makes `window` an ordinary top-level window, not a dialog: the title bar
// has Minimise, Maximise and Close, and it still belongs to its parent's
// window (it stays in front of it and does not block it).
void useOrdinaryWindow(QWidget *window);

// The size a viewer window opens at: its content at 100% (`natural`, in
// device-independent pixels) plus `padding`, shrunk keeping its shape when it
// would pass 80% of the host window or the screen; never below the window's
// minimum size. `padding` is all that comes on top of the content: its margins
// and the ZoomStrip.
QSize viewerWindowSize(const QSizeF &natural, const QSize &padding, const QWidget *window);

} // namespace vn
