# SYW - Show Your Work

SYW records how a document evolved, not just how it ended. You edit a normal DOCX in your usual editor;
every time you save, SYW exports Markdown with pandoc and commits both files to git, so the history becomes
part of the work. With an online editor, each Markdown download becomes a checkpoint in the same Git history.
The idea and goals are in [SYW.md](SYW.md). This README covers the **code**.

```
 editor (LibreOffice)  --save-->  DOCX  --pandoc-->  Markdown  --git add / commit-->  history
                                   ^                                                   |
                                   +------------- SYW watches, prompts, shows log <----+
```

For Git client installation and a school Git server where teachers can review revisions, see [INSTALL.md](INSTALL.md).

## Layout

| File | Role |
|------|------|
| `SYW.h` / `SYW.cpp` | **Core** (`class SYW`) and `main()`. No GUI types in the class; everything external goes through hooks; git through libgit2. |
| `MainWindow.h` / `MainWindow.cpp` | **Qt front end**: File and View menus, branch/commit/file tree, Markdown popup viewer, snapshot diff, editor process, file watching. Wires the hooks. |
| `Error.h` | `Error` object, `MSG_ERR()` and the `Error::Publisher` output hook. |
| `Makefile` | GNU make build (explicit Qt flags, `moc` rule). |
| `CMakeLists.txt` | CMake build for MSVC x64 and Ninja. Links the XmlCls C++ library and stages the Qt runtime beside `SYW.exe`. |
| `SYW.md` | Design document: the "why". |

The headers are documented with Doxygen-style comments (`@brief`, `@param`, `@details`), so
`doxygen` can generate API docs if you add a `Doxyfile`.

## Build

### Linux (GNU make)

Requirements: GNU make, g++ (C++17 or later), Qt 6 Widgets, libgit2 1.1 or newer, and the sibling repositories
`../XmlCls` and `../cpp-base64` that the link line currently expects.

libgit2: `sudo apt install libgit2-dev` (Debian/Ubuntu) or `sudo dnf install libgit2-devel` (Fedora, EPEL), then
build with `LIBGIT2_PREFIX=/usr`. Or build it from source (installs under `/usr/local`, the Makefile default):

```sh
git clone --branch v1.9.1 https://github.com/libgit2/libgit2.git && cd libgit2
cmake -B build -DCMAKE_BUILD_TYPE=Release -DBUILD_TESTS=OFF -DBUILD_CLI=OFF
cmake --build build && sudo cmake --install build
```

libgit2 1.9 builds **without SSH** unless asked: add `-DUSE_SSH=libssh2` (needs `libssh2-devel` / `libssh2-1-dev`)
for `git@host:...` remotes. `-DUSE_SSH=exec` runs the system `ssh` instead (uses `~/.ssh/config` and the agent,
but it is a child process, so not for iPadOS). Add `-DBUILD_SHARED_LIBS=OFF` for a static library.

```sh
gmake                      # builds ./SYW  (release)
gmake DEBUG=-g             # debug build
gmake QT_PREFIX=/path/to/Qt/6.x/gcc_64    # different Qt (default: /usr/local/Qt/6.5.3/gcc_64)
gmake LIBGIT2_PREFIX=/usr  # libgit2 from the distribution (default: /usr/local)
gmake LIBGIT2_LIBS="/usr/local/lib64/libgit2.a -lssl -lcrypto -lz -lrt"   # static libgit2
gmake clean
```

`MainWindow.h` contains `Q_OBJECT`, so the Makefile runs Qt's `moc` to produce `moc_MainWindow.cpp`
before compiling. Build output is also logged to `Install.log`.

### Windows 11 x64 (MSVC 2022 and Ninja)

Install the Visual Studio 2022 **Desktop development with C++** workload, CMake 3.21 or newer,
Ninja, Git, and the Qt 6 **MSVC 2022 64-bit** desktop kit with Qt Widgets. Run the build commands
from the **x64 Native Tools Command Prompt for VS 2022**. Running `cl` there should report `for x64`.

SYW uses the same dependency layout as the Windows XmlCls build. Keep `SYW`, `XmlCls`,
`libxml2`, and `vcpkg` under the same parent directory. XmlCls fetches its sibling `cpp-base64`
checkout if needed. If you already built XmlCls this way, go straight to the SYW build below.

