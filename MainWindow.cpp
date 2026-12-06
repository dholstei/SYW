/**
 * @file MainWindow.cpp
 * @brief Implementation of the Qt front end. See MainWindow.h for the hook table.
 */
#include "MainWindow.h"

#include "diff_match_patch.h"

#include <QAction>
#include <QApplication>
#include <QCloseEvent>
#include <QCheckBox>
#include <QComboBox>
#include <QDialog>
#include <QDialogButtonBox>
#include <QDateTime>
#include <QDesktopServices>
#include <QRegularExpression>
#include <QSaveFile>
#include <QScopedValueRollback>
#include <QStandardPaths>
#include <QUrl>
#include <QDir>
#include <QFileDialog>
#include <QFileInfo>
#include <QFormLayout>
#include <QInputDialog>
#include <QLineEdit>
#include <QLabel>
#include <QMenuBar>
#include <QMessageBox>
#include <QSettings>
#include <QVBoxLayout>
#include <QHash>
#include <QSet>
#include <QStatusBar>
#include <QTextBrowser>
#include <QTextDocument>
#include <QTreeWidget>
#include <QTreeWidgetItemIterator>

namespace {
/// Kind of a tree item, stored in `Qt::UserRole + 1`.
enum ItemKind { KindBranch = 0, KindCommit = 1, KindFile = 2 };

/// Extra per-item data on file items (`Qt::UserRole + n`).
enum FileData { RoleHash = Qt::UserRole + 2, RolePath = Qt::UserRole + 3, RoleStatus = Qt::UserRole + 4 };

/// Is this file item a Markdown file that exists in its commit (status not `D`)?
bool IsViewableMarkdown(const QTreeWidgetItem* item)
{
    if (item->data(0, Qt::UserRole + 1).toInt() != KindFile) return false;
    const QString path = item->data(0, RolePath).toString();
    const QString status = item->data(0, RoleStatus).toString();
    return path.endsWith(".md", Qt::CaseInsensitive) && !status.startsWith('D');
}

/**
 * @brief Split text into diff tokens.
 *
 * - SYW::Word: a run of letters/digits/underscore, a run of white space, or one other character.
 * - SYW::Line: text up to and including each newline.
 * - SYW::Paragraph: lines up to and including the blank line(s) that end them.
 *
 * Concatenating the tokens always gives back the input exactly.
 */
QStringList Tokenize(const QString& text, SYW::diffLevel level)
{
    QStringList tok;
    const int n = int(text.size());
    int i = 0;

    if (level == SYW::Word) {
        while (i < n) {
            int j = i + 1;
            const QChar c = text[i];
            if (c.isLetterOrNumber() || c == '_') {
                while (j < n && (text[j].isLetterOrNumber() || text[j] == '_')) ++j;
            } else if (c.isSpace()) {
                while (j < n && text[j].isSpace()) ++j;
            }
            tok << text.mid(i, j - i);
            i = j;
        }
        return tok;
    }

    // Line and Paragraph: first cut into lines (keeping the '\n').
    QStringList lines;
    while (i < n) {
        int j = text.indexOf('\n', i);
        j = (j < 0) ? n : j + 1;
        lines << text.mid(i, j - i);
        i = j;
    }
    if (level == SYW::Line) return lines;

    // Paragraph: a blank line closes the paragraph; consecutive blank lines belong to it.
    QString cur;
    bool sawBlank = false;
    for (const QString& ln : lines) {
        const bool blank = ln.trimmed().isEmpty();
        if (sawBlank && !blank) { tok << cur; cur.clear(); sawBlank = false; }
        cur += ln;
        if (blank) sawBlank = true;
    }
    if (!cur.isEmpty()) tok << cur;
    return tok;
}

/**
 * @brief Diff two texts with diff_match_patch at the given granularity and render HTML.
 *
 * Each distinct token is mapped to one QChar (1, 2, 3...), so diff_main() compares tokens, not characters.
 * This is the same trick diff_match_patch uses internally for its line mode, repeated here because
 * its `diff_charsToLines()` is private. The result is cleaned with diff_cleanupSemantic() while still
 * encoded, then decoded token by token.
 *
 * Qt rich text has no `<ins>/<del>`, so changes are `<span>`s with a background colour (plus underline /
 * line-through so they do not rely on colour alone). The whole thing is inside `<pre style="white-space:
 * pre-wrap">` so line breaks and indentation of the Markdown source survive.
 *
 * @returns `true` on success; on failure `html` holds the reason.
 */
bool DiffToHtml(const std::string& oldText, const std::string& newText, SYW::diffLevel level, std::string& html)
{
    const QStringList tokOld = Tokenize(QString::fromUtf8(oldText.c_str(), int(oldText.size())), level);
    const QStringList tokNew = Tokenize(QString::fromUtf8(newText.c_str(), int(newText.size())), level);

    QHash<QString, int> code;       // token -> 1..N
    QStringList table;              // code - 1 -> token
    const int kMaxTokens = 0xD7FF;  // stay below the UTF-16 surrogate range

    auto encode = [&](const QStringList& tokens, QString& out) -> bool {
        out.reserve(int(tokens.size()));
        for (const QString& t : tokens) {
            int k = code.value(t, 0);
            if (k == 0) {
                if (table.size() >= kMaxTokens) return false;
                table << t;
                k = int(table.size());
                code.insert(t, k);
            }
            out += QChar(ushort(k));
        }
        return true;
    };

    QString encOld, encNew;
    if (!encode(tokOld, encOld) || !encode(tokNew, encNew)) {
        html = "Too many distinct tokens for the selected diff level; try Line or Paragraph.";
        return false;
    }

    diff_match_patch dmp;
    dmp.Diff_Timeout = 0;           // exact result; token strings are short
    QList<Diff> diffs = dmp.diff_main(encOld, encNew, false);
    dmp.diff_cleanupSemantic(diffs);

    QString out = "<pre style=\"white-space: pre-wrap; font-family: monospace;\">";
    for (const Diff& d : diffs) {
        QString text;
        for (const QChar ch : d.text) {
            const int k = ch.unicode();
            if (k < 1 || k > table.size()) {
                html = "Internal error: unknown token code in diff result.";
                return false;
            }
            text += table[k - 1];
        }
        const QString esc = text.toHtmlEscaped();
        switch (d.operation) {
        case INSERT:
            out += "<span style=\"background-color:#b7f0b1; text-decoration: underline;\">" + esc + "</span>";
            break;
        case DELETE:
            out += "<span style=\"background-color:#ffb3b3; text-decoration: line-through;\">" + esc + "</span>";
            break;
        default:
            out += esc;
            break;
        }
    }
    out += "</pre>";
    html = out.toStdString();
    return true;
}
}

