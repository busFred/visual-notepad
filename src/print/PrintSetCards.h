// The ready-made sets at the top of the Print window's Page and Text tab: a
// card for each, with small pages of the document printed so and how many
// they are.
#pragma once

#include "print/PrintSettings.h"

#include <QAbstractButton>
#include <QImage>
#include <QList>

namespace vn::print {

class PrintSetCard : public QAbstractButton
{
public:
    // The most small pages a card shows.
    static constexpr int mostPages = 4;

    PrintSetCard(PrintSet set, QWidget *parent = nullptr);
    PrintSet set() const { return m_set; }
    // The first pages drawn small, and the line under them ("4 pages").
    void setPages(const QList<QImage> &pages, const QString &count);
    const QList<QImage> &pages() const { return m_pages; }
    QString countText() const { return m_count; }
    // The room a small page has, in pixels, for `count` of them.
    static QSize pageRoom(int count);

    QSize sizeHint() const override;
    QSize minimumSizeHint() const override { return sizeHint(); }

protected:
    void paintEvent(QPaintEvent *) override;

private:
    PrintSet m_set;
    QString m_note;
    QString m_count;
    QList<QImage> m_pages;
};

} // namespace vn::print
