/**
 * @file SYW.h
 * @brief SYW (Show Your Work) core class: document editing session, Markdown export and git history.
 *
 * @details
 * SYW records the evolution of a document. One @ref SYW object manages a single editing session:
 *
 *  1. @ref SYW::Open launches an external editor on a DOCX file (and checks that the file lives in a git repo),
 *  2. every time the editor saves, @ref SYW::Save converts the DOCX to Markdown with pandoc and commits
 *     both files to git (through libgit2: no git executable and no shell are needed),
 *  3. when the editor closes, @ref SYW::Exit does a final save and quits the program.
 *
 * The class is deliberately GUI- and OS-independent. Everything that touches the outside world (file
 * dialogs, processes, directories, user prompts) is reached through `std::function` **hooks** that the
 * front end (see @ref MainWindow) overrides. The defaults are inert and fail safe: they report failure
 * rather than pretend success.
 *
 * @par Error contract
 * Every operation clears @ref SYW::err on entry, records failures with @ref SYW::SetErr, and publishes the
 * result once, on exit, through `MSG_ERR(err)` (see Error.h). Where the message goes is decided by
 * `Error::Publisher` (printf for a CLI, a popup for the Qt application).
 *
 * @par Assumptions
 *  - The DOCX and its Markdown file live in the root of a git repository.
 *  - The process current directory is changed to the file's directory on Open().
 */
#ifndef SYW_H
#define SYW_H

#include <cstdint>
#include <functional>
#include <string>
#include <vector>

#include "Error.h"

// libgit2 handles used by the private helpers; git2.h itself is included only in SYW.cpp.
struct git_repository;
struct git_commit;
struct git_credential;

/**
 * @brief One file touched by a commit.
 */
struct GitFile
{
    std::string status;     ///< git name-status code: `A` added, `M` modified, `D` deleted, `R100` renamed, ...
    std::string path;       ///< Path relative to the repository root (for a rename: `old<TAB>new`).
};

/**
 * @brief One commit and the files it changed.
 */
struct GitCommit
{
    std::string hash;       ///< Abbreviated commit hash.
    std::string date;       ///< Author date, `YYYY-MM-DD`.
    std::string author;     ///< Author name.
    std::string subject;    ///< Single-line subject as formatted by Git (%s).
    std::string message;    ///< Full commit message (%B), including paragraph breaks.
    std::vector<GitFile> files;     ///< Files changed (nominally the DOCX and the MD file).
};

/**
 * @brief One local branch and its most recent commits (newest first).
 */
struct GitBranch
{
    std::string name;       ///< Branch name, e.g. `master`.
    bool current = false;   ///< `true` for the checked-out branch.
    std::vector<GitCommit> commits;     ///< At most SYW::LogLimit commits, newest first.
};

/**
 * @brief One SYW editing session.
 *
 * @see MainWindow for the Qt front end that wires up the hooks.
 */
class SYW
{
public:
    /// @name State
    /// @{

    /**
     * @brief Result of the most recent operation.
     *
     * Cleared at the start of Open() and Save(), published with `MSG_ERR(err)` at their end.
     * Test it with `if (err)`; see Error.h.
     */
    Error err;

    /// Git server; Push() builds the URL of a new `origin` as `<git_server>/<git_user>/<git_repo>.git`.
    std::string git_server = "https://github.com";
    /// Account on the git server; also the user name suggested when the server asks for HTTPS credentials.
    std::string git_user = "user";

    /**
     * @brief printf-style command template used to launch the editor.
     *
     * `%s` is replaced with the absolute path of the file. The path is already quoted in the template
     * because the command line is split with QProcess::splitCommand() by the front end.
     */
    std::string editor = "flatpak run --command=libreoffice org.libreoffice.LibreOffice --writer \"%s\"";

    /**
     * @brief printf-style command template used to convert the DOCX to Markdown.
     *
     * Both `%s` are replaced with the absolute path of the file **without its extension**
     * (see @ref BasePath). The commit step assumes the output is `<base>.md`.
     */
    std::string to_Markdown = "pandoc \"%s.docx\" -t markdown -o \"%s.md\"";