/**
 * @details Creates the (initially disabled) branch/commit/file tree, builds the menu, wires the SYW hooks and
 * connects three signals:
 *  - QProcess::finished -> warn if the editor crashed or returned non-zero, then SYW::Exit(),
 *  - QFileSystemWatcher::fileChanged -> restart the debounce timer,
 *  - debounce timeout -> SYW::Save().
 *
 * LibreOffice saves by writing a temporary file and renaming it, which drops the path from the watcher;
 * that is why SYW::OnSaved re-arms it (see watchFile()).
 */
MainWindow::MainWindow(SYW& s, QWidget* parent)
    : QMainWindow(parent), syw(s)
{
    setWindowTitle("SYW");
    resize(900, 600);

    tree = new QTreeWidget(this);
    tree->setColumnCount(3);
    tree->setHeaderLabels({"Branch / Commit / File", "Date", "Author"});
    tree->setUniformRowHeights(true);
    tree->setSelectionMode(QAbstractItemView::ExtendedSelection);   // Ctrl/Shift: pick two snapshots later
    new QTreeWidgetItem(tree, QStringList("Open a document or an online repository to begin."));
    tree->setEnabled(false);              // active only while an editor is running
    setCentralWidget(tree);

#ifdef Q_OS_IOS
    menuBar()->setNativeMenuBar(false);   // draw File/View inside the window
#endif
    buildMenu();
    wireSyw();

#if QT_CONFIG(process)
    // Editor closed -> final save and quit.
    connect(&editorProc, QOverload<int, QProcess::ExitStatus>::of(&QProcess::finished),
            this, [this](int code, QProcess::ExitStatus status) {
                tree->setEnabled(false);
                pushAct->setEnabled(false);
                if (status != QProcess::NormalExit || code != 0) {
                    syw.SetErr(WARN, "The editor exited abnormally", "%s, exit code %d",
                               status == QProcess::CrashExit ? "crashed" : "exited", code);
                    MSG_ERR(syw.err);
                }
                syw.Exit();
            });
#endif

#ifdef Q_OS_IOS
    // Safari is set once to download into this folder (downloadSetup()); it must exist for the Files app to
    // offer it. QStandardPaths::DownloadLocation is <sandbox>/Documents/Downloads on iPadOS.
    downloads = QStandardPaths::writableLocation(QStandardPaths::DownloadLocation);
    if (downloads.isEmpty() || !QDir().mkpath(downloads)) {
        syw.SetErr(ERR, "Cannot create SYW's Downloads folder", "%s", qPrintable(downloads));
        MSG_ERR(syw.err);
    }
    // SYW is suspended while Safari is in front, so the watcher missed any export: look again on return.
    connect(qApp, &QGuiApplication::applicationStateChanged, this, [this](Qt::ApplicationState state) {
        if (state == Qt::ApplicationActive && exportLock) debounce.start();
    });
    exportHint.setSingleShot(true);
    exportHint.setInterval(5 * 60 * 1000);
    connect(&exportHint, &QTimer::timeout, this, [this]() {
        if (exportLock && !imported)
            statusBar()->showMessage("No Markdown export has reached On My iPad > SYW > Downloads yet. "
                                     "Check Settings > Apps > Safari > Downloads.");
    });
#endif

    // Saves from LibreOffice are write-to-temp + rename, so the watcher loses the
    // path after each change; debounce, then Save() (whose OnSaved re-adds the path).
    debounce.setSingleShot(true);
    debounce.setInterval(500);
    connect(&watcher, &QFileSystemWatcher::fileChanged, this, [this]() { debounce.start(); });
    connect(&watcher, &QFileSystemWatcher::directoryChanged, this, [this]() { debounce.start(); });
    connect(&debounce, &QTimer::timeout, this, [this]() {
        if (exportLock) importExports();
        else if (syw.CurrentFile[0] && !syw.online) syw.Save();
    });
}

/**
 * @details **File > Open...** (standard Open shortcut) calls SYW::Open(); **File > Configure...** calls configure();
 * **File > Push** (disabled until a document is open) calls push(); **File > Quit** closes the window.
 * **View > Document** (disabled until a single Markdown file is selected, see updateViewActions()) calls
 * viewDocument(); **View > Diff** (disabled until two are selected) calls viewDiff(). Double-clicking a Markdown file in the tree does the same.
 * Disabled menu entries are explicitly painted grey (palette, Disabled group) so they read as unavailable
 * on every platform style.
 */
