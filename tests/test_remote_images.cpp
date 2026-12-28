// Remote pictures in the Markdown preview, against a stub HTTP server on
// this machine: nothing is requested before the user agrees, the download
// limits hold, and hosts on this machine or a local network are never
// contacted. Runs offscreen without a network (one test uses DNS if there is
// one). The stub is on 127.0.0.1, so most tests let local hosts through with
// RemoteImages::setAllowLocalHostsForTests; the ones about local hosts don't.
#include "Settings.h"
#include "ThreadCpuTime.h"
#include "Theme.h"
#include "editor/DocumentLayout.h"
#include "markdown/BlockRenderer.h"
#include "markdown/MarkdownModel.h"
#include "markdown/RemoteImages.h"
#include "markdown/VisualView.h"
#include "print/MarkdownPrint.h"

#include <QBuffer>
#include <QDataStream>
#include <QImageReader>
#include <QFrame>
#include <QHostInfo>
#include <QLabel>
#include <QPushButton>
#include <QSet>
#include <QSignalSpy>
#include <QTcpServer>
#include <QTcpSocket>
#include <QTemporaryDir>
#include <QElapsedTimer>
#include <QPainter>
#include <QScopeGuard>
#include <QDir>
#include <QTest>
#include <QTextDocument>

#include <algorithm>
#ifdef Q_OS_UNIX
#include <sys/stat.h>
#endif
#include <functional>

using namespace vn;

namespace {

QByteArray encoded(int width, int height, const char *format)
{
    QImage image(width, height, QImage::Format_RGB32);
    image.fill(Qt::red);
    QByteArray bytes;
    QBuffer buffer(&bytes);
    buffer.open(QIODevice::WriteOnly);
    image.save(&buffer, format);
    return bytes;
}

// Answers GET requests on 127.0.0.1 and remembers them.
class HttpStub : public QObject
{
public:
    HttpStub()
        : m_small(encoded(40, 20, "PNG"))
        , m_wide(encoded(2000, 500, "PNG"))
        , m_huge(encoded(4500, 4500, "BMP")) // 61 MB: a valid picture far over the limit.
    {
        listen();
        connect(&m_server, &QTcpServer::newConnection, this, [this] {
            while (QTcpSocket *socket = m_server.nextPendingConnection())
                accept(socket);
        });
    }

    void listen() { QVERIFY(m_server.listen(QHostAddress::LocalHost, 0)); }
    QUrl url(const QString &path) const
    {
        return QUrl(QStringLiteral("http://127.0.0.1:%1%2").arg(m_server.serverPort()).arg(path));
    }
    QString host() const { return QStringLiteral("127.0.0.1:%1").arg(m_server.serverPort()); }

    QStringList requests; // "/path", in arrival order.
    // Called for each request of the app, before it is answered.
    std::function<void()> onRequest;
    QList<QByteArray> headers; // The raw header block of each.
    int hung = 0;         // Connections held open without an answer.
    qint64 sent = 0;      // Bytes handed to the network by the last response.
    qint64 hugeSize() const { return m_huge.size(); }

private:
    void accept(QTcpSocket *socket)
    {
        socket->setParent(&m_server);
        auto buffer = std::make_shared<QByteArray>();
        connect(socket, &QTcpSocket::readyRead, socket, [this, socket, buffer] {
            buffer->append(socket->readAll());
            const qsizetype end = buffer->indexOf("\r\n\r\n");
            if (end < 0)
                return;
            const QList<QByteArray> line = buffer->left(buffer->indexOf("\r\n")).split(' ');
            const QString path = line.value(1);
            // Other programs on this machine probe new listening ports; only
            // requests of the app count.
            if (buffer->left(end).contains("VisualNotepad)")) {
                requests.append(path);
                headers.append(buffer->left(end));
                if (onRequest)
                    onRequest();
            }
            buffer->clear();
            respond(socket, path);
        });
        connect(socket, &QTcpSocket::bytesWritten, socket, [this](qint64 bytes) { sent += bytes; });
        connect(socket, &QTcpSocket::disconnected, socket, &QObject::deleteLater);
    }

    static void send(QTcpSocket *socket, const QByteArray &status, const QByteArray &type, const QByteArray &body,
                     const QByteArray &extra = {}, qint64 declared = -1)
    {
        QByteArray head = "HTTP/1.1 " + status + "\r\nConnection: close\r\n" + extra;
        if (!type.isEmpty())
            head += "Content-Type: " + type + "\r\n";
        if (declared != 0)
            head += "Content-Length: " + QByteArray::number(declared < 0 ? body.size() : declared) + "\r\n";
        // A piece at a time, the next once the system took the last, so that
        // `sent` tells how much the client read: Windows takes a single
        // write of any size into its socket buffers, read or not.
        static constexpr qint64 piece = 64 * 1024;
        auto data = std::make_shared<QByteArray>(head + "\r\n" + body);
        auto offset = std::make_shared<qint64>(0);
        const auto feed = [socket, data, offset] {
            if (*offset >= data->size() || socket->bytesToWrite() > 0)
                return;
            const qint64 n = qMin(piece, data->size() - *offset);
            socket->write(data->constData() + *offset, n);
            *offset += n;
            if (*offset >= data->size())
                socket->disconnectFromHost();
        };
        connect(socket, &QTcpSocket::bytesWritten, socket, feed);
        feed();
    }

    static QByteArray svg(const QByteArray &content)
    {
        return R"(<svg xmlns="http://www.w3.org/2000/svg" width="40" height="20"><rect width="40" height="20" fill="red"/>)"
               + content + "</svg>";
    }

    static void redirect(QTcpSocket *socket, const QString &to)
    {
        send(socket, "302 Found", {}, {}, "Location: " + to.toUtf8() + "\r\n", 0);
    }

    void respond(QTcpSocket *socket, const QString &path)
    {
        if (path.startsWith(QLatin1String("/ok")))
            send(socket, "200 OK", "image/png", m_small, "Set-Cookie: session=1\r\n");
        else if (path == QLatin1String("/rare.png"))
            send(socket, "200 OK", "image/png", encoded(80, 50, "TIFF"));
        else if (path == QLatin1String("/wide.png"))
            send(socket, "200 OK", "image/png", m_wide);
        else if (path == QLatin1String("/photo.png"))
            send(socket, "200 OK", "image/png", encoded(1200, 800, "PNG"));
        else if (path == QLatin1String("/text"))
            send(socket, "200 OK", "text/plain", "this is not a picture");
        else if (path == QLatin1String("/missing"))
            send(socket, "404 Not Found", "text/plain", "gone");
        else if (path == QLatin1String("/big")) // Announces the size.
            send(socket, "200 OK", "image/bmp", m_huge);
        else if (path == QLatin1String("/stream")) // No size announced, all of it.
            send(socket, "200 OK", "image/bmp", m_huge, {}, 0);
        else if (path == QLatin1String("/ok.svg"))
            send(socket, "200 OK", "image/svg+xml", svg(QByteArray()));
        else if (path == QLatin1String("/unc.svg")) // The SVG plugin would open \\host\share\x.png itself.
            send(socket, "200 OK", "image/svg+xml", svg(R"(<image href="\\host\share\x.png" width="4" height="4"/>)"));
        else if (path == QLatin1String("/pi.svg")) // QtSvg takes the address in double quotes, the second.
            send(socket, "200 OK", "image/svg+xml",
                 QByteArray(R"(<?xml-stylesheet type="text/css" href='x' href="//host/share/pi.css"?>)") + svg(QByteArray()));
        else if (path == QLatin1String("/bmp")) // Large but within the limit.
            send(socket, "200 OK", "image/bmp", encoded(1000, 1000, "BMP"));
        else if (path == QLatin1String("/redirect"))
            redirect(socket, QStringLiteral("/ok.png"));
        else if (path == QLatin1String("/redirect-file"))
            redirect(socket, QStringLiteral("file:///etc/hostname"));
        else if (path == QLatin1String("/redirect-ftp"))
            redirect(socket, QStringLiteral("ftp://127.0.0.1/ok.png"));
        else if (path == QLatin1String("/redirect-login"))
            redirect(socket, QStringLiteral("http://user:secret@127.0.0.1/ok.png"));
        else if (path.startsWith(QLatin1String("/to/"))) // Redirects to the percent-encoded address that follows.
            redirect(socket, QUrl::fromPercentEncoding(path.mid(4).toLatin1()));
        else if (path.startsWith(QLatin1String("/hops/"))) { // Redirects N times, then a picture.
            const int left = path.mid(6).toInt();
            if (left > 0)
                redirect(socket, QStringLiteral("/hops/%1").arg(left - 1));
            else
                send(socket, "200 OK", "image/png", m_small);
        } else if (path.startsWith(QLatin1String("/hang"))) {
            ++hung; // Never answers.
        } else {
            send(socket, "400 Bad Request", "text/plain", "?");
        }
    }

    QTcpServer m_server;
    QByteArray m_small;
    QByteArray m_wide;
    QByteArray m_huge;
};

RenderContext context(bool allow, qreal width = 400)
{
    RenderContext ctx;
    ctx.font = theme::textFont();
    ctx.codeFont = theme::editorFont();
    ctx.width = width;
    ctx.allowRemoteImages = allow;
    return ctx;
}

std::unique_ptr<RenderedBlock> renderHtml(const QString &html, const RenderContext &ctx)
{
    core::Block block;
    block.kind = core::BlockKind::Html;
    const QByteArray utf8 = html.toUtf8();
    block.html = rust::String(utf8.constData(), utf8.size());
    return RenderedBlock::create(block, html, ctx);
}

QString imageTag(const QUrl &url, const QString &attributes = {})
{
    return QStringLiteral("<p><img src=\"%1\" %2></p>").arg(url.toString(), attributes);
}

} // namespace

class TestRemoteImages : public QObject
{
    Q_OBJECT

private Q_SLOTS:
    void missingPicturesAreNotReadFromTheWorkingFolder();
    void dataPicturesShow();
    void dataPicturesDecodeOnce();
    void tinyFontSizesAreClamped();
    void initTestCase();
    void init();
    void cleanup();

