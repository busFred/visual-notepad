// Asynchronous math rendering tests using fake_math_worker: proves layout and
// paint never wait on a slow worker, placeholders show and update, scroll
// anchor holds, abandoned requests drop, Print/PDF waits, \tag completes both
// parts, and cache hits paint immediately without placeholders.
#include "Theme.h"
#include "editor/DocumentLayout.h"
#include "markdown/BlockRenderer.h"
#include "markdown/MarkdownModel.h"
#include "markdown/MathRenderer.h"
#include "markdown/VisualView.h"
#include "print/MarkdownPrint.h"
#include "print/PrintDialog.h"
#include "print/PrintLayout.h"

#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QFont>
#include <QImage>
#include <QPainter>
#include <QScrollBar>
#include <QTemporaryDir>
#include <QScopeGuard>
#include <QTest>
#include <QTextDocument>

using namespace vn;
using namespace vn::print;

namespace {

int darkPixelCount(const QImage &image, const QRect &rect)
{
    const QRect bounds = rect.intersected(image.rect());
    int count = 0;
    for (int y = bounds.top(); y <= bounds.bottom(); ++y) {
        for (int x = bounds.left(); x <= bounds.right(); ++x) {
            // Solid drawn formula ink is much darker than the 7%/18% placeholder tint.
            if (qGray(image.pixel(x, y)) < 120)
                ++count;
        }
    }
    return count;
}

int logLineCount(const QString &path)
{
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly))
        return 0;
    int lines = 0;
    while (!file.atEnd()) {
        if (!file.readLine().trimmed().isEmpty())
            ++lines;
    }
    return lines;
}

QByteArray readLog(const QString &path)
{
    QFile file(path);
    return file.open(QIODevice::ReadOnly) ? file.readAll() : QByteArray();
}

struct DocView
{
    QTextDocument doc;
    std::unique_ptr<MarkdownModel> model;
    std::unique_ptr<VisualView> view;

    explicit DocView(const QString &markdown, int width = 760, int height = 520)
    {
        doc.setDocumentLayout(new DocumentLayout(&doc));
        doc.setPlainText(markdown);
        model = std::make_unique<MarkdownModel>(&doc);
        model->flush();
        view = std::make_unique<VisualView>(model.get());
        view->resize(width, height);
        view->show();
        (void)QTest::qWaitForWindowExposed(view.get());
    }
};

} // namespace

class TestMathAsync : public QObject
{
    Q_OBJECT

private Q_SLOTS:
    void initTestCase();
    void init();
    void cleanup();
    void layoutAndPaintDoNotBlockOnSlowWorker();
    void noWorkerAnswersWithTheSourceAtOnce();
    void formulaAppearsAndUpdatesHeight();
    void scrollAnchorHoldsWhenFormulaAboveArrives();
    void closingViewOrEditingFormulaDropsRequest();
    void printPdfWaitsForPendingFormula();
    void taggedFormulaCompletesBothParts();
    void cacheHitPaintsImmediatelyWithoutPlaceholder();
    void screenshotsPendingAndArrived();

private:
    QTemporaryDir m_dir;
    QString m_logPath;
};

void TestMathAsync::initTestCase()
{
    QVERIFY(m_dir.isValid());
    m_logPath = m_dir.filePath(QStringLiteral("worker.log"));
    math::setWorkerProgram(QString::fromUtf8(FAKE_MATH_WORKER));
}

void TestMathAsync::init()
{
    QFile::remove(m_logPath);
    qputenv("VN_FAKE_WORKER_LOG", m_logPath.toLocal8Bit());
    qunsetenv("VN_FAKE_WORKER_DELAY_MS");
    math::stopWorker();
    math::forgetWorkerFailures();
    math::setAbandonedGraceMs(300);
}

