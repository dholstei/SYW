/**
 * @file SYW.cpp
 * @brief SYW core implementation and the Qt application entry point (main()).
 *
 * The API is documented in SYW.h; the comments here describe how each part is implemented. All git
 * operations (history, commit, push, file snapshots) use libgit2: no git executable, no shell.
 */
#include "SYW.h"
#include "MainWindow.h"
#include "XmlCls.h"       // configuration files (libxml2 wrapper); kept out of the header

#include <git2.h>         // every git operation; kept out of the header (SYW.h forward-declares the handles)

#include <cctype>
#include <cerrno>
#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <utility>
#include <algorithm>

#include <QApplication>
#include <QMessageBox>

/**
 * @brief Definition of the error publisher (declared in Error.h).
 *
 * @details This definition satisfies the linker and gives a CLI behaviour: print level, message and
 * data with printf(). The Qt application replaces it once, at the top of main(), with a popup.
 */
// CLI default: print the error. main() replaces this with a Qt popup.
std::function<void(const Error&)> Error::Publisher = [](const Error& e) {
    printf("%s: %s", LvlStr(e.level).c_str(), e.msg.c_str());
    if (!e.data.empty()) printf(" (%s)", e.data.c_str());
    printf("\n");
};

/**
 * @brief Application entry point.
 *
 * @details
 *  1. Creates the QApplication.
 *  2. Replaces Error::Publisher with a QMessageBox (icon by level, `msg` as the text, `data` as the
 *     detail text).
 *  3. Creates the SYW session and the MainWindow, which wires the SYW hooks to Qt.
 *  3a. Loads the default configuration (SYW::LoadConfig()).
 *  4. Opens the optional document or online repository supplied on the command line.
 *  5. Runs the Qt event loop until SYW::Quit is called.
 *
 * @param argc Argument count.
 * @param argv Arguments. Use `--file <document>` or `--repo <directory>` to start a session.
 * @returns The exit code of the Qt event loop.
 */
int main(int argc, char** argv) {
    // Build Qt infrastructure and initialize the application
    QApplication app(argc, argv);

    // Qt app: errors become a popup
    Error::Publisher = [](const Error& e) {
        QMessageBox::Icon icon = QMessageBox::Information;
        if (e.level == WARN) icon = QMessageBox::Warning;
        if (e.level == ERR)  icon = QMessageBox::Critical;

        QMessageBox box(icon, QString::fromStdString(LvlStr(e.level)),
                        QString::fromStdString(e.msg), QMessageBox::Ok,
                        QApplication::activeWindow());
        if (!e.data.empty()) box.setInformativeText(QString::fromStdString(e.data));
        box.exec();
    };

    SYW syw;
    MainWindow window(syw);   // wires the SYW hooks to the GUI
    window.show();

    syw.LoadConfig();         // ~/.syw.xml; errors are published, the compiled-in defaults stay in force

    const QStringList args = app.arguments();
    for (int i = 1; i + 1 < args.size(); ++i) {
        const bool repository = args[i] == "--repo";
        if (repository || args[i] == "--file") syw.Open(args[++i].toStdString(), repository);
    }

    // Main loop of the application (ends when SYW::Quit is called)
    return app.exec();
}

/// @details libgit2 is reference counted: each session holds one init, released by the destructor.
SYW::SYW(/* args */)
{
    GitInit = git_libgit2_init();
}

SYW::~SYW()
{
    if (GitInit >= 0) git_libgit2_shutdown();
}

/**
 * @details Formats `fmt` into a 2 KiB buffer with vsnprintf() (truncating), then fills `err.level`,
 * `err.msg` and `err.data`. Does not publish.
 */
void SYW::SetErr(lvl level, const char* msg, const char* fmt, ...)
{
    char buf[2048];

    buf[0] = '\0';
    if (fmt) {
        va_list ap;
        va_start(ap, fmt);
        vsnprintf(buf, sizeof buf, fmt, ap);
        va_end(ap);
    }
    err.level = level;
    err.msg = msg;
    err.data = buf;
}

/**
 * @details Uses `goto done` so that every exit path, success or failure, publishes `err` exactly once.
 * On any failure after @ref CurrentFile was set, it is cleared again so the session returns to "no file
 * open". Command lines are built with snprintf() and checked for truncation.
 */
void SYW::Open(const std::string& file, bool repository)
{
    std::string abs;
    FILE* fp;
    char cmd[8192];
    int n;

    err = Error();

    if (CurrentFile[0]) {
        SetErr(WARN, "An editor is already running", "%s", CurrentFile);
        goto done;
    }
    if (file.empty()) {
        SetErr(ERR, "No file name given", nullptr);
        goto done;
    }

    abs = AbsPath(file);
    if (abs.size() >= sizeof CurrentFile) {
        SetErr(ERR, "File path too long", "%zu characters (max %zu): %s",
               abs.size(), sizeof CurrentFile - 1, abs.c_str());
        goto done;
    }

    if (!repository) {
        fp = fopen(abs.c_str(), "rb");
        if (!fp) {
            SetErr(ERR, "Cannot open file", "%s: %s", abs.c_str(), strerror(errno));
            goto done;
        }
        fclose(fp);
    }

    if (!(repository ? CdToRepo(abs) : CdToFile(abs))) {
        SetErr(ERR, "Cannot enter the selected directory", "%s", abs.c_str());
        goto done;
    }

    snprintf(CurrentFile, sizeof CurrentFile, "%s", abs.c_str());

    // The root DOCX/MD files are presumed to live in a root git repo; check before editing.
    if (!RefreshLog()) {
        CurrentFile[0] = '\0';
        goto done;
    }

    // Reapply user defaults before reading this repository's overrides on a retry.
    if ((!DefaultConfigPath.empty() && !LoadConfig()) || !LoadDocConfig()) {
        CurrentFile[0] = '\0';
        return;                         // configuration routines already published the error
    }

    if (online) {
        const std::string target = RepoRoot + "/" + exportName + ".md";
        if (target.size() >= sizeof CurrentFile) {
            SetErr(ERR, "Markdown path too long", "%s", target.c_str());
        } else {
            snprintf(CurrentFile, sizeof CurrentFile, "%s", target.c_str());
            if (OpenBrowser()) {
                OnOpened();
                return;
            }
            if (!err) SetErr(ERR, "Could not start the online editor", "%s", link.c_str());
        }
        CurrentFile[0] = '\0';
        goto done;
    }
    if (repository) {
        SetErr(ERR, "Choose an online editor in File > Configure", "%s", DocConfigPath.c_str());
        CurrentFile[0] = '\0';
        goto done;
    }

    n = snprintf(cmd, sizeof cmd, editor.c_str(), CurrentFile);
    if (n < 0 || (size_t)n >= sizeof cmd) {
        SetErr(ERR, "Editor command too long", "%s", CurrentFile);
        CurrentFile[0] = '\0';
        goto done;
    }

    EditorPID = LaunchEditor(cmd);
    if (EditorPID == 0) {
        if (!err) SetErr(ERR, "Could not launch the editor", "%s", cmd);
        CurrentFile[0] = '\0';
        goto done;
    }

    OnOpened();

done:
    MSG_ERR(err);
}

/**
 * @details Uses `goto done` (stop, report). The only shell call left is the @ref to_Markdown conversion;
 * staging and committing are done by CommitFiles() with libgit2 (it also asks for the commit message, and
 * only when something changed). After a successful commit and the log refresh, Push() runs if @ref auto_push
 * is on and a repo is associated (@ref git_repo set, or a remote exists).
 */
