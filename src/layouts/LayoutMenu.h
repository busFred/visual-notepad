// View > Reading Layout: the layouts the document has, with a check mark at
// the one in use, and keeping, naming and forgetting them (ReadingLayouts.h).
#pragma once

#include "layouts/ReadingLayouts.h"

#include <QString>

#include <functional>

class QMenu;
class QWidget;

namespace vn {

class DocumentTab;

// Fills the menu for the tab, as it opens. Dialogs belong to `window`.
void fillLayoutMenu(QMenu *menu, DocumentTab *tab, QWidget *window);

// "Scroll", "1 Column", "2 Columns", or its name.
QString layoutTitle(const LayoutView &view);

// Asks whether to delete the named layout. False if the user cancelled.
bool confirmLayoutDeletion(QWidget *parent, const QString &name);

// Asks for a name, `name` to start with; `note` says what it is for. A name
// `taken` says is another's cannot be chosen (`takenNote` says so). False if
// the user cancelled.
bool askLayoutName(QWidget *parent, const QString &title, const QString &note, QString *name,
                   const std::function<bool(const QString &)> &taken, const QString &takenNote = {});

} // namespace vn
