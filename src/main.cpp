#include "DesktopSettings.h"
#include "ExternalFiles.h"
#include "InstanceChannel.h"
#include "MainWindow.h"
#include "Session.h"
#include "TextFile.h"
#include "Theme.h"
#include "TouchContextMenu.h"
#include "markdown/BlockRenderer.h"
#include "markdown/MathRenderer.h"

#include <QApplication>
#include <QDir>
#include <QIcon>
#include <QImageReader>
#include <QProcess>
#include <QCommandLineParser>

#include <cstring>

#ifdef Q_OS_WIN
#include <cstdio>
#include <cstring>
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#endif

int main(int argc, char *argv[])
{
#ifdef Q_OS_WIN
    // DLLs loaded from now on (Qt's plugins and what they need, anything a
    // file dialog or the shell pulls in) come from the app's folder,
    // System32 and AddDllDirectory folders only: never from the current
    // folder (a document's, when the app was opened from one) or PATH. Qt
    // loads plugins by full path with plain LoadLibrary, which follows these
    // defaults; deployed plugins' own dependencies sit beside the exe.
    SetDefaultDllDirectories(LOAD_LIBRARY_SEARCH_DEFAULT_DIRS);
    SetDllDirectoryW(L"");
#endif
    // Keep Qt's usual per-picture memory ceiling in both the app and the worker.
    constexpr int pictureLimitMiB = 256;
    QImageReader::setAllocationLimit(pictureLimitMiB);
    // Started by the app itself to draw formulas (see MathRenderer.h): no
    // window, no session, no settings.
    if (argc == 2 && std::strcmp(argv[1], "--math-worker") == 0)
        vn::math::runWorker(argc, argv);
#ifdef Q_OS_LINUX
    // Our Qt is not the system's, so it has no desktop integration by
    // default. Use the desktop's file dialogs through the XDG portal, and
    // find the OS cursor theme (the bundled libxcb-cursor only searches its
    // build prefix).
    if (qEnvironmentVariableIsEmpty("QT_QPA_PLATFORMTHEME"))
        qputenv("QT_QPA_PLATFORMTHEME", "xdgdesktopportal");
    if (qEnvironmentVariableIsEmpty("XCURSOR_PATH"))
        qputenv("XCURSOR_PATH", "~/.local/share/icons:~/.icons:/usr/local/share/icons:/usr/share/icons:/usr/share/pixmaps");
    if (qEnvironmentVariableIsEmpty("XCURSOR_SIZE")) {
        // Else libxcb-cursor guesses Xft.dpi * 16 / 72 (21 px at 96 dpi), so
        // the cursor would change size when it enters our windows.
        if (const int size = vn::desktop::cursorSize())
            qputenv("XCURSOR_SIZE", QByteArray::number(size));
    }
    // Wayland stays the fallback, should XWayland not answer.
    const bool xwayland = qEnvironmentVariableIsEmpty("QT_QPA_PLATFORM") && vn::desktop::needsXWaylandTitleBar();
    if (xwayland)
        qputenv("QT_QPA_PLATFORM", "xcb;wayland");
#endif
    QApplication app(argc, argv);
#ifdef Q_OS_LINUX
    if (xwayland)
        qunsetenv("QT_QPA_PLATFORM"); // Not for the programs we start (a browser for a link).
#endif
#ifdef Q_OS_WIN
    // QCommandLineParser reports --version in a message box in a GUI program,
    // which blocks scripts and smoke tests. Answer (after the
    // platform plugin loaded, so that a smoke test covers it) on the parent's console.
    for (int i = 1; i < argc; ++i) {
        if (std::strcmp(argv[i], "--version") == 0 || std::strcmp(argv[i], "-v") == 0) {
            if (AttachConsole(ATTACH_PARENT_PROCESS))
                std::freopen("CONOUT$", "w", stdout);
            std::printf("visnotepad %s\n", VN_VERSION);
            std::fflush(stdout);
            return 0;
        }
    }
#endif
    QApplication::setApplicationName(QStringLiteral("visnotepad"));
    QApplication::setApplicationDisplayName(QStringLiteral("Visual Notepad"));
    QApplication::setWindowIcon(QIcon(QStringLiteral(":/vn/app/visnotepad.svg")));
    QApplication::setApplicationVersion(QStringLiteral(VN_VERSION));
    QApplication::setOrganizationName(QStringLiteral("visnotepad"));

    QCommandLineParser parser;
    parser.setApplicationDescription(QStringLiteral("Visual Notepad"));
    parser.addHelpOption();
    parser.addVersionOption();
    parser.addPositionalArgument(QStringLiteral("files"), QStringLiteral("Files to open."), QStringLiteral("[files...]"));
    // A new untitled window, not the last session: what a launch handed on
    // at quit asked for (see ExternalFiles::commandLines).
    QCommandLineOption newWindow(QStringLiteral("new-window"), QStringLiteral("Open a new window, without the last session."));
    newWindow.setFlags(QCommandLineOption::HiddenFromHelp);
    parser.addOption(newWindow);
    parser.process(app);

    // Resolve paths in the launching process, which may have a different
    // working directory from the one that will open them.
    QStringList files = parser.positionalArguments();
    for (QString &file : files)
        file = QDir::current().absoluteFilePath(file);
    vn::ExternalFiles externalFiles(app);
    vn::InstanceChannel instance;
    QObject::connect(&instance, &vn::InstanceChannel::requested, &externalFiles, &vn::ExternalFiles::request);
    // Only the process that owns the session's lock reads or writes the
    // session. A running copy that doesn't take the files (stuck, quitting,
    // a dialog open) still owns it: then run on our own, as opening the files
    // matters more than sharing one process, without a session at all, so as
    // not to overwrite that copy's or prune its backups. Unsaved work here is
    // then asked about on closing, as with recovery turned off.
    const vn::InstanceChannel::StartResult started = instance.start(files);
    if (started == vn::InstanceChannel::StartResult::Forwarded)
        return 0;
    const bool sessionOwned = started != vn::InstanceChannel::StartResult::Failed;
    if (!sessionOwned)
        vn::SessionManager::instance().setPersistent(false);

    vn::math::setWorkerProgram(QCoreApplication::applicationFilePath());
    vn::RenderedBlock::useMermaidRendererSetting();
    vn::theme::apply(app);
    vn::touch::installContextMenus(app);
    vn::TextFile::setHighlightInSlices(true);

    auto &session = vn::SessionManager::instance();
    session.start();
    if (files.isEmpty()) {
        // (Nothing to restore in a session not ours. A new window asked for:
        // unsaved work from the last session stays in its backups for the
        // next start, as when files are given.)
        if (sessionOwned && parser.isSet(newWindow))
            session.carryOverUnsaved();
        if (!sessionOwned || parser.isSet(newWindow) || !session.restore()) {
            auto *window = new vn::MainWindow;
            window->setAttribute(Qt::WA_DeleteOnClose);
            window->newFile();
            window->show();
        }
    } else {
        // Only the given files open; unsaved work from the last session stays
        // in its backups for the next start without arguments.
        session.carryOverUnsaved();
        auto *window = new vn::MainWindow;
        window->setAttribute(Qt::WA_DeleteOnClose);
        for (const QString &file : files)
            window->openFile(file);
        window->show();
    }

    // (After a crash; what the session still needs of them stays.)
    session.removeLeftoverPacks();
    externalFiles.finishStartup();
    const int code = app.exec();
    // Requests handed over while a dialog asked, and then the app quit: they
    // were taken (their launches were told so), so new launches make them,
    // once this one has let go of the channel and the session. The first
    // takes them over; the others hand theirs to it.
    // (Not when a signal ended the app: a shutdown or logout is no time to
    // start it again. One from a session manager's request may still try,
    // which the ending session then refuses or ends.)
    const QList<QStringList> waiting = externalFiles.takeWaiting();
    if (!waiting.isEmpty() && !vn::SessionManager::instance().endedBySystem()) {
        instance.release();
        for (const QStringList &arguments : vn::ExternalFiles::commandLines(waiting)) {
            if (!QProcess::startDetached(QCoreApplication::applicationFilePath(), arguments))
                qWarning("Could not start Visual Notepad again for files handed over while quitting: %s",
                         qPrintable(arguments.join(u' ')));
        }
    }
    return code;
}