void MainWindow::buildMenu()
{
    QMenu* file = menuBar()->addMenu("&File");

#if QT_CONFIG(process)                    // a desktop editor is a separate program
    QAction* open = file->addAction("&Open...");
    open->setShortcut(QKeySequence::Open);
    connect(open, &QAction::triggered, this, [this]() { syw.Open(); });
#endif

    QAction* openOnline = file->addAction("Open Online &Document");
    connect(openOnline, &QAction::triggered, this, [this]() {
        const QString repo = pickRepository();
        if (!repo.isEmpty()) syw.Open(repo.toStdString(), true);
    });

    QAction* configureAct = file->addAction("&Configure...");
    connect(configureAct, &QAction::triggered, this, [this]() { configure(); });

    pushAct = file->addAction("&Push");
    pushAct->setEnabled(false);          // enabled once a document is open
    connect(pushAct, &QAction::triggered, this, [this]() { push(); });

    file->addSeparator();

    QAction* quit = file->addAction("&Quit");
    quit->setShortcut(QKeySequence::Quit);
    connect(quit, &QAction::triggered, this, &QWidget::close);
#ifdef Q_OS_IOS
    pushAct->setVisible(false);          // sharing is by zipped repository for now
    quit->setVisible(false);             // iPadOS apps do not quit themselves
#endif

    QMenu* view = menuBar()->addMenu("&View");

    viewDocumentAct = view->addAction("&Document");
    viewDocumentAct->setEnabled(false);
    connect(viewDocumentAct, &QAction::triggered, this, [this]() { viewDocument(); });

    viewDiffAct = view->addAction("D&iff");
    viewDiffAct->setEnabled(false);
    connect(viewDiffAct, &QAction::triggered, this, [this]() { viewDiff(); });

    // Disabled entries must look greyed out whatever the platform style does by default.
    auto greyDisabled = [](QMenu* menu) {
        QPalette p = menu->palette();
        const QColor grey(128, 128, 128);
        p.setColor(QPalette::Disabled, QPalette::WindowText, grey);
        p.setColor(QPalette::Disabled, QPalette::Text, grey);
        p.setColor(QPalette::Disabled, QPalette::ButtonText, grey);
        menu->setPalette(p);
    };
    greyDisabled(file);
    greyDisabled(view);

    connect(tree, &QTreeWidget::itemSelectionChanged, this, [this]() { updateViewActions(); });
    connect(tree, &QTreeWidget::itemDoubleClicked, this, [this]() {
        if (viewDocumentAct->isEnabled()) viewDocument();
    });
}

/**
 * @details Hooks that report failure (Shell, LaunchEditor) pass the exit code or PID back to SYW and put the
 * description in `Error` (via SYW::SetErr), so the error contract holds across the GUI boundary.
 * Command lines are split with QProcess::splitCommand(), so templates must quote paths containing spaces.
 * Git itself is not run as a process (SYW uses libgit2); Shell only runs the Markdown conversion.
 */
