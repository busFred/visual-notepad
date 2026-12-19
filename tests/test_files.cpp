// File handling: encodings, line endings, language override, tab management
// and drag and drop.
#include "DocumentTab.h"
#include "Encodings.h"
#include "MainWindow.h"
#include "SaveGate.h"
#include "Settings.h"
#include "TextFile.h"
#include "Theme.h"
#include "editor/TextView.h"

#include <QDir>
#include <QElapsedTimer>
#include <QDragEnterEvent>
#include <QDropEvent>
#include <QMimeData>
#include <QSet>
#include <QTemporaryDir>
#include <QSignalSpy>
#include <QStringEncoder>
#include <QScopeGuard>
#include <QTest>
#include <QTextBlock>
#include <QTextCursor>
#include <QTextLayout>
#include <QTextDocument>
#include <QUrl>

#include <algorithm>
#include <memory>

#ifdef Q_OS_WIN
#include <chrono>
#include <thread>
#ifndef NOMINMAX
#define NOMINMAX
#endif
// Leaves out rpcndr.h, whose `small` macro breaks code below.
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#endif

using vn::DocumentTab;
using vn::TextFile;
namespace enc = vn::encoding;

class TestFiles : public QObject
{
    Q_OBJECT

private Q_SLOTS:
    void initTestCase();
    void cleanup();
    void backgroundBytes_data();
    void backgroundBytes();
    void backgroundErrors();
    void saveThresholdAndLoad();
    void saveDuringReload();
    void queuedSaveWritesTheTextAsRequested();
#ifdef Q_OS_UNIX
    void linkSwappedInIsNeverTakenUpQuietly_data();
    void linkSwappedInIsNeverTakenUpQuietly();
#endif
    void undoPastASaveMadeWhileTypingStaysModified();
    void incompleteReadsAreRefused_data();
    void incompleteReadsAreRefused();
    void backupOverAnUnreadFileAsksBeforeSaving();
    void overlappingSaves();
    void saveAsDuringSave();
    void opensEncodings_data();
    void opensEncodings();
    void setEncodingWritesUtf16();
    void unrepresentableCharacterRefusesSave();
    void reopenWithEncoding();
    void guessesBig5_data();
    void guessesBig5();
    void legacySettingIsUsed();
    void multiByteRoundTrips_data();
    void multiByteRoundTrips();
    void curatedEncodingsRoundTrip();
    void menuListsEveryCodecOnce();
    void lineEndingChangeIsSaved();
    void languageOverride();
    void newFileLanguageSetting();
    void largeFileIsNotHighlighted();
    void visualOnlyFileIsHighlightedWhenSourceIsShown();
    void highlightedLateEqualsHighlightedAtLoad();
    void sourceViewsAlwaysHighlight();
    void closeScopes();
    void dropOpensFiles();
#ifdef Q_OS_WIN
    void saveWaitsForAFileInUse_data();
    void saveWaitsForAFileInUse();
    void saveOverAFileHeldForGoodFails_data();
    void saveOverAFileHeldForGoodFails();
#endif

private:
    QString write(const QString &name, const QByteArray &content);
    static QByteArray read(const QString &path);
    static void append(DocumentTab &tab, const QString &text);

    QTemporaryDir m_dir;
};

void TestFiles::initTestCase()
{
    QVERIFY(m_dir.isValid());
    vn::theme::apply(*qApp);
}

QString TestFiles::write(const QString &name, const QByteArray &content)
{
    const QString path = m_dir.filePath(name);
    QFile file(path);
    if (!file.open(QIODevice::WriteOnly) || file.write(content) != content.size())
        return {};
    return path;
}

QByteArray TestFiles::read(const QString &path)
{
    QFile file(path);
    return file.open(QIODevice::ReadOnly) ? file.readAll() : QByteArray();
}

void TestFiles::append(DocumentTab &tab, const QString &text)
{
    QTextCursor cursor(tab.document());
    cursor.movePosition(QTextCursor::End);
    cursor.insertText(text);
}

void TestFiles::cleanup()
{
    TextFile::setSaveThresholdForTests(0);
}

void TestFiles::backgroundBytes_data()
{
    QTest::addColumn<QString>("codec");
    QTest::addColumn<bool>("crlf");
    for (const QString &name : {enc::utf8, enc::utf8Bom, enc::utf16LE, enc::utf16BE, QStringLiteral("windows-1252")}) {
        QTest::newRow(qPrintable(name + u"-lf")) << name << false;
        QTest::newRow(qPrintable(name + u"-crlf")) << name << true;
    }
}

void TestFiles::backgroundBytes()
{
    TextFile::setSaveThresholdForTests(testSaveThreshold);
    QFETCH(QString, codec);
    QFETCH(bool, crlf);
    const auto file = TextFile::create();
    const QString path = write(QStringLiteral("bytes.txt"), "old");
    const QString line = QStringLiteral("café\u00a0") + QString(122, u'a') + u'\n';
    file->loadBackup(path, line.repeated(testSaveThreshold / line.size() + 1), codec,
                     crlf ? TextFile::LineEnding::CRLF : TextFile::LineEnding::LF);
    QVERIFY2(file->save(path), qPrintable(file->errorString()));
    const QByteArray expected = read(path);
    const QByteArray hash = file->diskBaseline().hash;
    // Force the worker to produce the bytes itself.
    QVERIFY(QFile::remove(path));
    file->document()->setModified(true);
    QVERIFY(file->saveInBackground());
    QTRY_VERIFY(!file->isSaving());
    QVERIFY2(!file->isModified(), qPrintable(file->errorString()));
    QCOMPARE(read(path), expected);
    QCOMPARE(file->diskBaseline().hash, hash);
    QCOMPARE(file->diskBaseline().size, expected.size());
}

