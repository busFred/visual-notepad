#include "PlainText.h"

#include <QLabel>
#include <QMessageBox>
#include <QTextDocument>
#include <QTextDocumentFragment>
#include <QVariant>

namespace vn {

namespace {

// Where to cut so a surrogate pair stays whole.
qsizetype cutBefore(const QString &text, qsizetype at)
{
    return at > 0 && at < text.size() && text.at(at).isLowSurrogate() ? at - 1 : at;
}

// A document that loads nothing a fragment asks for.
class NoResources final : public QTextDocument
{
protected:
    QVariant loadResource(int, const QUrl &) override { return {}; }
};

} // namespace

QString plainTextOfHtml(const QString &html)
{
    // One for each thread: blocks are classified off the window's thread too.
    static thread_local NoResources provider;
    return QTextDocumentFragment::fromHtml(html, &provider).toPlainText();
}

QString elideMiddle(const QString &text, qsizetype maxLength)
{
    if (text.size() <= maxLength)
        return text;
    const qsizetype kept = qMax<qsizetype>(0, maxLength - 1); // Besides the ellipsis.
    const qsizetype head = cutBefore(text, kept - kept / 2);
    qsizetype tail = text.size() - (kept - head);
    if (tail < text.size() && text.at(tail).isLowSurrogate())
        ++tail;
    return text.left(head) + QChar(0x2026) + text.mid(tail);
}

QString wrappable(const QString &text, qsizetype run)
{
    QString out;
    out.reserve(text.size() + text.size() / qMax<qsizetype>(1, run));
    qsizetype since = 0;
    for (qsizetype i = 0; i < text.size(); ++i) {
        const QChar c = text.at(i);
        since = c.isSpace() ? 0 : since + 1;
        out += c;
        // (Never between the halves of a pair.)
        if (since >= run && !c.isHighSurrogate() && i + 1 < text.size()) {
            out += QChar(0x200B);
            since = 0;
        }
    }
    return out;
}

QString plainToolTip(const QString &text, qsizetype maxLength)
{
    QString shown = text;
    if (shown.size() > maxLength)
        shown = shown.left(cutBefore(shown, maxLength)) + QChar(0x2026);
    return QStringLiteral("<p style='white-space:pre'>") + shown.toHtmlEscaped() + QStringLiteral("</p>");
}

void makePlainText(QMessageBox &box)
{
    box.setTextFormat(Qt::PlainText); // The informative label follows.
    for (QLabel *label : box.findChildren<QLabel *>()) {
        label->setTextFormat(Qt::PlainText);
        label->setOpenExternalLinks(false);
        label->setTextInteractionFlags(label->textInteractionFlags()
                                       & ~(Qt::LinksAccessibleByMouse | Qt::LinksAccessibleByKeyboard));
    }
}

void plainWarning(QWidget *parent, const QString &title, const QString &text)
{
    QMessageBox box(QMessageBox::Warning, title, text, QMessageBox::Ok, parent);
    makePlainText(box);
    box.exec();
}

} // namespace vn
