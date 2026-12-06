#!/bin/bash
#
#   include.sh: Structured logging and macOS build helpers for SYW
#
#   LOGGER / run_step / require_file follow XmlCls's .github/workflows/include.sh.
#   Layout on the runner ($GITHUB_WORKSPACE), siblings as on the development machines:
#     SYW/          this repository (with extern/diff-match-patch)
#     XmlCls/       dholstei/XmlCls, pulled in by SYW's CMakeLists.txt (add_subdirectory)
#     cpp-base64/   cloned by XmlCls's CMakeLists.txt at configure time (../cpp-base64)
#     build-macos/  CMake build tree (Unix Makefiles, so products land where CMake says)
#

set -o pipefail

# Default log path unless overridden by caller environment
if [ -z "$LOG" ]; then export LOG=/tmp/build-macos.log; fi

# Set VERBOSE=1 in workflow env to stream full command stdout; defaults to concise mode
VERBOSE="${VERBOSE:-0}"

# One deployment target for OpenSSL, libssh2, libgit2, XmlCls and SYW, so the final link
# does not warn "object file was built for newer macOS version than being linked".
# Qt 6.8 itself requires macOS 12 or later.
MACOS_MIN="${MACOS_MIN:-12.0}"
export MACOSX_DEPLOYMENT_TARGET="$MACOS_MIN"

# Only arm64 is built: the macos-15 runners are Apple Silicon. Every static dependency is
# arm64-only, so SYW must match (Qt's frameworks are universal, which is fine).
MACOS_ARCH="arm64"

# Install prefixes of the cached static dependencies
OPENSSL_PREFIX=/tmp/openssl-macos
LIBSSH2_PREFIX=/tmp/libssh2-macos
LIBGIT2_PREFIX=/tmp/libgit2-macos

# SYW build tree and products
SYW_BUILD="build-macos"
SYW_APP="${SYW_BUILD}/SYW.app"
SYW_EXE="${SYW_APP}/Contents/MacOS/SYW"

# Flags shared by every CMake configure. Unix Makefiles, not Xcode: a single-config
# generator puts products exactly where CMake's output variables say; Xcode adds its own
# per-config folders. CMAKE_IGNORE_PREFIX_PATH keeps Homebrew's openssl@3, libgit2,
# libssh2 or libxml2 on the runner out of every find_*(): libxml2, zlib and iconv come
# from the macOS SDK, everything else from the prefixes above.
MACOS_CMAKE_ARGS=(
    -G "Unix Makefiles"
    -DCMAKE_BUILD_TYPE=Release
    -DCMAKE_OSX_ARCHITECTURES="$MACOS_ARCH"
    -DCMAKE_OSX_DEPLOYMENT_TARGET="$MACOS_MIN"
    -DCMAKE_INSTALL_LIBDIR=lib
    "-DCMAKE_IGNORE_PREFIX_PATH=/opt/homebrew;/usr/local"
)

# pkg-config (used by libgit2 to find libssh2, and by FindLibXml2 as a hint) must only see
# our own prefixes, never Homebrew's .pc files.
export PKG_CONFIG_LIBDIR="${LIBSSH2_PREFIX}/lib/pkgconfig:${OPENSSL_PREFIX}/lib/pkgconfig"
export PKG_CONFIG_PATH=""

#   LOGGER: Writes timestamped messages with the caller's exact file and line number
#   Args:
#     $1 - Log level (INFO, WARN, ERROR)
#     $2 - Log message text
function LOGGER() {
    local LEVEL="$1"
    local LOGMSG="$2"

    # BASH_SOURCE[2] / BASH_LINENO[1] resolve to the script and line that invoked run_step
    local FILE="${BASH_SOURCE[2]:-${BASH_SOURCE[1]:-main}}"
    local LINE="${BASH_LINENO[1]:-${BASH_LINENO[0]:-0}}"

    printf '[%s:%s %s] [%s] %s\n' \
        "$FILE" "$LINE" "$(date -u '+%Y-%m-%dT%H:%M:%SZ')" "$LEVEL" "$LOGMSG" | tee -a "$LOG"
}

