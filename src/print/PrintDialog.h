// The Print window: a live preview of the pages on the left, the choices on
// the right (in the Preferences window's style), Save as PDF, and Next to
// the system's print window, which picks the printer.
#pragma once

#include "print/MarkdownPrint.h"
#include "print/PrintLayout.h"

#include <QDialog>

#include <memory>

class QComboBox;
class QLabel;
class QLineEdit;
class QPrintDialog;
class QPrinter;
class QPushButton;
class QToolButton;
class QVBoxLayout;

namespace vn::pref {
class Switch;
}

namespace vn::print {

class PagePreview;

// What is printed: a snapshot of a tab when the window opens.
struct PrintDocument
{
    QString text;
    DocumentInfo info;
    int caretPosition = 0;  // For "Current page"
    int selectionStart = 0; // For "Selection"; empty when start == end
    int selectionEnd = 0;
    int tabSize = 4;
    // A Markdown file prints as the Visual view shows it (MarkdownSource),
    // or as its source text, as the Markdown section of the window says.
    bool markdown = false;
    // The user agreed to the file's remote pictures (see MarkdownSource::Options).
    bool remoteImages = false;
};

class PrintDialog : public QDialog
{
    Q_OBJECT

public:
    enum class Range { All, CurrentPage, Selection, Custom };

    explicit PrintDialog(const PrintDocument &document, QWidget *parent = nullptr);
    ~PrintDialog() override;

    PageSetup pageSetup() const { return m_setup; }
    // The source the chosen range prints from: the selection's own pages
    // for Range::Selection, else the whole document's.
    const PageSource &source() const;
    Range range() const;
    // Pages (from 0, in source()) to print; empty while a custom range is wrong.
    QList<int> pagesToPrint() const;
    // Page of source() in the preview, from 0.
    int previewPage() const { return m_previewPage; }

    // Writes the chosen pages to a PDF file, first waiting (a while) for
    // diagrams still being drawn. The file is replaced only once all of it
    // is written: if it could not be, an existing one is kept as it was, and
    // false is returned (and why in *error). Printing or saving remembers
    // the choices (Settings, print/...) for the next time.
    // While it waits the window takes no input and cannot be closed.
    bool writePdf(const QString &fileName, QString *error = nullptr);
    // Sets up a printer and the system print window from the choices: the
    // pages it counts are the selection's when Selection is chosen.
    void prepareSystemPrint(QPrinter &printer, QPrintDialog &dialog) const;
    // Prints to `printer` as the system print window left it: its paper and
    // orientation, its page range (the pages chosen here if it left them as
    // shown: see the .cpp), the page order and, when the printer does not
    // make copies itself, the copies. Waits for diagrams as writePdf does.
    bool printWithSystemChoices(QPrinter &printer);
    // The path Save as PDF suggests: the file's own name with .pdf, beside it.
    QString suggestedPdfPath() const;
    // Save as PDF after the file window: to `chosen` (".pdf" added when it
    // has no suffix). Shows what went wrong; true if it was saved.
    bool saveAsPdfTo(const QString &chosen);
    // For tests: whether the system print window can give Selection back
    // (not on macOS).
    void setSystemWindowGivesSelection(bool gives) { m_systemGivesSelection = gives; }
    // For tests: the selection's source (null without a selection).
    const PageSource *selectionSource() const { return m_selectionSource.get(); }

    // While saving or printing waits for diagrams, the window stays open.
    void done(int result) override;

Q_SIGNALS:
    // The preview was redrawn for new choices (for tests).
    void previewChanged();
    // Pages were printed or saved: their indices in the order painted (for tests).
    void pagesPrinted(const QList<int> &pages);

protected:
    void closeEvent(QCloseEvent *event) override;

private:
    class Busy;
    void buildOptions(QVBoxLayout *page);
    void loadSettings();
    void saveSettings() const;
    // Lays the pages out again for the current choices and redraws.
    void refresh();
    void updatePreview();
    void showPage(int page);
    void stepPage(int delta);
    void saveAsPdf();
    void next();
    std::unique_ptr<PageSource> makeSource(const QString &text, int firstLineNumber) const;
    // The sources again, for a change between rendered and source text.
    void makeSources();
    PlainTextSource::Options textOptions(int firstLineNumber) const;
    // A Markdown file printed as the Visual view shows it.
    bool printsRendered() const;
    MarkdownSource::Options markdownOptions() const;
    // Sets a source's options from the choices, and lays it out for `content`.
    void paginate(PageSource &source, int firstLine, const QSizeF &content) const;
    // Shows the sections that apply to the choices.
    void updateSections();
    // Lays `source` out for `content` and waits (a while) for its diagrams
    // still being drawn, laying it out again as they come, so that they
    // print. Meanwhile the window takes no input and cannot be closed.
    // False if the window was deleted meanwhile (by its parent): then
    // nothing of it may be touched.
    bool layOutForPrinting(PageSource &source, const QSizeF &content);
    int firstLineOf(const PageSource &source) const;
    // The caret's page in `source` as it is laid out now.
    int caretPage(const PageSource &source) const;
    void setBusy(bool busy);

    PrintDocument m_document;
    PageSetup m_setup;
    std::unique_ptr<PageSource> m_source;          // Whole document
    std::unique_ptr<PageSource> m_selectionSource; // Selection, if any
    int m_selectionFirstLine = 1;
    QString m_baseDirectory; // Of a Markdown file's pictures
    int m_previewPage = 0;
    QList<int> m_pages;
    bool m_busy = false;
#ifdef Q_OS_MACOS
    bool m_systemGivesSelection = false;
#else
    bool m_systemGivesSelection = true;
#endif

    PagePreview *m_preview = nullptr;
    QLabel *m_pageLabel = nullptr;
    QToolButton *m_previous = nullptr;
    QToolButton *m_next = nullptr;
    QComboBox *m_range = nullptr;
    QWidget *m_customRow = nullptr;
    QLineEdit *m_custom = nullptr;
    QLabel *m_customError = nullptr;
    QComboBox *m_paper = nullptr;
    QComboBox *m_orientation = nullptr;
    QComboBox *m_margins = nullptr;
    QComboBox *m_header = nullptr;
    QComboBox *m_footer = nullptr;
    QWidget *m_textSection = nullptr;
    pref::Switch *m_lineNumbers = nullptr;
    pref::Switch *m_wrap = nullptr;
    QComboBox *m_fontSize = nullptr;
    QComboBox *m_markdownMode = nullptr;
    QWidget *m_renderedRows = nullptr; // Columns, links and text size
    QComboBox *m_columns = nullptr;
    pref::Switch *m_linkAddresses = nullptr;
    QComboBox *m_textSize = nullptr;
    QWidget *m_frame = nullptr;
    QPushButton *m_cancelButton = nullptr;
    QPushButton *m_pdfButton = nullptr;
    QPushButton *m_nextButton = nullptr;
};

} // namespace vn::print