    /**
     * @brief Name of this document's repository on the git server (without `.git`).
     *
     * The server (@ref git_server, @ref git_user) is shared by all documents; the repository is not. Per
     * document: stored only in `<git dir>/.syw.xml`. Used by Push() to build the URL of a new `origin`.
     * Empty means "use the name of the repository's directory".
     */
    std::string git_repo;

    /**
     * @brief Push after every commit (config element `<auto_push value="1"/>`; `0` = off, e.g. when working offline).
     *
     * Applies only when a repository is associated with the document, that is, @ref git_repo is set or the
     * repository already has a remote (see Save()). Can be set in either configuration file.
     */
    bool auto_push = true;

    /// Online editor settings from <editor online="1">. The name excludes the .md extension.
    bool online = false;
    std::string browser, link, exportName;

    /// Prepare the download watcher and launch the configured browser independently.
    std::function<bool()> OpenBrowser = []() { return false; };

    /// PID of the running editor process, or 0 when no editor is running.
    long EditorPID = 0;
    /// Absolute path of the open file; empty (`""`) when no file is open.
    char CurrentFile[4096] = "";

    /// @name Git state (filled by RefreshLog())
    /// @{
    std::string RepoRoot;               ///< Top-level directory of the git repository.
    std::string CurrentBranch;          ///< Checked-out branch; empty for a detached HEAD.
    std::vector<GitBranch> Branches;    ///< Local branches (current branch first) with commits and files.
    int LogLimit = 50;                  ///< Maximum number of commits listed per branch.

    /// Granularity of a text diff (see DiffHtml and DiffFiles).
    enum diffLevel {
        Word,       ///< Words, runs of white space and single punctuation marks.
        Line,       ///< Lines (text up to and including a newline).
        Paragraph   ///< Blocks separated by a blank line; usually coincides with Line when pandoc runs with `--wrap=none`.
    };
    /// Granularity used by DiffFiles(). Settable; to be loaded from the configuration file later.
    diffLevel DiffLevel = Word;
    /// @}
    /// @}

    /// @name Git credentials (session only, never written to a file)
    /// Filled by the @ref GetCredentials hook during a push, reused by later pushes, cleared when the server
    /// rejects them.
    /// @{
    std::string CredUser;               ///< HTTPS user name.
    std::string CredSecret;             ///< HTTPS password or access token.
    /// @}

    /// Constructs an idle session (no file open, all hooks at their inert defaults) and initialises libgit2.
    SYW(/* args */);
    /// Destroys the session and shuts libgit2 down. Does not stop the editor; use Exit() first.
    ~SYW();

    /// @name Hooks
    /// Override these from the front end. Defaults are inert and fail safe.
    /// @{

    /**
     * @brief OS and GUI-independent file name getter.
     * 
     * Defines a function that returns the file name. This function must be overridden in caller code
     * to provide a custom implementation for retrieving the file name in different environments or contexts.
     *
     * @returns The file name, or an empty string if the user cancelled.
     */
    std::function<std::string()> GetFileName = []() { return ""; };

    /**
     * @brief OS shell command executor; used only for the @ref to_Markdown conversion (git goes through libgit2).
     *
     * @param command The shell command to execute (run in the current directory).
     * @param output  Receives stdout+stderr, or a description if the command could not be run.
     * @returns The exit code, or -1 if the command could not be started, crashed or timed out.
     *
     * @note Save() treats any non-zero exit code as a failed conversion, so a front end must pass the real
     *       exit code through.
     */
    std::function<int(const std::string&, std::string&)> Shell =
        [](const std::string&, std::string& output) { output = "Shell hook not set"; return -1; };

    /**
     * @brief Launches the editor process (non-blocking) and reports its PID.
     *
     * Must be overridden by the GUI layer.
     *
     * @param command Fully expanded editor command line (see @ref editor).
     * @returns The PID, or 0 on failure. On failure the hook should describe the problem with SetErr().
     */
    std::function<long(const std::string&)> LaunchEditor = [](const std::string&) { return 0L; };

    /**
     * @brief Absolute form of a path.
     * @param file A path, possibly relative to the current directory.
     * @returns The absolute path.
     */
    std::function<std::string(const std::string&)> AbsPath = [](const std::string& file) { return file; };