void MainWindow::wireSyw()
{
    syw.GetFileName = [this]() {
        if (syw.online) return pickRepository().toStdString();
        return QFileDialog::getOpenFileName(this, "Open document", QString(),
                                            "Word documents (*.docx);;All files (*)")
            .toStdString();
    };

    syw.AbsPath = [](const std::string& file) {
        return QFileInfo(QString::fromUtf8(file.c_str())).absoluteFilePath().toStdString();
    };

    syw.CdToFile = [](const std::string& file) {
        const QFileInfo selected(QString::fromStdString(file));
        return QDir::setCurrent(selected.absolutePath());
    };
    syw.CdToRepo = [](const std::string& path) {
        return QDir::setCurrent(QString::fromStdString(path));
    };

    // libgit2 reports the repository root with symbolic links resolved; compare like with like.
    syw.CanonicalPath = [](const std::string& path) {
        const QFileInfo fi(QString::fromUtf8(path.c_str()));
        if (fi.exists()) return fi.canonicalFilePath().toStdString();
        const QString dir = QFileInfo(fi.absolutePath()).canonicalFilePath();     // file not created yet
        if (dir.isEmpty()) return std::string();
        return QDir(dir).filePath(fi.fileName()).toStdString();
    };

    syw.BasePath = [](const std::string& file) {
        QFileInfo fi(QString::fromUtf8(file.c_str()));
        return fi.absoluteDir().filePath(fi.completeBaseName()).toStdString();
    };

    syw.GetCommitMessage = [this]() {
        bool ok = false;
        QString msg = QInputDialog::getMultiLineText(
            this, "Commit revision", "What changed, and why?",
            QDateTime::currentDateTime().toString("'Revision' yyyy-MM-dd hh:mm"), &ok);
        if (!ok) return std::string();          // cancelled: skip the commit
        return msg.trimmed().toStdString();
    };

    // HTTPS sign-in for Push(): libgit2 cannot use git's credential helpers. Kept for the session by SYW.
    syw.GetCredentials = [this](const std::string& url, std::string& user, std::string& secret) {
        bool ok = false;
        const QString where = QString::fromUtf8(url.c_str());
        const QString name = QInputDialog::getText(this, "Git sign-in", "User name for " + where,
                                                   QLineEdit::Normal, QString::fromUtf8(user.c_str()), &ok).trimmed();
        if (!ok || name.isEmpty()) return false;
        const QString token = QInputDialog::getText(this, "Git sign-in",
                                                    "Password or access token for " + name + " at " + where,
                                                    QLineEdit::Password, QString(), &ok);
        if (!ok || token.isEmpty()) return false;
        user = name.toUtf8().constData();
        secret = token.toUtf8().constData();
        return true;
    };

#if QT_CONFIG(process)
    syw.Shell = [](const std::string& command, std::string& output) -> int {
        QStringList args = QProcess::splitCommand(QString::fromStdString(command));
        if (args.isEmpty()) { output = "Empty command"; return -1; }

        QString program = args.takeFirst();
        QProcess p;
        p.setProcessChannelMode(QProcess::MergedChannels);   // stdout + stderr
        p.start(program, args);                              // runs in the current directory
        if (!p.waitForStarted(5000)) {
            output = (program + ": " + p.errorString()).toStdString();
            return -1;
        }
        if (!p.waitForFinished(120000)) {      // pandoc on a large DOCX can take a while
            p.kill();
            output = (program + ": timed out").toStdString();
            return -1;
        }
        output = QString::fromUtf8(p.readAll()).toStdString();
        if (p.exitStatus() != QProcess::NormalExit) return -1;
        return p.exitCode();
    };

    syw.LaunchEditor = [this](const std::string& command) -> long {
        QStringList args = QProcess::splitCommand(QString::fromStdString(command));
        if (args.isEmpty()) {
            syw.SetErr(ERR, "Editor command is empty", nullptr);
            return 0;
        }
        QString program = args.takeFirst();
        editorProc.start(program, args);
        if (!editorProc.waitForStarted(5000)) {
            syw.SetErr(ERR, "Could not launch the editor", "%s: %s",
                       program.toUtf8().constData(),
                       editorProc.errorString().toUtf8().constData());
            return 0;
        }
        return static_cast<long>(editorProc.processId());
    };
#else
    syw.Shell = [](const std::string&, std::string& output) -> int {
        output = "This platform cannot run programs";
        return -1;
    };
    syw.LaunchEditor = [this](const std::string& command) -> long {
        syw.SetErr(ERR, "Desktop editors cannot run on this platform", "%s\nChoose an online editor in File > Configure.",
                   command.c_str());
        return 0;
    };
#endif

    syw.OpenBrowser = [this]() { return openBrowser(); };

    syw.DiffHtml = DiffToHtml;

#ifdef Q_OS_IOS
    // Only the sandbox's own folders are writable; keep .syw.xml in the app's data folder.
    syw.HomeDir = []() {
        const QString dir = QStandardPaths::writableLocation(QStandardPaths::AppDataLocation);
        if (dir.isEmpty() || !QDir().mkpath(dir)) return std::string();
        return dir.toStdString();
    };

    // No global git configuration on iPadOS: ask for the author once, SYW stores it in the repository.
    syw.GetIdentity = [this](std::string& name, std::string& email) {
        bool ok = false;
        const QString who = QInputDialog::getText(this, "Commit author",
                                                  "Your name, as it should appear on this repository's revisions",
                                                  QLineEdit::Normal, QString(), &ok).trimmed();
        if (!ok || who.isEmpty()) return false;
        const QString mail = QInputDialog::getText(this, "Commit author", "Your e-mail address",
                                                   QLineEdit::Normal, QString(), &ok).trimmed();
        if (!ok || mail.isEmpty()) return false;
        name = who.toUtf8().constData();
        email = mail.toUtf8().constData();
        return true;
    };
#else
    syw.HomeDir = []() { return QDir::homePath().toStdString(); };
#endif

    syw.OnStatus = [this](const std::string& text) {
        statusBar()->showMessage(QString::fromUtf8(text.c_str()), 10000);
    };

    syw.OnOpened = [this]() {
        tree->setEnabled(true);
        pushAct->setEnabled(true);
        statusBar()->showMessage(syw.online
            ? "Watching for " + QDir(downloads).filePath(QString::fromStdString(syw.exportName) + ".md")
            : "Editing " + QString::fromUtf8(syw.CurrentFile));
        watchFile();
        showTree();
    };

    syw.OnSaved = [this]() {
        watchFile();
        showTree();
    };

    syw.Quit = []() { QApplication::quit(); };
}

/// @details Adds SYW::CurrentFile to the watcher if it exists and is not already watched.
void MainWindow::watchFile()
{
    const QString path = QString::fromUtf8(syw.CurrentFile);
    if (syw.online || path.isEmpty() || watcher.files().contains(path)) return;
    if (QFileInfo::exists(path)) watcher.addPath(path);
}

QStringList MainWindow::markdownExports() const
{
    const QString name = QRegularExpression::escape(QString::fromStdString(syw.exportName));
    const QRegularExpression pattern("\\A" + name + "(?: \\([0-9]+\\))?\\.md\\z");
    const QDir dir(downloads);
    QStringList files;
    for (const QString& file : dir.entryList({"*.md"}, QDir::Files | QDir::NoSymLinks | QDir::Hidden,
                                             QDir::Time | QDir::Reversed)) {
        if (pattern.match(file).hasMatch()) files.append(dir.filePath(file));
    }
    return files;
}

bool MainWindow::openBrowser()
{
    const QString name = QString::fromStdString(syw.exportName);
    // A single portable basename. This also keeps cleanup and Git paths inside their directories.
    static const QRegularExpression invalid(R"re([<>:"/\\|?*\x00-\x1f])re");
    if (name.trimmed().isEmpty() || name == "." || name == ".." || invalid.match(name).hasMatch()) {
        syw.SetErr(ERR, "Expected an export basename in editor/name/@value", "%s", syw.exportName.c_str());
        return false;
    }
    const QString link = QString::fromStdString(syw.link);
    const QUrl url(link, QUrl::StrictMode);
    if (!url.isValid() || url.host().isEmpty() || (url.scheme() != "https" && url.scheme() != "http")) {
        syw.SetErr(ERR, "Expected a web document URL in editor/link", "%s", syw.link.c_str());
        return false;
    }
    QString program;                      // empty: the system browser
#if QT_CONFIG(process)
    QStringList args = QProcess::splitCommand(QString::fromStdString(syw.browser));
    if (!args.isEmpty()) {
        program = args.takeFirst();
        const int arg = args.indexOf("%s");
        if (arg < 0 || args.count("%s") != 1) {
            syw.SetErr(ERR, "Browser command needs one %s argument", "%s", syw.browser.c_str());
            return false;
        }
        args[arg] = link;
    }