void SYW::Save()
{
    std::string base, out;
    std::vector<std::string> files;
    char cmd[8192], md[4096];
    int n, rc;
    bool committed = false;

    if (CurrentFile[0] == '\0') return;
    err = Error();

    files.push_back(CurrentFile);
    if (!online) {
        // --- DOCX -> Markdown ---
        base = BasePath(CurrentFile);
        n = snprintf(cmd, sizeof cmd, to_Markdown.c_str(), base.c_str(), base.c_str());
        if (n < 0 || (size_t)n >= sizeof cmd) {
            SetErr(ERR, "Markdown conversion command too long", "%s", base.c_str());
            goto done;
        }

        rc = Shell(cmd, out);
        if (rc != 0) {
            SetErr(ERR, "Markdown conversion failed", "exit code %d\n%s\n%s", rc, cmd, out.c_str());
            goto done;
        }

        n = snprintf(md, sizeof md, "%s.md", base.c_str());
        if (n < 0 || (size_t)n >= sizeof md) {
            SetErr(ERR, "Markdown file name too long", "%s", base.c_str());
            goto done;
        }
        files.push_back(md);
    }

    // --- git add + git commit -- <files> (libgit2) ---
    if (!CommitFiles(files, committed)) goto done;

    RefreshLog();   // sets err itself on failure

    // Auto push: only for a document with an associated repo (git_repo set, or a remote exists), so a document
    // that was never published stays quiet. Push() clears and publishes err itself; keep ours for the end.
    if (committed && auto_push && (!git_repo.empty() || HasRemote())) {
        Error kept = err;
        std::string summary;
        if (Push(summary) && !summary.empty()) OnStatus(summary);
        err = kept;
    }

done:
    OnSaved();      // GUI update / re-arm the file watcher, even after an error
    MSG_ERR(err);
}

/**
 * @details Save() publishes its own error, so Exit() always proceeds to clear EditorPID and quit.
 */
void SYW::Exit()
{
    if (!online) Save();
    EditorPID = 0;
    Quit();
}

/**
 * @details FileAtCommit() validates its arguments and publishes its own errors, so a failure there returns
 * immediately without a second message. A failure of the DiffHtml hook is recorded here, with the hook's
 * explanation (it puts it in `html`) as `err.data`.
 */
bool SYW::DiffFiles(const std::string& oldHash, const std::string& oldPath,
                    const std::string& newHash, const std::string& newPath, std::string& html)
{
    std::string oldText, newText;

    err = Error();
    html.clear();

    if (!FileAtCommit(oldHash, oldPath, oldText)) return false;     // error already published
    if (!FileAtCommit(newHash, newPath, newText)) return false;

    if (!DiffHtml(oldText, newText, DiffLevel, html)) {
        SetErr(ERR, "Could not compute the diff", "%s", html.c_str());
        html.clear();
        MSG_ERR(err);
        return false;
    }
    return true;
}

// ---------------------------------------------------------------------------------------------------
// Configuration files
// ---------------------------------------------------------------------------------------------------

namespace {
/// A string setting stored as `<name>text</name>` under the `<SYW>` root.
struct ConfigKey { const char* name; std::string SYW::* member; };
const ConfigKey ConfigKeys[] = {
    { "git_server",  &SYW::git_server  },
    { "git_user",    &SYW::git_user    },
    { "git_repo",    &SYW::git_repo    },     // per document: only the per-document file writes it
    { "to_Markdown", &SYW::to_Markdown },
};
const char* const DiffLevelNames[] = { "Word", "Line", "Paragraph" };   // index == SYW::diffLevel

/// Text with the five XML special characters replaced by entities.
std::string XmlEscape(const std::string& s)
{
    std::string out;
    size_t i;

    out.reserve(s.size() + 16);
    for (i = 0; i < s.size(); ++i) {
        switch (s[i]) {
        case '&':  out += "&amp;";  break;
        case '<':  out += "&lt;";   break;
        case '>':  out += "&gt;";   break;
        case '"':  out += "&quot;"; break;
        case '\'': out += "&apos;"; break;
        default:   out += s[i];
        }
    }
    return out;
}

/// Case-insensitive match of `text` (surrounding white space ignored) against the diff level names.
bool ParseDiffLevel(const char* text, SYW::diffLevel& level)
{
    char word[32];
    int i;
    size_t k;

    if (sscanf(text, "%31s", word) != 1) return false;
    for (i = 0; i < 3; ++i) {
        const char* name = DiffLevelNames[i];
        if (strlen(name) != strlen(word)) continue;
        for (k = 0; name[k] && tolower((unsigned char)name[k]) == tolower((unsigned char)word[k]); ++k) {}
        if (!name[k]) { level = (SYW::diffLevel)i; return true; }
    }
    return false;
}

/// Parse `1/0`, `true/false`, `yes/no`, `on/off` (case-insensitive, white space ignored).
bool ParseBool(const char* text, bool& value)
{
    static const char* const yes[] = { "1", "true", "yes", "on" };
    static const char* const no[]  = { "0", "false", "no", "off" };
    char word[16];
    size_t k;
    int i;

    if (sscanf(text, "%15s", word) != 1) return false;
    for (k = 0; word[k]; ++k) word[k] = (char)tolower((unsigned char)word[k]);
    for (i = 0; i < 4; ++i) {
        if (strcmp(word, yes[i]) == 0) { value = true;  return true; }
        if (strcmp(word, no[i]) == 0)  { value = false; return true; }
    }
    return false;
}

/// `/SYW/<key>` exists in the document?
bool HasKey(XmlDoc& xd, const char* key)
{
    char q[128];
    snprintf(q, sizeof q, "/SYW/%s", key);
    return xd.XPath<bool>(q);
}

/// Text of `/SYW/<key>`.
std::string KeyText(XmlDoc& xd, const char* key)
{
    char q[128];
    snprintf(q, sizeof q, "string(/SYW/%s)", key);
    return xd.XPath<std::string>(q);
}
}

/**
 * @details Opens the file with the XmlDoc constructor (parse errors arrive in `XmlDoc::err`), checks the root
 * element, then for every key that is present copies its text into the member. `diffLevel` is matched
 * case-insensitively against `Word`, `Line`, `Paragraph`; anything else is an error and leaves @ref DiffLevel
 * unchanged. Keys are applied one by one, so an error part-way leaves the earlier keys applied.
 */
bool SYW::ReadConfigFile(const char* path)
{
    char cmd[256];
    int k;

    XmlDoc xd(path);
    if (xd.err) {
        SetErr(ERR, "Cannot parse the configuration file", "%s\n%s", path, xd.err.msg.c_str());
        return false;
    }
    if (!xd.XPath<bool>("/SYW")) {
        SetErr(ERR, "Not a SYW configuration file (root element must be <SYW>)", "%s", path);
        return false;
    }

    for (k = 0; k < (int)(sizeof ConfigKeys / sizeof ConfigKeys[0]); ++k) {
        if (!HasKey(xd, ConfigKeys[k].name)) continue;
        const std::string text = KeyText(xd, ConfigKeys[k].name);
        if (xd.err) {
            SetErr(ERR, "Cannot read a configuration value", "%s: %s\n%s", path, ConfigKeys[k].name, xd.err.msg.c_str());
            return false;
        }
        this->*(ConfigKeys[k].member) = text;
    }

    if (HasKey(xd, "editor")) {
        online = xd.XPath<bool>("/SYW/editor[@online='1']");
        if (online) {
            browser = xd.XPath<std::string>("string(/SYW/editor/browser)");
            link = xd.XPath<std::string>("string(/SYW/editor/link)");
            exportName = xd.XPath<std::string>("string(/SYW/editor/name/@value)");
        } else {
            editor = KeyText(xd, "editor");
        }
    }

    if (HasKey(xd, "diffLevel")) {
        const std::string text = KeyText(xd, "diffLevel");
        diffLevel level;
        if (xd.err) {
            SetErr(ERR, "Cannot read a configuration value", "%s: diffLevel\n%s", path, xd.err.msg.c_str());
            return false;
        }
        if (!ParseDiffLevel(text.c_str(), level)) {
            snprintf(cmd, sizeof cmd, "%.200s", text.c_str());
            SetErr(ERR, "Invalid diffLevel (use Word, Line or Paragraph)", "%s: \"%s\"", path, cmd);
            return false;
        }
        DiffLevel = level;
    }

    if (HasKey(xd, "auto_push")) {            // <auto_push value="1"/>  (element text is accepted too)
        std::string text = xd.XPath<std::string>("string(/SYW/auto_push/@value)");
        if (!xd.err && text.empty()) text = KeyText(xd, "auto_push");
        bool value = false;
        if (xd.err) {
            SetErr(ERR, "Cannot read a configuration value", "%s: auto_push\n%s", path, xd.err.msg.c_str());
            return false;
        }
        if (!ParseBool(text.c_str(), value)) {
            snprintf(cmd, sizeof cmd, "%.200s", text.c_str());
            SetErr(ERR, "Invalid auto_push (use value=\"1\" or value=\"0\")", "%s: \"%s\"", path, cmd);
            return false;
        }
        auto_push = value;
    }
    return true;
}

