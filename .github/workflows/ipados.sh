#!/bin/bash
#
#   ipados.sh: iPadOS build helpers for SYW (build-ipados.yml)
#
#   Simulator only for now (no signing). The static libraries are built with Unix Makefiles,
#   as in XmlCls's iPadOS workflow. The app itself uses the Xcode generator, the one Qt
#   supports for iOS apps (Info.plist, launch screen, static plugin import); its products are
#   checked at the exact paths that generator uses for a fixed configuration and SDK.
#     build-ios-sim/  CMake/Xcode build tree for the iPad simulator
#

# shellcheck source=include.sh
source "$(dirname "${BASH_SOURCE[0]}")/include.sh"

# One deployment target for OpenSSL, libssh2, libgit2, XmlCls and SYW (as in XmlCls's iPadOS
# build, so the app link does not warn about objects built for a newer iOS).
IPADOS_MIN="${IPADOS_MIN:-16.0}"
# macos.sh exports MACOSX_DEPLOYMENT_TARGET; it must not leak into an iOS build.
unset MACOSX_DEPLOYMENT_TARGET

# Qt's prebuilt iOS simulator libraries are x86_64 only (an arm64 slice is the device's), so
# every simulator library and SYW are x86_64, and the simulator runs SYW under Rosetta on the
# Apple Silicon runner. A device build (later) is arm64.
IPADOS_ARCH="x86_64"
IPADOS_SDK="iphonesimulator"

# Install prefixes of the cached static dependencies (simulator builds)
OPENSSL_PREFIX=/tmp/openssl-ios-sim
LIBSSH2_PREFIX=/tmp/libssh2-ios-sim
LIBGIT2_PREFIX=/tmp/libgit2-ios-sim

# SYW build tree and products. The Xcode generator puts the app in <config>-<sdk>/. Under Xcode
# SYW links XmlCls's object files directly (no libXmlCls.a, see CMakeLists.txt).
SYW_BUILD="build-ios-sim"
SYW_CONFIG="Release"
SYW_PRODUCTS="${SYW_BUILD}/${SYW_CONFIG}-${IPADOS_SDK}"
SYW_APP="${SYW_PRODUCTS}/SYW.app"
SYW_EXE="${SYW_APP}/SYW"
SYW_BUNDLE_ID="com.github.dholstei.SYW"     # MACOSX_BUNDLE_GUI_IDENTIFIER in CMakeLists.txt

# What check_macho expects of every product: platform 7 is the iOS Simulator
TARGET_ARCH="$IPADOS_ARCH"
TARGET_PLATFORM=7
TARGET_MIN="$IPADOS_MIN"

# Flags shared by the library configures. CMAKE_SYSTEM_NAME=iOS with the simulator SDK makes
# CMake pass -isysroot and -mios-simulator-version-min. libxml2, zlib and iconv come from that
# SDK; Homebrew's prefixes are kept out of every find_*().
IPADOS_CMAKE_ARGS=(
    -G "Unix Makefiles"
    -DCMAKE_BUILD_TYPE=Release
    -DCMAKE_SYSTEM_NAME=iOS
    -DCMAKE_OSX_SYSROOT="$IPADOS_SDK"
    -DCMAKE_OSX_ARCHITECTURES="$IPADOS_ARCH"
    -DCMAKE_OSX_DEPLOYMENT_TARGET="$IPADOS_MIN"
    -DCMAKE_INSTALL_LIBDIR=lib
    "-DCMAKE_IGNORE_PREFIX_PATH=/opt/homebrew;/usr/local"
)

# OpenSSL found the way XmlCls's iPadOS build finds it: explicit files, nothing searched
IPADOS_OPENSSL_ARGS=(
    -DOPENSSL_ROOT_DIR="$OPENSSL_PREFIX"
    -DOPENSSL_USE_STATIC_LIBS=TRUE
    -DOPENSSL_INCLUDE_DIR="${OPENSSL_PREFIX}/include"
    -DOPENSSL_CRYPTO_LIBRARY="${OPENSSL_PREFIX}/lib/libcrypto.a"
    -DOPENSSL_SSL_LIBRARY="${OPENSSL_PREFIX}/lib/libssl.a"
)