#endif                                    // else: a browser command from a desktop's configuration is ignored

    downloads = QStandardPaths::writableLocation(QStandardPaths::DownloadLocation);
    const QDir dir(downloads);
    if (downloads.isEmpty() || !dir.exists() || QFileInfo(downloads) == QFileInfo(QString::fromStdString(syw.RepoRoot))) {
        syw.SetErr(ERR, "Downloads must exist and be separate from the repository root", "%s", qPrintable(downloads));
        return false;
    }
    auto lock = std::make_unique<QLockFile>(dir.filePath(".syw-" + name + ".lock"));
    lock->setStaleLockTime(0);
    if (!lock->tryLock()) {
        syw.SetErr(ERR, "Could not reserve the Downloads filename for this session", "%s", qPrintable(name));
        return false;
    }
    if (!watcher.addPath(downloads)) {
        syw.SetErr(ERR, "Cannot watch Downloads", "%s", qPrintable(downloads));
        return false;
    }
    for (const QString& file : markdownExports()) {
        QFile stale(file);
        if (!stale.remove()) {
            watcher.removePath(downloads);
            syw.SetErr(ERR, "Cannot clear previous export", "%s: %s", qPrintable(file), qPrintable(stale.errorString()));
            return false;
        }
    }
#ifdef Q_OS_IOS
    downloadSetup();
#endif
#if QT_CONFIG(process)
    const bool launched = program.isEmpty() ? QDesktopServices::openUrl(url)
                                            : QProcess::startDetached(program, args);
#else
    const bool launched = QDesktopServices::openUrl(url);
#endif
    if (!launched) {
        watcher.removePath(downloads);
        syw.SetErr(ERR, "Cannot open the browser", "%s", program.isEmpty() ? qPrintable(link) : qPrintable(program));
        return false;
    }
    exportLock = std::move(lock);
    imported = false;
#ifdef Q_OS_IOS
    exportHint.start();
#endif
    return true;
}

#ifdef Q_OS_IOS
/**
 * @details Shown before Safari opens, until the user ticks "Don't show this again" (QSettings key
 * `ipados/hideDownloadSetup`). SYW cannot read Safari's settings, so it cannot tell whether this was done.
 */
void MainWindow::downloadSetup()
{
    QSettings settings("dholstei", "SYW");
    if (settings.value("ipados/hideDownloadSetup", false).toBool()) return;

    const QString name = (QString::fromStdString(syw.exportName) + ".md").toHtmlEscaped();
    QMessageBox box(QMessageBox::Information, "Before the first export",
                    "<p>SYW records the Markdown file you download from the online editor, but it can only "
                    "see its own folder. Set Safari to save downloads there (once):</p>"
                    "<ol><li>Open the <b>Settings</b> app, then <b>Apps &gt; Safari &gt; Downloads</b> "
                    "(older iPadOS: <b>Safari &gt; Downloads</b>).</li>"
                    "<li>Choose <b>Other...</b></li>"
                    "<li>Pick <b>On My iPad &gt; SYW &gt; Downloads</b>.</li></ol>"
                    "<p>Then download the document as Markdown, named <b>" + name + "</b>. "
                    "This applies to all Safari downloads; change it back the same way.</p>"
                    "<p>Tip: put Safari and SYW side by side (Split View) to see each revision arrive.</p>",
                    QMessageBox::Ok, this);
    box.setTextFormat(Qt::RichText);
    QCheckBox* hide = new QCheckBox("Don't show this again", &box);
    box.setCheckBox(hide);
    box.exec();
    if (hide->isChecked()) {
        settings.setValue("ipados/hideDownloadSetup", true);
        settings.sync();
        if (settings.status() != QSettings::NoError) {
            syw.SetErr(WARN, "Cannot remember the setting", "QSettings status %d", int(settings.status()));
            MSG_ERR(syw.err);
        }
    }
}
#endif

/// @details See the declaration. On iPadOS only folders directly inside Documents are offered.
QString MainWindow::pickRepository()
{
#ifdef Q_OS_IOS
    const QString docs = QStandardPaths::writableLocation(QStandardPaths::DocumentsLocation);
    const QDir dir(docs);
    QStringList repos;
    for (const QString& entry : dir.entryList(QDir::Dirs | QDir::NoDotAndDotDot, QDir::Name)) {
        if (QFileInfo::exists(dir.filePath(entry) + "/.git")) repos.append(entry);
    }
    if (docs.isEmpty() || repos.isEmpty()) {
        syw.SetErr(WARN, "No document repository in SYW's folder",
                   "In the Files app, copy or unzip a repository into On My iPad > SYW.\n%s", qPrintable(docs));
        MSG_ERR(syw.err);
        return QString();
    }
    bool ok = false;
    const QString pick = QInputDialog::getItem(this, "Open online document", "Repository", repos, 0, false, &ok);
    if (!ok || pick.isEmpty()) return QString();
    return dir.filePath(pick);
#else
    return QFileDialog::getExistingDirectory(this, "Open online document repository");
#endif
}

/// @details See the declaration.
QTextBrowser* MainWindow::newViewer(const QString& title, int width, int height)
{
    QTextBrowser* viewer;
#ifdef Q_OS_IOS
    Q_UNUSED(width);
    Q_UNUSED(height);
    QDialog* box = new QDialog(this);
    box->setAttribute(Qt::WA_DeleteOnClose);
    box->setWindowTitle(title);
    QVBoxLayout* layout = new QVBoxLayout(box);
    QLabel* heading = new QLabel(title, box);       // no title bar shows it on iPadOS
    layout->addWidget(heading);
    viewer = new QTextBrowser(box);
    viewer->setOpenLinks(false);
    layout->addWidget(viewer);
    QDialogButtonBox* buttons = new QDialogButtonBox(QDialogButtonBox::Close, box);
    connect(buttons, &QDialogButtonBox::rejected, box, &QDialog::close);
    layout->addWidget(buttons);
    box->showMaximized();
#else
    viewer = new QTextBrowser(this);
    viewer->setWindowFlag(Qt::Window);
    viewer->setAttribute(Qt::WA_DeleteOnClose);
    viewer->setOpenLinks(false);
    viewer->setWindowTitle(title);
    viewer->resize(width, height);
    viewer->show();
#endif
    return viewer;
}