/**
 * @details If the file exists it is opened and every key is either replaced with XmlNode::parse() (an element's
 * text is changed by replacing the element) or added with XmlNode::AddChild(); elements this program does
 * not know are left alone. Otherwise a new document is built from a minimal string with the string
 * constructor and given its filename by `Save(path)`. All text is XML-escaped.
 */
bool SYW::WriteConfigFile(const char* path, bool document)
{
    std::string el[8];
    const char* names[8];
    bool keepExisting[8] = { false, false, false, false, false, false, false, false };   // add if missing, never overwrite
    FILE* fp;
    int k, nstr, count;

    nstr = 0;
    for (k = 0; k < (int)(sizeof ConfigKeys / sizeof ConfigKeys[0]); ++k) {
        names[nstr] = ConfigKeys[k].name;
        if (!document && strcmp(names[nstr], "git_repo") == 0) {
            // The repository belongs to one document: the default file only declares an empty <git_repo/>
            // (and keeps whatever the user wrote there), it never receives this document's value.
            el[nstr] = "<git_repo/>";
            keepExisting[nstr] = true;
        } else {
            el[nstr] = std::string("<") + names[nstr] + ">" + XmlEscape(this->*(ConfigKeys[k].member)) + "</" + names[nstr] + ">";
        }
        ++nstr;
    }
    names[nstr] = "editor";
    if (online) {
        el[nstr] = "<editor online=\"1\"><browser>" + XmlEscape(browser) + "</browser><link>"
                 + XmlEscape(link) + "</link><name value=\"" + XmlEscape(exportName) + "\"/></editor>";
    } else {
        el[nstr] = "<editor>" + XmlEscape(editor) + "</editor>";
    }
    ++nstr;
    names[nstr] = "diffLevel";
    el[nstr] = std::string("<diffLevel>") + DiffLevelNames[DiffLevel] + "</diffLevel>";
    names[nstr + 1] = "auto_push";
    el[nstr + 1] = auto_push ? "<auto_push value=\"1\"/>" : "<auto_push value=\"0\"/>";
    count = nstr + 2;

    fp = fopen(path, "rb");
    if (fp) {                                               // update in place
        fclose(fp);
        XmlDoc xd(path);
        if (xd.err) {
            SetErr(ERR, "Cannot parse the configuration file", "%s\n%s", path, xd.err.msg.c_str());
            return false;
        }
        if (!xd.XPath<bool>("/SYW")) {
            SetErr(ERR, "Not a SYW configuration file (root element must be <SYW>)", "%s", path);
            return false;
        }
        for (k = 0; k < count; ++k) {
            char q[128];
            snprintf(q, sizeof q, "/SYW/%s", names[k]);
            if (HasKey(xd, names[k])) {
                if (keepExisting[k]) continue;
                XmlNode n = xd.XPath<XmlNode>(q);
                if (!n.err) n.parse(el[k]);
                if (n.err) {
                    SetErr(ERR, "Cannot update a configuration value", "%s: %s\n%s", path, names[k], n.err.msg.c_str());
                    return false;
                }
            } else {
                XmlNode root = xd.XPath<XmlNode>("/SYW");
                if (!root.err) root.AddChild(el[k]);
                if (root.err) {
                    SetErr(ERR, "Cannot add a configuration value", "%s: %s\n%s", path, names[k], root.err.msg.c_str());
                    return false;
                }
            }
        }
        xd.Save();
        if (xd.err) {
            SetErr(ERR, "Cannot write the configuration file", "%s\n%s", path, xd.err.msg.c_str());
            return false;
        }
        return true;
    }

    std::string xml = "<SYW>";                              // new file
    for (k = 0; k < count; ++k) xml += el[k];
    xml += "</SYW>";
    XmlDoc nd(xml);                                         // std::string: parsed from memory
    if (nd.err) {
        SetErr(ERR, "Cannot build the configuration document", "%s", nd.err.msg.c_str());
        return false;
    }
    nd.Save(path);                                          // gives the document its filename
    if (nd.err) {
        SetErr(ERR, "Cannot write the configuration file", "%s\n%s", path, nd.err.msg.c_str());
        return false;
    }
    return true;
}

/// @details Path is `<HomeDir()>/.syw.xml`. A file that does not exist yet is created from the current values.
bool SYW::LoadConfig()
{
    std::string home = HomeDir();
    FILE* fp;
    bool ok = false;

    err = Error();

    if (home.empty()) {
        SetErr(WARN, "Cannot find the home directory, using the built-in settings", nullptr);
        goto done;
    }
    DefaultConfigPath = home + "/.syw.xml";

    fp = fopen(DefaultConfigPath.c_str(), "rb");
    if (fp) {
        fclose(fp);
        if (!ReadConfigFile(DefaultConfigPath.c_str())) goto done;
    } else if (errno == ENOENT) {
        if (!WriteConfigFile(DefaultConfigPath.c_str(), false)) goto done;
    } else {
        SetErr(ERR, "Cannot open the configuration file", "%s: %s", DefaultConfigPath.c_str(), strerror(errno));
        goto done;
    }
    ok = true;

done:
    MSG_ERR(err);
    return ok;
}

/**
 * @details GitDir() gives the real git directory (also for worktrees and submodules, where `.git` is a
 * file); the configuration file is `.syw.xml` inside it, so it is never part of a commit.
 */
bool SYW::LoadDocConfig()
{
    std::string dir;
    FILE* fp;
    bool ok = false;

    err = Error();
    DocConfigPath.clear();

    if (!GitDir(dir)) goto done;
    DocConfigPath = dir + "/.syw.xml";

    fp = fopen(DocConfigPath.c_str(), "rb");
    if (fp) {
        fclose(fp);
        if (!ReadConfigFile(DocConfigPath.c_str())) goto done;
    }
    ok = true;

done:
    MSG_ERR(err);
    return ok;
}

bool SYW::SaveConfig(configScope scope)
{
    const std::string& path = (scope == ConfigDocument) ? DocConfigPath : DefaultConfigPath;
    bool ok = false;

    err = Error();

    if (path.empty()) {
        SetErr(ERR, scope == ConfigDocument ? "No document is open" : "The home directory is unknown",
               "There is no configuration file to write to.");
        goto done;
    }
    ok = WriteConfigFile(path.c_str(), scope == ConfigDocument);

done:
    MSG_ERR(err);
    return ok;
}

// ---------------------------------------------------------------------------------------------------
// Git (libgit2)
//
// The repository is opened from the current directory (searching upwards, like git) at the start of each
// operation and closed at its end. Every libgit2 object is declared at the top of its function as nullptr
// and freed at `done:`. Failures record the libgit2 return code and git_error_last()'s message in `data`.
// ---------------------------------------------------------------------------------------------------

namespace {

#ifdef _WIN32
#define strncasecmp _strnicmp
#endif

/// libgit2's message for the most recent failure on this thread; never null.
const char* GitMsg()
{
    const git_error* e = git_error_last();
    return (e && e->message && e->message[0]) ? e->message : "no message from libgit2";
}

/// True if `s` is 1-64 hexadecimal digits (a git object name, or an abbreviation of one).
bool IsHexHash(const std::string& s)
{
    size_t i;

    if (s.empty() || s.size() > 64) return false;
    for (i = 0; i < s.size(); ++i)
        if (!isxdigit((unsigned char)s[i])) return false;
    return true;
}

} // namespace

/// Open the repository containing the current directory. Sets `err` on failure.
bool SYW::OpenRepo(git_repository** repo)
{
    int rc;

    *repo = nullptr;
    if (GitInit < 0) {
        SetErr(ERR, "libgit2 could not be initialised", "git_libgit2_init() returned %d", GitInit);
        return false;
    }
    rc = git_repository_open_ext(repo, ".", 0, nullptr);
    if (rc == GIT_ENOTFOUND) {
        SetErr(ERR, "Not in a git repository", "%s\n%s", CurrentFile, GitMsg());
        return false;
    }
    if (rc < 0) {
        SetErr(ERR, "Cannot open the git repository", "%s\nlibgit2 error %d: %s", CurrentFile, rc, GitMsg());
        *repo = nullptr;
        return false;
    }
    return true;
}