# pkg-config (libgit2 finds libssh2 with it) must only see our own prefixes.
export PKG_CONFIG_LIBDIR="${LIBSSH2_PREFIX}/lib/pkgconfig:${OPENSSL_PREFIX}/lib/pkgconfig"
export PKG_CONFIG_PATH=""

#   build_openssl_ipados_sim: Downloads and cross-compiles static OpenSSL for the iPad simulator
#   (the simulator half of XmlCls's build_openssl_ios).
#   Args:
#     $1 - OpenSSL version string (default: 3.3.2)
function build_openssl_ipados_sim() {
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

    # Plain iossimulator-xcrun has no -arch flag, so it would follow whatever the host is.
    run_step "Configure OpenSSL (iPhoneSimulator ${IPADOS_ARCH})" \
        ./Configure "iossimulator-${IPADOS_ARCH}-xcrun" no-shared no-tests no-apps \
            "-mios-simulator-version-min=${IPADOS_MIN}" \
            --prefix="$OPENSSL_PREFIX" --libdir=lib
    run_step "Compile OpenSSL (iPhoneSimulator)" make -j"$NCPU"
    run_step "Install OpenSSL (iPhoneSimulator)" make install_sw

    check_macho  "OpenSSL libcrypto (iPhoneSimulator)" "${OPENSSL_PREFIX}/lib/libcrypto.a"
    check_macho  "OpenSSL libssl (iPhoneSimulator)"    "${OPENSSL_PREFIX}/lib/libssl.a"
    require_file "OpenSSL headers" "${OPENSSL_PREFIX}/include/openssl/ssl.h"
    require_file "OpenSSL pkg-config file" "${OPENSSL_PREFIX}/lib/pkgconfig/libcrypto.pc"
}

#   build_git_deps_ipados_sim: Builds static libssh2 and libgit2 for the iPad simulator against
#   the static OpenSSL, with the same backends as the macOS build (macos.sh).
#   Args:
#     $1 - libssh2 version (default 1.11.1)
#     $2 - libgit2 version (default 1.9.7)
function build_git_deps_ipados_sim() {
    local SSH_VER="${1:-1.11.1}"
    local GIT_VER="${2:-1.9.7}"
    local SRC_DIR="/tmp/git-deps-build-ios"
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
    run_step "CMake configure libssh2 (iPhoneSimulator)" \
        cmake -S libssh2 -B libssh2/build "${IPADOS_CMAKE_ARGS[@]}" "${IPADOS_OPENSSL_ARGS[@]}" \
            -DCMAKE_FIND_ROOT_PATH="$OPENSSL_PREFIX" \
            -DCMAKE_INSTALL_PREFIX="$LIBSSH2_PREFIX" \
            -DBUILD_SHARED_LIBS=OFF -DBUILD_STATIC_LIBS=ON \
            -DBUILD_EXAMPLES=OFF -DBUILD_TESTING=OFF \
            -DCRYPTO_BACKEND=OpenSSL -DENABLE_ZLIB_COMPRESSION=OFF
    run_step "Build libssh2 (iPhoneSimulator)" cmake --build libssh2/build --parallel "$NCPU"
    run_step "Install libssh2 (iPhoneSimulator)" cmake --install libssh2/build

    check_macho  "libssh2 archive (iPhoneSimulator)" "${LIBSSH2_PREFIX}/lib/libssh2.a"
    require_file "libssh2 header"  "${LIBSSH2_PREFIX}/include/libssh2.h"
    require_file "libssh2 pkg-config file" "${LIBSSH2_PREFIX}/lib/pkgconfig/libssh2.pc"

    # --- libgit2 ---
    # Same backends as macOS, except the regex engine: regcomp_l is unavailable on iOS, so the
    # bundled one is used. libgit2 takes iconv from iOS's libc.
    run_step "Clone libgit2 ${GIT_VER}" \
        git clone --depth 1 --branch "v${GIT_VER}" https://github.com/libgit2/libgit2.git libgit2
    run_step "CMake configure libgit2 (iPhoneSimulator)" \
        cmake -S libgit2 -B libgit2/build "${IPADOS_CMAKE_ARGS[@]}" "${IPADOS_OPENSSL_ARGS[@]}" \
            "-DCMAKE_FIND_ROOT_PATH=${OPENSSL_PREFIX};${LIBSSH2_PREFIX}" \
            -DCMAKE_PREFIX_PATH="$LIBSSH2_PREFIX" \
            -DCMAKE_INSTALL_PREFIX="$LIBGIT2_PREFIX" \
            -DBUILD_SHARED_LIBS=OFF -DBUILD_TESTS=OFF -DBUILD_CLI=OFF -DBUILD_EXAMPLES=OFF \
            -DUSE_HTTPS=OpenSSL -DUSE_SHA1=CollisionDetection -DUSE_SHA256=HTTPS \
            -DUSE_SSH=libssh2 -DUSE_GSSAPI=OFF \
            -DUSE_HTTP_PARSER=builtin -DREGEX_BACKEND=builtin -DUSE_BUNDLED_ZLIB=OFF
    run_step "Build libgit2 (iPhoneSimulator)" cmake --build libgit2/build --parallel "$NCPU"
    run_step "Install libgit2 (iPhoneSimulator)" cmake --install libgit2/build

    check_macho  "libgit2 archive (iPhoneSimulator)" "${LIBGIT2_PREFIX}/lib/libgit2.a"
    require_file "libgit2 header"  "${LIBGIT2_PREFIX}/include/git2.h"
    run_step "libgit2 uses libssh2 agent auth" \
        bash -c 'nm -u "$1" 2>/dev/null | grep -q "_libssh2_agent_userauth"' _ "${LIBGIT2_PREFIX}/lib/libgit2.a"
    run_step "libgit2 uses OpenSSL for HTTPS" \
        bash -c 'nm -u "$1" 2>/dev/null | grep -q "_SSL_new"' _ "${LIBGIT2_PREFIX}/lib/libgit2.a"
}

