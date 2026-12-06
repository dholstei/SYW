/**
 * @file MainWindow.h
 * @brief Qt front end for SYW: menus, branch/commit/file tree, document viewer, editor process and file watching.
 */
#ifndef MAINWINDOW_H
#define MAINWINDOW_H

#include <QtGlobal>                 // QT_CONFIG(), Q_OS_IOS
#include <QFileSystemWatcher>
#include <QMainWindow>
#include <QLockFile>
#if QT_CONFIG(process)              // no QProcess on iPadOS: no desktop editor, no pandoc, no browser command
#include <QProcess>
#endif
#include <memory>
#include <QTimer>

#include "SYW.h"

class QAction;
class QTextBrowser;
class QTreeWidget;

/**
 * @brief Main window of the SYW application.
 *
 * @details
 * MainWindow owns everything Qt-specific and connects it to the GUI-independent @ref SYW core by
 * assigning the core's hooks in wireSyw():
 *
 * | SYW hook          | Implemented with                                            |
 * |-------------------|-------------------------------------------------------------|
 * | GetFileName       | QFileDialog::getOpenFileName(); online: pickRepository()    |
 * | AbsPath           | QFileInfo::absoluteFilePath()                               |
 * | CdToFile          | QDir::setCurrent()                                          |
 * | BasePath          | QFileInfo::completeBaseName() + absoluteDir()               |
 * | CanonicalPath     | QFileInfo::canonicalFilePath() (canonical directory + name if missing) |
 * | Shell             | QProcess, Markdown conversion only (stdout+stderr merged, 5 s start / 120 s run limit); iPadOS: fails |
 * | GetCredentials    | two QInputDialog::getText() prompts (user name, password/token hidden) |
 * | LaunchEditor      | the @ref editorProc QProcess; iPadOS: fails                 |
 * | GetCommitMessage  | QInputDialog::getMultiLineText()                            |
 * | GetIdentity       | iPadOS only: two QInputDialog::getText() prompts (name, e-mail) |
 * | DiffHtml          | diff_match_patch on word/line/paragraph tokens, see DiffToHtml() |
 * | HomeDir           | QDir::homePath(); iPadOS: the app's data folder (QStandardPaths::AppDataLocation) |
 * | OnOpened/OnSaved  | enable/refresh the @ref tree, (re-)arm @ref watcher          |
 * | Quit              | QApplication::quit()                                        |
 *
 * @par View menu
 * **View > Document** is enabled only while exactly one item is selected in the @ref tree and that item is
 * a Markdown file that exists in its commit. It opens a separate, non-modal window showing the rendered
 * Markdown of that snapshot (SYW::FileAtCommit()); any number of these windows can be open at once.
 *
 * **View > Diff** is enabled only while exactly two Markdown file items are selected (two snapshots, usually of
 * the same file in different commits). The older one is found with SYW::OrderCommits(), the comparison is made
 * by SYW::DiffFiles() through the @ref SYW::DiffHtml hook (implemented here with diff_match_patch) at the
 * granularity SYW::DiffLevel, and shown in a popup window, again any number at once.
 *
 * @par File menu
 * **File > Configure...** (configure()) edits the five settings of SYW (git server and user, editor and
 * Markdown commands, diff level) and writes them to `~/.syw.xml` or, for the open document, to
 * `<git dir>/.syw.xml`. **File > Push** (push()) runs SYW::Push(); it is enabled while a document is open.
 *
 * @par Lifecycle
 *  - **File > Open** calls SYW::Open(), which launches the editor.
 *  - A save in the editor changes the file; @ref watcher notices, @ref debounce waits 500 ms, then
 *    SYW::Save() converts, commits and refreshes the tree.
 *  - When the editor exits (or the window is closed) SYW::Exit() performs a final save and quits.
 *
 * @par iPadOS
 * iPadOS apps cannot start programs (Qt has no QProcess there, `QT_CONFIG(process)` is off), so only the online
 * editors work: **File > Open...**, the editor and Markdown commands and the browser command are left out, and
 * the link always opens in Safari through QDesktopServices::openUrl(). Push and Quit are hidden (push comes
 * later; iPadOS apps do not quit themselves). Each app only sees its own folders (the *sandbox*):
 *  - Repositories live in SYW's Documents folder, which Info.plist shows in the Files app as
 *    *On My iPad > SYW* (copy or unzip a repository there; Files can also compress one to share it).
 *    **Open Online Document** lists the repositories found there (pickRepository()).
 *  - The export is picked up from *On My iPad > SYW > Downloads* (QStandardPaths::DownloadLocation), created at
 *    start-up. Safari has to be set once to download there; the first online session explains how
 *    (downloadSetup()), and the status bar reminds the user if nothing arrives within 5 minutes.
 *  - iPadOS suspends SYW while Safari is in front, so nothing is noticed then; the Downloads folder is scanned
 *    again whenever SYW becomes active.
 *  - There is no global git configuration, so the commit author is asked once per repository (GetIdentity).
 *  - Windows have no title bar to close them, so the Document and Diff viewers come with a Close button
 *    (newViewer()), and the menu bar is drawn inside the window.
 */