    /**
     * @brief Enter the directory containing the selected file.
     * @param file Absolute path of a file.
     * @returns `false` on failure.
     */
    std::function<bool(const std::string&)> CdToFile = [](const std::string&) { return false; };

    /// Enter the selected online repository directory.
    std::function<bool(const std::string&)> CdToRepo = [](const std::string&) { return false; };

    /**
     * @brief Canonical form of a path: absolute, symbolic links resolved, `/` as separator.
     *
     * Used to find a file's path relative to the repository root, which libgit2 reports in canonical form.
     * Must also work for a file that does not exist yet (canonical directory + file name).
     *
     * @param path An absolute path.
     * @returns The canonical path, or an empty string if it cannot be resolved.
     */
    std::function<std::string(const std::string&)> CanonicalPath = [](const std::string& path) { return path; };

    /**
     * @brief Asks for HTTPS credentials when the git server wants them during Push().
     *
     * libgit2 cannot run git's credential helpers, so the front end asks (MainWindow: two input dialogs).
     * The answer is kept in @ref CredUser / @ref CredSecret for the rest of the session. SSH remotes use the
     * SSH agent or an unencrypted key in `~/.ssh` instead and never call this hook.
     *
     * @param url    URL of the remote.
     * @param user   In: suggested user name (from the URL, else @ref git_user). Out: the user name.
     * @param secret Out: password or access token (GitHub needs a personal access token).
     * @returns `false` if the user cancelled; the push then fails.
     */
    std::function<bool(const std::string& url, std::string& user, std::string& secret)> GetCredentials =
        [](const std::string&, std::string&, std::string&) { return false; };

    /**
     * @brief Asks for the commit author when git knows none (`user.name` / `user.email` not set anywhere).
     *
     * CommitFiles() calls it when git_signature_default() finds no identity, then stores the answer in the
     * repository's own configuration (`.git/config`, like `git config user.name ...` without `--global`), so
     * each repository asks only once and the answer travels with a zipped repository. The default declines,
     * which keeps the error telling the user to run `git config --global`. MainWindow sets it on iPadOS,
     * where there is no global git configuration.
     *
     * @param name  Out: the author's name.
     * @param email Out: the author's e-mail address.
     * @returns `false` if the user cancelled; the commit then fails with the usual error.
     */
    std::function<bool(std::string& name, std::string& email)> GetIdentity =
        [](std::string&, std::string&) { return false; };

    /**
     * @brief `file` without its extension, directory kept.
     * @param file Absolute path, e.g. `/a/b/report.docx`.
     * @returns The path without extension, e.g. `/a/b/report`.
     */
    std::function<std::string(const std::string&)> BasePath = [](const std::string& file) { return file; };

    /**
     * @brief Asks for the commit message of a revision.
     * @returns The message, or an empty string to skip the commit (the files stay staged).
     */
    std::function<std::string()> GetCommitMessage = []() { return std::string("SYW revision"); };

    /**
     * @brief Computes a diff of two texts and renders it as HTML.
     *
     * Must be overridden by the GUI layer (MainWindow uses diff_match_patch). The default reports failure
     * rather than pretending to succeed.
     *
     * @param oldText Text of the older snapshot (UTF-8).
     * @param newText Text of the newer snapshot (UTF-8).
     * @param level   Granularity of the comparison.
     * @param html    Receives the rendered diff on success, or a description of the problem on failure.
     * @returns `true` on success, `false` on failure.
     */
    std::function<bool(const std::string& oldText, const std::string& newText, diffLevel level, std::string& html)>
        DiffHtml = [](const std::string&, const std::string&, diffLevel, std::string& html) {
            html = "DiffHtml hook not set";
            return false;
        };

    /// Home directory of the user (where `.syw.xml` lives). Default: `$HOME`, else `%USERPROFILE%`; MainWindow uses QDir::homePath().
    std::function<std::string()> HomeDir = []() {
        const char* h = getenv("HOME");
        if (!h || !*h) h = getenv("USERPROFILE");
        return std::string(h ? h : "");
    };