#   run_step: Executes a command with explicit START/SUCCESS/FAILURE markers.
#   Captures output to a temporary buffer and dumps the last 60 lines only on failure.
#   Args:
#     $1      - Human-readable step description
#     $2..$N  - Command and arguments to execute
function run_step() {
    local DESC="$1"; shift
    local TMP_OUT RC
    TMP_OUT=$(mktemp)

    # Temporarily disable errexit so we always trap the exit code and log FAILURE
    set +e
    LOGGER "INFO" "--- START: ${DESC} | CMD: $* ---"

    if [ "$VERBOSE" = "1" ]; then
        "$@" 2>&1 | tee -a "$LOG"
        RC=${PIPESTATUS[0]}
    else
        "$@" >"$TMP_OUT" 2>&1
        RC=$?
    fi

    if [ "$RC" -eq 0 ]; then
        LOGGER "INFO" "--- SUCCESS: ${DESC} ---"
        rm -f "$TMP_OUT"
    else
        LOGGER "ERROR" "--- FAILURE (exit ${RC}): ${DESC} | CMD: $* ---"
        if [ "$VERBOSE" != "1" ]; then
            printf -- '--- OUTPUT (tail 60 lines): %s ---\n' "$DESC" >> "$LOG"
            tail -n 60 "$TMP_OUT" | tee -a "$LOG"
        fi
        rm -f "$TMP_OUT"
        exit "$RC"
    fi
}

#   require_file: Fails loudly if a build product is missing, listing what IS in its
#   directory so the log shows where the build actually put things.
#   Args:
#     $1 - Human-readable description
#     $2 - Path that must exist as a regular file (symlinks are followed)
function require_file() {
    local DESC="$1"
    local FILE="$2"
    local DIR TOP

    if [ -z "$FILE" ]; then
        LOGGER "ERROR" "--- FAILURE: ${DESC} | path is empty ---"
        exit 1
    fi
    if [ -f "$FILE" ]; then
        LOGGER "INFO" "--- OK: ${DESC} | ${FILE} ---"
        return 0
    fi

    LOGGER "ERROR" "--- FAILURE: ${DESC} | missing ${FILE} ---"
    DIR=$(dirname "$FILE")
    # Top-level directory of a relative path; for an absolute path, its parent directory
    TOP="${FILE%%/*}"
    if [ -z "$TOP" ]; then TOP=$(dirname "$DIR"); fi
    {
        printf -- '--- Contents of %s ---\n' "$DIR"
        ls -la "$DIR" 2>&1
        printf -- '--- All .a files and executables under %s ---\n' "$TOP"
        find "$TOP" \( -name '*.a' -o -name '*.dylib' -o -perm -u+x -type f \) 2>&1 | head -n 200
    } | tee -a "$LOG"
    exit 1
}

#   require_env: Fails loudly if an environment variable the build depends on is empty.
#   Args:
#     $1 - Variable name
function require_env() {
    local NAME="$1"
    if [ -z "${!NAME}" ]; then
        LOGGER "ERROR" "--- FAILURE: environment variable ${NAME} is empty ---"
        exit 1
    fi
    LOGGER "INFO" "--- OK: ${NAME}=${!NAME} ---"
}

#   check_macho: Confirms a Mach-O file or archive is arm64 and built for macOS
#   (LC_BUILD_VERSION platform 1) with exactly MACOS_MIN as its minimum OS, in every member.
#   Args:
#     $1 - Human-readable description
#     $2 - Path to the executable, dylib or static archive
function check_macho() {
    local DESC="$1"
    local FILE="$2"

    require_file "$DESC" "$FILE"
    run_step "${DESC}: architecture" \
        bash -c 'lipo -info "$1" | tee /dev/stderr | grep -qw "$2"' _ "$FILE" "$MACOS_ARCH"
    run_step "${DESC}: platform 1 (macOS)" \
        bash -c 'otool -l "$1" | grep -A4 LC_BUILD_VERSION | tee /dev/stderr | grep -qw "platform 1"' _ "$FILE"
    # Every object must carry the same minos; one built for a newer macOS would make
    # the final link warn and the app refuse to start on older systems.
    run_step "${DESC}: minos ${MACOS_MIN} only" \
        bash -c 'v=$(otool -l "$1" | grep -A4 LC_BUILD_VERSION | awk "/minos/ {print \$2}" | sort -u) || exit 1
                 printf "minos found: %s\n" "$v" >&2
                 [ "$v" = "$2" ]' _ "$FILE" "$MACOS_MIN"
}

#   check_archive: check_macho plus a check that the archive holds the expected object file.
#   Args:
#     $1 - Human-readable description
#     $2 - Archive path
#     $3 - Object-file name stem expected inside (e.g. XmlCls)
function check_archive() {
    local DESC="$1"
    local ARCHIVE="$2"
    local STEM="$3"

    check_macho "$DESC" "$ARCHIVE"
    run_step "${DESC}: contains ${STEM}.o" \
        bash -c 'ar -t "$1" | tee /dev/stderr | grep -Eq "^$2(\.c|\.cpp)?\.o$"' _ "$ARCHIVE" "$STEM"
}