    void findsWhatQtWillRequest();
    void findsNamesSpelledWithFoldingLetters();
    void entityEncodedAddressesAreListedAndFetchedOnlyAfterConsent();
    void redirectRules();
    void nothingIsRequestedWithoutConsent();
    void emptyListItemDoesNotRequestRemoteWithoutConsent();
    void proseMentioningImageWordsIsNotScanned();
    void downloadsAfterConsent();
    void wideDownloadsShrinkAndZoom();
    void downloadsFitTheFigureBox();
    void downloadLimits_data();
    void downloadLimits();
    void failuresAreNotRetried();
    void sendsNoCookiesAndNoCredentials();
    void limitsConcurrentDownloads();
    void stalledDownloadTimesOut();
    void capsDistinctAddresses();
    void viewAsksBeforeLoading();
    void aGroupOfRemotePictures();
    void dontLoadNeverContacts();
    void neverPreferenceDoesNotAsk();
    void consentIsSharedByViews();
    void localImagesStillLoad();
    void rarePictures_data();
    void rarePictures();
    void commonPictureWithRareName();
    void rarePictureInSvg();
    void svgFromElsewhereReadsNoLocalFiles();
    void rareDownload();
    void rareDataAndZoom();
    void corruptRarePicture();
    void pictureSignatures();
    void picturePlugins_data();
    void picturePlugins();
    void largeTiffLoadsInBackground();
    void addressesAreJudged_data();
    void addressesAreJudged();
    void lookedUpAddressesAreJudged();
    void localHostsAreNeverContacted();
    void namesResolvingToThisMachineAreRefused();
    void namesKeepTheirHostHeader();
    void printingUsesDownloadedPictures();

private:
    std::unique_ptr<HttpStub> m_stub;
    std::unique_ptr<QTextDocument> m_doc;
    MarkdownModel *m_model = nullptr;
    // A visible view of a document with two pictures from the stub.
    std::unique_ptr<VisualView> openView(const QString &markdown);
    static QPushButton *button(QWidget *parent, const QString &text);
};

void TestRemoteImages::initTestCase()
{
    theme::apply(*qApp);
}

void TestRemoteImages::init()
{
    RemoteImages::setAllowLocalHostsForTests(true); // The stub is on 127.0.0.1.
    m_stub = std::make_unique<HttpStub>();
    RemoteImages::instance().clear();
    RemoteImages::instance().setTimeout(10000);
    Settings::instance().reset(key::remoteImages);
    Settings::instance().reset(key::rareImages);
}

void TestRemoteImages::cleanup()
{
    if (QTest::currentTestFailed() && m_stub) {
        // What reached the stub, for failures only seen on another system.
        qInfo() << "stub requests:" << m_stub->requests << "hung:" << m_stub->hung << "sent:" << m_stub->sent;
        for (const QByteArray &head : std::as_const(m_stub->headers))
            qInfo().noquote() << "request head:" << QString::fromLatin1(head).replace(QLatin1String("\r\n"), QLatin1String(" | "));
    }
    RemoteImages::setAllowLocalHostsForTests(true);
    RemoteImages::instance().clear();
    Settings::instance().reset(key::rareImages);
    m_doc.reset();
    m_model = nullptr;
    m_stub.reset();
}

std::unique_ptr<VisualView> TestRemoteImages::openView(const QString &markdown)
{
    m_doc = std::make_unique<QTextDocument>();
    m_doc->setDocumentLayout(new DocumentLayout(m_doc.get()));
    m_doc->setPlainText(markdown);
    m_model = new MarkdownModel(m_doc.get());
    auto view = std::make_unique<VisualView>(m_model);
    view->resize(760, 600);
    view->show();
    return view;
}

QPushButton *TestRemoteImages::button(QWidget *parent, const QString &text)
{
    for (QPushButton *b : parent->findChildren<QPushButton *>()) {
        if (b->text() == text)
            return b;
    }
    return nullptr;
}

namespace {

core::Block htmlBlock(const QString &html)
{
    core::Block block;
    block.kind = core::BlockKind::Html;
    const QByteArray utf8 = html.toUtf8();
    block.html = rust::String(utf8.constData(), utf8.size());
    return block;
}

// Pictures asked for in many spellings; the numbered files exist on the stub.
QString tricky(const QString &host)
{
    return QStringLiteral(
               "<p><img src=\"&#104;ttp://%1/ok1.png\"> <img src=\"&#x68;ttp://%1/ok2.png\">"
               "<img src=\"http&colon;//%1/ok3.png\"> <IMG SRC='http://%1/ok4.png?a=1&amp;b=2'>"
               "<img src=\"&#104;&#116;&#116;&#112;&#58;&#47;&#47;%1/ok5.png\">"
               "<img src=\"ftp://%1/no.png\"><img src=\"local/pic.png\"><img data-src=\"http://%1/lazy.png\">"
               "<a href=\"http://%1/page\">link</a></p>"
               "<table background=\"http://%1/ok6.png\"><tr><td>x</td></tr></table>"
               "<p style=\"background-image: url('http://%1/ok7.png')\">styled</p>"
               "<table><tr><td style=\"background-image: url(&#104;ttp://%1/ok8.png)\">cell</td></tr></table>")
        .arg(host);
}

} // namespace

void TestRemoteImages::findsWhatQtWillRequest()
{
    const QString host = m_stub->host();
    const RenderContext ctx = context(false);
    const QStringList found = RenderedBlock::remoteImages(htmlBlock(tricky(host)), ctx);
    // Whatever the spelling, what Qt decodes and asks for is listed: numeric
    // entities, background attributes and styles (even with entities in them).
    const auto has = [&](const char *name) {
        return std::any_of(found.begin(), found.end(), [&](const QString &url) {
            return url.startsWith(QStringLiteral("http://%1/%2.png").arg(host, QString::fromLatin1(name)));
        });
    };
    for (const char *name : {"ok1", "ok2", "ok4", "ok5", "ok6", "ok7", "ok8"})
        QVERIFY2(has(name), name);
    QVERIFY(!has("ok3")); // &colon; is not decoded by Qt, so it is no address.
    // Not requested by Qt, so not listed (and never fetched).
    for (const QString &url : found) {
        QVERIFY(!url.contains(QLatin1String("lazy")));
        QVERIFY(!url.contains(QLatin1String("no.png")));
        QVERIFY(!url.contains(QLatin1String("/page")));
    }
    QVERIFY(RenderedBlock::remoteImages(htmlBlock(QStringLiteral("<p>no pictures, see http://example.com</p>")), ctx).isEmpty());
    QVERIFY(m_stub->requests.isEmpty());
}

// Qt matches tag and attribute names ignoring case by Unicode rules, where
// the Kelvin sign is a "k" and the long s an "s": the quick look at the
// HTML's bytes for names that load pictures must not miss those.
void TestRemoteImages::findsNamesSpelledWithFoldingLetters()
{
    const QString host = m_stub->host();
    const RenderContext ctx = context(false);
    const QString kelvin = QStringLiteral("<table><tr><td bac\u212Aground=\"http://%1/k.png\">x</td></tr></table>").arg(host);
    QCOMPARE(RenderedBlock::remoteImages(htmlBlock(kelvin), ctx), QStringList{QStringLiteral("http://%1/k.png").arg(host)});
    const QString longS = QStringLiteral("<\u017Ftyle>p { background-image: url(http://%1/s.png) }</\u017Ftyle><p>x</p>").arg(host);
    QCOMPARE(RenderedBlock::remoteImages(htmlBlock(longS), ctx), QStringList{QStringLiteral("http://%1/s.png").arg(host)});
    QVERIFY(m_stub->requests.isEmpty());
}

void TestRemoteImages::entityEncodedAddressesAreListedAndFetchedOnlyAfterConsent()
{
    const QString host = m_stub->host();
    const QString html = tricky(host);
    const QStringList listed = RenderedBlock::remoteImages(htmlBlock(html), context(false));
    QVERIFY(listed.size() >= 5);
    const auto view = openView(html + QLatin1String("\n"));
    auto *banner = view->findChild<QFrame *>(QStringLiteral("RemoteImageBanner"));
    QVERIFY(banner && banner->isVisible());
    const QString text = banner->findChild<QLabel *>()->text();
    QVERIFY2(text.contains(QStringLiteral("%1 (%2)").arg(host).arg(listed.size())), qPrintable(text));
    view->grab();
    QTest::qWait(400);
    QVERIFY(m_stub->requests.isEmpty());

    QTest::mouseClick(button(banner, QStringLiteral("Load images")), Qt::LeftButton);
    QTRY_VERIFY(m_stub->requests.size() >= listed.size());
    view->grab();
    QTest::qWait(500);
    view->grab();
    // Everything fetched is something the banner listed, and nothing else.
    QStringList fetched;
    for (const QString &path : std::as_const(m_stub->requests))
        fetched.append(QStringLiteral("http://%1%2").arg(host, path));
    for (const QString &url : std::as_const(fetched))
        QVERIFY2(listed.contains(url), qPrintable(url));
    // And all of it, backgrounds included, was fetched.
    for (const QString &url : listed)
        QVERIFY2(fetched.contains(url), qPrintable(url));
}

void TestRemoteImages::redirectRules()
{
    const auto allowed = [](const char *from, const char *to) {
        return RemoteImages::redirectAllowed(QUrl(QString::fromLatin1(from)), QUrl(QString::fromLatin1(to)));
    };
    QVERIFY(allowed("http://a.example/x", "http://b.example/y"));
    QVERIFY(allowed("http://a.example/x", "https://b.example/y"));
    QVERIFY(allowed("https://a.example/x", "https://b.example/y"));
    QVERIFY(!allowed("https://a.example/x", "http://b.example/y")); // Never to less safe.
    QVERIFY(!allowed("https://a.example/x", "http://a.example/x"));
    QVERIFY(!allowed("http://a.example/x", "file:///etc/passwd"));
    QVERIFY(!allowed("http://a.example/x", "ftp://a.example/x.png"));
    QVERIFY(!allowed("http://a.example/x", "data:image/png;base64,AAAA"));
    QVERIFY(!allowed("http://a.example/x", "http://user:pw@b.example/y"));
    QVERIFY(!allowed("http://a.example/x", "http:///nohost"));
    // Only web addresses are ever fetched.
    for (const char *url : {"file:///etc/passwd", "ftp://a.example/x.png", "data:image/png;base64,AAAA", "pic.png", "http:///x"})
        QCOMPARE(RemoteImages::instance().request(QUrl(QString::fromLatin1(url))), RemoteImages::State::Failed);
    QVERIFY(m_stub->requests.isEmpty());
}

void TestRemoteImages::nothingIsRequestedWithoutConsent()
{
    const QUrl url = m_stub->url(QStringLiteral("/ok.png"));
    const auto block = renderHtml(imageTag(url), context(false));
    QVERIFY(!block->isPending());
    QTest::qWait(300);
    QVERIFY(m_stub->requests.isEmpty());
    QCOMPARE(RemoteImages::instance().state(url), RemoteImages::State::Missing);
    // Not even a picture another document already downloaded shows.
    QVERIFY(RemoteImages::instance().request(url) != RemoteImages::State::Missing);
    QTRY_COMPARE(RemoteImages::instance().state(url), RemoteImages::State::Loaded);
    const auto refused = renderHtml(imageTag(url), context(false));
    QVERIFY(!refused->pictureAt(QPointF(5, 5)));
    QCOMPARE(m_stub->requests.size(), 1);
}

void TestRemoteImages::emptyListItemDoesNotRequestRemoteWithoutConsent()
{
    const QUrl url = m_stub->url(QStringLiteral("/ok.png"));
    const QString html = QStringLiteral("<ul><li><span style=\"background-image:url('%1')\"></span></li></ul>")
                             .arg(url.toString());
    const auto item = RenderedBlock::createItem(htmlBlock(html), html, context(false));
    QVERIFY(!item->isPending());
    QImage img(400, 100, QImage::Format_ARGB32_Premultiplied);
    img.fill(Qt::white);
    QPainter painter(&img);
    item->paint(painter, QPointF(0, 0), 400);
    QTest::qWait(300);
    QVERIFY(m_stub->requests.isEmpty());
    QCOMPARE(RemoteImages::instance().state(url), RemoteImages::State::Missing);
}

void TestRemoteImages::proseMentioningImageWordsIsNotScanned()
{
    const QString prose = QStringLiteral(
        "The background color and CSS style matter here.\n\n"
        "Mentioning <img without a remote address or `<img src=\"http://example.com/a.png\">`.\n\n"
        "<p style=\"color: red\">styled text only</p>\n\n"
        "<p><a href=\"http://example.com/page\">a link</a></p>\n\n"
        "```html\n<img src=\"http://example.com/code.png\">\n```\n");
    const int before = RenderedBlock::remoteImageScanCount();
    const auto view = openView(prose);
    view->grab();
    QCOMPARE(RenderedBlock::remoteImageScanCount() - before, 0);
    auto *banner = view->findChild<QFrame *>(QStringLiteral("RemoteImageBanner"));
    QVERIFY(!banner || banner->isHidden());
    QVERIFY(m_stub->requests.isEmpty());

    // Adding one real remote image scans only that block, not the prose ones.
    const QString host = m_stub->host();
    const int beforeMixed = RenderedBlock::remoteImageScanCount();
    const auto mixed = openView(prose + QStringLiteral("\n![pic](http://%1/ok.png)\n").arg(host));
    mixed->grab();
    QCOMPARE(RenderedBlock::remoteImageScanCount() - beforeMixed, 1);
    auto *mixedBanner = mixed->findChild<QFrame *>(QStringLiteral("RemoteImageBanner"));
    QVERIFY(mixedBanner && mixedBanner->isVisible());
    QVERIFY(m_stub->requests.isEmpty());
}

void TestRemoteImages::downloadsAfterConsent()
{
    const QUrl url = m_stub->url(QStringLiteral("/ok.png"));
    const auto placeholder = renderHtml(imageTag(url), context(false));
    QSignalSpy ready(&RemoteImages::instance(), &RemoteImages::ready);
    const auto first = renderHtml(imageTag(url), context(true));
    QVERIFY(first->isPending());
    QTRY_VERIFY(ready.count() > 0);
    QCOMPARE(RemoteImages::instance().state(url), RemoteImages::State::Loaded);
    const auto done = renderHtml(imageTag(url), context(true));
    QVERIFY(!done->isPending());
    QVERIFY(done->height() != placeholder->height());
    QCOMPARE(m_stub->requests, QStringList{QStringLiteral("/ok.png")});
    // The picture is 40x20 and can be enlarged without downloading again.
    const auto picture = done->pictureAt(QPointF(10, 5));
    QVERIFY(picture);
    QCOMPARE(picture->title, QStringLiteral("ok.png"));
    QCOMPARE(done->pictureImage(*picture).size(), QSize(40, 20));
    QCOMPARE(m_stub->requests.size(), 1);
}

void TestRemoteImages::wideDownloadsShrinkAndZoom()
{
    const QUrl url = m_stub->url(QStringLiteral("/wide.png"));
    renderHtml(imageTag(url), context(true));
    QTRY_COMPARE(RemoteImages::instance().state(url), RemoteImages::State::Loaded);
    // 2000x500 in a 400 wide column keeps its shape: about 100 high.
    const auto rendered = renderHtml(imageTag(url), context(true));
    QVERIFY2(rendered->height() < 200, qPrintable(QString::number(rendered->height())));
    QVERIFY(rendered->height() > 100);
    const auto picture = rendered->pictureAt(QPointF(200, 50));
    QVERIFY(picture);
    QCOMPARE(rendered->pictureImage(*picture).size(), QSize(2000, 500));
}

void TestRemoteImages::downloadsFitTheFigureBox()
{
    const QUrl url = m_stub->url(QStringLiteral("/wide.png"));
    RenderContext ctx = context(true, 800);
    ctx.figureWidth = 300;
    renderHtml(imageTag(url), ctx);
    QTRY_COMPARE(RemoteImages::instance().state(url), RemoteImages::State::Loaded);
    // 2000x500: 300 wide, though the column has room, in its shape.
    auto rendered = renderHtml(imageTag(url), ctx);
    auto figures = rendered->figures();
    QCOMPARE(int(figures.size()), 1);
    QVERIFY2(qAbs(figures[0].rect.width() - 300) < 1.5, qPrintable(QString::number(figures[0].rect.width())));
    QVERIFY(qAbs(figures[0].rect.height() - 75) < 1.5);
    // The user's size, and the box's height.
    ctx.figureScales.insert(figures[0].id, {{1, 0.5}});
    figures = renderHtml(imageTag(url), ctx)->figures();
    QVERIFY(qAbs(figures[0].rect.width() - 150) < 1.5);
    ctx.figureScales.clear();
    ctx.figureHeight = 40;
    figures = renderHtml(imageTag(url), ctx)->figures();
    QVERIFY(qAbs(figures[0].rect.height() - 40) < 1.5);
    // Still the picture to zoom.
    const auto picture = renderHtml(imageTag(url), ctx)->pictureAt(figures[0].rect.center());
    QVERIFY(picture);
    QCOMPARE(renderHtml(imageTag(url), ctx)->pictureImage(*picture).size(), QSize(2000, 500));
}

void TestRemoteImages::downloadLimits_data()
{
    QTest::addColumn<QString>("path");
    QTest::addColumn<bool>("loads");
    QTest::newRow("picture") << QStringLiteral("/ok.png") << true;
    QTest::newRow("large but allowed") << QStringLiteral("/bmp") << true;
    QTest::newRow("redirect") << QStringLiteral("/redirect") << true;
    QTest::newRow("5 redirects") << QStringLiteral("/hops/5") << true;
    QTest::newRow("6 redirects") << QStringLiteral("/hops/6") << false;
    QTest::newRow("redirect to file") << QStringLiteral("/redirect-file") << false;
    QTest::newRow("redirect to ftp") << QStringLiteral("/redirect-ftp") << false;
    QTest::newRow("redirect with credentials") << QStringLiteral("/redirect-login") << false;
    QTest::newRow("not a picture") << QStringLiteral("/text") << false;
    QTest::newRow("SVG") << QStringLiteral("/ok.svg") << true;
    QTest::newRow("SVG naming another machine") << QStringLiteral("/unc.svg") << false;
    QTest::newRow("SVG with a style sheet on another machine") << QStringLiteral("/pi.svg") << false;
    QTest::newRow("404") << QStringLiteral("/missing") << false;
    QTest::newRow("over 20 MiB, announced") << QStringLiteral("/big") << false;
    QTest::newRow("over 20 MiB, unannounced") << QStringLiteral("/stream") << false;
}

void TestRemoteImages::downloadLimits()
{
    QFETCH(QString, path);
    QFETCH(bool, loads);
    const QUrl url = m_stub->url(path);
    QCOMPARE(RemoteImages::instance().request(url), RemoteImages::State::Loading);
    const auto expected = loads ? RemoteImages::State::Loaded : RemoteImages::State::Failed;
    QTRY_COMPARE_WITH_TIMEOUT(RemoteImages::instance().state(url), expected, 15000);
    QCOMPARE(RemoteImages::instance().fullImage(url).isNull(), !loads);
    if (path == QLatin1String("/big") || path == QLatin1String("/stream")) {
        // The client stopped reading soon after the limit (a third of the picture).
        QTest::qWait(300);
        QVERIFY2(m_stub->sent < m_stub->hugeSize() * 3 / 4, qPrintable(QString::number(m_stub->sent)));
    }
}

void TestRemoteImages::failuresAreNotRetried()
{
    const QUrl url = m_stub->url(QStringLiteral("/text"));
    RemoteImages::instance().request(url);
    QTRY_COMPARE(RemoteImages::instance().state(url), RemoteImages::State::Failed);
    QCOMPARE(m_stub->requests.size(), 1);
    // Rendering again and again asks, but nothing goes out.
    for (int i = 0; i < 5; ++i) {
        const auto block = renderHtml(imageTag(url), context(true));
        QVERIFY(!block->isPending());
    }
    QTest::qWait(200);
    QCOMPARE(m_stub->requests.size(), 1);
    // Only an explicit new attempt tries again.
    RemoteImages::instance().clearFailures();
    RemoteImages::instance().request(url);
    QTRY_COMPARE(m_stub->requests.size(), 2);
}

void TestRemoteImages::sendsNoCookiesAndNoCredentials()
{
    RemoteImages::instance().request(m_stub->url(QStringLiteral("/ok1.png")));
    QTRY_COMPARE(m_stub->requests.size(), 1);
    QTRY_COMPARE(RemoteImages::instance().state(m_stub->url(QStringLiteral("/ok1.png"))), RemoteImages::State::Loaded);
    RemoteImages::instance().request(m_stub->url(QStringLiteral("/ok2.png"))); // After a Set-Cookie.
    QTRY_COMPARE(m_stub->requests.size(), 2);
    for (const QByteArray &head : std::as_const(m_stub->headers)) {
        const QByteArray lower = head.toLower();
        QVERIFY(!lower.contains("cookie:"));
        QVERIFY(!lower.contains("authorization:"));
        QVERIFY(!lower.contains("referer:"));
        QVERIFY(lower.contains("accept: image/*"));
        QVERIFY(lower.contains("user-agent: mozilla/5.0 (compatible; visualnotepad)")); // No version.
    }
}

void TestRemoteImages::limitsConcurrentDownloads()
{
    for (int i = 0; i < 10; ++i)
        RemoteImages::instance().request(m_stub->url(QStringLiteral("/hang%1").arg(i)));
    QTRY_COMPARE(m_stub->hung, RemoteImages::maxConcurrent);
    QTest::qWait(300);
    QCOMPARE(m_stub->hung, RemoteImages::maxConcurrent);
}

void TestRemoteImages::stalledDownloadTimesOut()
{
    RemoteImages::instance().setTimeout(300);
    const QUrl url = m_stub->url(QStringLiteral("/hang"));
    RemoteImages::instance().request(url);
    QTRY_COMPARE_WITH_TIMEOUT(RemoteImages::instance().state(url), RemoteImages::State::Failed, 5000);
}

void TestRemoteImages::capsDistinctAddresses()
{
    for (int i = 0; i < RemoteImages::maxAddresses; ++i)
        QCOMPARE(RemoteImages::instance().request(m_stub->url(QStringLiteral("/ok-%1.png").arg(i))), RemoteImages::State::Loading);
    const QUrl beyond = m_stub->url(QStringLiteral("/ok-beyond.png"));
    QCOMPARE(RemoteImages::instance().request(beyond), RemoteImages::State::Failed);
    QTRY_COMPARE_WITH_TIMEOUT(m_stub->requests.size(), RemoteImages::maxAddresses, 15000);
    QTest::qWait(200);
    QCOMPARE(m_stub->requests.size(), RemoteImages::maxAddresses);
    QVERIFY(!m_stub->requests.contains(QStringLiteral("/ok-beyond.png")));
    // Known addresses keep working; a placeholder stays for the rest.
    QCOMPARE(RemoteImages::instance().request(m_stub->url(QStringLiteral("/ok-0.png"))), RemoteImages::State::Loaded);
    QVERIFY(!renderHtml(imageTag(beyond), context(true))->isPending());
}

void TestRemoteImages::viewAsksBeforeLoading()
{
    const QUrl a = m_stub->url(QStringLiteral("/ok.png"));
    const QUrl b = m_stub->url(QStringLiteral("/wide.png"));
    const auto view = openView(QStringLiteral("# Title\n\n![one](%1)\n\nText.\n\n![two](%2)\n").arg(a.toString(), b.toString()));
    auto *banner = view->findChild<QFrame *>(QStringLiteral("RemoteImageBanner"));
    QVERIFY(banner);
    QVERIFY(banner->isVisible());
    // It lists the hosts and how many pictures come from each.
    const QString text = banner->findChild<QLabel *>()->text();
    QVERIFY2(text.contains(m_stub->host() + QLatin1String(" (2)")), qPrintable(text));
    QVERIFY(text.contains(QLatin1String("2 remote image")));
    QVERIFY(button(banner, QStringLiteral("Load images")));
    QVERIFY(button(banner, QStringLiteral("Don't load")));
    // In the interface's font, as the bar about algorithms is, not the
    // editor's, whatever that is (another size as the view is zoomed).
    const QFont editorFont = view->font();
    QFont zoomed = editorFont;
    zoomed.setPointSizeF(editorFont.pointSizeF() * 2);
    zoomed.setItalic(true);
    zoomed.setStyleHint(QFont::TypeWriter);
    view->setFont(zoomed);
    const auto parts = banner->findChildren<QWidget *>(Qt::FindDirectChildrenOnly);
    QCOMPARE(parts.size(), 3);
    for (const QWidget *part : parts)
        QCOMPARE(part->font(), QApplication::font());
    view->setFont(editorFont);
    // Painting, scrolling and waiting send nothing.
    view->grab();
    QTest::qWait(400);
    QVERIFY(m_stub->requests.isEmpty());
    QCOMPARE(m_model->remoteConsent(), MarkdownModel::RemoteConsent::Undecided);

    const QImage before = view->grab().toImage();
    if (const QString dir = qEnvironmentVariable("VN_SCREENSHOT_DIR"); !dir.isEmpty())
        before.save(dir + QStringLiteral("/remote-images-banner.png"));
    QTest::mouseClick(button(banner, QStringLiteral("Load images")), Qt::LeftButton);
    QCOMPARE(m_model->remoteConsent(), MarkdownModel::RemoteConsent::Allow);
    QVERIFY(!banner->isVisible());
    QTRY_COMPARE(m_stub->requests.size(), 2);
    QTRY_COMPARE(RemoteImages::instance().state(a), RemoteImages::State::Loaded);
    QTRY_COMPARE(RemoteImages::instance().state(b), RemoteImages::State::Loaded);
    QTRY_VERIFY(view->grab().toImage() != before);
    QTest::qWait(300);
    if (const QString dir = qEnvironmentVariable("VN_SCREENSHOT_DIR"); !dir.isEmpty())
        view->grab().save(dir + QStringLiteral("/remote-images-loaded.png"));
    // Re-rendering after edits does not ask again or download again.
    QTextCursor cursor(m_doc.get());
    cursor.insertText(QStringLiteral("More. "));
    QTest::qWait(400);
    view->grab();
    QVERIFY(!banner->isVisible());
    QCOMPARE(m_stub->requests.size(), 2);
}

// Two that stand together: in one row once they are here, and neither
// showing them so nor resting the pointer on one asks for anything itself.
void TestRemoteImages::aGroupOfRemotePictures()
{
    const auto view = openView(QStringLiteral("![one](%1)\n\n![two](%1)\n\n![gone](%2)\n\nText.\n")
                                   .arg(m_stub->url(QStringLiteral("/photo.png")).toString(),
                                        m_stub->url(QStringLiteral("/missing")).toString()));
    QVERIFY(QTest::qWaitForWindowExposed(view.get()));
    view->setReadOnly(true);
    view->activateWindow();
    view->grab();
    const auto peekShows = [&view] {
        const auto *peek = view->findChild<QWidget *>(QStringLiteral("PicturePeek"));
        return peek && peek->isVisible();
    };
    const auto rest = [&view, &peekShows] {
        for (int y = 20; y < 260 && !peekShows(); y += 60) {
            QTest::mouseMove(view->viewport(), QPoint(150, y));
            QTest::qWait(700);
        }
    };
    rest();
    QVERIFY(!peekShows());
    QVERIFY(m_stub->requests.isEmpty());

    QTest::mouseMove(view->viewport(), QPoint(2, 2));
    m_model->setRemoteConsent(MarkdownModel::RemoteConsent::Allow);
    QTRY_COMPARE(m_stub->requests.size(), 2);
    QTRY_VERIFY(!view->grab().isNull() && view->figuresAtLine(0).size() >= 2);
    QTest::qWait(300);
    view->grab();
    const auto figures = view->figuresAtLine(0);
    QCOMPARE(figures[0].rect.top(), figures[1].rect.top());
    QVERIFY(figures[1].rect.left() > figures[0].rect.right());
    QVERIFY(qAbs(figures[0].rect.width() - 1.5 * figures[0].rect.height()) < 2); // (In its shape.)
    rest();
    QVERIFY(peekShows());
    QCOMPARE(m_stub->requests.size(), 2);
}

void TestRemoteImages::dontLoadNeverContacts()
{
    const QUrl a = m_stub->url(QStringLiteral("/ok.png"));
    const auto view = openView(QStringLiteral("![one](%1)\n").arg(a.toString()));
    auto *banner = view->findChild<QFrame *>(QStringLiteral("RemoteImageBanner"));
    QVERIFY(banner && banner->isVisible());
    QTest::mouseClick(button(banner, QStringLiteral("Don't load")), Qt::LeftButton);
    QCOMPARE(m_model->remoteConsent(), MarkdownModel::RemoteConsent::Deny);
    QVERIFY(!banner->isVisible());
    // Edits, reparses, settings changes and hiding and showing again: no
    // bar, no request.
    QTextCursor cursor(m_doc.get());
    cursor.movePosition(QTextCursor::End);
    cursor.insertText(QStringLiteral("\nMore text.\n"));
    QTRY_VERIFY(!m_model->hasPendingEdits());
    Settings::instance().setValue(key::textLineHeight, 1.8);
    view->hide();
    view->show();
    view->grab();
    QTest::qWait(400);
    Settings::instance().reset(key::textLineHeight);
    QVERIFY(!banner->isVisible());
    QVERIFY(m_stub->requests.isEmpty());
    QCOMPARE(RemoteImages::instance().state(a), RemoteImages::State::Missing);
}

void TestRemoteImages::neverPreferenceDoesNotAsk()
{
    Settings::instance().setValue(key::remoteImages, QStringLiteral("never"));
    const auto view = openView(QStringLiteral("![one](%1)\n").arg(m_stub->url(QStringLiteral("/ok.png")).toString()));
    view->grab();
    QTest::qWait(300);
    auto *banner = view->findChild<QFrame *>(QStringLiteral("RemoteImageBanner"));
    QVERIFY(!banner || !banner->isVisible());
    QVERIFY(m_stub->requests.isEmpty());
    // Even a session decision to load does not override it.
    m_model->setRemoteConsent(MarkdownModel::RemoteConsent::Allow);
    view->grab();
    QTest::qWait(300);
    QVERIFY(m_stub->requests.isEmpty());
    // Back to asking: the bar comes up when the document was undecided.
    m_model->setRemoteConsent(MarkdownModel::RemoteConsent::Undecided);
    Settings::instance().reset(key::remoteImages);
    banner = view->findChild<QFrame *>(QStringLiteral("RemoteImageBanner"));
    QVERIFY(banner && banner->isVisible());
    QVERIFY(m_stub->requests.isEmpty());
}

void TestRemoteImages::consentIsSharedByViews()
{
    const auto view = openView(QStringLiteral("![one](%1)\n").arg(m_stub->url(QStringLiteral("/ok.png")).toString()));
    VisualView second(m_model);
    second.resize(600, 400);
    second.show();
    auto *first = view->findChild<QFrame *>(QStringLiteral("RemoteImageBanner"));
    auto *other = second.findChild<QFrame *>(QStringLiteral("RemoteImageBanner"));
    QVERIFY(first && first->isVisible() && other && other->isVisible());
    QTest::mouseClick(button(other, QStringLiteral("Don't load")), Qt::LeftButton);
    QVERIFY(!first->isVisible());
    QVERIFY(!other->isVisible());
    QTest::qWait(200);
    QVERIFY(m_stub->requests.isEmpty());
}

void TestRemoteImages::localImagesStillLoad()
{
    QTemporaryDir dir;
    QImage picture(60, 30, QImage::Format_RGB32);
    picture.fill(Qt::blue);
    QVERIFY(picture.save(dir.filePath(QStringLiteral("local.png"))));
    RenderContext ctx = context(false);
    ctx.baseDirectory = dir.path();
    const auto block = renderHtml(QStringLiteral("<p><img src=\"local.png\"></p>"), ctx);
    QVERIFY(!block->isPending());
    const auto point = block->pictureAt(QPointF(10, 5));
    QVERIFY(point);
    QCOMPARE(point->path, dir.filePath(QStringLiteral("local.png")));
    QVERIFY(point->url.isEmpty());
}

void TestRemoteImages::rarePictures_data()
{
    QTest::addColumn<QString>("mode");
    QTest::addColumn<QString>("action");
    QTest::addColumn<QString>("after");
    QTest::addColumn<bool>("loads");
    QTest::newRow("document") << QStringLiteral("ask") << QStringLiteral("Load for this document") << QStringLiteral("ask") << true;
    QTest::newRow("always button") << QStringLiteral("ask") << QStringLiteral("Always load") << QStringLiteral("always") << true;
    QTest::newRow("never button") << QStringLiteral("ask") << QStringLiteral("Never load") << QStringLiteral("never") << false;
    QTest::newRow("always") << QStringLiteral("always") << QString() << QStringLiteral("always") << true;
    QTest::newRow("never") << QStringLiteral("never") << QString() << QStringLiteral("never") << false;
}

namespace {

bool showsRed(const QImage &image)
{
    int red = 0;
    for (int y = 0; y < image.height(); ++y)
        for (int x = 0; x < image.width(); ++x)
            if (image.pixel(x, y) == qRgb(255, 0, 0) && ++red > 500)
                return true;
    return false;
}

} // namespace

void TestRemoteImages::rarePictures()
{
    QFETCH(QString, mode);
    QFETCH(QString, action);
    QFETCH(QString, after);
    QFETCH(bool, loads);
    const QByteArray tiff = encoded(160, 90, "TIFF");
    if (tiff.isEmpty())
        QSKIP("No TIFF writer");
    QTemporaryDir dir;
    QFile file(dir.filePath(QStringLiteral("scan.png")));
    QVERIFY(file.open(QIODevice::WriteOnly));
    QCOMPARE(file.write(tiff), tiff.size());
    file.close();
    const QString picture = QStringLiteral("![Scan](%1)\n").arg(file.fileName());
    Settings::instance().setValue(key::rareImages, mode);
    const int before = rareDecoderAttempts();
    const auto view = openView(QStringLiteral("# Field notes\n\nThe original scan is attached below.\n\n") + picture);
    view->resize(1000, 420);
    view->grab();
    QCoreApplication::processEvents();
    const auto banner = [&] { return view->findChild<QFrame *>(QStringLiteral("RareImageBanner")); };
    const auto prints = [&] {
        print::MarkdownSource::Options options;
        options.rareImages = m_model->rareImagesAllowed();
        print::MarkdownSource source(picture, options);
        source.paginate(QSizeF(468, 648));
        QImage page(468, 648, QImage::Format_RGB32);
        page.fill(Qt::white);
        QPainter painter(&page);
        source.paintPage(painter, 0);
        painter.end();
        return showsRed(page);
    };
    if (mode != u"always") {
        QVERIFY(!showsRed(view->grab().toImage()));
        QVERIFY(!prints());
        QCOMPARE(rareDecoderAttempts(), before);
    }
    if (!action.isEmpty()) {
        QTRY_VERIFY(banner() && banner()->isVisible());
        if (const QString shot = qEnvironmentVariable("VN_SCREENSHOT"); !shot.isEmpty())
            QVERIFY(view->grab().save(shot));
        auto *choice = button(banner(), action);
        QVERIFY(choice);
        QTest::mouseClick(choice, Qt::LeftButton);
    }
    QTRY_COMPARE(showsRed(view->grab().toImage()), loads);
    QCOMPARE(prints(), loads);
    QCOMPARE(Settings::instance().text(key::rareImages), after);
    QVERIFY(!banner() || !banner()->isVisible());
    if (!loads)
        QCOMPARE(rareDecoderAttempts(), before);
    if (after == u"ask") {
        QTextDocument other;
        MarkdownModel model(&other);
        QVERIFY(!model.rareImagesAllowed());
        QVERIFY(renderHtml(imageTag(QUrl::fromLocalFile(file.fileName())), context(false))->figures().empty());
    }
}

void TestRemoteImages::commonPictureWithRareName()
{
    QTemporaryDir dir;
    QFile file(dir.filePath(QStringLiteral("scan.tif")));
    QVERIFY(file.open(QIODevice::WriteOnly));
    QVERIFY(file.write(encoded(80, 50, "PNG")) > 0);
    file.close();
    const auto view = openView(QStringLiteral("# Notes\n\n![Scan](%1)\n").arg(file.fileName()));
    QTRY_VERIFY(showsRed(view->grab().toImage()));
    QCoreApplication::processEvents();
    QVERIFY(!view->findChild<QFrame *>(QStringLiteral("RareImageBanner")));
}

void TestRemoteImages::rarePictureInSvg()
{
    const QByteArray tiff = encoded(80, 50, "TIFF");
    if (tiff.isEmpty())
        QSKIP("No TIFF writer");
    const auto svg = [](const QByteArray &href) {
        return QByteArray(R"(<svg xmlns="http://www.w3.org/2000/svg" width="80" height="50">)"
                          R"(<image width="80" height="50" href=")") + href + R"("/></svg>)";
    };
    QTemporaryDir dir;
    QFile file(dir.filePath(QStringLiteral("linked.png")));
    QVERIFY(file.open(QIODevice::WriteOnly));
    QCOMPARE(file.write(tiff), tiff.size());
    file.close();
    for (const auto &href : {QByteArray("data:image/png;base64,") + tiff.toBase64(), file.fileName().toUtf8()}) {
        bool blocked = false;
        const int before = rareDecoderAttempts();
        // (As the bytes of a file in that folder: the link is to a file.)
        QVERIFY(decodePicture(svg(href), {false, [&] { blocked = true; }}, dir.path()).isNull());
        QVERIFY(blocked);
        QCOMPARE(rareDecoderAttempts(), before);
        const QImage allowed = decodePicture(svg(href), {true, {}}, dir.path());
        QVERIFY(!allowed.isNull());
        QCOMPARE(allowed.pixelColor(20, 20), QColor(Qt::red));
    }
}

void TestRemoteImages::rareDataAndZoom()
{
    const QByteArray tiff = encoded(80, 50, "TIFF");
    if (tiff.isEmpty())
        QSKIP("No TIFF writer");
    const QString html = QStringLiteral("<p><img src=\"data:image/png;base64,%1\"></p>").arg(QString::fromLatin1(tiff.toBase64()));
    QTemporaryDir dir;
    QFile file(dir.filePath(QStringLiteral("scan.png")));
    QVERIFY(file.open(QIODevice::WriteOnly));
    QCOMPARE(file.write(tiff), tiff.size());
    file.close();
    // A second document cannot borrow the first one's data or zoom permission.
    for (const bool allowed : {true, false}) {
        RenderContext ctx = context(false);
        ctx.pictures.allowRare = allowed;
        const int before = rareDecoderAttempts();
        const auto embedded = renderHtml(html, ctx);
        QImage image(int(ctx.width), int(embedded->height()) + 1, QImage::Format_RGB32);
        image.fill(Qt::white);
        QPainter painter(&image);
        embedded->paint(painter, QPointF(), ctx.width);
        painter.end();
        QCOMPARE(showsRed(image), allowed);
        const auto local = renderHtml(imageTag(QUrl::fromLocalFile(file.fileName())), ctx);
        const auto picture = local->firstPicture();
        QVERIFY(picture);
        QCOMPARE(!local->pictureImage(*picture).isNull(), allowed);
        if (!allowed)
            QCOMPARE(rareDecoderAttempts(), before);
    }
}

void TestRemoteImages::rareDownload()
{
    if (encoded(80, 50, "TIFF").isEmpty())
        QSKIP("No TIFF writer");
    const QUrl url = m_stub->url(QStringLiteral("/rare.png"));
    const int before = rareDecoderAttempts();
    const auto view = openView(QStringLiteral("# Notes\n\n![Scan](%1)\n").arg(url.toString()));
    m_model->setRemoteConsent(MarkdownModel::RemoteConsent::Allow);
    QTRY_VERIFY(view->findChild<QFrame *>(QStringLiteral("RareImageBanner")));
    QVERIFY(!showsRed(view->grab().toImage()));
    QCOMPARE(rareDecoderAttempts(), before);
    m_model->allowRareImages();
    QTRY_VERIFY(showsRed(view->grab().toImage()));
    QVERIFY(RemoteImages::instance().fullImage(url).isNull());
    QCOMPARE(m_stub->requests.size(), 1);
}

void TestRemoteImages::pictureSignatures()
{
    QCOMPARE(rasterFormat("\x89PNG\r\n\x1a\n"), QByteArray("png"));
    QCOMPARE(rasterFormat("\xff\xd8\xff"), QByteArray("jpeg"));
    QCOMPARE(rasterFormat("GIF87a"), QByteArray("gif"));
    QCOMPARE(rasterFormat("GIF89a"), QByteArray("gif"));
    QCOMPARE(rasterFormat("RIFF1234WEBP"), QByteArray("webp"));
    QCOMPARE(rasterFormat("BM"), QByteArray("bmp"));
    QVERIFY(rasterFormat(QByteArray::fromHex("00000100")).isEmpty());
    QVERIFY(rasterFormat(QByteArray::fromHex("00000200")).isEmpty());
    QByteArray icon = QByteArray::fromHex("00000100010020200000010020003000000016000000");
    QCOMPARE(rasterFormat(icon), QByteArray("ico"));
    icon[2] = 2;
    QCOMPARE(rasterFormat(icon), QByteArray("cur"));
    icon[4] = 0;
    QVERIFY(rasterFormat(icon).isEmpty());
    icon[4] = 2; // The image would overlap the second directory entry.
    QVERIFY(rasterFormat(icon).isEmpty());
    QVERIFY(rasterFormat("RIFF1234WAVE").isEmpty());
    QVERIFY(rasterFormat("\x89PNG").isEmpty());
    QVERIFY(rasterFormat("GIF88a").isEmpty());
    QVERIFY(rasterFormat("icns").isEmpty());
    QVERIFY(!decodePicture("<?xml version='1.0'?><!-- Drawing --><svg width='10' height='10'>"
                           "<rect width='10' height='10'/></svg>").isNull());
}

void TestRemoteImages::svgFromElsewhereReadsNoLocalFiles()
{
    // decodePicture() is given the bytes of a download or of a data: URL.
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString secret = dir.filePath(QStringLiteral("secret.png"));
    QImage blue(40, 20, QImage::Format_ARGB32);
    blue.fill(Qt::blue);
    QVERIFY(blue.save(secret));
    const auto svg = [](const QByteArray &content) {
        return QByteArray(R"(<svg xmlns="http://www.w3.org/2000/svg" width="40" height="20">)"
                          R"(<rect width="40" height="20" fill="red"/>)") + content + "</svg>";
    };
    const QImage linked = decodePicture(svg("<image href=\"" + secret.toUtf8() + "\" width=\"40\" height=\"20\"/>"));
    QVERIFY(!linked.isNull());
    QCOMPARE(linked.pixelColor(linked.width() / 2, linked.height() / 2), QColor(Qt::red));

    // Nor a style sheet of this machine, which QtSvg would open itself.
    const QString sheet = dir.filePath(QStringLiteral("style.css"));
    QFile css(sheet);
    QVERIFY(css.open(QIODevice::WriteOnly));
    css.write("rect { fill: #00ff00; }");
    css.close();
    const QImage styled = decodePicture("<?xml-stylesheet type=\"text/css\" href=\"" + sheet.toUtf8() + "\"?>" + svg({}));
    QVERIFY(!styled.isNull());
    QCOMPARE(styled.pixelColor(styled.width() / 2, styled.height() / 2), QColor(Qt::red));
#ifdef Q_OS_UNIX
    // A pipe nobody writes to: opened, it would hang the read for good.
    const QString pipe = dir.filePath(QStringLiteral("pipe.css"));
    QCOMPARE(::mkfifo(QFile::encodeName(pipe).constData(), 0600), 0);
    QVERIFY(!decodePicture("<?xml-stylesheet type=\"text/css\" href=\"" + pipe.toUtf8() + "\"?>" + svg({})).isNull());
#endif
}

void TestRemoteImages::picturePlugins_data()
{
    QTest::addColumn<QByteArray>("format");
    for (const char *name : {"tga", "ico", "icns", "wbmp"})
        QTest::newRow(name) << QByteArray(name);
}

void TestRemoteImages::picturePlugins()
{
    QFETCH(QByteArray, format);
    if (!QImageReader::supportedImageFormats().contains(format))
        QSKIP("No reader for this format");
    QByteArray bytes;
    if (format != "icns")
        bytes = encoded(64, 64, format.constData());
    if (format == "tga" && !bytes.startsWith(QByteArray::fromHex("000002000000"))) {
        // Uncompressed 24-bit true colour, no palette, 64 x 64, BGR pixels
        // and the version 2 footer. Its first four bytes also start a CUR.
        bytes = QByteArray::fromHex("000002000000000000000000400040001820");
        bytes += QByteArray::fromHex("0000ff").repeated(64 * 64);
        bytes += QByteArray(8, '\0') + QByteArray("TRUEVISION-XFILE.\0", 18);
    } else if (format == "wbmp" && bytes.isEmpty()) {
        bytes = QByteArray::fromHex("00004040") + QByteArray(64 * 8, '\x55');
    } else if (format == "icns") {
        // One 64-pixel PNG, without the optional table of contents.
        const QByteArray png = encoded(64, 64, "PNG");
        QDataStream out(&bytes, QIODevice::WriteOnly);
        out.writeRawData("icns", 4);
        out << quint32(16 + png.size());
        out.writeRawData("icp6", 4);
        out << quint32(8 + png.size());
        out.writeRawData(png.constData(), png.size());
    }
    QVERIFY(!bytes.isEmpty());
    QTemporaryDir dir;
    QFile file(dir.filePath(QStringLiteral("picture.png"))); // No hint from the extension.
    QVERIFY(file.open(QIODevice::WriteOnly));
    QCOMPARE(file.write(bytes), bytes.size());
    file.close();

    const int before = rareDecoderAttempts();
    const auto view = openView(QStringLiteral("# Notes\n\n![Picture](%1)\n").arg(file.fileName()));
    const auto banner = [&] { return view->findChild<QFrame *>(QStringLiteral("RareImageBanner")); };
    if (format == "ico") {
        QTRY_VERIFY(showsRed(view->grab().toImage()));
        QCoreApplication::processEvents();
        QVERIFY(!banner());
        QCOMPARE(rareDecoderAttempts(), before);
        return;
    }
    QTRY_VERIFY(banner() && banner()->isVisible());
    QVERIFY(!showsRed(view->grab().toImage()));
    QCOMPARE(rareDecoderAttempts(), before);
    m_model->allowRareImages();
    QTRY_VERIFY(!banner()->isVisible());
    QTRY_COMPARE(view->figuresAtLine(2).size(), size_t(1));
    if (format != "wbmp")
        QTRY_VERIFY(showsRed(view->grab().toImage()));
    // WBMP is monochrome. Check the actual decoded dimensions in every case.
    QCOMPARE(decodePicture(bytes, {true, {}}).size(), QSize(64, 64));
}

void TestRemoteImages::largeTiffLoadsInBackground()
{
    const QByteArray tiff = encoded(1500, 900, "TIFF");
    if (tiff.isEmpty())
        QSKIP("No TIFF writer");
    QTemporaryDir dir;
    QFile file(dir.filePath(QStringLiteral("large.tif")));
    QVERIFY(file.open(QIODevice::WriteOnly));
    QCOMPARE(file.write(tiff), tiff.size());
    file.close();
    const QString html = imageTag(QUrl::fromLocalFile(file.fileName()));
    RenderContext ctx = context(false);
    ctx.picturesLater = true;
    const int before = rareDecoderAttempts();
    QVERIFY(!renderHtml(html, ctx)->isPending());
    QCOMPARE(rareDecoderAttempts(), before);

    ctx.pictures.allowRare = true;
    const int reads = RenderedBlock::pictureFileReads();
    const auto waiting = renderHtml(html, ctx);
    QVERIFY(waiting->isPending());
    QTRY_VERIFY_WITH_TIMEOUT(!renderHtml(html, ctx)->isPending(), 10000);
    const auto shown = renderHtml(html, ctx);
    QCOMPARE(shown->height(), waiting->height());
    QVERIFY(!shown->picturePreviews().isEmpty());
    QVERIFY(showsRed(shown->picturePreviews().first()));
    // A failed worker read followed by a synchronous retry would draw too.
    QCOMPARE(RenderedBlock::pictureFileReads(), reads + 1);
}

void TestRemoteImages::corruptRarePicture()
{
    const QByteArray truncated = QByteArray::fromHex("49492a0008000000");
    const int before = rareDecoderAttempts();
    QVERIFY(decodePicture(truncated).isNull());
    QCOMPARE(rareDecoderAttempts(), before);
    QVERIFY(decodePicture(truncated, {true, {}}).isNull());
    QCOMPARE(rareDecoderAttempts(), before + 1);
}

void TestRemoteImages::addressesAreJudged_data()
{
    QTest::addColumn<QString>("host");
    QTest::addColumn<bool>("allowed");
    const auto row = [](const char *host, bool allowed) {
        QTest::newRow(*host ? host : "(empty)") << QString::fromLatin1(host) << allowed;
    };
    // Public.
    row("93.184.216.34", true);
    row("8.8.8.8", true);
    row("2606:4700::1111", true);
    row("2a00:1450:4001:80b::200e", true);
    row("1572395042", true); // 93.184.216.34 in decimal.
    row("example.com", true);
    row("images.example.org.", true);
    row("localhost.example.com", true); // Only the last labels count.
    row("example.local.com", true);
    row("mylan.com", true);
    // Loopback, any spelling.
    row("127.0.0.1", false);
    row("127.255.255.254", false);
    row("2130706433", false); // Decimal.
    row("0x7f000001", false); // Hex.
    row("0x7F.1", false);
    row("0177.0.0.1", false); // Octal.
    row("017700000001", false);
    row("127.1", false); // Short.
    row("127.0.1", false);
    row("127.0.0.1.", false);
    row("::1", false);
    row("[::1]", false);
    row("0:0:0:0:0:0:0:1", false);
    // Private, link-local (cloud metadata), carrier-grade NAT.
    row("10.0.0.1", false);
    row("10.255.255.255", false);
    row("172.15.255.255", true);
    row("172.16.0.0", false);
    row("172.31.255.255", false);
    row("172.32.0.0", true);
    row("192.167.255.255", true);
    row("192.168.0.1", false);
    row("192.169.0.0", true);
    row("3232235777", false); // 192.168.1.1.
    row("169.254.169.254", false);
    row("2852039166", false); // 169.254.169.254.
    row("169.253.255.255", true);
    row("100.63.255.255", true);
    row("100.64.0.0", false);
    row("100.127.255.255", false);
    row("100.128.0.0", true);
    row("fc00::1", false);
    row("fd12:3456:789a::1", false);
    row("fe80::1", false);
    row("febf::1", false);
    row("fec0::1", false); // Old site-local.
    // Unspecified, multicast, reserved, broadcast.
    row("0.0.0.0", false);
    row("0", false);
    row("0.1.2.3", false);
    row("::", false);
    row("224.0.0.1", false);
    row("239.255.255.250", false);
    row("223.255.255.255", true);
    row("ff02::1", false);
    row("240.0.0.1", false);
    row("255.255.255.255", false);
    // IPv4 inside IPv6.
    row("::ffff:127.0.0.1", false);
    row("::ffff:7f00:1", false);
    row("::ffff:10.0.0.1", false);
    row("::ffff:169.254.169.254", false);
    row("::ffff:192.168.1.1", false);
    row("::ffff:93.184.216.34", true);
    row("::127.0.0.1", false);
    row("::ffff:0:127.0.0.1", false);
    row("64:ff9b::7f00:1", false);
    row("64:ff9b::a9fe:a9fe", false);
    row("64:ff9b::5db8:d822", true); // 93.184.216.34.
    row("64:ff9b:1::1", false);
    row("2002:7f00:1::1", false); // 6to4 of 127.0.0.1.
    row("2002:c0a8:101::1", false); // 6to4 of 192.168.1.1.
    row("2002:5db8:d822::1", true); // 6to4 of 93.184.216.34.
    row("2001:0:4136:e378::1", false); // Teredo.
    row("2001:db8::1", false); // Documentation.
    // Names of this machine and local networks.
    row("localhost", false);
    row("LOCALHOST.", false);
    row("foo.localhost", false);
    row("localhost.localdomain", false);
    row("printer.local", false);
    row("metadata.google.internal", false);
    row("nas.lan", false);
    row("router.home.arpa", false);
    row("intranet", false); // Single label.
    row("intranet.", false);
    row("", false);
}

void TestRemoteImages::addressesAreJudged()
{
    QFETCH(QString, host);
    QFETCH(bool, allowed);
    RemoteImages::setAllowLocalHostsForTests(false);
    QCOMPARE(RemoteImages::hostAllowed(host), allowed);
    if (const QHostAddress address = RemoteImages::literalAddress(host); !address.isNull()) {
        QCOMPARE(RemoteImages::isPublicAddress(address), allowed);
        QVERIFY(!RemoteImages::hostIsLocalName(host)); // An address is no name.
    } else if (!host.isEmpty()) {
        QCOMPARE(RemoteImages::hostIsLocalName(host), !allowed);
    }
    if (allowed)
        return; // Public hosts are not contacted from a test.
    // Refused for a picture and as a redirect target, before any request.
    const QString authority = host.contains(u':') && !host.startsWith(u'[') ? u'[' + host + u']' : host;
    const QUrl url(QStringLiteral("http://%1/x.png").arg(authority));
    QVERIFY(!RemoteImages::redirectAllowed(QUrl(QStringLiteral("http://example.com/")), url));
    QCOMPARE(RemoteImages::instance().request(url), RemoteImages::State::Failed);
}

void TestRemoteImages::lookedUpAddressesAreJudged()
{
    RemoteImages::setAllowLocalHostsForTests(false);
    const auto allowed = [](std::initializer_list<const char *> addresses) {
        QList<QHostAddress> list;
        for (const char *a : addresses)
            list.append(QHostAddress(QString::fromLatin1(a)));
        return RemoteImages::resolvedAddressesAllowed(list);
    };
    QVERIFY(allowed({"93.184.216.34"}));
    QVERIFY(allowed({"93.184.216.34", "2606:2800:220:1:248:1893:25c8:1946"}));
    QVERIFY(!allowed({}));
    // Any local address among them refuses the name.
    QVERIFY(!allowed({"93.184.216.34", "127.0.0.1"}));
    QVERIFY(!allowed({"10.0.0.5", "93.184.216.34"}));
    QVERIFY(!allowed({"93.184.216.34", "::ffff:169.254.169.254"}));
    QVERIFY(!allowed({"2606:4700::1111", "fd00::1"}));
}

void TestRemoteImages::localHostsAreNeverContacted()
{
    HttpStub second; // Where the redirects below point.
    const QString port = QString::number(second.url({}).port());

    // The stub itself, in any spelling: refused before anything is sent,
    // also when a document asks for it with consent given.
    RemoteImages::setAllowLocalHostsForTests(false);
    const QString stubPort = QString::number(m_stub->url({}).port());
    for (const char *form : {"127.0.0.1", "localhost", "[::1]", "2130706433", "0x7f000001", "127.1", "0177.0.0.1",
                             "[::ffff:127.0.0.1]"}) {
        const QUrl url(QStringLiteral("http://%1:%2/ok.png").arg(QString::fromLatin1(form), stubPort));
        QCOMPARE(RemoteImages::instance().request(url), RemoteImages::State::Failed);
        const auto block = renderHtml(imageTag(url), context(true));
        QVERIFY(!block->isPending());
        QVERIFY(!block->pictureAt(QPointF(5, 5)));
    }
    // Not even listed by the bar: they would never load.
    QVERIFY(RenderedBlock::remoteImages(htmlBlock(imageTag(m_stub->url(QStringLiteral("/ok.png")))), context(false)).isEmpty());

    // Redirects from a host that may be contacted (the stub, let through
    // for its first answer only) to local ones: refused at once, and nothing
    // reaches the second server.
    const QStringList targets = {
        second.url(QStringLiteral("/ok.png")).toString(),
        QStringLiteral("http://localhost:%1/ok.png").arg(port),
        QStringLiteral("http://[::1]:%1/ok.png").arg(port),
        QStringLiteral("http://[::ffff:127.0.0.1]:%1/ok.png").arg(port),
        QStringLiteral("http://2130706433:%1/ok.png").arg(port),
        QStringLiteral("http://10.0.0.1/ok.png"),
        QStringLiteral("http://192.168.0.1/ok.png"),
        QStringLiteral("http://169.254.169.254/latest/meta-data/"),
        QStringLiteral("http://intranet/ok.png"),
    };
    m_stub->onRequest = [] { RemoteImages::setAllowLocalHostsForTests(false); };
    for (const QString &target : targets) {
        RemoteImages::setAllowLocalHostsForTests(true);
        const QUrl url = m_stub->url(QStringLiteral("/to/") + QString::fromLatin1(QUrl::toPercentEncoding(target)));
        QCOMPARE(RemoteImages::instance().request(url), RemoteImages::State::Loading);
        // Well within the 10 s a connection attempt would be given.
        QTRY_COMPARE_WITH_TIMEOUT(RemoteImages::instance().state(url), RemoteImages::State::Failed, 3000);
    }
    QTest::qWait(300);
    // Each address asked for. (On a busy machine Qt now and then sends a
    // request a second time, on a new connection a tenth of a second later,
    // and the stub counts it twice. It is not the app asking again: an
    // address that failed stays failed.)
    const QSet<QString> asked(m_stub->requests.cbegin(), m_stub->requests.cend());
    QCOMPARE(asked.size(), targets.size());
    QVERIFY(second.requests.isEmpty());

    // With local hosts let through, the same redirect is followed: the
    // refusals above were the address check.
    m_stub->onRequest = nullptr;
    RemoteImages::setAllowLocalHostsForTests(true);
    const QUrl followed = m_stub->url(QStringLiteral("/to/") + QString::fromLatin1(QUrl::toPercentEncoding(targets.first())));
    RemoteImages::instance().clearFailures();
    QCOMPARE(RemoteImages::instance().request(followed), RemoteImages::State::Loading);
    QTRY_COMPARE(RemoteImages::instance().state(followed), RemoteImages::State::Loaded);
    QCOMPARE(second.requests, QStringList{QStringLiteral("/ok.png")});
}

void TestRemoteImages::namesResolvingToThisMachineAreRefused()
{
    // A public name whose addresses are this machine's (localtest.me is kept
    // that way for such tests): only the lookup can tell. Needs DNS.
    const QHostInfo info = QHostInfo::fromName(QStringLiteral("localtest.me"));
    const QList<QHostAddress> addresses = info.addresses();
    if (addresses.isEmpty()
        || !std::all_of(addresses.begin(), addresses.end(), [](const QHostAddress &a) { return a.isLoopback(); }))
        QSKIP("localtest.me does not resolve to this machine here (no DNS?)");
    RemoteImages::setAllowLocalHostsForTests(false);
    QVERIFY(RemoteImages::hostAllowed(QStringLiteral("localtest.me"))); // Its name passes...
    const QUrl url(QStringLiteral("http://localtest.me:%1/ok.png").arg(m_stub->url({}).port()));
    QCOMPARE(RemoteImages::instance().request(url), RemoteImages::State::Loading);
    // ...its addresses don't.
    QTRY_COMPARE_WITH_TIMEOUT(RemoteImages::instance().state(url), RemoteImages::State::Failed, 5000);
    QTest::qWait(300);
    QVERIFY(m_stub->requests.isEmpty());
}

void TestRemoteImages::namesKeepTheirHostHeader()
{
    // A name is looked up and the request sent to the address found, still
    // naming the host it is for (local hosts let through: offline, only
    // "localhost" has an address).
    const QUrl url(QStringLiteral("http://localhost:%1/ok.png").arg(m_stub->url({}).port()));
    RemoteImages::instance().request(url);
    QTRY_COMPARE(RemoteImages::instance().state(url), RemoteImages::State::Loaded);
    QCOMPARE(m_stub->headers.size(), 1);
    const QByteArray expected = QStringLiteral("\r\nhost: localhost:%1").arg(url.port()).toLatin1();
    QVERIFY2(m_stub->headers.first().toLower().contains(expected), m_stub->headers.first().constData());
}

// Keep tests away from the user's settings file.
static void useTestSettings()
{
    static QTemporaryDir dir;
    vn::Settings::instance().useFile(dir.filePath(QStringLiteral("settings.ini")));
}
Q_COREAPP_STARTUP_FUNCTION(useTestSettings)

// A picture missing beside the document, or whose name differs once
// decoded, is never looked for by Qt in the folder the app started in (where
// a file of that name would be read past the SVG check).
void TestRemoteImages::missingPicturesAreNotReadFromTheWorkingFolder()
{
    QTemporaryDir docs, work;
    QVERIFY(docs.isValid() && work.isValid());
    QImage red(30, 30, QImage::Format_RGB32);
    red.fill(Qt::red);
    QVERIFY(red.save(work.filePath(QStringLiteral("only-here.png"))));
    QVERIFY(red.save(work.filePath(QStringLiteral("b%2541.png"))));
    const QString before = QDir::currentPath();
    QVERIFY(QDir::setCurrent(work.path()));
    const auto restore = qScopeGuard([&] { QDir::setCurrent(before); });
    RenderContext ctx = context(false);
    ctx.baseDirectory = docs.path();
    for (const QString &name : {QStringLiteral("only-here.png"), QStringLiteral("b%2541.png")}) {
        const auto block = renderHtml(QStringLiteral("<p><img src=\"%1\"></p>").arg(name), ctx);
        QImage image(QSize(int(ctx.width), int(block->height()) + 1), QImage::Format_RGB32);
        image.fill(Qt::white);
        {
            QPainter painter(&image);
            block->paint(painter, QPointF(0, 0), ctx.width);
        }
        int redPixels = 0;
        for (int y = 0; y < image.height(); ++y)
            for (int x = 0; x < image.width(); ++x)
                redPixels += QColor(image.pixel(x, y)) == QColor(Qt::red);
        QVERIFY2(redPixels == 0, qPrintable(name));
    }
}

// A picture carried in the document (data:) shows, decoded as files are.
void TestRemoteImages::dataPicturesShow()
{
    QImage red(20, 20, QImage::Format_RGB32);
    red.fill(Qt::red);
    QByteArray png;
    QBuffer buffer(&png);
    buffer.open(QIODevice::WriteOnly);
    QVERIFY(red.save(&buffer, "PNG"));
    const RenderContext ctx = context(false);
    const auto block = renderHtml(
        QStringLiteral("<p><img src=\"data:image/png;base64,%1\"></p>").arg(QString::fromLatin1(png.toBase64())), ctx);
    QImage image(QSize(int(ctx.width), int(block->height()) + 1), QImage::Format_RGB32);
    image.fill(Qt::white);
    {
        QPainter painter(&image);
        block->paint(painter, QPointF(0, 0), ctx.width);
    }
    int redPixels = 0;
    for (int y = 0; y < image.height(); ++y)
        for (int x = 0; x < image.width(); ++x)
            redPixels += QColor(image.pixel(x, y)) == QColor(Qt::red);
    QVERIFY(redPixels > 300);
}

// A picture carried in the document is decoded once, not again for every
// rendering of its block (a new width, an edit, zoom); a short name that
// looks like the app's own, written in the text, shows broken.
void TestRemoteImages::dataPicturesDecodeOnce()
{
    QImage red(30, 20, QImage::Format_RGB32);
    red.fill(Qt::red);
    QByteArray png;
    QBuffer buffer(&png);
    buffer.open(QIODevice::WriteOnly);
    QVERIFY(red.save(&buffer, "PNG"));
    const QString html =
        QStringLiteral("<p><img src=\"data:image/png;base64,%1\"> and <img src=\"data:image/png;base64,%1\"></p>")
            .arg(QString::fromLatin1(png.toBase64()));
    const auto redPixels = [](const RenderedBlock &block, qreal width) {
        QImage image(QSize(int(width), int(block.height()) + 1), QImage::Format_RGB32);
        image.fill(Qt::white);
        {
            QPainter painter(&image);
            block.paint(painter, QPointF(0, 0), width);
        }
        int count = 0;
        for (int y = 0; y < image.height(); ++y)
            for (int x = 0; x < image.width(); ++x)
                count += QColor(image.pixel(x, y)) == QColor(Qt::red);
        return count;
    };
    const int before = RenderedBlock::dataPictureDecodes();
    for (const qreal width : {400.0, 300.0, 400.0, 20.0}) {
        const auto block = renderHtml(html, context(false, width));
        QCOMPARE(redPixels(*block, width), width >= 60 ? 2 * 30 * 20 : 2 * 20 * 13);
    }
    QCOMPARE(RenderedBlock::dataPictureDecodes() - before, 1);

    const auto forged = renderHtml(QStringLiteral("<p><img src=\"vn-data:0\"> <img src=\"%1\"></p>")
                                       .arg(QStringLiteral("data:image/png;base64,") + QString::fromLatin1(png.toBase64())),
                                   context(false));
    QCOMPARE(redPixels(*forged, 400), 30 * 20);
}

// A tiny font size in raw HTML made Qt try every fallback font for seconds.
void TestRemoteImages::tinyFontSizesAreClamped()
{
    ThreadCpuTimer timer; // (Seconds of work, not of waiting.)
    const auto block = renderHtml(QStringLiteral("<p><span style=\"font-size:0.1pt\">t</span></p>"), context(false));
    QVERIFY(block->height() > 0);
    QVERIFY2(timer.elapsed() < 2000, qPrintable(QString::number(timer.elapsed())));
}

void TestRemoteImages::printingUsesDownloadedPictures()
{
    // A picture of a document the user agreed to, already downloaded for the
    // Visual view, prints; one not downloaded yet is downloaded for printing
    // (and waited for); without the user's agreement nothing is.
    const QUrl url = m_stub->url(QStringLiteral("/ok.png"));
    QVERIFY(RemoteImages::instance().request(url) != RemoteImages::State::Missing);
    QTRY_COMPARE(RemoteImages::instance().state(url), RemoteImages::State::Loaded);
    const qsizetype requests = m_stub->requests.size();
    const QSizeF letter(468, 648);
    const auto firstKind = [&](print::MarkdownSource &source) {
        source.paginate(letter);
        const auto placed = source.pageContents(0);
        return placed.isEmpty() ? md::RowKind::Gap : placed.constFirst().kind;
    };
    const auto options = [](bool agreed) {
        print::MarkdownSource::Options options;
        options.remoteImages = agreed;
        return options;
    };
    const auto markdown = [](const QUrl &address) { return QStringLiteral("![pic](%1)\n").arg(address.toString()); };
    {
        print::MarkdownSource source(markdown(url), options(true));
        QCOMPARE(firstKind(source), md::RowKind::Picture);
        QVERIFY(!source.isPending());
    }
    // Without the user's agreement it stays missing, and one not downloaded
    // yet is not fetched.
    {
        print::MarkdownSource source(markdown(url), options(false));
        QVERIFY(firstKind(source) != md::RowKind::Picture);
    }
    const QUrl other = m_stub->url(QStringLiteral("/wide.png"));
    {
        print::MarkdownSource source(markdown(other), options(false));
        QVERIFY(firstKind(source) != md::RowKind::Picture);
        QVERIFY(!source.isPending());
        QTest::qWait(200);
        QCOMPARE(m_stub->requests.size(), requests);
        QCOMPARE(RemoteImages::instance().state(other), RemoteImages::State::Missing);
    }
    // With it, printing downloads it: missing and pending until it is in.
    print::MarkdownSource source(markdown(other), options(true));
    QVERIFY(firstKind(source) != md::RowKind::Picture);
    QVERIFY(source.isPending());
    QCOMPARE(source.downloading(), QList<QUrl>({other}));
    QTRY_COMPARE(RemoteImages::instance().state(other), RemoteImages::State::Loaded);
    QCOMPARE(m_stub->requests.size(), requests + 1);
    source.picturesArrived();
    QCOMPARE(firstKind(source), md::RowKind::Picture);
    QVERIFY(!source.isPending());
    QVERIFY(source.downloading().isEmpty());
}

QTEST_MAIN(TestRemoteImages)
#include "test_remote_images.moc"