    /// Short, non-error progress text for the user ("Pushed 1 commit to origin/main"). Default: ignore.
    std::function<void(const std::string&)> OnStatus = [](const std::string&) {};

    /// Called after an editor has been launched for a file.
    std::function<void()> OnOpened = []() {};
    /// Called after Save() has run (success or not), so the GUI can refresh and re-arm file watching.
    std::function<void()> OnSaved = []() {};
    /// Called at the end of Exit() to terminate the program.
    std::function<void()> Quit = []() {};
    /// @}

    /**
     * @brief Record an error in @ref err (printf style).
     *
     * @param level Severity (INFO, WARN or ERR).
     * @param msg   Short, human-readable summary.
     * @param fmt   printf format for the `data` field (details such as paths, exit codes and command
     *              output), or `nullptr` for no data. Output is truncated at 2047 characters.
     * @param ...   Arguments for `fmt`.
     *
     * @note This only records the error. Publishing happens at the end of the public operation, or
     *       explicitly with `MSG_ERR(err)`.
     */
    void SetErr(lvl level, const char* msg, const char* fmt, ...);

    /**
     * @brief Open a document or an online writing session in its Git repository.
     * @param file Path to the document or repository.
     * @param repository True when the selected path is a repository directory.
     * @details Loads the repository configuration and launches the configured editor.
     * An online session watches for Markdown exports until the user quits SYW.
     */
    void Open(const std::string& file, bool repository = false);

    /// Ask the user for a file name (see @ref GetFileName) and Open() it; does nothing if cancelled.
    void Open() {
        std::string fileName = GetFileName();
        if (!fileName.empty()) Open(fileName, online);
    }

    /**
     * @brief Record a desktop save or an imported Markdown export.
     * @details Converts desktop documents before staging the document and Markdown.
     * Online sessions stage the imported Markdown directly. A change prompts for
     * a revision message, refreshes history, and follows the configured push setting.
     */
    void Save();

    /**
     * @brief The editing process has completed, do the `other thing` and quit the program.
     *
     * Performs a final desktop Save(), clears the editor state and calls @ref Quit.
     */
    void Exit();

    /**
     * @brief Fill @ref Branches, @ref CurrentBranch and @ref RepoRoot from git, using the current directory.
     *
     * A repository with no commits yet is **not** an error: @ref Branches is simply empty and `true` is
     * returned. The previous contents are replaced only if every git command succeeded.
     *
     * @returns `true` on success; `false` with @ref err set on failure (git missing, not a repository,
     *          a git command failed). Unusable branch names are skipped with a WARN in @ref err.
     */
    bool RefreshLog();

    /**
     * @brief Stage `files` and, if that changed anything, commit exactly those files (`git add` + `git commit -- <files>`).
     *
     * Other changes already staged in the index are left staged and are not part of the commit. Asks
     * @ref GetCommitMessage only when there is something to commit; an empty answer skips the commit (the
     * files stay staged). The author and committer come from `user.name` / `user.email` in the git
     * configuration. No publishing: sets @ref err and returns.
     *
     * @param files     Absolute paths inside the repository (a missing file is staged as deleted).
     * @param committed Set to `true` if a commit was made.
     * @returns `true` on success (also when there was nothing to commit or the author declined);
     *          `false` with @ref err set on failure.
     */
    bool CommitFiles(const std::vector<std::string>& files, bool& committed);

    /**
     * @brief Absolute path of the repository's git directory (`git rev-parse --absolute-git-dir`), no trailing `/`.
     *
     * Correct for worktrees and submodules, where `.git` is a file. No publishing: sets @ref err and returns.
     */
    bool GitDir(std::string& dir);

    /// Which configuration file SaveConfig() writes.
    enum configScope {
        ConfigDefault,      ///< `~/.syw.xml`: defaults for every document.
        ConfigDocument      ///< `<git dir>/.syw.xml`: this document's repository only (never committed).
    };

    /// Path of the default configuration file (`~/.syw.xml`); set by LoadConfig().
    std::string DefaultConfigPath;
    /// Path of the per-document file (`<git dir>/.syw.xml`); empty until Open() has found the repository.
    std::string DocConfigPath;