void TestFiles::backgroundErrors()
{
    TextFile::setSaveThresholdForTests(testSaveThreshold);
    const auto file = TextFile::create();
    const QString path = write(QStringLiteral("error.txt"), "old");
    file->loadBackup(path, QString(testSaveThreshold, u'a') + QStringLiteral("中文"),
                     QStringLiteral("windows-1252"), TextFile::LineEnding::LF);
    QVERIFY(!file->save(path));
    const QString reason = file->errorString();
    QVERIFY(!reason.isEmpty());
    QSignalSpy failed(file.get(), &TextFile::saveFailed);
    QVERIFY(file->saveInBackground());
    file->waitForSave();
    QCOMPARE(failed.size(), 1);
    QCOMPARE(file->errorString(), reason);
    QVERIFY(!file->hasSaveConflict());
    QVERIFY(file->isModified());
    QCOMPARE(read(path), QByteArray("old"));

#ifdef Q_OS_UNIX
    file->setEncoding(enc::utf8);
    const QString target = write(QStringLiteral("target.txt"), "foreign");
    SaveGate gate;
    QVERIFY(file->saveInBackground());
    QVERIFY(gate.entered());
    QVERIFY(QFile::remove(path));
    QVERIFY(QFile::link(target, path));
    gate.release();
    file->waitForSave();
    QCOMPARE(failed.size(), 2);
    QVERIFY(file->hasSaveConflict());
    const QString conflict = file->errorString();
    QVERIFY(conflict.contains(target));
    QVERIFY(!file->save(path));
    QCOMPARE(file->errorString(), conflict);
    QVERIFY(file->isModified());
    QCOMPARE(read(target), QByteArray("foreign"));
#endif
}

void TestFiles::saveThresholdAndLoad()
{
    // Exercise the production cutoff without the override used by the races.
    QCOMPARE(TextFile::largeSaveChars, 8 * 1024 * 1024);
    const QByteArray below = (QByteArray(127, 's') + '\n').repeated(TextFile::largeSaveChars / 128).chopped(1);
    const QString path = write(QStringLiteral("threshold.txt"), below);
    const auto file = TextFile::create();
    file->loadAsync(path);
    QVERIFY(file->isLoading());
    QVERIFY(!file->saveInBackground());
    QVERIFY(!file->save(path));
    const auto other = TextFile::create();
    QVERIFY(!other->save(path));
    QTRY_VERIFY(!file->isLoading());
    QCOMPARE(file->text().size(), TextFile::largeSaveChars - 1);
    QVERIFY(!file->saveInBackground());
    QVERIFY(file->save(path));
    QVERIFY(!file->isSaving());
    QCOMPARE(read(path), below);

    // One above the cutoff in memory, still one below it on disk.
    QTextCursor(file->document()).insertText(QStringLiteral("xx"));
    SaveGate gate;
    QVERIFY(file->saveInBackground());
    QVERIFY(gate.entered());
    gate.release();
    file->waitForSave();
    QCOMPARE(read(path), file->text().toUtf8());

    // Undo the growth. Only the previous disk size now qualifies.
    file->document()->undo();
    QCOMPARE(file->text().size(), below.size());
    QVERIFY(file->saveInBackground());
    QVERIFY(file->waitForSave());
    QCOMPARE(read(path), below);
    QVERIFY(!file->saveInBackground());
}

void TestFiles::saveDuringReload()
{
    TextFile::setSaveThresholdForTests(testSaveThreshold);
    const QString path = write(QStringLiteral("reload.txt"), QByteArray(testSaveThreshold, 'a'));
    const auto file = TextFile::create();
    QVERIFY(file->load(path));
    // checkDisk starts a reload. Its completion is queued, even if its
    // worker has already finished when the save begins.
    const QByteArray external(testSaveThreshold + 1, 'b');
    QCOMPARE(write(QStringLiteral("reload.txt"), external), path);
    file->checkDisk();
    QTextCursor(file->document()).insertText(QStringLiteral("mine"));
    SaveGate gate;
    QVERIFY(file->saveInBackground());
    QVERIFY(gate.entered());
    QCoreApplication::processEvents();
    QVERIFY(file->text().startsWith(QStringLiteral("mine")));
    gate.release();
    QTRY_VERIFY(!file->isSaving());
    QVERIFY(file->hasSaveConflict());
    QVERIFY(file->isModified());
    QCOMPARE(read(path), external);
}

void TestFiles::queuedSaveWritesTheTextAsRequested()
{
    TextFile::setSaveThresholdForTests(testSaveThreshold);
    const QString path = write(QStringLiteral("queued.txt"), QByteArray(testSaveThreshold, 'a'));
    const auto file = TextFile::create();
    QVERIFY(file->load(path));
    QTextCursor(file->document()).insertText(QStringLiteral("one "));
    SaveGate gate;
    QVERIFY(file->saveInBackground());
    QVERIFY(gate.entered());
    // Save again while the first write runs, then keep typing.
    QTextCursor(file->document()).insertText(QStringLiteral("two "));
    const QByteArray asked = file->text().toUtf8();
    QVERIFY(file->saveInBackground());
    QTextCursor(file->document()).insertText(QStringLiteral("three "));
    gate.release();
    QTRY_VERIFY(!file->isSaving());
    // The file holds what Save was pressed on; the rest is still unsaved.
    QCOMPARE(read(path), asked);
    QVERIFY(file->isModified());
    QVERIFY(file->save(path));
    QCOMPARE(read(path), file->text().toUtf8());
    QVERIFY(!file->isModified());
}

#ifdef Q_OS_UNIX
void TestFiles::linkSwappedInIsNeverTakenUpQuietly_data()
{
    QTest::addColumn<int>("size");
    QTest::addColumn<bool>("sameBytes");
    QTest::addColumn<bool>("edited");
    for (const int size : {64, int(testSaveThreshold + 64)}) {
        for (const bool same : {true, false}) {
            for (const bool edited : {true, false}) {
                QTest::addRow("%d bytes, %s, %s", size, same ? "same bytes" : "other bytes", edited ? "edited" : "clean")
                    << size << same << edited;
            }
        }
    }
}