bool MainWindow::importExports()
{
    if (importing) return false;          // the revision prompt runs a nested Qt event loop
    QScopedValueRollback<bool> busy(importing, true);
    const QString target = QString::fromUtf8(syw.CurrentFile);
    for (;;) {
        if (pendingRevision) {
            syw.Save();
            if (syw.err) return false;
            pendingRevision = false;
        }
        const auto exports = markdownExports();
        if (exports.isEmpty()) return true;
        const QString path = exports.first();
        QFile source(path);
        QSaveFile destination(target);   // atomic replacement, including across file systems
        if (QFileInfo(target).isSymLink() || !source.open(QIODevice::ReadOnly)
            || !destination.open(QIODevice::WriteOnly)) {
            syw.SetErr(ERR, "Cannot import Markdown export", "%s -> %s", qPrintable(path), qPrintable(target));
            MSG_ERR(syw.err);
            return false;
        }
        char buffer[65536];
        qint64 size;
        while ((size = source.read(buffer, sizeof buffer)) > 0) {
            if (destination.write(buffer, size) != size) break;
        }
        source.close();
        if (size != 0 || !destination.commit()) {
            syw.SetErr(ERR, "Cannot replace repository Markdown", "%s -> %s", qPrintable(path), qPrintable(target));
            MSG_ERR(syw.err);
            return false;
        }
        if (!source.remove()) {
            syw.SetErr(ERR, "Cannot remove imported export", "%s: %s", qPrintable(path), qPrintable(source.errorString()));
            MSG_ERR(syw.err);
            return false;
        }
        // Release the download name before the modal commit prompt. Scan again afterwards.
        pendingRevision = true;
        imported = true;
#ifdef Q_OS_IOS
        exportHint.stop();
#endif
    }
}

/**
 * @details Remembers which items are expanded (by key), clears the tree and rebuilds it from SYW::Branches:
 * one top-level item per branch (the current one in bold), one child per commit (hash and subject; date and
 * author in the other columns) and one grandchild per file (`[M] resume.docx`). An empty branch list means
 * the repository has no commits yet. A rename (`old<TAB>new`) is shown as `old -> new`.
 */
void MainWindow::showTree()
{
    // A refresh (after every save) must not collapse what the user has opened.
    QSet<QString> expanded;
    bool refresh = false;
    for (QTreeWidgetItemIterator it(tree); *it; ++it) {
        const QString key = (*it)->data(0, Qt::UserRole).toString();
        if (key.isEmpty()) continue;                // placeholder row
        refresh = true;
        if ((*it)->isExpanded()) expanded.insert(key);
    }

    tree->clear();

    if (syw.Branches.empty()) {
        new QTreeWidgetItem(tree, QStringList("(no commits yet)"));
        updateViewActions();
        return;
    }

    for (const GitBranch& b : syw.Branches) {
        const QString bname = QString::fromUtf8(b.name.c_str());
        const QString bkey = "b:" + bname;

        QTreeWidgetItem* bi = new QTreeWidgetItem(tree);
        bi->setText(0, bname + (b.current ? "  (current)" : ""));
        bi->setData(0, Qt::UserRole, bkey);
        bi->setData(0, Qt::UserRole + 1, KindBranch);
        if (b.current) {
            QFont f = bi->font(0);
            f.setBold(true);
            bi->setFont(0, f);
        }

        for (const GitCommit& c : b.commits) {
            const QString hash = QString::fromUtf8(c.hash.c_str());
            const QString ckey = bkey + "/c:" + hash;

            QTreeWidgetItem* ci = new QTreeWidgetItem(bi);
            ci->setText(0, hash + "  " + QString::fromUtf8(c.subject.c_str()));
            ci->setText(1, QString::fromUtf8(c.date.c_str()));
            ci->setText(2, QString::fromUtf8(c.author.c_str()));
            QString message = QString::fromStdString(c.message);
            if (message.endsWith('\n')) message.chop(1);  // Git's terminating newline
            if (!message.isEmpty()) {
                const QString tip = "<div style='white-space:pre-wrap'>" + message.toHtmlEscaped() + "</div>";
                for (int column = 0; column < tree->columnCount(); ++column) ci->setToolTip(column, tip);
            }
            ci->setData(0, Qt::UserRole, ckey);
            ci->setData(0, Qt::UserRole + 1, KindCommit);

            for (const GitFile& f : c.files) {
                QString path = QString::fromUtf8(f.path.c_str());
                path.replace('\t', " -> ");
                QTreeWidgetItem* fi = new QTreeWidgetItem(ci);
                fi->setText(0, "[" + QString::fromUtf8(f.status.c_str()) + "] " + path);
                fi->setData(0, Qt::UserRole, ckey + "/f:" + QString::fromUtf8(f.path.c_str()));
                fi->setData(0, Qt::UserRole + 1, KindFile);
                // For a rename ("old<TAB>new") the file at this commit is the new name.
                fi->setData(0, RoleHash, hash);
                fi->setData(0, RolePath, QString::fromUtf8(f.path.c_str()).section('\t', -1));
                fi->setData(0, RoleStatus, QString::fromUtf8(f.status.c_str()));
            }
            ci->setExpanded(expanded.contains(ckey));
        }
        bi->setExpanded(refresh ? expanded.contains(bkey) : b.current);
    }

    for (int col = 0; col < tree->columnCount(); ++col) tree->resizeColumnToContents(col);
    updateViewActions();
}