For a fresh setup, run these commands from the parent directory where you keep your repositories:

```bat
git clone https://github.com/dholstei/SYW.git
git clone https://github.com/dholstei/XmlCls.git
git clone https://gitlab.gnome.org/GNOME/libxml2.git
git clone https://github.com/microsoft/vcpkg.git
vcpkg\bootstrap-vcpkg.bat -disableMetrics
vcpkg\vcpkg.exe install openssl:x64-windows-static-md libgit2:x64-windows-static-md
cmake -S libxml2 -B libxml2\build-ninja-x64 -G Ninja -DCMAKE_BUILD_TYPE=Release -DBUILD_SHARED_LIBS=ON -DLIBXML2_WITH_ICONV=OFF
cmake --build libxml2\build-ninja-x64
cd SYW
```

Build SYW from its repository root:

```bat
git submodule update --init --recursive
cmake -S . -B build-win64 -G Ninja
cmake --build build-win64
```

Ninja builds Release by default for this project. CMake selects the newest installed kit matching
`C:\Qt\6.*\msvc2022_64`. For a different installation, add `-DQT_KIT="D:/Qt/6.8.3/msvc2022_64"`
to the configure command, using your actual kit path. The build links XmlCls against the existing
libxml2 build and places the runtime DLLs and Qt platform plugins alongside `build-win64\SYW.exe`.

## Run

### Linux

```sh
./SYW                      # then File > Open...
./SYW --file path/to/document.docx
```

### Windows