void TestFiles::linkSwappedInIsNeverTakenUpQuietly()
{
    QFETCH(int, size);
    QFETCH(bool, sameBytes);
    QFETCH(bool, edited);
    TextFile::setSaveThresholdForTests(testSaveThreshold);
    const QByteArray original(size, 'a');
    const QByteArray foreign = sameBytes ? original : QByteArray(size, 'v');
    const QString path = write(QStringLiteral("swapped.txt"), original);
    const QString target = write(QStringLiteral("swap-target.txt"), foreign);
    const auto file = TextFile::create();
    QVERIFY(file->load(path));
    if (edited)
        QTextCursor(file->document()).insertText(QStringLiteral("mine"));

    QTest::qWait(20);
    QVERIFY(QFile::remove(path));
    QVERIFY(QFile::link(target, path));
    file->checkDisk();
    QTest::qWait(300);
    // Not reloaded from the link's file, and flagged.
    QVERIFY(file->text().endsWith(QString::fromLatin1(original)));
    QVERIFY(file->isChangedOnDisk());
    if (!edited)
        QTextCursor(file->document()).insertText(QStringLiteral("mine"));
    // The save asks; the file linked to is not written.
    QVERIFY(!file->save(path));
    QVERIFY(file->hasSaveConflict());
    QVERIFY(file->errorString().contains(target));
    QCOMPARE(read(target), foreign);
    QVERIFY(QFile::remove(path));
}
#endif

void TestFiles::undoPastASaveMadeWhileTypingStaysModified()
{
    TextFile::setSaveThresholdForTests(testSaveThreshold);
    const QByteArray original(testSaveThreshold, 'a');
    const QString path = write(QStringLiteral("undo-clean.txt"), original);
    const auto file = TextFile::create();
    QVERIFY(file->load(path));
    QTextCursor(file->document()).insertText(QStringLiteral("one "));
    SaveGate gate;
    QVERIFY(file->saveInBackground());
    QVERIFY(gate.entered());
    QTextCursor(file->document()).insertText(QStringLiteral("two "));
    gate.release();
    QTRY_VERIFY(!file->isSaving());
    QCOMPARE(read(path), QByteArray("one ") + original);
    QVERIFY(file->isModified());
    // Back to the text as opened: not what is on disk any more.
    file->document()->undo();
    file->document()->undo();
    QCOMPARE(file->text().toUtf8(), original);
    QVERIFY(file->isModified());
}

void TestFiles::incompleteReadsAreRefused_data()
{
    QTest::addColumn<int>("size");
    QTest::newRow("read at once") << 4096;
    QTest::newRow("read in the background") << int(testSaveThreshold + 4096);
}

void TestFiles::incompleteReadsAreRefused()
{
    QFETCH(int, size);
    TextFile::setSaveThresholdForTests(testSaveThreshold);
    const struct Restore
    {
        ~Restore() { TextFile::setReadFaultForTests(false); }
    } restore;
    const QByteArray original(size, 'a');
    const QString path = write(QStringLiteral("fault.txt"), original);

    // A file that cannot be read to its end does not open as a shorter one.
    TextFile::setReadFaultForTests(true);
    const auto broken = TextFile::create();
    QVERIFY(!broken->load(path));
    QVERIFY(!broken->errorString().isEmpty());
    TextFile::setReadFaultForTests(false);

    const auto file = TextFile::create();
    QVERIFY(file->load(path));
    // Changed on disk, but the reload cannot read it: the text stays.
    const QByteArray external(size + 7, 'b');
    QTest::qWait(20);
    write(QStringLiteral("fault.txt"), external);
    TextFile::setReadFaultForTests(true);
    file->checkDisk();
    QTest::qWait(300);
    QCOMPARE(file->text().toUtf8(), original);
    // Nor is it written over: what is there could not be compared.
    QTextCursor(file->document()).insertText(QStringLiteral("mine"));
    QVERIFY(!file->save(path));
    QCOMPARE(read(path), external);
    QVERIFY(file->isModified());

    // Readable again, the change on disk is still seen as one.
    TextFile::setReadFaultForTests(false);
    QVERIFY(!file->save(path));
    QVERIFY(file->hasSaveConflict());
    QCOMPARE(read(path), external);
}

void TestFiles::backupOverAnUnreadFileAsksBeforeSaving()
{
    const struct Restore
    {
        ~Restore() { TextFile::setReadFaultForTests(false); }
    } restore;
    const QString path = write(QStringLiteral("unread.txt"), "on disk");
    const auto file = TextFile::create();
    TextFile::setReadFaultForTests(true);
    file->loadBackup(path, QStringLiteral("restored"), enc::utf8, TextFile::LineEnding::LF);
    TextFile::setReadFaultForTests(false);
    write(QStringLiteral("unread.txt"), "changed since, by someone else");
    QVERIFY(!file->save(path));
    QVERIFY(file->hasSaveConflict());
    QCOMPARE(read(path), QByteArray("changed since, by someone else"));
    // Asked, and told to: written.
    QVERIFY(file->save(path, true));
    QCOMPARE(read(path), QByteArray("restored"));
}