/// Look up a commit from a (possibly abbreviated) hexadecimal hash. Sets `err` on failure.
bool SYW::LookupCommit(git_repository* repo, const std::string& hash, git_commit** commit)
{
    git_object* obj = nullptr;
    git_object* peeled = nullptr;
    int rc;
    bool ok = false;

    *commit = nullptr;
    if (!IsHexHash(hash)) {
        SetErr(ERR, "Invalid commit hash", "\"%s\"", hash.c_str());
        return false;
    }
    rc = git_revparse_single(&obj, repo, hash.c_str());
    if (rc < 0) {
        SetErr(ERR, rc == GIT_EAMBIGUOUS ? "Ambiguous commit hash" : "Unknown commit",
                 "%s\nlibgit2 error %d: %s", hash.c_str(), rc, GitMsg());
        goto done;
    }
    rc = git_object_peel(&peeled, obj, GIT_OBJECT_COMMIT);
    if (rc < 0) {
        SetErr(ERR, "Not a commit", "%s\nlibgit2 error %d: %s", hash.c_str(), rc, GitMsg());
        goto done;
    }
    *commit = (git_commit*)peeled;
    peeled = nullptr;
    ok = true;

done:
    git_object_free(peeled);
    git_object_free(obj);
    return ok;
}

/// Hash, date, author, subject and message of `c`, formatted like `git log --date=short %h %ad %an %s %B`.
bool SYW::DescribeCommit(git_commit* c, GitCommit& gc)
{
    git_buf shortId = GIT_BUF_INIT;
    const git_signature* author;
    const char* text;
    struct tm* tm;
    time_t when;
    char date[32];
    int rc;
    bool ok = false;

    rc = git_object_short_id(&shortId, (const git_object*)c);
    if (rc < 0 || !shortId.ptr) {
        SetErr(ERR, "Cannot abbreviate a commit hash", "%s\nlibgit2 error %d: %s",
                 git_oid_tostr_s(git_commit_id(c)), rc, GitMsg());
        goto done;
    }
    gc.hash = shortId.ptr;

    author = git_commit_author(c);
    if (!author) {
        SetErr(ERR, "Commit has no author", "%s", gc.hash.c_str());
        goto done;
    }
    // --date=short shows the date in the author's own time zone.
    when = (time_t)(author->when.time + (git_time_t)author->when.offset * 60);
    tm = gmtime(&when);
    if (!tm || strftime(date, sizeof date, "%Y-%m-%d", tm) == 0) {
        SetErr(ERR, "Cannot format a commit date", "%s: %lld", gc.hash.c_str(), (long long)author->when.time);
        goto done;
    }
    gc.date = date;
    gc.author = author->name ? author->name : "";

    text = git_commit_summary(c);           // %s: first paragraph, lines joined with spaces
    if (!text) {
        SetErr(ERR, "Cannot read a commit subject", "%s\n%s", gc.hash.c_str(), GitMsg());
        goto done;
    }
    gc.subject = text;
    text = git_commit_message(c);           // %B
    gc.message = text ? text : "";
    ok = true;

done:
    git_buf_dispose(&shortId);
    return ok;
}

/**
 * Files changed by `c`, like `git log --name-status`: compared with the first parent (with the empty tree
 * for a root commit), renames detected (`R086<TAB>old<TAB>new` split as status `R086`, path `old<TAB>new`).
 * Merge commits list no files, as in plain `git log`.
 */
bool SYW::ChangedFiles(git_repository* repo, git_commit* c, std::vector<GitFile>& files)
{
    git_commit* parent = nullptr;
    git_tree* tree = nullptr;
    git_tree* parentTree = nullptr;
    git_diff* diff = nullptr;
    git_diff_options opts;
    git_diff_find_options find;
    const git_diff_delta* d;
    char status[16];
    size_t i, n;
    int rc;
    bool ok = false;

    if (git_commit_parentcount(c) > 1) return true;

    rc = git_commit_tree(&tree, c);
    if (rc < 0) {
        SetErr(ERR, "Cannot read a commit tree", "%s\nlibgit2 error %d: %s", git_oid_tostr_s(git_commit_id(c)), rc, GitMsg());
        goto done;
    }
    if (git_commit_parentcount(c) == 1) {
        rc = git_commit_parent(&parent, c, 0);
        if (rc == 0) rc = git_commit_tree(&parentTree, parent);
        if (rc < 0) {
            SetErr(ERR, "Cannot read a parent commit", "%s\nlibgit2 error %d: %s", git_oid_tostr_s(git_commit_id(c)), rc, GitMsg());
            goto done;
        }
    }

    rc = git_diff_options_init(&opts, GIT_DIFF_OPTIONS_VERSION);
    if (rc == 0) rc = git_diff_tree_to_tree(&diff, repo, parentTree, tree, &opts);
    if (rc == 0) rc = git_diff_find_options_init(&find, GIT_DIFF_FIND_OPTIONS_VERSION);
    if (rc == 0) {
        find.flags = GIT_DIFF_FIND_RENAMES;     // git's default since 2.9 (diff.renames=true)
        rc = git_diff_find_similar(diff, &find);
    }
    if (rc < 0) {
        SetErr(ERR, "Cannot list the files of a commit", "%s\nlibgit2 error %d: %s", git_oid_tostr_s(git_commit_id(c)), rc, GitMsg());
        goto done;
    }

    n = git_diff_num_deltas(diff);
    for (i = 0; i < n; ++i) {
        d = git_diff_get_delta(diff, i);
        if (!d) continue;
        GitFile f;
        if (d->status == GIT_DELTA_RENAMED || d->status == GIT_DELTA_COPIED) {
            snprintf(status, sizeof status, "%c%03u", git_diff_status_char(d->status), (unsigned)d->similarity);
            f.path = std::string(d->old_file.path ? d->old_file.path : "") + "\t" + (d->new_file.path ? d->new_file.path : "");
        } else {
            snprintf(status, sizeof status, "%c", git_diff_status_char(d->status));
            const char* p = (d->status == GIT_DELTA_DELETED) ? d->old_file.path : d->new_file.path;
            f.path = p ? p : "";
        }
        f.status = status;
        files.push_back(std::move(f));
    }
    ok = true;

done:
    git_diff_free(diff);
    git_tree_free(parentTree);
    git_tree_free(tree);
    git_commit_free(parent);
    return ok;
}

/// At most @ref LogLimit commits of local branch `branch`, newest first (`git log <branch> -n <LogLimit>`).
bool SYW::BranchLog(git_repository* repo, const std::string& branch, std::vector<GitCommit>& commits)
{
    git_revwalk* walk = nullptr;
    git_commit* c = nullptr;
    git_oid oid;
    char refname[1024];
    int rc = 0, n, count = 0;
    bool ok = false;

    n = snprintf(refname, sizeof refname, "refs/heads/%s", branch.c_str());
    if (n < 0 || (size_t)n >= sizeof refname) {
        SetErr(ERR, "Branch name too long", "%s", branch.c_str());
        goto done;
    }
    rc = git_revwalk_new(&walk, repo);
    if (rc == 0) rc = git_revwalk_sorting(walk, GIT_SORT_TOPOLOGICAL | GIT_SORT_TIME);   // newest first, children before parents
    if (rc == 0) rc = git_revwalk_push_ref(walk, refname);
    if (rc < 0) {
        SetErr(ERR, "Cannot read the history of a branch", "%s\nlibgit2 error %d: %s", refname, rc, GitMsg());
        goto done;
    }

    while (count < LogLimit && (rc = git_revwalk_next(&oid, walk)) == 0) {
        rc = git_commit_lookup(&c, repo, &oid);
        if (rc < 0) {
            SetErr(ERR, "Cannot read a commit", "%s: %s\nlibgit2 error %d: %s", refname, git_oid_tostr_s(&oid), rc, GitMsg());
            goto done;
        }
        GitCommit gc;
        if (!DescribeCommit(c, gc) || !ChangedFiles(repo, c, gc.files)) goto done;
        commits.push_back(std::move(gc));
        git_commit_free(c);
        c = nullptr;
        ++count;
    }
    if (rc < 0 && rc != GIT_ITEROVER) {
        SetErr(ERR, "Cannot walk the history of a branch", "%s\nlibgit2 error %d: %s", refname, rc, GitMsg());
        goto done;
    }
    ok = true;

done:
    git_commit_free(c);
    git_revwalk_free(walk);
    return ok;
}

