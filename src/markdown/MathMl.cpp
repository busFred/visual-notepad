#include "MathMl.h"

#include "../Settings.h"
#include "MathTag.h"
#include "vn_core_bridge/lib.h"

#include <QMimeData>

namespace vn::mathml {

// The macros of the Preferences. (Not as math::withMacros() has them: the
// parser refuses \newcommand for a name it knows, and \def takes its place.)
static QString withMacros(const QString &tex)
{
    const QVariantMap macros = Settings::instance().value(key::mathMacros).toMap();
    QString prefix;
    for (auto it = macros.cbegin(); it != macros.cend(); ++it) {
        const QString command = it.key().trimmed();
        if (command.startsWith(u'\\') && command.size() > 1)
            prefix += QStringLiteral("\\def%1{%2}").arg(command, it.value().toString());
    }
    return prefix + tex;
}

Result fromTex(const QString &tex, bool display)
{
    Result result;
    const mathtag::Split split = mathtag::split(tex);
    result.tagLeftOut = split.hasTag;
    const QByteArray source = withMacros(split.body).toUtf8();
    const core::MathMl made = core::tex_to_mathml(rust::Str(source.constData(), size_t(source.size())), display);
    result.markup = QString::fromUtf8(made.markup.data(), qsizetype(made.markup.size()));
    result.error = QString::fromUtf8(made.error.data(), qsizetype(made.error.size()));
    return result;
}

QMimeData *clipboardData(const QString &markup)
{
    auto *mime = new QMimeData;
    mime->setText(markup);
#ifdef Q_OS_WIN
    // The registered formats Word looks for first, in UTF-16LE. (Without a
    // terminating zero: it is not part of the markup.)
    const QByteArray utf16(reinterpret_cast<const char *>(markup.utf16()), markup.size() * 2);
    mime->setData(QStringLiteral("application/x-qt-windows-mime;value=\"MathML\""), utf16);
    mime->setData(QStringLiteral("application/x-qt-windows-mime;value=\"MathML Presentation\""), utf16);
#else
    mime->setData(QStringLiteral("application/mathml+xml"), markup.toUtf8());
#endif
    return mime;
}

} // namespace vn::mathml