    /**
     * @brief Load the default configuration, `~/.syw.xml` (see @ref HomeDir).
     *
     * Call once at startup, before Open(). The file's root element is `<SYW>`; recognised children are
     * `git_server`, `git_user`, `git_repo`, `editor`, `to_Markdown`, `diffLevel` (`Word`, `Line` or `Paragraph`) and
     * `auto_push` (`<auto_push value="1"/>`; also `true/false`, `yes/no`, `on/off`), with `git_repo`
     * (meant for the per-document file; see @ref git_repo).
     * Missing elements keep their current value; unknown elements are ignored. If the file does not exist
     * it is created from the current (compiled-in) values.
     *
     * @returns `true` on success; `false` with @ref err set if the home directory is unknown, the file
     *          cannot be parsed, is not a `<SYW>` document, has an invalid `diffLevel`, or cannot be created.
     *          The members keep whatever values were valid up to the failure.
     */
    bool LoadConfig();

    /**
     * @brief Load the per-document configuration, `<git dir>/.syw.xml`, over the defaults.
     *
     * Called by Open() after the repository has been found (and before the editor is launched, since it
     * may change @ref editor). Sets @ref DocConfigPath. A missing file is not an error. A broken file
     * is reported before an editor is launched.
     *
     * @returns `true` on success; `false` with @ref err set on failure.
     */
    bool LoadDocConfig();

    /**
     * @brief Write the current configuration values to a configuration file.
     *
     * All settings are written (for ConfigDefault `git_repo` is only declared empty). An existing file is updated in place (other elements are kept);
     * otherwise a new one is created.
     *
     * @param scope ConfigDefault (`~/.syw.xml`) or ConfigDocument (`<git dir>/.syw.xml`, needs an open document).
     * @returns `true` on success; `false` with @ref err set on failure.
     */
    bool SaveConfig(configScope scope);

    /**
     * @brief Read one configuration file into the members. No publishing: sets @ref err and returns.
     * @param path File to read; it must exist.
     */
    bool ReadConfigFile(const char* path);

    /**
     * @brief Write the members to one configuration file. No publishing: sets @ref err and returns.
     * @param path     File to create or update.
     * @param document `true` for a per-document file: `git_repo` is written as well. The default file only
     *                 gets an empty `<git_repo/>` (added if missing, an existing one is left alone), because the
     *                 repository belongs to one document.
     */
    bool WriteConfigFile(const char* path, bool document);

    /**
     * @brief What the current branch tracks, and how far it is ahead of and behind it (like `git status -sb`).
     *
     * @param upstream Receives the upstream branch (`origin/main`), or an empty string if the branch has none.
     * @param ahead    Commits not yet pushed (0 if there is no upstream).
     * @param behind   Commits on the server not yet here, as of the last fetch (0 if no upstream).
     * @returns `true` on success; `false` with @ref err set if git failed, there are no commits yet, or
     *          HEAD is detached (nothing can be pushed).
     */
    bool UpstreamStatus(std::string& upstream, int& ahead, int& behind);

    /**
     * @brief Push the current branch to its upstream git server. Does not ask for confirmation.
     *
     * 1. UpstreamStatus() decides what to do. With an upstream and nothing ahead, nothing is pushed and
     *    `summary` says so (not an error).
     * 2. With an upstream: push the branch to it (`git push`).
     * 3. Without one: the remote is `origin` if present, else the first remote. If there is no remote
     *    at all, `origin` is added as `<git_server>/<git_user>/<git_repo>.git` (@ref git_repo, or the repository directory name if that is empty).
     *    Then the branch is pushed and recorded as upstream (`git push -u <remote> <branch>`).
     *
     * Credentials: SSH remotes try the SSH agent, then `~/.ssh/id_ed25519`, `id_ecdsa`, `id_rsa` (no
     * passphrase). HTTPS remotes ask the @ref GetCredentials hook (at most 3 times). A ref the server
     * refuses (e.g. not a fast-forward) is an error even though the connection succeeded.
     *
     * @param summary Receives a one-line result for the status bar.
     * @returns `true` on success (including "nothing to push"); `false` with @ref err set on failure.
     */
    bool Push(std::string& summary);