/**
 * libgit2 credential callback (`payload` is the SYW object): SSH agent, then `~/.ssh` key files without
 * passphrase, for SSH; the @ref GetCredentials hook, at most 3 times, for HTTPS. Giving up returns
 * GIT_EUSER with the reason in @ref PushWhy.
 */
int SYW::CredentialCallback(git_credential** out, const char* url, const char* userFromUrl, unsigned int allowed, void* payload)
{
    static const char* const keys[] = { "id_ed25519", "id_ecdsa", "id_rsa" };
    SYW& s = *(SYW*)payload;
    const char* sshUser = (userFromUrl && *userFromUrl) ? userFromUrl : "git";
    char priv[4096], pub[4200];
    FILE* fp;
    int n;

    if (allowed & GIT_CREDENTIAL_USERNAME)              // SSH asks for the user name first
        return git_credential_username_new(out, sshUser);

    if (allowed & GIT_CREDENTIAL_SSH_KEY) {
        if (s.PushSshTries == 0) {
            ++s.PushSshTries;
            if (git_credential_ssh_key_from_agent(out, sshUser) == 0) return 0;
        }
        while (s.PushSshTries >= 1 && s.PushSshTries <= 3) {
            const char* key = keys[s.PushSshTries - 1];
            ++s.PushSshTries;
            n = snprintf(priv, sizeof priv, "%s/.ssh/%s", s.HomeDir().c_str(), key);
            if (n < 0 || (size_t)n >= sizeof priv) continue;
            fp = fopen(priv, "rb");
            if (!fp) continue;
            fclose(fp);
            snprintf(pub, sizeof pub, "%s.pub", priv);
            fp = fopen(pub, "rb");
            if (fp) fclose(fp);
            if (git_credential_ssh_key_new(out, sshUser, fp ? pub : nullptr, priv, "") == 0) return 0;
        }
        s.PushWhy = "SSH: no key was accepted (tried the SSH agent, then ~/.ssh/id_ed25519, id_ecdsa and id_rsa "
                    "without passphrase). Unlock your key in an SSH agent before starting SYW.";
        return GIT_EUSER;
    }

    if (allowed & GIT_CREDENTIAL_USERPASS_PLAINTEXT) {
        if (s.PushHttpsTries >= 3) {
            s.PushWhy = "HTTPS: the server rejected the credentials 3 times.";
            s.CredUser.clear();
            s.CredSecret.clear();
            return GIT_EUSER;
        }
        if (s.PushHttpsTries > 0 || s.CredSecret.empty()) {     // nothing cached, or the cached set was rejected
            std::string user = s.CredUser;
            std::string secret;
            if (user.empty()) user = (userFromUrl && *userFromUrl) ? userFromUrl : s.git_user;
            s.CredSecret.clear();
            if (!s.GetCredentials(url ? url : "", user, secret) || user.empty() || secret.empty()) {
                s.PushWhy = "HTTPS: no credentials were given.";
                return GIT_EUSER;
            }
            s.CredUser = user;
            s.CredSecret = secret;
        }
        ++s.PushHttpsTries;
        return git_credential_userpass_plaintext_new(out, s.CredUser.c_str(), s.CredSecret.c_str());
    }

    s.PushWhy = "The server asked for an authentication method SYW does not support.";
    return GIT_EUSER;
}

/// libgit2 push callback, once per pushed ref: `status` is null when the server accepted it.
int SYW::PushRefCallback(const char* refname, const char* status, void* payload)
{
    SYW& s = *(SYW*)payload;

    if (status) s.PushRejected += std::string(refname ? refname : "?") + ": " + status + "\n";
    return 0;
}

/// Push one refspec (`refs/heads/x:refs/heads/y`) to the named remote. Sets `err` on failure.
bool SYW::PushRefspec(git_repository* repo, const char* remoteName, const std::string& refspec)
{
    git_remote* remote = nullptr;
    git_push_options opts;
    char* specs[1];
    git_strarray arr;
    const char* url;
    int rc;
    bool ok = false;

    PushSshTries = PushHttpsTries = 0;
    PushWhy.clear();
    PushRejected.clear();
    rc = git_remote_lookup(&remote, repo, remoteName);
    if (rc < 0) {
        SetErr(ERR, "Cannot find the git remote", "%s\nlibgit2 error %d: %s", remoteName, rc, GitMsg());
        goto done;
    }
    url = git_remote_pushurl(remote);
    if (!url) url = git_remote_url(remote);
    if (!url) url = "(no URL)";

    rc = git_push_options_init(&opts, GIT_PUSH_OPTIONS_VERSION);
    if (rc < 0) {
        SetErr(ERR, "Cannot prepare the push", "libgit2 error %d: %s", rc, GitMsg());
        goto done;
    }
    opts.proxy_opts.type = GIT_PROXY_AUTO;          // like git: http.proxy, then HTTPS_PROXY / HTTP_PROXY
    opts.callbacks.credentials = CredentialCallback;
    opts.callbacks.push_update_reference = PushRefCallback;
    opts.callbacks.payload = this;

    specs[0] = (char*)refspec.c_str();
    arr.strings = specs;
    arr.count = 1;
    rc = git_remote_push(remote, &arr, &opts);
    if (rc < 0) {
        if (!PushWhy.empty())
            SetErr(ERR, "git push failed: not signed in", "%s %s\n%s", url, refspec.c_str(), PushWhy.c_str());
        else
            SetErr(ERR, "git push failed", "%s %s\nlibgit2 error %d: %s", url, refspec.c_str(), rc, GitMsg());
        goto done;
    }
    if (!PushRejected.empty()) {
        SetErr(ERR, "The git server refused the push", "%s\n%s(For \"non-fast-forward\": the server has commits "
                 "that are not here; pull them first.)", url, PushRejected.c_str());
        goto done;
    }
    ok = true;

done:
    git_remote_free(remote);
    return ok;
}

// ---------------------------------------------------------------------------------------------------
// History
// ---------------------------------------------------------------------------------------------------

/**
 * @details
 *  1. Opens the repository from the current directory; its working directory is the root (a bare
 *     repository has none and is refused).
 *  2. Reads `HEAD`: a symbolic ref to `refs/heads/<name>` gives the current branch, also when that branch
 *     has no commits yet; anything else is a detached HEAD (empty name).
 *  3. Lists local branches, sorted by name like `git for-each-ref`, current branch first.
 *  4. Walks each branch (BranchLog()), newest first, at most @ref LogLimit commits.
 *
 * Results are collected in temporaries and swapped into the members only when every step succeeded.
 */
bool SYW::RefreshLog()
{
    git_repository* repo = nullptr;
    git_reference* head = nullptr;
    git_reference* ref = nullptr;
    git_branch_iterator* it = nullptr;
    git_branch_t type;
    std::string top, cur;
    std::vector<std::string> names;
    std::vector<GitBranch> branches;
    const char* name;
    const char* target;
    size_t i;
    int rc;
    bool ok = false;

    if (!OpenRepo(&repo)) return false;

    // 1. repository root
    if (git_repository_is_bare(repo) || !git_repository_workdir(repo)) {
        SetErr(ERR, "Bare repositories are not supported", "%s", git_repository_path(repo));
        goto done;
    }
    top = git_repository_workdir(repo);
    while (top.size() > 1 && top.back() == '/') top.pop_back();

    // 2. current branch
    rc = git_reference_lookup(&head, repo, "HEAD");
    if (rc < 0) {
        SetErr(ERR, "Cannot read HEAD", "%s\nlibgit2 error %d: %s", top.c_str(), rc, GitMsg());
        goto done;
    }
    if (git_reference_type(head) == GIT_REFERENCE_SYMBOLIC) {
        target = git_reference_symbolic_target(head);
        if (target && strncmp(target, "refs/heads/", 11) == 0) cur = target + 11;
    }

    // 3. local branches
    rc = git_branch_iterator_new(&it, repo, GIT_BRANCH_LOCAL);
    if (rc < 0) {
        SetErr(ERR, "Cannot list the branches", "%s\nlibgit2 error %d: %s", top.c_str(), rc, GitMsg());
        goto done;
    }
    while ((rc = git_branch_next(&ref, &type, it)) == 0) {
        rc = git_branch_name(&name, ref);
        if (rc < 0 || !name) {
            SetErr(ERR, "Cannot read a branch name", "%s\nlibgit2 error %d: %s",
                   git_reference_name(ref) ? git_reference_name(ref) : "?", rc, GitMsg());
            goto done;
        }
        names.push_back(name);
        git_reference_free(ref);
        ref = nullptr;
    }
    if (rc != GIT_ITEROVER) {
        SetErr(ERR, "Cannot list the branches", "%s\nlibgit2 error %d: %s", top.c_str(), rc, GitMsg());
        goto done;
    }
    std::sort(names.begin(), names.end());
    for (i = 0; i < names.size(); ++i)          // current branch first
        if (names[i] == cur) { std::swap(names[0], names[i]); break; }

    // 4. commits and files of each branch
    for (i = 0; i < names.size(); ++i) {
        GitBranch b;
        b.name = names[i];
        b.current = (b.name == cur);
        if (!BranchLog(repo, b.name, b.commits)) goto done;
        branches.push_back(std::move(b));
    }

    Branches.swap(branches);
    RepoRoot = top;
    CurrentBranch = cur;
    ok = true;

done:
    git_reference_free(ref);
    git_branch_iterator_free(it);
    git_reference_free(head);
    git_repository_free(repo);
    return ok;
}