/**
 * @details Looks at the tree selection. **Document** is enabled when exactly one item is selected and
 * IsViewableMarkdown() accepts it (a file item, path ends in `.md` case-insensitively, status not `D` because a
 * deleted file does not exist in that commit). **Diff** is enabled when exactly two items are selected and both
 * are viewable Markdown. The tree is rebuilt after every save, which clears the selection, so this also runs
 * at the end of showTree().
 */
void MainWindow::updateViewActions()
{
    const QList<QTreeWidgetItem*> sel = tree->selectedItems();

    viewDocumentAct->setEnabled(sel.size() == 1 && IsViewableMarkdown(sel[0]));
    viewDiffAct->setEnabled(sel.size() == 2 && IsViewableMarkdown(sel[0]) && IsViewableMarkdown(sel[1]));
}

/**
 * @details Fetches the file with SYW::FileAtCommit() (errors are already published there) and shows it in a
 * QTextBrowser that is its own top-level window: non-modal, deleted when closed, and parented to the main
 * window so it goes away with it. QTextBrowser::setMarkdown() renders CommonMark/GitHub-style Markdown, so
 * pandoc-specific extensions may not render perfectly. Links are not followed.
 */
void MainWindow::viewDocument()
{
    const QList<QTreeWidgetItem*> sel = tree->selectedItems();
    if (sel.size() != 1 || !viewDocumentAct->isEnabled()) return;

    const QString hash = sel[0]->data(0, RoleHash).toString();
    const QString path = sel[0]->data(0, RolePath).toString();

    std::string content;
    if (!syw.FileAtCommit(hash.toStdString(), path.toUtf8().constData(), content)) return;

    QTextBrowser* viewer = newViewer(path + " @ " + hash, 700, 800);
    viewer->setMarkdown(QString::fromUtf8(content.c_str()));
}

/**
 * @details The two selected items come in selection order, which says nothing about age, so
 * SYW::OrderCommits() decides which is old and which is new. SYW::DiffFiles() fetches both snapshots and calls
 * the DiffHtml hook (DiffToHtml()). The popup is a QTextBrowser like the one in viewDocument(), with a header
 * naming both commits (hash, subject, date, author, taken from the tree rows) above the diff. The granularity is
 * SYW::DiffLevel.
 */
void MainWindow::viewDiff()
{
    const QList<QTreeWidgetItem*> sel = tree->selectedItems();
    if (sel.size() != 2 || !viewDiffAct->isEnabled()) return;

    QTreeWidgetItem* older = sel[0];
    QTreeWidgetItem* newer = sel[1];

    bool bIsOlder = false;
    if (!syw.OrderCommits(older->data(0, RoleHash).toString().toStdString(),
                          newer->data(0, RoleHash).toString().toStdString(), bIsOlder))
        return;
    if (bIsOlder) std::swap(older, newer);

    const QString oldHash = older->data(0, RoleHash).toString();
    const QString newHash = newer->data(0, RoleHash).toString();
    const QString oldPath = older->data(0, RolePath).toString();
    const QString newPath = newer->data(0, RolePath).toString();

    std::string html;
    if (!syw.DiffFiles(oldHash.toStdString(), oldPath.toUtf8().constData(),
                       newHash.toStdString(), newPath.toUtf8().constData(), html))
        return;

    // Header: one line per commit, from the tree rows (commit item is the file item's parent).
    auto describe = [](QTreeWidgetItem* file, const QString& path) {
        QTreeWidgetItem* commit = file->parent();
        return QString("%1 &nbsp; <small>%2, %3</small><br><small>%4</small>")
            .arg(commit ? commit->text(0).toHtmlEscaped() : QString())
            .arg(commit ? commit->text(1).toHtmlEscaped() : QString())
            .arg(commit ? commit->text(2).toHtmlEscaped() : QString())
            .arg(path.toHtmlEscaped());
    };
    const QString header =
        "<p><b>Old:</b> " + describe(older, oldPath) + "<br><b>New:</b> " + describe(newer, newPath) +
        "<br><small>Legend: <span style=\"background-color:#ffb3b3; text-decoration: line-through;\">removed</span> "
        "<span style=\"background-color:#b7f0b1; text-decoration: underline;\">added</span></small></p><hr>";

    QTextBrowser* viewer = newViewer("Diff " + oldHash + " .. " + newHash, 800, 800);
    viewer->setHtml(header + QString::fromUtf8(html.c_str()));
}

/**
 * @details The dialog is modal. Edits are plain QLineEdits; the diff level is a QComboBox whose index equals
 * SYW::diffLevel. The "Save to" combo box has the default file always and the document file only while
 * SYW::DocConfigPath is set (a document is open); it starts on the document file in that case. Cancel changes
 * nothing.
 */