void TestFiles::overlappingSaves()
{
    TextFile::setSaveThresholdForTests(testSaveThreshold);
    const QString path = write(QStringLiteral("owner.txt"), QByteArray(testSaveThreshold, 'a'));
    const auto owner = TextFile::create();
    const auto other = TextFile::create();
    QVERIFY(owner->load(path));
    QVERIFY(other->load(path));
    QTextCursor(owner->document()).insertText(QStringLiteral("owner"));
    SaveGate gate;
    QVERIFY(owner->saveInBackground());
    QVERIFY(gate.entered());
    QVERIFY(!other->saveInBackground());
    QVERIFY(!other->save(path));
    gate.release();
    QVERIFY(owner->save(path));
    QVERIFY(!owner->isSaving());
    QCOMPARE(gate.calls(), 1);

    // Process the first writer's queued completion with the next one held.
    // A stale signal must not join or finish this new worker.
    SaveGate second;
    QVERIFY(owner->saveInBackground());
    QVERIFY(second.entered());
    QCoreApplication::processEvents();
    QVERIFY(owner->isSaving());
    second.release();
    QTRY_VERIFY(!owner->isSaving());
    QCOMPARE(read(path), owner->text().toUtf8());
}

void TestFiles::saveAsDuringSave()
{
    TextFile::setSaveThresholdForTests(testSaveThreshold);
    const QString path = write(QStringLiteral("original.txt"), QByteArray(testSaveThreshold, 'a'));
    const QString moved = m_dir.filePath(QStringLiteral("moved.txt"));
    const auto file = TextFile::create();
    QVERIFY(file->load(path));
    QTextCursor(file->document()).insertText(QStringLiteral("first"));
    const QByteArray first = file->text().toUtf8();
    SaveGate gate;
    QVERIFY(file->saveInBackground());
    QVERIFY(gate.entered());
    QTextCursor(file->document()).insertText(QStringLiteral("second"));
    gate.release();
    QVERIFY(file->save(moved));
    QVERIFY(!file->isSaving());
    QCOMPARE(file->path(), moved);
    QCOMPARE(read(path), first);
    QCOMPARE(read(moved), file->text().toUtf8());
    QCOMPARE(TextFile::find(moved).get(), file.get());
    QVERIFY(!TextFile::find(path));
    QVERIFY(!file->isModified());
}

void TestFiles::opensEncodings_data()
{
    QTest::addColumn<QByteArray>("bytes");
    QTest::addColumn<QString>("encoding");
    QTest::addColumn<QString>("text");
    QTest::addColumn<QByteArray>("appended");

    const QString cafe = QStringLiteral("café\n");
    QTest::newRow("utf8") << QByteArray("caf\xc3\xa9\n") << enc::utf8 << cafe << QByteArray("\xc3\xa9");
    QTest::newRow("utf8bom") << QByteArray("\xEF\xBB\xBF" "caf\xc3\xa9\n") << enc::utf8Bom << cafe
                             << QByteArray("\xc3\xa9");
    QTest::newRow("utf16le") << QByteArray("\xFF\xFE" "c\0a\0f\0\xe9\0\n\0", 12) << enc::utf16LE << cafe
                             << QByteArray("\xe9\0", 2);
    QTest::newRow("utf16be") << QByteArray("\xFE\xFF" "\0c\0a\0f\0\xe9\0\n", 12) << enc::utf16BE << cafe
                             << QByteArray("\0\xe9", 2);
    QTest::newRow("latin1") << QByteArray("caf\xe9\n") << enc::legacy() << cafe << QByteArray("\xe9");
}

void TestFiles::opensEncodings()
{
    QFETCH(QByteArray, bytes);
    QFETCH(QString, encoding);
    QFETCH(QString, text);
    QFETCH(QByteArray, appended);

    const QString path = write(QStringLiteral("enc.txt"), bytes);
    DocumentTab tab;
    QVERIFY2(tab.load(path), qPrintable(tab.errorString()));
    QCOMPARE(tab.encoding(), encoding);
    QCOMPARE(tab.text(), text);
    QVERIFY(!tab.isModified());

    // An edit re-encodes in the same encoding, BOM included.
    append(tab, QStringLiteral("é"));
    QVERIFY2(tab.save(path), qPrintable(tab.errorString()));
    QCOMPARE(read(path), bytes + appended);
}

void TestFiles::setEncodingWritesUtf16()
{
    const QString path = write(QStringLiteral("to16.txt"), "ab");
    DocumentTab tab;
    QVERIFY(tab.load(path));
    QCOMPARE(tab.encoding(), enc::utf8);
    tab.setEncoding(enc::utf16LE);
    QVERIFY(tab.isModified());
    QVERIFY(tab.save(path));
    QCOMPARE(read(path), QByteArray("\xFF\xFE" "a\0b\0", 6));
}

void TestFiles::unrepresentableCharacterRefusesSave()
{
    const QString path = write(QStringLiteral("latin.txt"), "caf\xe9");
    DocumentTab tab;
    QVERIFY(tab.load(path));
    QCOMPARE(tab.encoding(), enc::legacy());
    append(tab, QStringLiteral("中")); // Not in any Western code page.
    QVERIFY(!tab.save(path));
    QVERIFY(!tab.errorString().isEmpty());
    QCOMPARE(read(path), QByteArray("caf\xe9"));
    QVERIFY(tab.isModified());
}

void TestFiles::reopenWithEncoding()
{
    const QString path = write(QStringLiteral("reopen.txt"), "caf\xc3\xa9");
    DocumentTab tab;
    QVERIFY(tab.load(path));
    QCOMPARE(tab.text(), QStringLiteral("café"));
    QVERIFY(tab.reopenWithEncoding(enc::legacy()));
    QCOMPARE(tab.text(), QStringLiteral("cafÃ©"));
    QCOMPARE(tab.encoding(), enc::legacy());

    // Unsaved changes block it.
    append(tab, QStringLiteral("x"));
    QVERIFY(!tab.reopenWithEncoding(enc::utf8));
    QVERIFY(!tab.errorString().isEmpty());

    DocumentTab untitled;
    QVERIFY(!untitled.reopenWithEncoding(enc::utf8));
}

static QByteArray encoded(const char *codec, const QString &text)
{
    QStringEncoder encoder(codec);
    return encoder(text);
}