/// @details Resolves the commit, walks its tree to `path` and returns the blob's bytes unchanged.
bool SYW::FileAtCommit(const std::string& hash, const std::string& path, std::string& content)
{
    git_repository* repo = nullptr;
    git_commit* commit = nullptr;
    git_tree* tree = nullptr;
    git_tree_entry* entry = nullptr;
    git_blob* blob = nullptr;
    const void* raw;
    int rc;
    bool ok = false;

    err = Error();
    content.clear();

    if (!IsHexHash(hash)) {
        SetErr(ERR, "Invalid commit hash", "\"%s\"", hash.c_str());
        goto done;
    }
    if (path.empty()) {
        SetErr(ERR, "No file path given", "commit %s", hash.c_str());
        goto done;
    }
    if (!OpenRepo(&repo) || !LookupCommit(repo, hash, &commit)) goto done;

    rc = git_commit_tree(&tree, commit);
    if (rc < 0) {
        SetErr(ERR, "Cannot read the commit tree", "%s\nlibgit2 error %d: %s", hash.c_str(), rc, GitMsg());
        goto done;
    }
    rc = git_tree_entry_bypath(&entry, tree, path.c_str());
    if (rc < 0) {
        SetErr(ERR, rc == GIT_ENOTFOUND ? "The file is not in that commit" : "Cannot find the file in the commit",
               "%s:%s\nlibgit2 error %d: %s", hash.c_str(), path.c_str(), rc, GitMsg());
        goto done;
    }
    if (git_tree_entry_type(entry) != GIT_OBJECT_BLOB) {
        SetErr(ERR, "Not a file in that commit", "%s:%s", hash.c_str(), path.c_str());
        goto done;
    }
    rc = git_blob_lookup(&blob, repo, git_tree_entry_id(entry));
    if (rc < 0) {
        SetErr(ERR, "Cannot read the file from the repository", "%s:%s\nlibgit2 error %d: %s", hash.c_str(), path.c_str(), rc, GitMsg());
        goto done;
    }
    raw = git_blob_rawcontent(blob);
    if (raw) content.assign((const char*)raw, (size_t)git_blob_rawsize(blob));
    ok = true;

done:
    git_blob_free(blob);
    git_tree_entry_free(entry);
    git_tree_free(tree);
    git_commit_free(commit);
    git_repository_free(repo);
    MSG_ERR(err);
    return ok;
}

/**
 * @details Compares committer times. Commits made in the same second are ordered by ancestry: if `a`
 * descends from `b`, `b` is older. Commits on unrelated branches are ordered by time alone.
 */
bool SYW::OrderCommits(const std::string& a, const std::string& b, bool& bIsOlder)
{
    git_repository* repo = nullptr;
    git_commit* ca = nullptr;
    git_commit* cb = nullptr;
    git_time_t ta, tb;
    int rc;
    bool ok = false;

    err = Error();
    bIsOlder = false;

    if (!OpenRepo(&repo) || !LookupCommit(repo, a, &ca) || !LookupCommit(repo, b, &cb)) goto done;

    ta = git_commit_time(ca);
    tb = git_commit_time(cb);
    if (ta == tb && !git_oid_equal(git_commit_id(ca), git_commit_id(cb))) {
        rc = git_graph_descendant_of(repo, git_commit_id(ca), git_commit_id(cb));
        if (rc < 0) {
            SetErr(ERR, "Cannot compare the commits' ancestry", "%s %s\nlibgit2 error %d: %s", a.c_str(), b.c_str(), rc, GitMsg());
            goto done;
        }
        bIsOlder = (rc == 1);
    } else {
        bIsOlder = tb < ta;
    }
    ok = true;

done:
    git_commit_free(cb);
    git_commit_free(ca);
    git_repository_free(repo);
    MSG_ERR(err);
    return ok;
}

// ---------------------------------------------------------------------------------------------------
// Commit
// ---------------------------------------------------------------------------------------------------

/**
 * @details
 *  1. Refuses a repository in the middle of a merge, rebase, cherry-pick etc. (git would too).
 *  2. Makes each path relative to the repository root, both sides through the @ref CanonicalPath hook.
 *  3. `git add`: adds each file to the index (a missing file is removed from it), writes the index.
 *  4. `git diff --cached --quiet -- <files>`: HEAD's tree against the index, limited to the files
 *     (literal paths, no wildcards). No difference: done, nothing to commit.
 *  5. Asks @ref GetCommitMessage; cleans the message like `git commit -F` (git_message_prettify: trailing
 *     white space, surrounding and repeated blank lines).
 *  6. `-- <files>`: builds the commit's tree in a separate in-memory index, from HEAD's tree plus the
 *     index entries of exactly these files, so other staged changes stay out of the commit.
 *  7. Creates the commit on HEAD with author = committer = `user.name` / `user.email`. If git knows no author,
 *     @ref GetIdentity is asked once and the answer is stored in the repository's `.git/config`.
 *
 * git hooks (`pre-commit` etc.) are not run: libgit2 does not run programs.
 */