#   configure_syw_ipados_sim: Generates SYW's Xcode project for the iPad simulator with Qt's
#   qt-cmake (XmlCls comes in through add_subdirectory). Requires QT_ROOT_DIR (the iOS kit) from
#   jurplel/install-qt-action, which installs the macOS host Qt next to it (.../macos).
function configure_syw_ipados_sim() {
    local QT_HOST

    cd "$GITHUB_WORKSPACE" || exit 1

    require_env QT_ROOT_DIR
    QT_HOST="$(dirname "$QT_ROOT_DIR")/macos"
    require_file "Qt for iOS qt-cmake" "${QT_ROOT_DIR}/bin/qt-cmake"
    require_file "Qt6 CMake package (iOS)" "${QT_ROOT_DIR}/lib/cmake/Qt6/Qt6Config.cmake"
    require_file "Host Qt moc (macOS)" "${QT_HOST}/libexec/moc"
    require_file "XmlCls CMakeLists.txt" "XmlCls/CMakeLists.txt"
    require_file "diff-match-patch submodule" "SYW/extern/diff-match-patch/cpp/diff_match_patch.cpp"
    require_file "SYW iPadOS Info.plist template" "SYW/ios/Info.plist.in"
    require_file "OpenSSL libcrypto" "${OPENSSL_PREFIX}/lib/libcrypto.a"
    require_file "libssh2 archive"   "${LIBSSH2_PREFIX}/lib/libssh2.a"
    require_file "libgit2 archive"   "${LIBGIT2_PREFIX}/lib/libgit2.a"

    run_step "Remove stale ${SYW_BUILD}" rm -rf "$SYW_BUILD"
    run_step "CMake configure SYW (Xcode, iPhoneSimulator ${IPADOS_ARCH})" \
        "${QT_ROOT_DIR}/bin/qt-cmake" -S SYW -B "$SYW_BUILD" -G Xcode \
            -DQT_HOST_PATH="$QT_HOST" \
            -DCMAKE_OSX_SYSROOT="$IPADOS_SDK" \
            -DCMAKE_OSX_ARCHITECTURES="$IPADOS_ARCH" \
            -DCMAKE_OSX_DEPLOYMENT_TARGET="$IPADOS_MIN" \
            "-DCMAKE_IGNORE_PREFIX_PATH=/opt/homebrew;/usr/local" \
            "${IPADOS_OPENSSL_ARGS[@]}" \
            -DXMLCLS_DIR="${GITHUB_WORKSPACE}/XmlCls" \
            -DLIBGIT2_ROOT="$LIBGIT2_PREFIX" \
            -DLIBSSH2_ROOT="$LIBSSH2_PREFIX" \
            -DBUILD_TESTING=OFF

    require_file "SYW Xcode project" "${SYW_BUILD}/SYW.xcodeproj/project.pbxproj"
    require_file "cpp-base64 cloned by XmlCls configure" "cpp-base64/base64.cpp"
    # libxml2 must be the simulator SDK's
    run_step "libxml2 comes from the iPhoneSimulator SDK" \
        bash -c 'grep -E "^LIBXML2_(LIBRARY|INCLUDE_DIR):" "$1" | tee /dev/stderr | grep -q "iPhoneSimulator.*\.sdk"' \
            _ "${SYW_BUILD}/CMakeCache.txt"
}