#   build_openssl_macos: Downloads and compiles static OpenSSL for macOS arm64
#   Args:
#     $1 - OpenSSL version string (default: 3.3.2)
function build_openssl_macos() {
    local VER="${1:-3.3.2}"
    local TARBALL="openssl-${VER}.tar.gz"
    local URL="https://github.com/openssl/openssl/releases/download/openssl-${VER}/${TARBALL}"
    local SRC_DIR="/tmp/openssl-build"
    local NCPU
    NCPU=$(sysctl -n hw.ncpu)

    run_step "Remove stale OpenSSL build directory" rm -rf "$SRC_DIR" "$OPENSSL_PREFIX"
    run_step "Create OpenSSL build directory" mkdir -p "$SRC_DIR"
    cd "$SRC_DIR" || exit 1

    run_step "Download ${TARBALL} from ${URL}" curl -fSL --retry 3 -o "$TARBALL" "$URL"
    run_step "Extract ${TARBALL}" tar xzf "$TARBALL"
    cd "openssl-${VER}" || exit 1

    # darwin64-arm64-cc: explicit arch, so it cannot silently follow the host
    run_step "Configure OpenSSL (macOS ${MACOS_ARCH})" \
        ./Configure darwin64-arm64-cc no-shared no-tests no-apps \
            "-mmacosx-version-min=${MACOS_MIN}" \
            --prefix="$OPENSSL_PREFIX" --libdir=lib
    run_step "Compile OpenSSL (macOS)" make -j"$NCPU"
    run_step "Install OpenSSL (macOS)" make install_sw

    check_macho "OpenSSL libcrypto" "${OPENSSL_PREFIX}/lib/libcrypto.a"
    check_macho "OpenSSL libssl"    "${OPENSSL_PREFIX}/lib/libssl.a"
    require_file "OpenSSL headers"  "${OPENSSL_PREFIX}/include/openssl/ssl.h"
    require_file "OpenSSL pkg-config file" "${OPENSSL_PREFIX}/lib/pkgconfig/libcrypto.pc"
}