void TestFiles::guessesBig5_data()
{
    QTest::addColumn<bool>("guess");
    QTest::newRow("guess on") << true;
    QTest::newRow("guess off") << false;
}

void TestFiles::guessesBig5()
{
    QFETCH(bool, guess);
    vn::Settings &settings = vn::Settings::instance();
    settings.setValue(vn::key::guessEncoding, guess);
    const QString sentence = QStringLiteral("今天天氣很好，我們一起去公園散步，然後在咖啡店喝茶聊天。\n");
    QString text;
    for (int i = 0; i < 6; ++i)
        text += sentence;
    const QByteArray bytes = encoded("Big5", text);
    QCOMPARE(encoded("Big5", QStringLiteral("中文")), QByteArray("\xA4\xA4\xA4\xE5"));
    const QString path = write(QStringLiteral("big5.txt"), bytes);

    DocumentTab tab;
    QVERIFY(tab.load(path));
    if (guess) {
#ifdef VN_HAVE_ICU
        QCOMPARE(tab.encoding(), QStringLiteral("Big5"));
        QCOMPARE(tab.text(), text);
        QVERIFY(tab.save(path));
        QCOMPARE(read(path), bytes);
#else
        QSKIP("Built without ICU: no guessing");
#endif
    } else {
        QCOMPARE(tab.encoding(), enc::legacy());
        QVERIFY(tab.text() != text);
    }
    settings.reset(vn::key::guessEncoding);
}

void TestFiles::legacySettingIsUsed()
{
    vn::Settings &settings = vn::Settings::instance();
    settings.setValue(vn::key::guessEncoding, false);
    settings.setValue(vn::key::legacyEncoding, QStringLiteral("windows-1251"));
    const QString text = QStringLiteral("Привет, мир\n");
    const QString path = write(QStringLiteral("cyr.txt"), encoded("windows-1251", text));
    const QString nul = write(QStringLiteral("with-nul.txt"), QByteArray("a\0\xff", 3));

    DocumentTab tab;
    QVERIFY(tab.load(path));
    QCOMPARE(tab.encoding(), QStringLiteral("windows-1251"));
    QCOMPARE(tab.text(), text);
    // Files with NUL bytes that are not UTF-16 use it as well.
    DocumentTab binary;
    QVERIFY(binary.load(nul));
    QCOMPARE(binary.encoding(), QStringLiteral("windows-1251"));

    settings.reset(vn::key::legacyEncoding);
    QVERIFY(enc::isValid(enc::legacy()));
    settings.reset(vn::key::guessEncoding);
}

void TestFiles::multiByteRoundTrips_data()
{
    QTest::addColumn<QString>("codec");
    QTest::addColumn<QString>("text");
    QTest::newRow("GB18030") << QStringLiteral("GB18030") << QStringLiteral("简体中文测试\n");
    QTest::newRow("Shift_JIS") << QStringLiteral("Shift_JIS") << QStringLiteral("日本語のテスト\n");
    QTest::newRow("EUC-KR") << QStringLiteral("EUC-KR") << QStringLiteral("한국어 시험\n");
    QTest::newRow("ISO-2022-JP") << QStringLiteral("ISO-2022-JP") << QStringLiteral("日本語\n");
}

void TestFiles::multiByteRoundTrips()
{
    QFETCH(QString, codec);
    QFETCH(QString, text);
    const QByteArray bytes = encoded(codec.toLatin1().constData(), text);
    QVERIFY(!bytes.isEmpty());
    const QString path = write(QStringLiteral("mb.txt"), bytes);

    // Decoded under the chosen encoding, whatever opening guessed.
    DocumentTab tab;
    QVERIFY(tab.load(path));
    QVERIFY2(tab.reopenWithEncoding(codec), qPrintable(tab.errorString()));
    QCOMPARE(tab.encoding(), codec);
    QCOMPARE(tab.text(), text);
    // Saving writes the identical bytes.
    tab.document()->setModified(true);
    QVERIFY(tab.save(path));
    QCOMPARE(read(path), bytes);
}

void TestFiles::curatedEncodingsRoundTrip()
{
    int count = 0;
    for (const auto &group : enc::curatedGroups()) {
        for (const enc::Entry &entry : group) {
            const auto bytes = enc::encode(QStringLiteral("abc"), entry.name);
            QVERIFY2(bytes.has_value(), qPrintable(entry.name));
            QCOMPARE(enc::decode(*bytes, entry.name), QStringLiteral("abc"));

            const QString path = write(QStringLiteral("abc.txt"), *bytes);
            DocumentTab tab;
            QVERIFY2(tab.load(path), qPrintable(entry.name));
            QVERIFY2(tab.reopenWithEncoding(entry.name), qPrintable(entry.name));
            QCOMPARE(tab.text(), QStringLiteral("abc"));
            QVERIFY(tab.save(path));
            QCOMPARE(read(path), *bytes);
            ++count;
        }
    }
    QVERIFY(count >= 20);
}

void TestFiles::menuListsEveryCodecOnce()
{
    QSet<QString> seen;
    const auto add = [&](const enc::Entry &e) {
        QVERIFY2(!seen.contains(e.name.toLower()), qPrintable(e.name));
        QVERIFY2(enc::isValid(e.name), qPrintable(e.name));
        seen.insert(e.name.toLower());
    };
    for (const auto &group : enc::curatedGroups())
        std::for_each(group.begin(), group.end(), add);
    const auto others = enc::otherEntries();
    std::for_each(others.begin(), others.end(), add);
    QVERIFY(seen.contains(QStringLiteral("utf-8 bom")));
    QVERIFY(seen.contains(QStringLiteral("big5")));
    QVERIFY(!others.isEmpty());
    for (qsizetype i = 1; i < others.size(); ++i)
        QVERIFY(others[i - 1].name.compare(others[i].name, Qt::CaseInsensitive) <= 0);
    QCOMPARE(enc::canonical(QStringLiteral("utf8bom")), enc::utf8Bom);
    QCOMPARE(enc::canonical(QStringLiteral("BIG5")), QStringLiteral("Big5"));
    QVERIFY(enc::canonical(QStringLiteral("no-such-codec")).isEmpty());
}