#   build_syw_ipados_sim: Builds SYW.app for the iPad simulator (unsigned) and checks it.
function build_syw_ipados_sim() {
    local PLIST

    cd "$GITHUB_WORKSPACE" || exit 1

    run_step "Build SYW (iPhoneSimulator)" \
        xcodebuild build -project "${SYW_BUILD}/SYW.xcodeproj" -target SYW \
            -configuration "$SYW_CONFIG" -sdk "$IPADOS_SDK" -arch "$IPADOS_ARCH" \
            CODE_SIGNING_ALLOWED=NO

    check_macho   "SYW executable" "$SYW_EXE"
    # XmlCls's object files are linked into the app itself
    run_step "SYW contains XmlCls (XmlDoc, XmlJrnl symbols)" \
        bash -c 'syms=$(nm -U "$1") || exit 1
                 printf "%s\n" "$syms" | grep -q "XmlDoc" && printf "%s\n" "$syms" | grep -q "XmlJrnl"' _ "$SYW_EXE"

    # Info.plist: the Files-app keys and the bundle identifier the simulator steps use
    PLIST="${SYW_APP}/Info.plist"
    require_file "SYW Info.plist" "$PLIST"
    run_step "Info.plist: UIFileSharingEnabled" \
        bash -c '[ "$(plutil -extract UIFileSharingEnabled raw -o - "$1")" = "true" ]' _ "$PLIST"
    run_step "Info.plist: LSSupportsOpeningDocumentsInPlace" \
        bash -c '[ "$(plutil -extract LSSupportsOpeningDocumentsInPlace raw -o - "$1")" = "true" ]' _ "$PLIST"
    run_step "Info.plist: CFBundleIdentifier ${SYW_BUNDLE_ID}" \
        bash -c 'id=$(plutil -extract CFBundleIdentifier raw -o - "$1") || exit 1
                 printf "CFBundleIdentifier: %s\n" "$id" >&2
                 [ "$id" = "$2" ]' _ "$PLIST" "$SYW_BUNDLE_ID"

    # Qt, libgit2, libssh2 and OpenSSL are all static on iOS: only system libraries may remain.
    VERBOSE=1 run_step "SYW linked libraries (otool -L)" otool -L "$SYW_EXE"
    run_step "SYW has no Homebrew, Qt-install or dynamic git/ssh/ssl dependencies" \
        bash -c 'deps=$(otool -L "$1" | tail -n +2) || exit 1
                 bad=$(printf "%s\n" "$deps" | grep -E "/opt/homebrew|/usr/local|/Qt/|libgit2|libssh2|libssl|libcrypto")
                 if [ -n "$bad" ]; then printf "unexpected: %s\n" "$bad" >&2; exit 1; fi' _ "$SYW_EXE"
}