Install Pandoc for DOCX-to-Markdown conversion with the package ID from the [Pandoc Windows installation guide](https://pandoc.org/installing.html#windows).

```bat
winget install --source winget --exact --id JohnMacFarlane.Pandoc
```

Open a fresh command prompt so SYW inherits the updated `PATH`. From the SYW repository root, run:

```bat
where.exe pandoc
pandoc --version
build-win64\SYW.exe
```

Before opening your first document, choose **File > Configure** and select **Default for all
documents**. For a standard LibreOffice install, enter these values exactly as shown:

| Field | Value |
|---|---|
| Editor command | `"C:\Program Files\LibreOffice\program\soffice.exe" "%s"` |
| To Markdown | `pandoc "%s.docx" -t markdown -o "%s.md"` |

Click **OK**, then **File > Open** and choose a DOCX in a Git repository. The editor receives the
full document path. The two Markdown placeholders receive the path without its extension, so saving
`Meeting notes.docx` produces `Meeting notes.md` beside it. LibreOffice Writer has been tested on
Windows 11 x64. Microsoft Word testing is pending.

Windows defaults live in `%USERPROFILE%\.syw.xml`. If an editor or converter setting changes when
you open a document, run `git rev-parse --absolute-git-dir` in the **document's repository**.
An `<editor>` or `<to_Markdown>` entry in that directory's `.syw.xml` overrides the corresponding
user default.

### Desktop editor runtime requirements on both platforms

- the **document must be inside a git repository** (a new repo with no commits is fine; the first save
  makes the initial commit),
- `pandoc` on `PATH`, plus the editor specified in **File > Configure** (no `git` executable is needed: SYW
  uses libgit2),
- `user.name` / `user.email` set in the git configuration (`~/.gitconfig` or the repository's), otherwise
  commits fail (the error says so).

SYW changes the process **current directory** to the document's directory on open; the repository is found
from there (searching upwards, like git) and pandoc runs there.

### Online editors (Markdown exports)

Use **File > Open Online Document** to select a local Git repository. The command-line
equivalent is `SYW --repo <directory>`. The repository can be empty (`git init`).
With online editing selected in the user defaults, **File > Open** also opens a folder picker.

Set the online editor under **File > Configure** before opening the repository, or put the
following settings in `.syw.xml` inside the directory reported by `git rev-parse --absolute-git-dir`:

```xml
<SYW>
    <editor online="1">
        <browser>google-chrome --new-window "%s"</browser>
        <link>https://docs.google.com/document/d/YOUR_DOCUMENT_ID/edit</link>
        <name value="Proposal"/>
    </editor>
    <to_Markdown/>
</SYW>
```

Use the document's full URL (escape `&` as `&amp;` in XML) and the actual download basename
without `.md`. An empty `<browser/>` opens the system browser on Windows or Linux. A custom
browser command takes the URL as a separate `%s` argument, e.g. `xdg-open "%s"` on Linux.

Choose **File > Download > Markdown (.md)** in Google Docs, or use another editor's Markdown
export. Each completed download is a checkpoint. Save it in the Downloads directory shown by
SYW. For a Chromebook running SYW in Linux, create a Downloads folder under **Linux files** if needed
and choose that folder in Chrome.

On opening the session, SYW deletes old downloads named `Proposal.md` or `Proposal (1).md`,
`Proposal (2).md`, etc. Each new matching export replaces `Proposal.md` in the repository.
A changed snapshot gets the usual commit prompt, history, diff, and configured push behavior.
Only the Markdown file is staged. Use **File > Quit** to end the session; the browser can stay open.

## How it works

### Session flow

```
Open(file)
  absolute path -> can fopen() it? -> cd to its directory -> is it a git repo? -> launch editor
  (any failure: Error set, published, session stays idle)

editor saves  ->  QFileSystemWatcher  ->  500 ms debounce  ->  Save()
  pandoc DOCX -> MD                      (Shell hook: the only external command)
  CommitFiles():                         (libgit2)
    add DOCX MD to the index             git add
    HEAD tree vs index for DOCX MD       git diff --cached --quiet   (nothing changed? stop)
    ask for commit message               (empty / Cancel? skip, files stay staged)
    tree = HEAD + DOCX MD, commit        git commit -F <msg> -- DOCX MD
  RefreshLog(): walk each branch         git log --name-status -> branch / commit / file tree

editor exits / window closes  ->  Exit(): final Save(), then Quit()
```

Only the DOCX and its Markdown file are committed; other staged files are left alone. Push behavior follows the [Auto push](#auto-push) setting.

### Viewing a snapshot

The revision row shows Git's single-line subject. Hover over the row to read the full commit message, including line breaks and blank lines between paragraphs.

Select a single `.md` file in the tree (a commit's file node) and choose **View > Document** (or double-click
it). `SYW::FileAtCommit(hash, path, content)` reads the blob at `<hash>:<path>` (like `git show`) and `MainWindow::viewDocument()`
renders the result in a separate, non-modal window, so several snapshots can be open side by side. The action
is enabled by `MainWindow::updateViewActions()` only for a single Markdown file that exists in its commit.
The viewer uses `QTextBrowser::setMarkdown()`, which renders CommonMark/GitHub-style Markdown.

### Configuration

Settings live in XML files with a `<SYW>` root, read and written with [XmlCls](https://github.com/dholstei/XmlCls)
(`SYW.cpp`; XmlCls is not included from `SYW.h`):

```xml
<SYW>
    <git_server>https://github.com</git_server>
    <git_user>dholstei</git_user>
    <git_repo>resume</git_repo>      <!-- per document; ~/.syw.xml has an empty <git_repo/> -->
    <editor>flatpak run --command=libreoffice org.libreoffice.LibreOffice --writer "%s"</editor>
    <to_Markdown>pandoc "%s.docx" -t markdown -o "%s.md"</to_Markdown>
    <diffLevel>Line</diffLevel>
    <auto_push value="1"/>           <!-- 0 = off, e.g. when working offline -->
</SYW>
```

| File | Loaded by | Purpose |
|------|-----------|---------|
| `~/.syw.xml` | `SYW::LoadConfig()` in `main()`, before any document | Defaults. Created from the compiled-in values if missing. |
| `<git dir>/.syw.xml` (`SYW::GitDir()`, same as `git rev-parse --absolute-git-dir`) | `SYW::LoadDocConfig()` inside `Open()`, before the editor is launched | Per-document overrides plus `<git_repo>`; inside `.git`, so never committed. |

The server (`git_server`, `git_user`) is shared by all documents, but the repository is not: `<git_repo>` (`SYW::git_repo`) is
given a value only in the per-document file; `~/.syw.xml` just declares an empty `<git_repo/>` (SaveConfig adds it if
missing and never overwrites what is there), and in the Configure dialog it is editable only when
"This document only" is chosen. If it is empty, the repository's directory name is used.

Missing elements keep their value, unknown elements are ignored (and survive a save), `diffLevel` is
`Word`, `Line` or `Paragraph` (case-insensitive). SYW reports a broken configuration before starting an editing session.
**File > Configure...** (`MainWindow::configure()`) edits the values and calls `SYW::SaveConfig(scope)`,
which writes all of them to the chosen file: an existing file is updated element by element with
`XmlNode::parse()` / `AddChild()`, a new one is built with `XmlDoc(std::string)` and `Save(path)`. Saving as a default
while a document has overrides writes the effective values.

### Pushing

**File > Push** (enabled while a document is open) calls `SYW::Push(summary)`; there is no confirmation.

```
UpstreamStatus()                             branch.<b>.remote/.merge, ahead/behind the remote-tracking ref
  upstream, ahead 0     -> nothing to do ("Everything is pushed")
  upstream, ahead > 0   -> push refs/heads/<b>:<merge ref> to the upstream remote          (git push)
  no upstream           -> remote = origin, else the first remote
                           no remote at all -> create origin = <git_server>/<git_user>/<git_repo>.git   (repo = <git_repo> from .git/.syw.xml, else the directory name)
                           push refs/heads/<b>, then write branch.<b>.remote/.merge         (git push -u)
```

All of this is libgit2 (`git_remote_push()`); proxies are taken from `http.proxy` or `HTTPS_PROXY` as git does.
libgit2 cannot run git's credential helpers, so sign-in works like this:

- **SSH** remotes: the SSH agent, then `~/.ssh/id_ed25519`, `id_ecdsa`, `id_rsa` without passphrase.
- **HTTPS** remotes: the `GetCredentials` hook asks for a user name (suggested: `git_user`) and a password or access
  token (GitHub needs a [personal access token](https://github.com/settings/tokens)). The answer is kept in memory
  for the session, never written to disk, and asked again (at most 3 times) if the server rejects it.

A ref the server refuses (not a fast-forward, a server hook) is reported with the server's reason. A detached HEAD or
a repository with no commits is refused.

### Auto push

With `<auto_push value="1"/>` (`SYW::auto_push`, on by default; also accepts `true/false`, `yes/no`, `on/off`) every
commit made by `Save()` is followed by `Push()` when a repository is associated with
the document: `<git_repo>` is set (the first push then creates `origin`) or the repository already has a remote.
A document with neither is left alone. A failed push is reported (the commit is safe) and the next commit tries
again; set `value="0"` in `~/.syw.xml` or, for one document, in `.git/.syw.xml` while offline. In the Configure dialog
the **Git repository** field is editable only for "This document only" (the directory name often differs from the
repository name, so it stays editable after the first push; a remote that already exists is used by Push as it is); **Auto push** is a check box in either scope. Success is shown in the
status bar through the `OnStatus` hook.

### Diffing two snapshots

Select exactly two `.md` file nodes (Ctrl-click, usually the same file in two commits) and choose
**View > Diff**. The flow:

```
MainWindow::viewDiff()
  SYW::OrderCommits(a, b, bIsOlder)   committer times; same second -> ancestry (git_graph_descendant_of)
  SYW::DiffFiles(old, new, html)      two FileAtCommit() calls, then the DiffHtml hook at SYW::DiffLevel
    DiffToHtml()                      (MainWindow.cpp) diff_match_patch on tokens, rendered as HTML
```

`SYW::DiffLevel` (`enum SYW::diffLevel { Word, Line, Paragraph }`, default `Word`) sets the token size. Each
distinct token is encoded as one `QChar`, `diff_main()` compares those, `diff_cleanupSemantic()` tidies the
result and the tokens are decoded again. (`diff_charsToLines()` is private in diff-match-patch, so the encoding is
done in `Tokenize()`/`DiffToHtml()`.) Additions are green and underlined, deletions red and struck through;
Qt rich text has no `<ins>/<del>`, so spans are used. The popup lists both commits above the diff. The core
never sees diff-match-patch: it only knows the `DiffHtml` hook, so a different diff engine is a one-line swap.

### Hooks (the GUI boundary)

`SYW` never calls Qt. It calls these `std::function` members, which `MainWindow::wireSyw()` assigns. The
defaults are inert and fail safe (for example the default `Shell` returns -1), so a missing hook is an
error, not silent success. Git needs no hook beyond `CanonicalPath` and `GetCredentials`: it is a library call.

| Hook | Signature | Purpose |
|------|-----------|---------|
| `GetFileName` | `std::string()` | Ask the user for a file (empty = cancelled) |
| `AbsPath` | `std::string(const std::string&)` | Absolute path |
| `CdToFile` | `bool(const std::string&)` | `chdir` to the file's directory |
| `BasePath` | `std::string(const std::string&)` | Path without extension |
| `CanonicalPath` | `std::string(const std::string&)` | Path with symbolic links resolved, to match libgit2's repository root |
| `Shell` | `int(const std::string& cmd, std::string& out)` | Run the `to_Markdown` command, capture stdout+stderr, return the **real exit code** (-1 = could not run) |
| `GetCredentials` | `bool(const std::string& url, std::string& user, std::string& secret)` | HTTPS user name and password/token for a push (false = cancelled) |
| `LaunchEditor` | `long(const std::string&)` | Start the editor, return its PID (0 = failed) |
| `GetCommitMessage` | `std::string()` | Commit message (empty = skip the commit) |
| `OnOpened`, `OnSaved`, `Quit` | `void()` | Notifications |

Command templates are printf-style strings in `SYW`:

```cpp
std::string editor      = "flatpak run --command=libreoffice org.libreoffice.LibreOffice --writer \"%s\"";
std::string to_Markdown = "pandoc \"%s.docx\" -t markdown -o \"%s.md\"";
```

`editor` receives the absolute file path, `to_Markdown` the path without extension (twice).

### Error contract

Every failure is recorded in `SYW::err` with `SetErr(level, msg, fmt, ...)`: a short `msg` plus a
printf-formatted `data` (paths, exit codes, command output). Each public operation clears `err` on entry
and publishes it **once** on exit with `MSG_ERR(err)`, which calls `Error::Publisher`:

- default (`SYW.cpp`): `printf()` for command-line use,
- Qt application: `main()` replaces it with a `QMessageBox` (icon by level).

Code that calls `Open()` or `Save()` can inspect `if (syw.err)` afterwards. In the code, operations use
`goto done` cleanup so every path publishes exactly once.

## Conventions

- Plain C-style string handling (`snprintf`, `strerror`, char buffers, truncation checked) where practical.
- Conventional, well-tested library calls for paths, processes and git (`QFileInfo`, `QDir`, `QProcess`, libgit2).
- Paranoid error handling: every API failure ends up in `err` with `msg` and `data` (for libgit2: the return code
  and `git_error_last()`'s message).
- No git command lines: names, paths and messages go to libgit2 as data, so quotes and spaces need no escaping.

## Known limitations

- `fopen()` on a UTF-8 path fails for non-ASCII names on Windows; the rest goes through Qt.
- `to_Markdown` and the commit step assume `<name>.docx` produces `<name>.md`.
- git hooks (`pre-commit`, ...) and credential helpers are not run (libgit2 runs no programs).
- `to_Markdown` (pandoc) is still an external command through the `Shell` hook, so a desktop session cannot run on
  iPadOS yet; online sessions (Markdown exports) do not need it.
- Commands are split with `QProcess::splitCommand()`; file paths containing a double quote are not supported.

## Roadmap

- macOS build.
- iPadOS: git is done (libgit2); the DOCX-to-Markdown step still needs a replacement for the external pandoc.
- Windows follow-up:
  - `fopen()` on a UTF-8 path fails for non-ASCII names (use `_wfopen` with the path converted by Qt), in `SYW::Open()`
    and in the configuration-file checks.
  - Default `editor` template (`flatpak ...`) is Linux-only; ship a per-platform default (LibreOffice's `soffice.exe`).
  - Re-check the greyed-out menu entries (palette workaround in `MainWindow::buildMenu()`) on both platforms.
- Actions on tree selections (checkout).
- Git actions navigation: branches, diffs, timeline.
- Repository creation from the application.
- **File > New**: create a new, empty DOCX in the same directory as the current document, then spawn a
  separate SYW process (`SYW --file <new.docx>`) with its own editor. One process per document matches the
  one-editor-per-session design of `SYW`, so the core does not change.