#   build_git_deps_macos: Builds static libssh2 and libgit2 against the static OpenSSL.
#   SYW's credential callback uses git_credential_ssh_key_from_agent(), which needs the
#   libssh2 SSH backend (libgit2's "exec" backend does not call credential callbacks).
#   Args:
#     $1 - libssh2 version (default 1.11.1)
#     $2 - libgit2 version (default 1.9.7)
function build_git_deps_macos() {
    local SSH_VER="${1:-1.11.1}"
    local GIT_VER="${2:-1.9.7}"
    local SRC_DIR="/tmp/git-deps-build"
    local NCPU
    NCPU=$(sysctl -n hw.ncpu)

    require_file "OpenSSL libcrypto for libssh2/libgit2" "${OPENSSL_PREFIX}/lib/libcrypto.a"
    require_file "OpenSSL libssl for libgit2" "${OPENSSL_PREFIX}/lib/libssl.a"

    run_step "Remove stale libssh2/libgit2 build and install directories" \
        rm -rf "$SRC_DIR" "$LIBSSH2_PREFIX" "$LIBGIT2_PREFIX"
    run_step "Create libssh2/libgit2 build directory" mkdir -p "$SRC_DIR"
    cd "$SRC_DIR" || exit 1

    # --- libssh2 ---
    run_step "Clone libssh2 ${SSH_VER}" \
        git clone --depth 1 --branch "libssh2-${SSH_VER}" https://github.com/libssh2/libssh2.git libssh2
    run_step "CMake configure libssh2" \
        cmake -S libssh2 -B libssh2/build "${MACOS_CMAKE_ARGS[@]}" \
            -DCMAKE_INSTALL_PREFIX="$LIBSSH2_PREFIX" \
            -DBUILD_SHARED_LIBS=OFF -DBUILD_STATIC_LIBS=ON \
            -DBUILD_EXAMPLES=OFF -DBUILD_TESTING=OFF \
            -DCRYPTO_BACKEND=OpenSSL -DENABLE_ZLIB_COMPRESSION=OFF \
            -DOPENSSL_ROOT_DIR="$OPENSSL_PREFIX" -DOPENSSL_USE_STATIC_LIBS=TRUE
    run_step "Build libssh2" cmake --build libssh2/build --parallel "$NCPU"
    run_step "Install libssh2" cmake --install libssh2/build

    check_macho  "libssh2 archive" "${LIBSSH2_PREFIX}/lib/libssh2.a"
    require_file "libssh2 header"  "${LIBSSH2_PREFIX}/include/libssh2.h"
    require_file "libssh2 pkg-config file" "${LIBSSH2_PREFIX}/lib/pkgconfig/libssh2.pc"

    # --- libgit2 ---
    # Every backend chosen explicitly so nothing is picked up by auto-detection:
    # HTTPS and SHA256 through OpenSSL, SSH through libssh2, SHA1 collision-detecting,
    # system regex/zlib/iconv from the SDK, bundled HTTP parser, no GSSAPI.
    run_step "Clone libgit2 ${GIT_VER}" \
        git clone --depth 1 --branch "v${GIT_VER}" https://github.com/libgit2/libgit2.git libgit2
    run_step "CMake configure libgit2" \
        cmake -S libgit2 -B libgit2/build "${MACOS_CMAKE_ARGS[@]}" \
            -DCMAKE_INSTALL_PREFIX="$LIBGIT2_PREFIX" \
            -DCMAKE_PREFIX_PATH="$LIBSSH2_PREFIX" \
            -DBUILD_SHARED_LIBS=OFF -DBUILD_TESTS=OFF -DBUILD_CLI=OFF -DBUILD_EXAMPLES=OFF \
            -DUSE_HTTPS=OpenSSL -DUSE_SHA1=CollisionDetection -DUSE_SHA256=HTTPS \
            -DUSE_SSH=libssh2 -DUSE_GSSAPI=OFF \
            -DUSE_HTTP_PARSER=builtin -DREGEX_BACKEND=regcomp_l -DUSE_BUNDLED_ZLIB=OFF \
            -DOPENSSL_ROOT_DIR="$OPENSSL_PREFIX" -DOPENSSL_USE_STATIC_LIBS=TRUE
    run_step "Build libgit2" cmake --build libgit2/build --parallel "$NCPU"
    run_step "Install libgit2" cmake --install libgit2/build

    check_macho  "libgit2 archive" "${LIBGIT2_PREFIX}/lib/libgit2.a"
    require_file "libgit2 header"  "${LIBGIT2_PREFIX}/include/git2.h"
    # Proof the backends are compiled in, not just requested: the archive must call
    # into libssh2 (SSH agent auth) and OpenSSL (HTTPS).
    run_step "libgit2 uses libssh2 agent auth" \
        bash -c 'nm -u "$1" 2>/dev/null | grep -q "_libssh2_agent_userauth"' _ "${LIBGIT2_PREFIX}/lib/libgit2.a"
    run_step "libgit2 uses OpenSSL for HTTPS" \
        bash -c 'nm -u "$1" 2>/dev/null | grep -q "_SSL_new"' _ "${LIBGIT2_PREFIX}/lib/libgit2.a"
}

#   configure_syw_macos: Configures SYW (and XmlCls through add_subdirectory) with CMake.
#   Requires QT_ROOT_DIR from jurplel/install-qt-action.
function configure_syw_macos() {
    cd "$GITHUB_WORKSPACE" || exit 1

    require_env QT_ROOT_DIR
    require_file "Qt6 CMake package" "${QT_ROOT_DIR}/lib/cmake/Qt6/Qt6Config.cmake"
    require_file "XmlCls CMakeLists.txt" "XmlCls/CMakeLists.txt"
    require_file "diff-match-patch submodule" "SYW/extern/diff-match-patch/cpp/diff_match_patch.cpp"
    require_file "OpenSSL libcrypto" "${OPENSSL_PREFIX}/lib/libcrypto.a"
    require_file "libssh2 archive"   "${LIBSSH2_PREFIX}/lib/libssh2.a"
    require_file "libgit2 archive"   "${LIBGIT2_PREFIX}/lib/libgit2.a"

    run_step "Remove stale ${SYW_BUILD}" rm -rf "$SYW_BUILD"
    run_step "CMake configure SYW (macOS ${MACOS_ARCH})" \
        cmake -S SYW -B "$SYW_BUILD" "${MACOS_CMAKE_ARGS[@]}" \
            -DCMAKE_PREFIX_PATH="$QT_ROOT_DIR" \
            -DXMLCLS_DIR="${GITHUB_WORKSPACE}/XmlCls" \
            -DLIBGIT2_ROOT="$LIBGIT2_PREFIX" \
            -DLIBSSH2_ROOT="$LIBSSH2_PREFIX" \
            -DOPENSSL_ROOT_DIR="$OPENSSL_PREFIX" \
            -DOPENSSL_USE_STATIC_LIBS=TRUE

    # XmlCls's configure clones cpp-base64 next to it
    require_file "cpp-base64 cloned by XmlCls configure" "cpp-base64/base64.cpp"
    # libxml2 must be the SDK's, not Homebrew's
    run_step "libxml2 comes from the macOS SDK" \
        bash -c 'grep -E "^LIBXML2_(LIBRARY|INCLUDE_DIR):" "$1" | tee /dev/stderr | grep -q "MacOSX.*\.sdk"' \
            _ "${SYW_BUILD}/CMakeCache.txt"
}