void TestFiles::lineEndingChangeIsSaved()
{
    const QString path = write(QStringLiteral("eol.txt"), "a\nb\n");
    DocumentTab tab;
    QVERIFY(tab.load(path));
    QCOMPARE(tab.lineEnding(), DocumentTab::LineEnding::LF);
    QSignalSpy spy(&tab, &DocumentTab::formatChanged);
    tab.setLineEnding(DocumentTab::LineEnding::CRLF);
    QCOMPARE(spy.count(), 1);
    QVERIFY(tab.isModified());
    QVERIFY(tab.save(path));
    QCOMPARE(read(path), QByteArray("a\r\nb\r\n"));
}

void TestFiles::languageOverride()
{
    const QString path = write(QStringLiteral("readme.md"), "# Title\n");
    DocumentTab tab;
    QVERIFY(tab.load(path));
    QVERIFY(tab.isMarkdown());

    tab.setLanguage(QStringLiteral("Python"));
    QCOMPARE(tab.languageName(), QStringLiteral("Python"));
    QCOMPARE(tab.definitionName(), QStringLiteral("Python"));
    QVERIFY(!tab.isMarkdown());

    tab.setLanguage(QString());
    QVERIFY(tab.definitionName().isEmpty());
    QVERIFY(!tab.isMarkdown());

    // Saving under a new name goes back to choosing by file name.
    QVERIFY(tab.save(m_dir.filePath(QStringLiteral("script.py"))));
    QCOMPARE(tab.definitionName(), QStringLiteral("Python"));
}

// "Open new files as": plain text by default, Markdown when chosen; files
// with a name still go by their name.
void TestFiles::newFileLanguageSetting()
{
    vn::Settings::instance().reset(vn::key::newFileLanguage);
    QCOMPARE(vn::Settings::instance().text(vn::key::newFileLanguage), QStringLiteral("plaintext"));
    {
        vn::MainWindow window;
        window.newFile();
        DocumentTab *tab = window.currentTab();
        QVERIFY(tab);
        QVERIFY(!tab->isMarkdown());
        QVERIFY(tab->definitionName().isEmpty());
        QCOMPARE(tab->languageName(), QStringLiteral("Plain Text"));
        QVERIFY(!tab->visualView());
    }

    vn::Settings::instance().setValue(vn::key::newFileLanguage, QStringLiteral("markdown"));
    {
        vn::MainWindow window;
        window.newFile();
        DocumentTab *tab = window.currentTab();
        QVERIFY(tab);
        QVERIFY(tab->isMarkdown());
        QCOMPARE(tab->definitionName(), QStringLiteral("Markdown"));
    }
    // Only untitled files follow the setting.
    const QString path = write(QStringLiteral("notes.txt"), "plain\n");
    DocumentTab loaded;
    QVERIFY(loaded.load(path));
    QVERIFY(!loaded.isMarkdown());

    vn::Settings::instance().reset(vn::key::newFileLanguage);
    DocumentTab untitled;
    QVERIFY(!untitled.isMarkdown());
}