bool SYW::CommitFiles(const std::vector<std::string>& files, bool& committed)
{
    git_repository* repo = nullptr;
    git_index* index = nullptr;
    git_index* only = nullptr;
    git_reference* head = nullptr;
    git_object* headObj = nullptr;
    git_commit* parent = nullptr;
    git_tree* headTree = nullptr;
    git_tree* tree = nullptr;
    git_diff* diff = nullptr;
    git_signature* sig = nullptr;
    git_config* cfg = nullptr;
    git_buf clean = GIT_BUF_INIT;
    git_diff_options opts;
    git_oid treeId, commitId;
    const git_index_entry* entry;
    const git_commit* parents[1];
    std::vector<std::string> rel;
    std::vector<char*> specs;
    std::string root, path, msg, who, mail;
    FILE* fp;
    size_t i;
    int rc, state;
    bool ok = false;

    committed = false;
    if (files.empty()) return true;
    if (!OpenRepo(&repo)) return false;

    // 1. no commit in the middle of another operation
    state = git_repository_state(repo);
    if (state != GIT_REPOSITORY_STATE_NONE) {
        SetErr(ERR, "The repository is in the middle of a merge, rebase or similar operation",
               "git_repository_state() = %d. Finish or abort it with git first.", state);
        goto done;
    }
    if (!git_repository_workdir(repo)) {
        SetErr(ERR, "Bare repositories are not supported", "%s", git_repository_path(repo));
        goto done;
    }

    // 2. paths relative to the repository root
    root = git_repository_workdir(repo);
    while (root.size() > 1 && root.back() == '/') root.pop_back();
    root = CanonicalPath(root);
    if (root.empty()) {
        SetErr(ERR, "Cannot resolve the repository directory", "%s", git_repository_workdir(repo));
        goto done;
    }
    if (root.back() != '/') root += '/';
    for (i = 0; i < files.size(); ++i) {
        path = CanonicalPath(files[i]);
        if (path.empty()) {
            SetErr(ERR, "Cannot resolve a file path", "%s", files[i].c_str());
            goto done;
        }
#if defined(_WIN32) || defined(__APPLE__)       // case-insensitive file systems (Windows, macOS, iPadOS)
        if (path.size() <= root.size() || strncasecmp(path.c_str(), root.c_str(), root.size()) != 0) {
#else
        if (path.size() <= root.size() || strncmp(path.c_str(), root.c_str(), root.size()) != 0) {
#endif
            SetErr(ERR, "The file is not inside the git repository", "%s\nrepository: %s", path.c_str(), root.c_str());
            goto done;
        }
        rel.push_back(path.substr(root.size()));
    }

    // 3. git add
    rc = git_repository_index(&index, repo);
    if (rc < 0) {
        SetErr(ERR, "Cannot open the git index", "%s\nlibgit2 error %d: %s", root.c_str(), rc, GitMsg());
        goto done;
    }
    for (i = 0; i < rel.size(); ++i) {
        fp = fopen(files[i].c_str(), "rb");
        if (fp) {
            fclose(fp);
            rc = git_index_add_bypath(index, rel[i].c_str());
        } else if (errno == ENOENT) {
            rc = git_index_remove_bypath(index, rel[i].c_str());
        } else {
            SetErr(ERR, "Cannot read a file to commit", "%s: %s", files[i].c_str(), strerror(errno));
            goto done;
        }
        if (rc < 0) {
            SetErr(ERR, "git add failed", "%s\nlibgit2 error %d: %s", rel[i].c_str(), rc, GitMsg());
            goto done;
        }
    }
    rc = git_index_write(index);
    if (rc < 0) {
        SetErr(ERR, "Cannot write the git index", "%s\nlibgit2 error %d: %s", root.c_str(), rc, GitMsg());
        goto done;
    }

    // HEAD: its commit and tree, or none at all on an unborn branch (first commit)
    rc = git_repository_head(&head, repo);
    if (rc == GIT_EUNBORNBRANCH || rc == GIT_ENOTFOUND) {
        rc = 0;
    } else if (rc == 0) {
        rc = git_reference_peel(&headObj, head, GIT_OBJECT_COMMIT);
        if (rc == 0) {
            parent = (git_commit*)headObj;
            headObj = nullptr;
            rc = git_commit_tree(&headTree, parent);
        }
    }
    if (rc < 0) {
        SetErr(ERR, "Cannot read the HEAD commit", "%s\nlibgit2 error %d: %s", root.c_str(), rc, GitMsg());
        goto done;
    }

    // 4. anything new to commit?
    for (i = 0; i < rel.size(); ++i) specs.push_back((char*)rel[i].c_str());
    rc = git_diff_options_init(&opts, GIT_DIFF_OPTIONS_VERSION);
    if (rc == 0) {
        opts.flags |= GIT_DIFF_DISABLE_PATHSPEC_MATCH;      // --literal-pathspecs
        opts.pathspec.strings = specs.data();
        opts.pathspec.count = specs.size();
        rc = git_diff_tree_to_index(&diff, repo, headTree, index, &opts);
    }
    if (rc < 0) {
        SetErr(ERR, "Cannot compare the index with HEAD", "%s\nlibgit2 error %d: %s", root.c_str(), rc, GitMsg());
        goto done;
    }
    if (git_diff_num_deltas(diff) == 0) { ok = true; goto done; }   // unchanged

    // 5. commit message (empty = the author declined; the files stay staged for next time)
    msg = GetCommitMessage();
    if (msg.empty()) { ok = true; goto done; }
    rc = git_message_prettify(&clean, msg.c_str(), 0, '#');
    if (rc < 0) {
        SetErr(ERR, "Cannot clean up the commit message", "libgit2 error %d: %s", rc, GitMsg());
        goto done;
    }
    if (!clean.ptr || !clean.ptr[0]) {
        SetErr(ERR, "Empty commit message", "The message contained only white space; nothing was committed.");
        goto done;
    }

    rc = git_signature_default(&sig, repo);
    if (rc == GIT_ENOTFOUND && GetIdentity(who, mail)) {
        // Keep the answer in this repository's .git/config, like `git config user.name` without --global.
        rc = git_repository_config(&cfg, repo);
        if (rc < 0) {
            SetErr(ERR, "Cannot open the repository's git configuration", "%s\nlibgit2 error %d: %s",
                   root.c_str(), rc, GitMsg());
            goto done;
        }
        rc = git_config_set_string(cfg, "user.name", who.c_str());
        if (rc == 0) rc = git_config_set_string(cfg, "user.email", mail.c_str());
        if (rc < 0) {
            SetErr(ERR, "Cannot store the commit author in the repository", "%s\nlibgit2 error %d: %s",
                   root.c_str(), rc, GitMsg());
            goto done;
        }
        rc = git_signature_default(&sig, repo);
    }
    if (rc < 0) {
        SetErr(ERR, rc == GIT_ENOTFOUND ? "git user.name / user.email are not set" : "Cannot determine the commit author",
               "Set them, e.g. git config --global user.name \"Your Name\" and "
               "git config --global user.email you@example.com\nlibgit2 error %d: %s", rc, GitMsg());
        goto done;
    }

    // 6. the commit's tree: HEAD plus these files only
    rc = git_index_new(&only);
    if (rc == 0 && headTree) rc = git_index_read_tree(only, headTree);
    if (rc < 0) {
        SetErr(ERR, "Cannot prepare the commit tree", "libgit2 error %d: %s", rc, GitMsg());
        goto done;
    }
    for (i = 0; i < rel.size(); ++i) {
        entry = git_index_get_bypath(index, rel[i].c_str(), 0);
        if (entry) rc = git_index_add(only, entry);
        else if (git_index_get_bypath(only, rel[i].c_str(), 0)) rc = git_index_remove(only, rel[i].c_str(), 0);
        else rc = 0;
        if (rc < 0) {
            SetErr(ERR, "Cannot prepare the commit tree", "%s\nlibgit2 error %d: %s", rel[i].c_str(), rc, GitMsg());
            goto done;
        }
    }
    rc = git_index_write_tree_to(&treeId, only, repo);
    if (rc == 0) rc = git_tree_lookup(&tree, repo, &treeId);
    if (rc < 0) {
        SetErr(ERR, "Cannot write the commit tree", "%s\nlibgit2 error %d: %s", root.c_str(), rc, GitMsg());
        goto done;
    }

    // 7. commit
    parents[0] = parent;
    rc = git_commit_create(&commitId, repo, "HEAD", sig, sig, nullptr, clean.ptr, tree, parent ? 1 : 0, parents);
    if (rc < 0) {
        SetErr(ERR, "git commit failed", "%s\nlibgit2 error %d: %s", root.c_str(), rc, GitMsg());
        goto done;
    }
    committed = true;
    ok = true;

done:
    git_buf_dispose(&clean);
    git_config_free(cfg);
    git_signature_free(sig);
    git_diff_free(diff);
    git_tree_free(tree);
    git_tree_free(headTree);
    git_commit_free(parent);
    git_object_free(headObj);
    git_reference_free(head);
    git_index_free(only);
    git_index_free(index);
    git_repository_free(repo);
    return ok;
}

/// @details git_repository_path() is the real git directory, also for worktrees and submodules.
bool SYW::GitDir(std::string& dir)
{
    git_repository* repo = nullptr;
    const char* path;

    dir.clear();
    if (!OpenRepo(&repo)) return false;
    path = git_repository_path(repo);
    if (!path || !*path) {
        SetErr(ERR, "Cannot find the git directory", "%s", CurrentFile);
        git_repository_free(repo);
        return false;
    }
    dir = path;
    while (dir.size() > 1 && dir.back() == '/') dir.pop_back();
    git_repository_free(repo);
    return true;
}

// ---------------------------------------------------------------------------------------------------
// git push
// ---------------------------------------------------------------------------------------------------

/**
 * @details HEAD must be a branch with at least one commit. Its upstream comes from `branch.<name>.remote`
 * and `.merge`; an upstream that is configured but whose remote-tracking ref is missing (`[gone]`) counts as
 * none. Ahead/behind are counted against the remote-tracking ref, i.e. as of the last fetch.
 */
bool SYW::UpstreamStatus(std::string& upstream, int& ahead, int& behind)
{
    git_repository* repo = nullptr;
    git_reference* head = nullptr;
    git_reference* up = nullptr;
    const git_oid* local;
    const git_oid* remote;
    const char* name;
    size_t a = 0, b = 0;
    int rc;
    bool ok = false;

    upstream.clear();
    ahead = behind = 0;
    err = Error();

    if (!OpenRepo(&repo)) goto done;

    rc = git_repository_head(&head, repo);
    if (rc == GIT_EUNBORNBRANCH || rc == GIT_ENOTFOUND) {
        SetErr(WARN, "Nothing to push: there are no commits yet", nullptr);
        goto done;
    }
    if (rc < 0) {
        SetErr(ERR, "Cannot read HEAD", "libgit2 error %d: %s", rc, GitMsg());
        goto done;
    }
    if (!git_reference_is_branch(head)) {
        SetErr(ERR, "Cannot push a detached HEAD", "Check out a branch first.");
        goto done;
    }

    rc = git_branch_upstream(&up, head);
    if (rc == GIT_ENOTFOUND) { ok = true; goto done; }      // no upstream (or it is gone)
    if (rc < 0) {
        SetErr(ERR, "Cannot read the upstream branch", "%s\nlibgit2 error %d: %s", git_reference_name(head), rc, GitMsg());
        goto done;
    }
    rc = git_branch_name(&name, up);
    if (rc < 0 || !name) {
        SetErr(ERR, "Cannot read the upstream branch name", "%s\nlibgit2 error %d: %s", git_reference_name(up), rc, GitMsg());
        goto done;
    }
    local = git_reference_target(head);
    remote = git_reference_target(up);
    if (!local || !remote) {
        SetErr(ERR, "Cannot resolve the branch or its upstream", "%s, %s", git_reference_name(head), name);
        goto done;
    }
    rc = git_graph_ahead_behind(&a, &b, repo, local, remote);
    if (rc < 0) {
        SetErr(ERR, "Cannot count the commits to push", "%s\nlibgit2 error %d: %s", name, rc, GitMsg());
        goto done;
    }
    upstream = name;
    ahead = (int)a;
    behind = (int)b;
    ok = true;

done:
    git_reference_free(up);
    git_reference_free(head);
    git_repository_free(repo);
    MSG_ERR(err);
    return ok;
}

/**
 * @details With an upstream, the refspec is `refs/heads/<branch>:<branch.<branch>.merge>` on
 * `branch.<branch>.remote`. Without one: `origin`, else the first remote by name, else a new `origin`
 * (`<git_server>/<git_user>/<git_repo>.git`, @ref git_repo or the last component of @ref RepoRoot; `name.git` is
 * accepted too); after the push `branch.<branch>.remote` and `.merge` are written, which is what `-u` does.
 */
bool SYW::Push(std::string& summary)
{
    git_repository* repo = nullptr;
    git_remote* created = nullptr;
    git_config* cfg = nullptr;
    git_buf remoteBuf = GIT_BUF_INIT;
    git_buf mergeBuf = GIT_BUF_INIT;
    git_strarray remotes = { nullptr, 0 };
    std::string upstream, remote, refname, server;
    char url[2048], text[1024], key[1200];
    const char* base;
    size_t i;
    int ahead = 0, behind = 0, rc, n;
    bool ok = false;

    err = Error();
    summary.clear();

    if (RepoRoot.empty() || CurrentBranch.empty()) {
        SetErr(WARN, "Nothing to push", "Open a document on a branch first.");
        goto done;
    }
    if (!UpstreamStatus(upstream, ahead, behind)) return false;   // already published
    err = Error();
    refname = "refs/heads/" + CurrentBranch;

    if (!upstream.empty() && ahead == 0) {
        if (behind) snprintf(text, sizeof text, "Nothing to push (%d new on %s; pull needed)", behind, upstream.c_str());
        else        snprintf(text, sizeof text, "Everything is pushed (%s)", upstream.c_str());
        summary = text;
        ok = true;
        goto done;
    }

    if (!OpenRepo(&repo)) goto done;

    if (!upstream.empty()) {                                     // git push
        rc = git_branch_upstream_remote(&remoteBuf, repo, refname.c_str());
        if (rc == 0) rc = git_branch_upstream_merge(&mergeBuf, repo, refname.c_str());
        if (rc < 0 || !remoteBuf.ptr || !mergeBuf.ptr) {
            SetErr(ERR, "Cannot read the upstream configuration", "%s\nlibgit2 error %d: %s", refname.c_str(), rc, GitMsg());
            goto done;
        }
        if (!PushRefspec(repo, remoteBuf.ptr, refname + ":" + mergeBuf.ptr)) goto done;
        snprintf(text, sizeof text, "Pushed %d commit%s to %s", ahead, ahead == 1 ? "" : "s", upstream.c_str());
        summary = text;
        ok = true;
        goto done;
    }

    // No upstream yet: choose or create a remote, then push and record the upstream (-u).
    rc = git_remote_list(&remotes, repo);
    if (rc < 0) {
        SetErr(ERR, "Cannot list the git remotes", "libgit2 error %d: %s", rc, GitMsg());
        goto done;
    }
    for (i = 0; i < remotes.count; ++i) {
        if (strcmp(remotes.strings[i], "origin") == 0) { remote = "origin"; break; }
        if (remote.empty() || strcmp(remotes.strings[i], remote.c_str()) < 0) remote = remotes.strings[i];
    }

    if (remote.empty()) {
        server = git_server;
        while (!server.empty() && server.back() == '/') server.pop_back();
        if (!git_repo.empty()) {
            base = git_repo.c_str();
        } else {                                // fall back to the repository directory's name
            base = strrchr(RepoRoot.c_str(), '/');
            base = base ? base + 1 : RepoRoot.c_str();
        }
        n = (git_repo.size() > 4 && git_repo.compare(git_repo.size() - 4, 4, ".git") == 0)      // "name.git" is accepted too
            ? snprintf(url, sizeof url, "%s/%s/%s", server.c_str(), git_user.c_str(), base)
            : snprintf(url, sizeof url, "%s/%s/%s.git", server.c_str(), git_user.c_str(), base);
        if (n < 0 || (size_t)n >= sizeof url || server.empty() || git_user.empty() || !*base) {
            SetErr(ERR, "Cannot build the remote URL", "git_server=%s git_user=%s git_repo=%s",
                   git_server.c_str(), git_user.c_str(), base);
            goto done;
        }
        rc = git_remote_create(&created, repo, "origin", url);
        if (rc < 0) {
            SetErr(ERR, "git remote add failed", "origin %s\nlibgit2 error %d: %s", url, rc, GitMsg());
            goto done;
        }
        remote = "origin";
    }

    if (!PushRefspec(repo, remote.c_str(), refname + ":" + refname)) goto done;

    // -u: record the upstream. The push itself succeeded, so a failure here is only a warning.
    rc = git_repository_config(&cfg, repo);
    if (rc == 0) {
        n = snprintf(key, sizeof key, "branch.%s.remote", CurrentBranch.c_str());
        rc = (n < 0 || (size_t)n >= sizeof key) ? -1 : git_config_set_string(cfg, key, remote.c_str());
    }
    if (rc == 0) {
        n = snprintf(key, sizeof key, "branch.%s.merge", CurrentBranch.c_str());
        rc = (n < 0 || (size_t)n >= sizeof key) ? -1 : git_config_set_string(cfg, key, refname.c_str());
    }
    if (rc < 0) {
        SetErr(WARN, "Pushed, but could not record the upstream branch", "%s -> %s\nlibgit2 error %d: %s",
               CurrentBranch.c_str(), remote.c_str(), rc, GitMsg());
    }
    snprintf(text, sizeof text, "Pushed %s to %s and set it as upstream", CurrentBranch.c_str(), remote.c_str());
    summary = text;
    ok = true;

done:
    git_config_free(cfg);
    git_strarray_dispose(&remotes);
    git_buf_dispose(&mergeBuf);
    git_buf_dispose(&remoteBuf);
    git_remote_free(created);
    git_repository_free(repo);
    MSG_ERR(err);
    return ok;
}

/// @details Opens the repository directly (not through OpenRepo()) so that a failure leaves @ref err alone.
bool SYW::HasRemote()
{
    git_repository* repo = nullptr;
    git_strarray remotes = { nullptr, 0 };
    bool has = false;

    if (GitInit < 0 || git_repository_open_ext(&repo, ".", 0, nullptr) < 0) return false;
    if (git_remote_list(&remotes, repo) == 0) has = remotes.count > 0;
    git_strarray_dispose(&remotes);
    git_repository_free(repo);
    return has;
}