#   build_syw_macos: Builds the SYW app bundle and checks it and the XmlCls archive.
function build_syw_macos() {
    cd "$GITHUB_WORKSPACE" || exit 1

    run_step "Build SYW (macOS)" \
        cmake --build "$SYW_BUILD" --target SYW --parallel "$(sysctl -n hw.ncpu)" --verbose

    # XmlCls is built as a dependency of SYW, in build-macos/XmlCls/lib
    # (CMAKE_ARCHIVE_OUTPUT_DIRECTORY in XmlCls's CMakeLists.txt)
    check_archive "XmlCls archive" "${SYW_BUILD}/XmlCls/lib/libXmlCls.a" XmlCls
    check_macho   "SYW executable" "$SYW_EXE"
    require_file  "SYW Info.plist" "${SYW_APP}/Contents/Info.plist"

    # Shared-library dependencies: system libraries, Qt frameworks and nothing else.
    # libgit2, libssh2 and OpenSSL are static, so none of them may appear here.
    VERBOSE=1 run_step "SYW linked libraries (otool -L)" otool -L "$SYW_EXE"
    run_step "SYW links the SDK's libxml2" \
        bash -c 'otool -L "$1" | grep -q "/usr/lib/libxml2.2.dylib"' _ "$SYW_EXE"
    run_step "SYW links Qt Widgets" \
        bash -c 'otool -L "$1" | grep -q "QtWidgets.framework"' _ "$SYW_EXE"
    run_step "SYW has no Homebrew or dynamic git/ssh/ssl dependencies" \
        bash -c 'deps=$(otool -L "$1" | tail -n +2) || exit 1
                 bad=$(printf "%s\n" "$deps" | grep -E "/opt/homebrew|/usr/local|libgit2|libssh2|libssl|libcrypto")
                 if [ -n "$bad" ]; then printf "unexpected: %s\n" "$bad" >&2; exit 1; fi' _ "$SYW_EXE"
}

#   deploy_syw_macos: Copies Qt into the bundle with macdeployqt, re-signs it ad hoc
#   (macdeployqt rewrites install names, which invalidates the linker's signature) and
#   checks the result.
function deploy_syw_macos() {
    cd "$GITHUB_WORKSPACE" || exit 1

    require_env QT_ROOT_DIR
    require_file "macdeployqt" "${QT_ROOT_DIR}/bin/macdeployqt"
    run_step "macdeployqt SYW.app" "${QT_ROOT_DIR}/bin/macdeployqt" "$SYW_APP" -always-overwrite -verbose=1

    require_file "Bundled QtWidgets" "${SYW_APP}/Contents/Frameworks/QtWidgets.framework/Versions/A/QtWidgets"
    require_file "Bundled QtGui"     "${SYW_APP}/Contents/Frameworks/QtGui.framework/Versions/A/QtGui"
    require_file "Bundled QtCore"    "${SYW_APP}/Contents/Frameworks/QtCore.framework/Versions/A/QtCore"
    require_file "Bundled cocoa platform plugin" "${SYW_APP}/Contents/PlugIns/platforms/libqcocoa.dylib"

    # The build tree's rpath points at the runner's Qt install; leave only bundle-relative
    # rpaths, so the app can only run with the Qt copied into it.
    local RP RPATHS
    if ! RPATHS=$(otool -l "$SYW_EXE" | awk '/cmd LC_RPATH/ {getline; getline; print $2}'); then
        LOGGER "ERROR" "--- FAILURE: otool -l ${SYW_EXE} ---"
        exit 1
    fi
    for RP in $RPATHS; do
        case "$RP" in
            @*) LOGGER "INFO" "--- keep rpath ${RP} ---" ;;
            *)  run_step "Delete absolute rpath ${RP}" install_name_tool -delete_rpath "$RP" "$SYW_EXE" ;;
        esac
    done
    # Captured in a variable: with pipefail, grep -q closing a pipe early can fail the pipeline
    RPATHS=$(otool -l "$SYW_EXE" | awk '/cmd LC_RPATH/ {getline; getline; print $2}')
    if ! printf '%s\n' "$RPATHS" | grep -qx "@executable_path/../Frameworks"; then
        run_step "Add bundle rpath" install_name_tool -add_rpath "@executable_path/../Frameworks" "$SYW_EXE"
    fi

    run_step "Ad-hoc sign SYW.app" codesign --force --deep --sign - "$SYW_APP"
    run_step "Verify SYW.app signature" codesign --verify --deep --strict --verbose=2 "$SYW_APP"
    VERBOSE=1 run_step "SYW rpaths after deployment" \
        bash -c 'otool -l "$1" | grep -A2 LC_RPATH' _ "$SYW_EXE"
    run_step "Every Qt reference is bundle-relative" \
        bash -c 'qt=$(otool -L "$1" | tail -n +2 | grep "Qt") || exit 1
                 bad=$(printf "%s\n" "$qt" | grep -v -E "^[[:space:]]*@(rpath|executable_path)/")
                 if [ -n "$bad" ]; then printf "absolute Qt path: %s\n" "$bad" >&2; exit 1; fi' _ "$SYW_EXE"
}