// Highlighting a huge file would block the window on load; it keeps its
// language (Markdown editing, the visual view) without the colours.
void TestFiles::largeFileIsNotHighlighted()
{
    const QString small = write(QStringLiteral("small.md"), "# Title\n\ntext\n");
    const QString large = write(QStringLiteral("large.md"), QByteArray("- item\n").repeated(120'000));
    DocumentTab tab;
    QVERIFY(tab.load(small));
    QVERIFY(tab.file()->isHighlighted());
    QVERIFY(tab.load(large));
    QVERIFY(!tab.file()->isHighlighted());
    QVERIFY(tab.isMarkdown());
    QCOMPARE(tab.document()->blockCount(), 120'001);
    // Decided again on each load.
    QVERIFY(tab.load(small));
    QVERIFY(tab.file()->isHighlighted());
    QCOMPARE(tab.text(), QStringLiteral("# Title\n\ntext\n"));
}

namespace {

// Every block's formats, as the source view draws them.
QList<QList<QTextLayout::FormatRange>> formatsOf(QTextDocument *doc)
{
    QList<QList<QTextLayout::FormatRange>> all;
    for (QTextBlock block = doc->begin(); block.isValid(); block = block.next())
        all.append(block.layout()->formats());
    return all;
}

bool anyFormats(QTextDocument *doc)
{
    const auto all = formatsOf(doc);
    return std::any_of(all.cbegin(), all.cend(), [](const auto &formats) { return !formats.isEmpty(); });
}

const char markdownSample[] = "# Title\n\nSome *emphasis*, **strong** and `code`, a [link](https://example.com).\n\n"
                              "```python\nprint('hi')  # comment\n```\n\n- item\n- item 2\n\n> quote\n";

} // namespace

// A file shown only by the visual view is not highlighted when it opens (it
// takes a quarter of the time to open one); showing the source highlights
// all of it, without counting as a text change, and keeps it afterwards.
void TestFiles::visualOnlyFileIsHighlightedWhenSourceIsShown()
{
    vn::Settings::instance().setValue(vn::key::defaultMode, QStringLiteral("visual"));
    const auto restore = qScopeGuard([] { vn::Settings::instance().reset(vn::key::defaultMode); });
    const QString path = write(QStringLiteral("visualonly.md"), markdownSample);

    DocumentTab tab;
    QCOMPARE(tab.viewMode(), DocumentTab::ViewMode::Visual);
    QVERIFY(tab.load(path));
    tab.resize(800, 500);
    tab.show();
    QVERIFY(QTest::qWaitForWindowExposed(&tab));
    QVERIFY(tab.file()->isHighlighted());   // small enough ...
    QVERIFY(!tab.file()->isHighlighting()); // ... but nothing shows the colours
    QVERIFY(!anyFormats(tab.document()));
    const quint64 serial = tab.file()->changeSerial();

    tab.setViewMode(DocumentTab::ViewMode::Source);
    QVERIFY(tab.file()->isHighlighting());
    QVERIFY(anyFormats(tab.document()));
    QCOMPARE(tab.file()->changeSerial(), serial);
    QVERIFY(!tab.isModified());
    // The view paints them.
    QApplication::processEvents();
    QVERIFY(!tab.grab().isNull());

    // Back and forth: still highlighted, and typing keeps the source coloured.
    const auto colours = formatsOf(tab.document());
    tab.setViewMode(DocumentTab::ViewMode::Visual);
    QCOMPARE(formatsOf(tab.document()), colours);
    tab.setViewMode(DocumentTab::ViewMode::SourceVisual);
    QCOMPARE(formatsOf(tab.document()), colours);
    QTextCursor end(tab.document());
    end.movePosition(QTextCursor::End);
    end.insertText(QStringLiteral("\n## Added *later*\n"));
    const QTextBlock added = tab.document()->lastBlock().previous();
    QCOMPARE(added.text(), QStringLiteral("## Added *later*"));
    QVERIFY(!added.layout()->formats().isEmpty());

    // A file too large to highlight stays plain in every mode.
    const QString large = write(QStringLiteral("visualonly-large.md"), QByteArray("- item\n").repeated(120'000));
    DocumentTab big;
    QVERIFY(big.load(large));
    big.setViewMode(DocumentTab::ViewMode::Source);
    QVERIFY(!big.file()->isHighlighted());
    QVERIFY(!big.file()->isHighlighting());
}

// What is highlighted late is highlighted exactly like what is highlighted
// while loading: every block has the same formats.
void TestFiles::highlightedLateEqualsHighlightedAtLoad()
{
    QByteArray text;
    for (int i = 0; i < 50; ++i)
        text += QByteArray(markdownSample) + "\n| a | b |\n|---|---|\n| " + QByteArray::number(i)
                + " | `x` |\n\n<div>\nhtml\n</div>\n\n";
    const QString path = write(QStringLiteral("late.md"), text);
    const auto restore = qScopeGuard([] { vn::Settings::instance().reset(vn::key::defaultMode); });

    vn::Settings::instance().setValue(vn::key::defaultMode, QStringLiteral("source"));
    DocumentTab atLoad;
    QVERIFY(atLoad.load(path));
    QVERIFY(atLoad.file()->isHighlighting());
    const auto expected = formatsOf(atLoad.document());
    QVERIFY(anyFormats(atLoad.document()));

    vn::Settings::instance().setValue(vn::key::defaultMode, QStringLiteral("visual"));
    DocumentTab late;
    QVERIFY(late.load(path));
    QVERIFY(!late.file()->isHighlighting());
    late.setViewMode(DocumentTab::ViewMode::SourceVisual);
    QVERIFY(late.file()->isHighlighting());
    QCOMPARE(late.document()->blockCount(), atLoad.document()->blockCount());
    const auto got = formatsOf(late.document());
    QCOMPARE(got.size(), expected.size());
    for (int i = 0; i < got.size(); ++i)
        QVERIFY2(got[i] == expected[i], qPrintable(QStringLiteral("block %1").arg(i)));
    // The attach also queues a rehighlight; running it changes nothing.
    QTest::qWait(50);
    QCOMPARE(formatsOf(late.document()), expected);
}

// A file whose source is on screen is coloured from the start: a source or
// split default, a file that is not Markdown (it has no visual view) and a
// second view of a file whose first one is visual.
void TestFiles::sourceViewsAlwaysHighlight()
{
    const auto restore = qScopeGuard([] { vn::Settings::instance().reset(vn::key::defaultMode); });
    vn::Settings::instance().setValue(vn::key::defaultMode, QStringLiteral("visual"));

    DocumentTab python;
    QVERIFY(python.load(write(QStringLiteral("always.py"), "def f(x):\n    return x + 1  # comment\n")));
    QVERIFY(python.file()->isHighlighting());
    QVERIFY(anyFormats(python.document()));

    const QString md = write(QStringLiteral("always.md"), markdownSample);
    DocumentTab first;
    QVERIFY(first.load(md));
    QVERIFY(!first.file()->isHighlighting());
    std::unique_ptr<DocumentTab> second(first.openAnotherView(nullptr));
    QVERIFY(!first.file()->isHighlighting());
    second->setViewMode(DocumentTab::ViewMode::Source);
    QVERIFY(first.file()->isHighlighting());
    QVERIFY(anyFormats(first.document()));

    // A visual-only file given a code language shows as source, coloured.
    DocumentTab other;
    QVERIFY(other.load(md));
    QVERIFY(!other.file()->isHighlighting());
    other.setLanguage(QStringLiteral("Python"));
    QVERIFY(other.file()->isHighlighting());
    QVERIFY(anyFormats(other.document()));

    vn::Settings::instance().setValue(vn::key::defaultMode, QStringLiteral("split"));
    DocumentTab split;
    QVERIFY(split.load(md));
    QVERIFY(split.file()->isHighlighting());
    QVERIFY(anyFormats(split.document()));
}

void TestFiles::closeScopes()
{
    vn::MainWindow window;
    for (int i = 0; i < 4; ++i)
        window.newFile();
    QCOMPARE(window.tabCount(), 4);

    // Untitled, unmodified tabs close without prompting.
    QVERIFY(window.closeTabs(3, vn::MainWindow::CloseScope::Right));
    QCOMPARE(window.tabCount(), 4);
    QVERIFY(window.closeTabs(2, vn::MainWindow::CloseScope::Right));
    QCOMPARE(window.tabCount(), 3);
    QVERIFY(window.closeTabs(1, vn::MainWindow::CloseScope::Others));
    QCOMPARE(window.tabCount(), 1);
    QVERIFY(window.closeTabs(0, vn::MainWindow::CloseScope::Saved));
    QCOMPARE(window.tabCount(), 0);

    window.newFile();
    window.newFile();
    QVERIFY(window.closeTabs(0, vn::MainWindow::CloseScope::All));
    QCOMPARE(window.tabCount(), 0);
}

void TestFiles::dropOpensFiles()
{
    const QString a = write(QStringLiteral("drop-a.txt"), "a");
    const QString b = write(QStringLiteral("drop-b.txt"), "b");
    vn::MainWindow window;
    window.show();
    QVERIFY(QTest::qWaitForWindowExposed(&window));

    QMimeData mime;
    mime.setUrls({QUrl::fromLocalFile(a), QUrl::fromLocalFile(b)});
    const QPointF pos(100, 100);
    QDragEnterEvent enter(pos, Qt::CopyAction, &mime, Qt::LeftButton, Qt::NoModifier);
    QCoreApplication::sendEvent(&window, &enter);
    QVERIFY(enter.isAccepted());

    QDropEvent drop(pos, Qt::CopyAction, &mime, Qt::LeftButton, Qt::NoModifier);
    QCoreApplication::sendEvent(&window, &drop);
    QCOMPARE(window.tabCount(), 2);

    QMimeData text;
    text.setText(QStringLiteral("hello"));
    QDragEnterEvent reject(pos, Qt::CopyAction, &text, Qt::LeftButton, Qt::NoModifier);
    reject.setAccepted(false);
    QCoreApplication::sendEvent(&window, &reject);
    QVERIFY(!reject.isAccepted());
}

// Keep tests away from the user's settings file.
static void useTestSettings()
{
    static QTemporaryDir dir;
    vn::Settings::instance().useFile(dir.filePath(QStringLiteral("settings.ini")));
}
Q_COREAPP_STARTUP_FUNCTION(useTestSettings)

#ifdef Q_OS_WIN
namespace {

// Opens `path` as another program would, for reading, with `share`.
HANDLE holdOpen(const QString &path, DWORD share)
{
    return CreateFileW(reinterpret_cast<const wchar_t *>(QDir::toNativeSeparators(path).utf16()), GENERIC_READ,
                       share, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
}

void addSharingRows()
{
    QTest::addColumn<uint>("share");
    // Either way the file cannot be replaced while open: ERROR_ACCESS_DENIED.
    // A scanner's way, letting others rename or delete the file:
    QTest::newRow("delete shared") << uint(FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE);
    // Most programs' way (QFile's too):
    QTest::newRow("delete not shared") << uint(FILE_SHARE_READ | FILE_SHARE_WRITE);
}

} // namespace

void TestFiles::saveWaitsForAFileInUse_data()
{
    addSharingRows();
}

// Another program holding the file open for a moment (a scan of the file
// just written) makes replacing it fail on Windows: the save waits it out.
void TestFiles::saveWaitsForAFileInUse()
{
    QFETCH(uint, share);
    const QString name = QStringLiteral("held-%1.txt").arg(QTest::currentDataTag()).replace(u' ', u'-');
    const QString path = write(name, "old\n");
    DocumentTab tab;
    QVERIFY(tab.load(path));
    append(tab, QStringLiteral("new\n"));

    const HANDLE held = holdOpen(path, share);
    QVERIFY(held != INVALID_HANDLE_VALUE);
    std::thread release([held] {
        std::this_thread::sleep_for(std::chrono::milliseconds(150));
        CloseHandle(held);
    });
    const bool saved = tab.save(path);
    release.join();
    QVERIFY2(saved, qPrintable(tab.errorString()));
    QCOMPARE(read(path), QByteArray("old\nnew\n"));
    QVERIFY(!tab.isModified());
    // No temporary file left behind by the failed tries.
    QCOMPARE(QDir(m_dir.path()).entryList({name + u'*'}, QDir::Files | QDir::Hidden), QStringList{name});
}

void TestFiles::saveOverAFileHeldForGoodFails_data()
{
    addSharingRows();
}

// A file that stays in use is not waited for long: the save fails, says why,
// and leaves the file as it was.
void TestFiles::saveOverAFileHeldForGoodFails()
{
    QFETCH(uint, share);
    const QString name = QStringLiteral("locked-%1.txt").arg(QTest::currentDataTag()).replace(u' ', u'-');
    const QString path = write(name, "old\n");
    DocumentTab tab;
    QVERIFY(tab.load(path));
    append(tab, QStringLiteral("new\n"));

    const HANDLE held = holdOpen(path, share);
    QVERIFY(held != INVALID_HANDLE_VALUE);
    const auto close = qScopeGuard([held] { CloseHandle(held); });
    // On the clock, generously: what is timed is waiting (a save that tried
    // again and again would sleep between tries), which processor time
    // does not count.
    QElapsedTimer timer;
    timer.start();
    QVERIFY(!tab.save(path));
    QVERIFY2(timer.elapsed() < 5000, qPrintable(QString::number(timer.elapsed())));
    QVERIFY2(tab.errorString().contains(QStringLiteral("Another program")), qPrintable(tab.errorString()));
    QVERIFY(tab.isModified());
    QCOMPARE(read(path), QByteArray("old\n"));
    QCOMPARE(QDir(m_dir.path()).entryList({name + u'*'}, QDir::Files | QDir::Hidden), QStringList{name});
}
#endif

QTEST_MAIN(TestFiles)
#include "test_files.moc"