void MainWindow::configure()
{
    QDialog dlg(this);
    dlg.setWindowTitle("Configure SYW");
    dlg.setMinimumWidth(640);
    QFormLayout* form = new QFormLayout(&dlg);

    auto field = [&](const QString& label, const std::string& value) {
        QLineEdit* e = new QLineEdit(QString::fromUtf8(value.c_str()), &dlg);
        form->addRow(label, e);
        return e;
    };
    QLineEdit* server = field("Git server", syw.git_server);
    QLineEdit* user = field("Git user", syw.git_user);
    QLineEdit* repo = field("Git repository (this document)", syw.git_repo);
    repo->setPlaceholderText("default: the repository's directory name");
    // The directory name often differs from the repository name, so this stays editable for the document
    // even after the remote exists (then it is only used if a remote has to be created again).
    const bool hasRemote = !syw.RepoRoot.empty() && syw.HasRemote();
    QLineEdit* editor = field("Editor command (%s = the document)", syw.editor);
    QLineEdit* toMd = field("To Markdown (%s = path without .docx/.md)", syw.to_Markdown);

    QCheckBox* online = new QCheckBox("Use an online editor", &dlg);
    online->setChecked(syw.online);
    form->addRow(online);
    QLineEdit* browser = field("Browser command (%s = URL)", syw.browser);
    browser->setPlaceholderText("Leave empty to use the system browser");
    QLineEdit* link = field("Document URL", syw.link);
    QLineEdit* name = field("Export filename (without .md)", syw.exportName);
    const bool idle = !syw.CurrentFile[0];
    online->setEnabled(idle);
    auto selectEditor = [=](bool web) {
        editor->setEnabled(!web);
        toMd->setEnabled(!web);
        browser->setEnabled(idle && web);
        link->setEnabled(idle && web);
        name->setEnabled(idle && web);
    };
    connect(online, &QCheckBox::toggled, &dlg, selectEditor);
#if !QT_CONFIG(process)
    // Only online editors here. The desktop commands stay in the file, unchanged, for the desktop.
    online->setChecked(true);
    online->setEnabled(false);
    online->setToolTip("Only online editors work on this platform.");
    form->setRowVisible(editor, false);
    form->setRowVisible(toMd, false);
    form->setRowVisible(browser, false);
#endif
    selectEditor(online->isChecked());

    QComboBox* level = new QComboBox(&dlg);
    level->addItems({"Word", "Line", "Paragraph"});     // index == SYW::diffLevel
    level->setCurrentIndex(int(syw.DiffLevel));
    form->addRow("Diff level", level);

    QCheckBox* autoPush = new QCheckBox("Push after every commit (when a repository is set or a remote exists)", &dlg);
    autoPush->setChecked(syw.auto_push);
    form->addRow("Auto push", autoPush);
#ifdef Q_OS_IOS
    form->setRowVisible(autoPush, false);   // no Push on iPadOS yet; the setting is kept for the desktop
#endif

    QComboBox* scope = new QComboBox(&dlg);
    scope->addItem("Default for all documents (" + QString::fromUtf8(syw.DefaultConfigPath.c_str()) + ")",
                   int(SYW::ConfigDefault));
    if (!syw.DocConfigPath.empty()) {
        scope->addItem("This document only (" + QString::fromUtf8(syw.DocConfigPath.c_str()) + ")",
                       int(SYW::ConfigDocument));
        scope->setCurrentIndex(1);
    }
    form->addRow("Save to", scope);

    // The repository belongs to one document: editable only when saving to the document's file.
    auto syncRepo = [=]() {
        const bool doc = scope->currentData().toInt() == int(SYW::ConfigDocument);
        repo->setEnabled(doc);
        if (!doc) repo->setToolTip("The repository is per document; choose \"This document only\" to set it.");
        else if (hasRemote) repo->setToolTip("This document already has a remote, which Push uses as it is. The name is used when a remote has to be created.");
        else repo->setToolTip(QString());
    };
    connect(scope, QOverload<int>::of(&QComboBox::currentIndexChanged), &dlg, syncRepo);
    syncRepo();

    QDialogButtonBox* buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, &dlg);
    form->addRow(buttons);
    connect(buttons, &QDialogButtonBox::accepted, &dlg, &QDialog::accept);
    connect(buttons, &QDialogButtonBox::rejected, &dlg, &QDialog::reject);

    if (dlg.exec() != QDialog::Accepted) return;

    syw.git_server = server->text().toUtf8().constData();
    syw.git_user = user->text().toUtf8().constData();
    syw.online = online->isChecked();
    syw.browser = browser->text().toStdString();
    syw.link = link->text().trimmed().toStdString();
    syw.exportName = name->text().toStdString();
    syw.editor = editor->text().toUtf8().constData();
    syw.to_Markdown = toMd->text().toUtf8().constData();
    syw.DiffLevel = SYW::diffLevel(level->currentIndex());
    syw.auto_push = autoPush->isChecked();
    const SYW::configScope chosen = SYW::configScope(scope->currentData().toInt());
    if (chosen == SYW::ConfigDocument) syw.git_repo = repo->text().toUtf8().constData();
    if (syw.SaveConfig(chosen))
        statusBar()->showMessage("Configuration saved", 5000);
}

/// @details SYW::Push() publishes its own errors; on success its summary line is shown for 10 seconds.
void MainWindow::push()
{
    std::string summary;
    statusBar()->showMessage("Pushing...");
    QApplication::setOverrideCursor(Qt::WaitCursor);
    const bool ok = syw.Push(summary);
    QApplication::restoreOverrideCursor();
    if (ok) statusBar()->showMessage(QString::fromUtf8(summary.c_str()), 10000);
    else statusBar()->clearMessage();
}

/**
 * @details Disconnects the editor's `finished` handler first so the shutdown is handled here exactly once
 * (otherwise the terminated editor would trigger a second SYW::Exit()).
 */
void MainWindow::closeEvent(QCloseEvent* event)
{
    if (importing) {
        event->ignore();
        return;
    }
    if (exportLock) importExports();     // pick up completed downloads still in the debounce window
    debounce.stop();
#if QT_CONFIG(process)
    if (editorProc.state() != QProcess::NotRunning) {
        editorProc.disconnect(this);       // we handle the shutdown ourselves
        editorProc.terminate();
        if (!editorProc.waitForFinished(3000)) editorProc.kill();
    }
#endif
    syw.Exit();                            // final Save() + Quit()
    event->accept();
}