class MainWindow : public QMainWindow
{
    Q_OBJECT
public:
    /**
     * @brief Build the window and connect it to a SYW session.
     * @param syw    The session to drive. Must outlive the window.
     * @param parent Parent widget (normally none).
     */
    explicit MainWindow(SYW& syw, QWidget* parent = nullptr);

protected:
    /**
     * @brief Shut the session down when the window is closed.
     *
     * Terminates a still-running editor (kill after 3 s), then calls SYW::Exit() for the final save
     * and program exit.
     */
    void closeEvent(QCloseEvent* event) override;

private:
    /// Create the **File** menu (Open, Quit) and the **View** menu (Document, Diff).
    void buildMenu();
    /// Assign every SYW hook (see the table in the class description).
    void wireSyw();
    /// Watch SYW::CurrentFile for changes. Called after every save because editors replace the file.
    void watchFile();
    /// Watch the user's Downloads directory and open the configured URL.
    bool openBrowser();
    /// Return completed exports for this document in oldest-first order.
    QStringList markdownExports() const;
    /// Move each export to the repository and record it through the usual commit flow.
    bool importExports();
    /**
     * @brief Ask for the repository of an online document.
     *
     * Desktop: QFileDialog::getExistingDirectory(). iPadOS: a list of the folders in SYW's Documents folder that
     * contain `.git`; if there are none, a warning says where to put one.
     *
     * @returns The repository's absolute path, or an empty string if cancelled or none was found.
     */
    QString pickRepository();
    /**
     * @brief Create a read-only, non-modal viewer window that deletes itself when closed.
     *
     * Desktop: a top-level QTextBrowser of the given size. iPadOS: a maximized QDialog holding the browser and
     * a Close button, because iPadOS windows have no title bar. The window is already shown; the caller sets
     * the content.
     */
    QTextBrowser* newViewer(const QString& title, int width, int height);
#ifdef Q_OS_IOS
    /**
     * @brief Explain, once, how to make Safari download into SYW's Downloads folder.
     *
     * A message box with the Settings steps and a "Don't show this again" check box, remembered with QSettings.
     */
    void downloadSetup();
    QTimer exportHint;                 ///< 5 min after the browser opened: remind where exports must go.
#endif
    QString downloads;
    std::unique_ptr<QLockFile> exportLock;
    bool importing = false;
    bool imported = false;             ///< An export arrived since the browser was opened.
    bool pendingRevision = false;      ///< Retry a failed Git operation before moving the next export.
    /**
     * @brief Rebuild the tree from SYW::Branches.
     *
     * Three levels: branch > commit > file. Every item carries a unique key in `Qt::UserRole`
     * (`b:<branch>`, `.../c:<hash>`, `.../f:<path>`) and its kind (0 branch, 1 commit, 2 file) in
     * `Qt::UserRole + 1`, so later actions can tell what was selected. Expanded items stay expanded across
     * refreshes; on the first fill only the current branch is expanded.
     */
    void showTree();
    /**
     * @brief Enable or disable the View actions to match the tree selection.
     *
     * Called whenever the selection changes and after every rebuild of the tree.
     */
    void updateViewActions();
    /**
     * @brief Open a popup window with the rendered Markdown of the selected file at its commit.
     *
     * Does nothing unless exactly one Markdown file is selected. Errors are published through `syw.err`.
     */
    void viewDocument();
    /**
     * @brief Open a popup window comparing the two selected Markdown snapshots.
     *
     * Does nothing unless exactly two Markdown files are selected. Orders them old/new, calls
     * SYW::DiffFiles() and shows the HTML in a read-only QTextBrowser headed by both commits. Additions are
     * green, deletions red and struck through. Errors are published through `syw.err`.
     */
    void viewDiff();
    /**
     * @brief Show the settings dialog and save the result.
     *
     * One line edit per setting plus a combo box for the diff level, and a combo box choosing where to
     * save: the default file (`~/.syw.xml`) or, when a document is open, that document's file (preselected).
     * On OK the values are assigned to the SYW members, then SYW::SaveConfig() writes them. The editor
     * command is used the next time a file is opened; the others take effect immediately.
     */
    void configure();
    /// Run SYW::Push() and show its one-line result in the status bar (errors are published by SYW).
    void push();

    SYW& syw;                       ///< The session being driven.
    QAction* viewDocumentAct;       ///< **View > Document**; enabled by updateViewActions().
    QAction* pushAct;               ///< **File > Push**; enabled while a document is open.
    QAction* viewDiffAct;           ///< **View > Diff**; enabled by updateViewActions().
    QTreeWidget* tree;              ///< Branch > commit > file tree; enabled only while an editor is running.
#if QT_CONFIG(process)
    QProcess editorProc;            ///< The external editor process.
#endif
    QFileSystemWatcher watcher;     ///< Detects saves of the open file.
    QTimer debounce;                ///< Single-shot 500 ms timer coalescing bursts of file changes.
};

#endif // MAINWINDOW_H