#include "layouts/LayoutMenu.h"

#include "DocumentTab.h"
#include "PlainText.h"
#include "TextFile.h"
#include "layouts/LayoutFolder.h"

#include <QAction>
#include <QActionGroup>
#include <QDate>
#include <QDialog>
#include <QDialogButtonBox>
#include <QFormLayout>
#include <QLabel>
#include <QLineEdit>
#include <QMenu>
#include <QMessageBox>
#include <QPointer>
#include <QPushButton>

namespace vn {

namespace {

// A name in a menu: no longer than one is wide, "&" not a mnemonic.
QString menuText(const QMenu *menu, const QString &text)
{
    return menu->fontMetrics().elidedText(text, Qt::ElideRight, 260).replace(u'&', QLatin1String("&&"));
}

QString changedText(const QDateTime &changed)
{
    if (!changed.isValid())
        return {};
    const QDate day = changed.toLocalTime().date();
    return day == QDate::currentDate() ? QObject::tr("changed today")
                                       : QObject::tr("changed %1").arg(day.toString(Qt::ISODate));
}

} // namespace

QString layoutTitle(const LayoutView &view)
{
    return !view.name.isEmpty() ? view.name
           : view.columns == 0  ? QObject::tr("Scroll")
           : view.columns == 1  ? QObject::tr("1 Column")
                                : QObject::tr("%1 Columns").arg(view.columns);
}

void fillLayoutMenu(QMenu *menu, DocumentTab *tab, QWidget *window)
{
    menu->clear();
    qDeleteAll(menu->findChildren<QActionGroup *>(Qt::FindDirectChildrenOnly));
    if (!tab || !tab->canUseLayouts())
        return;
    ReadingLayouts *layouts = tab->file()->readingLayouts();
    layouts->refresh();
    const LayoutView now = tab->layoutView();
    QList<ReadingLayouts::Info> all = layouts->layouts();
    // The view on screen is there too when it has no layout of its own.
    if (now.name.isEmpty() && !layouts->layout(now)) {
        qsizetype at = 0;
        while (at < all.size() && all.at(at).view.name.isEmpty() && all.at(at).view.columns < now.columns)
            ++at;
        all.insert(at, {now, {}, 0, true});
    }
    auto *group = new QActionGroup(menu);
    const QPointer<DocumentTab> guard(tab);
    bool named = false;
    for (const ReadingLayouts::Info &info : std::as_const(all)) {
        const LayoutView view = info.view.name.isEmpty() ? info.view : LayoutView{0, info.view.name};
        if (!info.view.name.isEmpty() && !std::exchange(named, true))
            menu->addSeparator();
        // At the right, as a menu has shortcuts: when it changed, or whose
        // sizes it shows without any of its own.
        QString detail = changedText(info.changed);
        if (!layouts->layout(view)) {
            const std::optional<LayoutView> shown = layouts->shownIn(view);
            detail = shown ? QObject::tr("as in %1").arg(layoutTitle(*shown)) : QString();
        }
        QString text = menuText(menu, layoutTitle(info.view));
        if (!detail.isEmpty())
            text += u'\t' + detail;
        QAction *action = menu->addAction(text);
        action->setCheckable(true);
        action->setChecked(now.name.isEmpty() ? view == now : view.name.compare(now.name, Qt::CaseInsensitive) == 0);
        action->setData(info.view.name.isEmpty() ? QVariant(info.view.columns) : QVariant(info.view.name));
        // Not where there are no columns, or not so many.
        action->setEnabled(info.view.columns == 0 || action->isChecked()
                           || (tab->canShowColumns() && (!tab->isReadMode() || info.view.columns <= tab->columnsFit())));
        group->addAction(action);
        QObject::connect(action, &QAction::triggered, menu, [guard, view] {
            if (guard)
                guard->useLayout(view);
        });
    }
    menu->addSeparator();

    const auto taken = [guard, layouts = QPointer<ReadingLayouts>(layouts)](const QString &name) {
        return !guard || !layouts || layouts->hasName(name);
    };
    QObject::connect(menu->addAction(QObject::tr("Save &As…")), &QAction::triggered, menu, [=] {
        QString name;
        if (askLayoutName(window, QObject::tr("Save Reading Layout"),
                          QObject::tr("Keeps the number of columns, their width, and the sizes and arrangement of the pictures."), &name, taken)
            && guard)
            guard->saveLayoutAs(name);
    });
    QAction *rename = menu->addAction(QObject::tr("&Rename…"));
    rename->setEnabled(!now.name.isEmpty());
    QObject::connect(rename, &QAction::triggered, menu, [=] {
        QString name = now.name;
        const auto another = [&](const QString &to) { return to.compare(now.name, Qt::CaseInsensitive) != 0 && taken(to); };
        if (askLayoutName(window, QObject::tr("Rename Reading Layout"), {}, &name, another) && guard)
            guard->file()->readingLayouts()->rename(now.name, name);
    });
    QAction *remove = menu->addAction(QObject::tr("&Delete…"));
    remove->setEnabled(!now.name.isEmpty());
    QObject::connect(remove, &QAction::triggered, menu, [guard, now, window = QPointer<QWidget>(window)] {
        if (!confirmLayoutDeletion(window, now.name) || !guard)
            return;
        ReadingLayouts *layouts = guard->file()->readingLayouts();
        QString error;
        if (!layouts->removeNamed(now.name, &error))
            plainWarning(window, QObject::tr("Delete Reading Layout"),
                         QObject::tr("Could not delete “%1”:\n%2").arg(now.name, error));
        else if (layouts->hasName(now.name))
            plainWarning(window, QObject::tr("Delete Reading Layout"),
                         QObject::tr("“%1” was deleted, but the folder has an older copy of it. "
                                     "It is in the menu now, and can be deleted the same way.")
                             .arg(now.name));
    });
    // It says what goes: there is no undo.
    QAction *forget = menu->addAction(
        QObject::tr("&Forget Changes: Picture Sizes and Groups in %1")
            .arg(now.name.isEmpty() ? layoutTitle(now) : QObject::tr("“%1”").arg(menuText(menu, now.name))));
    const std::optional<ReadingLayouts::Info> own = layouts->layout(now);
    forget->setEnabled((own && !own->plain) || !layouts->figureScales(now).isEmpty()
                       || !layouts->groupChoices(now).isEmpty());
    QObject::connect(forget, &QAction::triggered, menu, [guard, now] {
        if (guard)
            guard->file()->readingLayouts()->forget(now);
    });
}

bool confirmLayoutDeletion(QWidget *parent, const QString &name)
{
    QMessageBox box(QMessageBox::Warning, QObject::tr("Delete Reading Layout"),
                    QObject::tr("Delete the reading layout “%1”?").arg(name), QMessageBox::NoButton, parent);
    box.setInformativeText(QObject::tr("Its picture sizes and groups are lost. This cannot be undone."));
    makePlainText(box); // Names the layout.
    const QPushButton *remove = box.addButton(QObject::tr("&Delete"), QMessageBox::DestructiveRole);
    box.setDefaultButton(box.addButton(QMessageBox::Cancel));
    box.exec();
    return box.clickedButton() == remove;
}

bool askLayoutName(QWidget *parent, const QString &title, const QString &note, QString *name,
                   const std::function<bool(const QString &)> &taken, const QString &takenNote)
{
    QDialog dialog(parent);
    dialog.setWindowTitle(title);
    auto *form = new QFormLayout(&dialog);
    auto *edit = new QLineEdit(*name, &dialog);
    edit->setObjectName(QStringLiteral("LayoutName"));
    edit->setMaxLength(int(layouts::mostNameLength));
    edit->setMinimumWidth(280);
    form->addRow(QObject::tr("&Name:"), edit);
    // One line, whatever it says, so that the dialog keeps its size.
    auto *hint = new QLabel(&dialog);
    hint->setObjectName(QStringLiteral("LayoutNameNote"));
    form->addRow(hint);
    auto *buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, &dialog);
    form->addRow(buttons);
    QObject::connect(buttons, &QDialogButtonBox::accepted, &dialog, &QDialog::accept);
    QObject::connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
    const auto check = [&] {
        const QString clean = layouts::cleanName(edit->text());
        const bool other = !clean.isEmpty() && taken(clean);
        hint->setText(!other                ? note
                      : takenNote.isEmpty() ? QObject::tr("There is a layout with this name already.")
                                            : takenNote);
        buttons->button(QDialogButtonBox::Ok)->setEnabled(!clean.isEmpty() && !other);
    };
    QObject::connect(edit, &QLineEdit::textChanged, &dialog, check);
    check();
    edit->selectAll();
    if (dialog.exec() != QDialog::Accepted)
        return false;
    *name = layouts::cleanName(edit->text());
    return true;
}

} // namespace vn