#   boot_ipad_simulator: Boots the newest available iPad simulator and prints its UDID
#   on stdout (all logging goes to stderr/LOG so the caller can capture the UDID).
#   Same as XmlCls's include.sh.
function boot_ipad_simulator() {
    local UDID
    UDID=$(xcrun simctl list devices available --json | python3 -c '
import json, sys
devs = json.load(sys.stdin)["devices"]
best = None
for runtime, lst in devs.items():
    if ".SimRuntime.iOS-" not in runtime:
        continue
    ver = tuple(int(x) for x in runtime.rsplit("iOS-", 1)[1].split("-"))
    for d in lst:
        if d.get("isAvailable") and d["name"].startswith("iPad"):
            if best is None or ver > best[0]:
                best = (ver, d["udid"], d["name"], runtime)
if best is None:
    sys.exit("no available iPad simulator")
print(best[1])
print("chosen: %s on %s" % (best[2], best[3]), file=sys.stderr)
')
    if [ -z "$UDID" ]; then
        LOGGER "ERROR" "--- FAILURE: no available iPad simulator found ---" >&2
        xcrun simctl list devices available 2>&1 | tee -a "$LOG" >&2
        exit 1
    fi
    # -b boots it if needed and waits until it is fully up
    run_step "Boot iPad simulator ${UDID}" xcrun simctl bootstatus "$UDID" -b >&2
    printf '%s\n' "$UDID"
}

#   smoke_test_syw_ipados_sim: Installs SYW.app on a booted iPad simulator, launches it and
#   confirms that after 10 s it is still running, that its start-up created
#   Documents/Downloads (the folder Safari is pointed at) and .syw.xml in its data folder,
#   and takes a screenshot (/tmp/syw-ipad.png).
function smoke_test_syw_ipados_sim() {
    local UDID DATA

    cd "$GITHUB_WORKSPACE" || exit 1
    require_file "SYW executable" "$SYW_EXE"
    UDID=$(boot_ipad_simulator) || exit 1

    # SYW is x86_64 (see IPADOS_ARCH): the simulator needs Rosetta to run it.
    run_step "Rosetta available for the x86_64 simulator app" \
        bash -c 'arch -x86_64 /usr/bin/true 2>/dev/null || softwareupdate --install-rosetta --agree-to-license'
    run_step "Rosetta runs x86_64 code" arch -x86_64 /usr/bin/true

    run_step "Install SYW.app on ${UDID}" xcrun simctl install "$UDID" "$SYW_APP"
    run_step "Launch ${SYW_BUNDLE_ID}" \
        xcrun simctl launch --stdout=/tmp/syw-ipad-stdout.log --stderr=/tmp/syw-ipad-stderr.log \
            "$UDID" "$SYW_BUNDLE_ID"
    run_step "Wait 10 s" sleep 10
    # launchctl lists a running app as "<pid> <status> UIKitApplication:<bundle id>[...]"
    run_step "SYW still running after 10 s" \
        bash -c 'xcrun simctl spawn "$1" launchctl list | grep "UIKitApplication:$2" | tee /dev/stderr | grep -qE "^[0-9]+"' \
            _ "$UDID" "$SYW_BUNDLE_ID"
    run_step "Screenshot" xcrun simctl io "$UDID" screenshot /tmp/syw-ipad.png
    require_file "Screenshot" /tmp/syw-ipad.png

    DATA=$(xcrun simctl get_app_container "$UDID" "$SYW_BUNDLE_ID" data)
    if [ -z "$DATA" ]; then
        LOGGER "ERROR" "--- FAILURE: no data container for ${SYW_BUNDLE_ID} ---"
        exit 1
    fi
    require_dir "SYW's Downloads folder (created at start-up)" "${DATA}/Documents/Downloads"
    run_step "SYW wrote .syw.xml in its data folder" \
        bash -c 'find "$1/Library" -name .syw.xml | tee /dev/stderr | grep -q .' _ "$DATA"

    run_step "Terminate SYW" xcrun simctl terminate "$UDID" "$SYW_BUNDLE_ID"
    run_step "Shut down simulator" xcrun simctl shutdown "$UDID"
}

#   package_syw_ipados_sim: Zips the simulator app with ditto (keeps symlinks and the bundle
#   layout); unzip and drag it onto a booted simulator, or `xcrun simctl install`.
#   Args:
#     $1 - Output zip path
function package_syw_ipados_sim() {
    local ZIP="$1"

    cd "$GITHUB_WORKSPACE" || exit 1
    run_step "Remove old ${ZIP}" rm -f "$ZIP"
    run_step "Zip SYW.app (iPhoneSimulator)" ditto -c -k --sequesterRsrc --keepParent "$SYW_APP" "$ZIP"
    require_file "SYW.app zip" "$ZIP"
}