#   smoke_test_syw_macos: Starts the deployed app and confirms it is still running after
#   10 s (dyld resolved every library, Qt found its platform plugin) and that Qt was loaded
#   from inside the bundle, not from the runner's Qt install.
function smoke_test_syw_macos() {
    local OUT=/tmp/syw-smoke.log
    local PID RC

    cd "$GITHUB_WORKSPACE" || exit 1
    require_file "Deployed SYW executable" "$SYW_EXE"

    LOGGER "INFO" "--- START: Launch ${SYW_EXE} for 10 s ---"
    DYLD_PRINT_LIBRARIES=1 "$SYW_EXE" >"$OUT" 2>&1 &
    PID=$!
    sleep 10
    if kill -0 "$PID" 2>/dev/null; then
        kill "$PID"
        wait "$PID" 2>/dev/null || true     # status 143 (SIGTERM) is expected
        LOGGER "INFO" "--- SUCCESS: SYW was still running after 10 s ---"
    else
        RC=0
        wait "$PID" || RC=$?               # GitHub runs steps with bash -e
        LOGGER "ERROR" "--- FAILURE: SYW exited early with status ${RC} ---"
        tail -n 60 "$OUT" | tee -a "$LOG"
        exit 1
    fi

    run_step "Qt loaded from inside SYW.app" \
        bash -c 'grep "QtWidgets.framework" "$1" | tee /dev/stderr | grep -q "SYW.app/Contents/Frameworks/QtWidgets.framework"' \
            _ "$OUT"
}

#   package_syw_macos: Zips the bundle with ditto, which keeps the frameworks' symlinks and
#   the code signature intact (upload-artifact alone would flatten symlinks).
#   Args:
#     $1 - Output zip path
function package_syw_macos() {
    local ZIP="$1"

    cd "$GITHUB_WORKSPACE" || exit 1
    run_step "Remove old ${ZIP}" rm -f "$ZIP"
    run_step "Zip SYW.app" ditto -c -k --sequesterRsrc --keepParent "$SYW_APP" "$ZIP"
    require_file "SYW.app zip" "$ZIP"
    run_step "List zip contents" bash -c 'unzip -l "$1" | tail -n 3' _ "$ZIP"
}

#   test_xmlcls_macos: Builds XmlCls's test.cpp (target XmlClsTest, defined because XmlCls's
#   include(CTest) defaults BUILD_TESTING ON) in the SYW build tree and runs it natively.
#   The full test output is always written to LOG (VERBOSE=1 for that step only).
function test_xmlcls_macos() {
    cd "$GITHUB_WORKSPACE" || exit 1

    run_step "Build XmlCls test.cpp (macOS)" \
        cmake --build "$SYW_BUILD" --target XmlClsTest --parallel "$(sysctl -n hw.ncpu)" --verbose
    check_macho "XmlCls test executable" "${SYW_BUILD}/XmlCls/bin/test"

    cd "${SYW_BUILD}/XmlCls" || exit 1
    VERBOSE=1 run_step "Run XmlCls test.cpp (macOS)" ./bin/test
}