void TestMathAsync::cleanup()
{
    math::cancelAll();
    math::stopWorker();
    qunsetenv("VN_FAKE_WORKER_DELAY_MS");
    qunsetenv("VN_FAKE_WORKER_LOG");
    math::setAbandonedGraceMs(300);
}

void TestMathAsync::noWorkerAnswersWithTheSourceAtOnce()
{
    math::setWorkerProgram(m_dir.filePath(QStringLiteral("no-such-worker")));
    const auto restore = qScopeGuard([] {
        math::setWorkerProgram(QString::fromUtf8(FAKE_MATH_WORKER));
        math::stopWorker();
        math::forgetWorkerFailures();
    });
    // The first formula finds out that nothing can draw it. (Held: one
    // nobody wants is called off, on a busy machine before that is known.)
    const math::RequestResult first = math::requestAsync(QStringLiteral("first"), false);
    QVERIFY(first.formula);
    QVERIFY(math::waitForSettled(10'000));
    // The next ones must not come back as stand-ins nobody will replace.
    const math::RequestResult second = math::requestAsync(QStringLiteral("second"), false);
    QVERIFY(second.formula);
    QVERIFY(!second.pending);
}

void TestMathAsync::layoutAndPaintDoNotBlockOnSlowWorker()
{
    // (a) A 2 s formula must never stall layout or paint on the window thread.
    const QString md = QStringLiteral("Intro paragraph.\n\n$$\ndelay:2000:valid\n$$\n\nAfter formula.\n");
    QElapsedTimer timer;
    timer.start();
    DocView dv(md);
    dv.view->grab();
    const qint64 elapsed = timer.elapsed();
    // (Well under the formula's 2 s; a loaded machine takes a few hundred
    // milliseconds to make the window alone.)
    QVERIFY2(elapsed < 1500, qPrintable(QStringLiteral("paint blocked for %1 ms").arg(elapsed)));
    QVERIFY(dv.view->hasPendingMath());
    QVERIFY(math::pendingCount() >= 1);
    QVERIFY(dv.view->waitForMath(10'000));
    QVERIFY(!dv.view->hasPendingMath());
}

void TestMathAsync::formulaAppearsAndUpdatesHeight()
{
    // (b) Placeholder height updates once the tall formula arrives.
    const QString md = QStringLiteral("$$\ndelay:200:tall\n$$\n\nBelow.\n");
    DocView dv(md);
    const QImage pendingShot = dv.view->grab().toImage();
    QVERIFY(dv.view->hasPendingMath());
    const RenderedBlock *pendingBlock = dv.view->renderedBlockOfLine(0);
    QVERIFY(pendingBlock);
    QVERIFY(pendingBlock->hasPendingMath());
    const qreal pendingHeight = pendingBlock->height();

    QVERIFY(dv.view->waitForMath(10'000));
    const QImage arrivedShot = dv.view->grab().toImage();
    const RenderedBlock *arrivedBlock = dv.view->renderedBlockOfLine(0);
    QVERIFY(arrivedBlock);
    QVERIFY(!arrivedBlock->hasPendingMath());
    const qreal arrivedHeight = arrivedBlock->height();
    QVERIFY2(qAbs(arrivedHeight - pendingHeight) > 5.0,
             qPrintable(QStringLiteral("height did not update: pending=%1 arrived=%2")
                            .arg(pendingHeight)
                            .arg(arrivedHeight)));
    // Formula area should now contain solid ink (more than the faint placeholder).
    const int darkBefore = darkPixelCount(pendingShot, QRect(0, 0, pendingShot.width(), 120));
    const int darkAfter = darkPixelCount(arrivedShot, QRect(0, 0, arrivedShot.width(), 120));
    QVERIFY2(darkAfter > darkBefore,
             qPrintable(QStringLiteral("dark pixels before=%1 after=%2").arg(darkBefore).arg(darkAfter)));
}

void TestMathAsync::scrollAnchorHoldsWhenFormulaAboveArrives()
{
    // (c) Scroll position stays anchored when a formula above the viewport arrives.
    QString md = QStringLiteral("$$\ndelay:200:tall\n$$\n\n");
    for (int i = 0; i < 80; ++i)
        md += QStringLiteral("Paragraph line %1 with some filler text to scroll.\n\n").arg(i);
    DocView dv(md, 760, 320);
    dv.view->grab();
    // Scroll down so the display formula is well above the viewport.
    dv.view->verticalScrollBar()->setValue(dv.view->verticalScrollBar()->maximum() / 2);
    const int topBefore = dv.view->topLine();
    QVERIFY(topBefore > 10);
    QVERIFY(dv.view->hasPendingMath());

    QVERIFY(dv.view->waitForMath(10'000));
    dv.view->grab();
    QCOMPARE(dv.view->topLine(), topBefore);
}

void TestMathAsync::closingViewOrEditingFormulaDropsRequest()
{
    // (d) Dropping a view or editing formulas away cancels their queued requests.
    math::setAbandonedGraceMs(0);

    {
        const int cancelsBefore = math::cancelledCount();
        const QString md = QStringLiteral("$$\ndelay:1500:drop_close_one\n$$\n\n$$\ndelay:1500:drop_close_two\n$$\n");
        {
            DocView dv(md);
            dv.view->grab();
            QVERIFY(dv.view->hasPendingMath());
        } // View destroyed here.
        QTRY_VERIFY_WITH_TIMEOUT(math::cancelledCount() > cancelsBefore, 5000);
        const QByteArray log = readLog(m_logPath);
        QVERIFY2(!log.contains("drop_close_two"), log.constData());
    }

    math::cancelAll();
    math::stopWorker();
    QFile::remove(m_logPath);

    {
        const int cancelsBefore = math::cancelledCount();
        const QString md = QStringLiteral("$$\ndelay:1500:drop_edit_one\n$$\n\n$$\ndelay:1500:drop_edit_two\n$$\n");
        DocView dv(md);
        dv.view->grab();
        QVERIFY(dv.view->hasPendingMath());
        dv.doc.setPlainText(QStringLiteral("Plain text only.\n"));
        dv.model->flush();
        dv.view->grab();
        QVERIFY(!dv.view->hasPendingMath());
        QTRY_VERIFY_WITH_TIMEOUT(math::cancelledCount() > cancelsBefore, 5000);
        const QByteArray log = readLog(m_logPath);
        QVERIFY2(!log.contains("drop_edit_two"), log.constData());
    }
}

void TestMathAsync::printPdfWaitsForPendingFormula()
{
    // (e) Print/PDF export waits until a delayed formula is drawn.
    const QString md = QStringLiteral("Header\n\n$$\ndelay:250:tall\n$$\n\nFooter\n");
    PrintDocument document;
    document.text = md;
    document.markdown = true;
    document.info.name = QStringLiteral("math.md");

    PrintDialog dialog(document);
    const QString pdfPath = m_dir.filePath(QStringLiteral("out.pdf"));
    QString error;
    QVERIFY2(dialog.writePdf(pdfPath, &error), qPrintable(error));
    QFileInfo info(pdfPath);
    QVERIFY(info.exists() && info.size() > 1000);
    const auto *source = dynamic_cast<const MarkdownSource *>(&dialog.source());
    QVERIFY(source);
    QCOMPARE(source->mathDrawing(), 0);
    // (Not on Windows: the stand-in worker runs in the AppContainer there,
    // which lets it write no file, its log included.)
#ifndef Q_OS_WIN
    const QByteArray log = readLog(m_logPath);
    QVERIFY2(log.contains("tall"), log.constData());
#endif
}

void TestMathAsync::taggedFormulaCompletesBothParts()
{
    // (f) A \tag formula sends both body and tag and completes only when both arrive.
    qputenv("VN_FAKE_WORKER_DELAY_MS", "200");
    const QString md = QStringLiteral("$$\nvalid \\tag{1}\n$$\n");
    DocView dv(md, 800, 300);
    dv.view->grab();
    QVERIFY(dv.view->hasPendingMath());
    const RenderedBlock *pending = dv.view->renderedBlockOfLine(0);
    QVERIFY(pending);
    QCOMPARE(pending->pendingMathKeys().size(), 2);

    QVERIFY(dv.view->waitForMath(10'000));
    const QImage shot = dv.view->grab().toImage();
    QVERIFY(!dv.view->hasPendingMath());
    // (Not on Windows: the stand-in worker runs in the AppContainer there,
    // which lets it write no file, its log included.)
#ifndef Q_OS_WIN
    const QByteArray log = readLog(m_logPath);
    QVERIFY2(log.contains("d:valid"), log.constData());
    QVERIFY2(log.contains("i:\\text{(1)}"), log.constData());
#endif
    // Body in the middle and tag at the right edge both painted with solid ink.
    QVERIFY(darkPixelCount(shot, QRect(shot.width() / 2 - 40, 0, 80, 120)) > 0);
    QVERIFY(darkPixelCount(shot, QRect(shot.width() - 160, 0, 160, 120)) > 0);
}

void TestMathAsync::cacheHitPaintsImmediatelyWithoutPlaceholder()
{
    // (g) A previously drawn formula renders immediately at another zoom with
    // no placeholder and no new worker request.
    const QString md = QStringLiteral("$$\ncached_formula_key\n$$\n");
    {
        DocView first(md);
        first.view->grab();
        QVERIFY(first.view->waitForMath(10'000));
    }
    // (The log not on Windows: the stand-in worker runs in the AppContainer
    // there, which lets it write no file.)
#ifdef Q_OS_WIN
    const bool logged = false;
#else
    const bool logged = true;
#endif
    const int loggedBefore = logLineCount(m_logPath);
    QVERIFY(!logged || loggedBefore >= 1);

    DocView second(md);
    QFont zoomed = second.view->font();
    zoomed.setPointSizeF(zoomed.pointSizeF() + 4);
    second.view->setFont(zoomed);
    const QImage shot = second.view->grab().toImage();
    QVERIFY(!second.view->hasPendingMath());
    QCOMPARE(math::pendingCount(), 0);
    if (logged)
        QCOMPARE(logLineCount(m_logPath), loggedBefore);
    QVERIFY(darkPixelCount(shot, QRect(0, 0, shot.width(), 120)) > 0);
}

void TestMathAsync::screenshotsPendingAndArrived()
{
    const QString shotDir = qEnvironmentVariable("VN_SCREENSHOT_DIR");
    qputenv("VN_FAKE_WORKER_DELAY_MS", "400");
    math::stopWorker();
    math::forgetWorkerFailures();

    const QString md = QStringLiteral(
        "# Equations\n\n"
        "Inline formula $shot_inline$ in a sentence.\n\n"
        "$$\nshot_display_one\n$$\n\n"
        "$$\nshot_display_two \\tag{1}\n$$\n");
    DocView dv(md, 760, 420);
    const QImage pendingShot = dv.view->grab().toImage();
    QVERIFY(dv.view->hasPendingMath());
    QVERIFY(dv.view->waitForMath(10'000));
    const QImage arrivedShot = dv.view->grab().toImage();
    QVERIFY(!dv.view->hasPendingMath());
    QVERIFY(pendingShot != arrivedShot);

    if (!shotDir.isEmpty()) {
        QDir().mkpath(shotDir);
        QVERIFY(pendingShot.save(QDir(shotDir).filePath(QStringLiteral("math-pending.png"))));
        QVERIFY(arrivedShot.save(QDir(shotDir).filePath(QStringLiteral("math-arrived.png"))));
    }
}

QTEST_MAIN(TestMathAsync)
#include "test_math_async.moc"