    /// `true` if the repository has at least one remote. Errors count as "no" and leave @ref err alone.
    bool HasRemote();

    /**
     * @brief Get the contents of a file as it was in a commit (like `git show <hash>:<path>`).
     *
     * Clears @ref err on entry and publishes it on exit, like Open() and Save().
     *
     * @param hash    Commit hash (abbreviated is fine); hexadecimal digits only.
     * @param path    Path relative to the repository root, `/` separated (for a rename, one side of GitFile::path).
     * @param content Receives the file contents (empty on failure).
     * @returns `true` on success; `false` with @ref err set on failure (bad arguments, unknown or ambiguous
     *          commit, the file does not exist in that commit).
     */
    bool FileAtCommit(const std::string& hash, const std::string& path, std::string& content);

    /**
     * @brief Tell which of two commits is older.
     *
     * Clears @ref err on entry and publishes it on exit, like the other operations.
     *
     * @param a        First commit (hexadecimal hash, abbreviated is fine).
     * @param b        Second commit.
     * @param bIsOlder Set to `true` if `b` is older than `a` (the caller should swap them to get old, new);
     *                 `false` otherwise, including when they cannot be told apart.
     * @returns `true` on success; `false` with @ref err set on failure (bad hash, git failed).
     */
    bool OrderCommits(const std::string& a, const std::string& b, bool& bIsOlder);

    /**
     * @brief Diff one file between two commits, rendered as HTML by the @ref DiffHtml hook.
     *
     * Fetches both snapshots with FileAtCommit() and hands them to DiffHtml with @ref DiffLevel. Use
     * OrderCommits() first if you do not know which commit is older.
     *
     * @param oldHash Commit of the older snapshot.
     * @param oldPath Path of the file in that commit.
     * @param newHash Commit of the newer snapshot.
     * @param newPath Path of the file in that commit (differs from `oldPath` after a rename).
     * @param html    Receives the rendered diff (empty on failure).
     * @returns `true` on success; `false` with @ref err set on failure.
     */
    bool DiffFiles(const std::string& oldHash, const std::string& oldPath,
                   const std::string& newHash, const std::string& newPath, std::string& html);

private:
    /// @name libgit2 helpers (SYW.cpp). Each records failures in @ref err and does not publish.
    /// @{
    int GitInit = -1;                   ///< `git_libgit2_init()` result from the constructor; negative = libgit2 unusable.

    /// Open the repository containing the current directory (searching upwards, like git).
    bool OpenRepo(git_repository** repo);
    /// Commit for a (possibly abbreviated) hexadecimal hash; the caller frees it.
    bool LookupCommit(git_repository* repo, const std::string& hash, git_commit** commit);
    /// Hash, date, author, subject and message, as `git log --date=short %h %ad %an %s %B`.
    bool DescribeCommit(git_commit* c, GitCommit& gc);
    /// Files changed against the first parent, renames detected (`git log --name-status`); none for merges.
    bool ChangedFiles(git_repository* repo, git_commit* c, std::vector<GitFile>& files);
    /// At most @ref LogLimit commits of a local branch, newest first, children before parents.
    bool BranchLog(git_repository* repo, const std::string& branch, std::vector<GitCommit>& commits);
    /// Push one refspec (`refs/heads/x:refs/heads/y`) to a named remote; a refused ref is an error.
    bool PushRefspec(git_repository* repo, const char* remoteName, const std::string& refspec);

    /// libgit2 credential callback; `payload` is this object.
    static int CredentialCallback(git_credential** out, const char* url, const char* userFromUrl,
                                  unsigned int allowed, void* payload);
    /// libgit2 per-ref push result callback; `payload` is this object.
    static int PushRefCallback(const char* refname, const char* status, void* payload);

    int PushSshTries = 0;               ///< Current push: 0 = SSH agent next, 1..3 = key files.
    int PushHttpsTries = 0;             ///< Current push: HTTPS credential sets handed to libgit2.
    std::string PushWhy;                ///< Current push: why the credential callback gave up.
    std::string PushRejected;           ///< Current push: `ref: reason` lines for refs the server refused.
    /// @}
};

#endif // SYW_H