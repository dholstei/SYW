#!/bin/bash
#
#   include.sh: Structured logging and build-product checks shared by SYW's workflows
#
#   LOGGER / run_step / require_file follow XmlCls's .github/workflows/include.sh.
#   Not sourced directly by the workflows: macos.sh and ipados.sh source it, then add their
#   platform's variables and functions.
#   Layout on the runner ($GITHUB_WORKSPACE), siblings as on the development machines:
#     SYW/          this repository (with extern/diff-match-patch)
#     XmlCls/       dholstei/XmlCls, pulled in by SYW's CMakeLists.txt (add_subdirectory)
#     cpp-base64/   cloned by XmlCls's CMakeLists.txt at configure time (../cpp-base64)
#     build-*/      CMake build trees
#

set -o pipefail

# Default log path unless overridden by caller environment
if [ -z "$LOG" ]; then export LOG=/tmp/build-syw.log; fi

# Set VERBOSE=1 in workflow env to stream full command stdout; defaults to concise mode
VERBOSE="${VERBOSE:-0}"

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

#   require_dir: Fails loudly if a directory is missing, listing its parent.
#   Args:
#     $1 - Human-readable description
#     $2 - Path that must exist as a directory
function require_dir() {
    local DESC="$1"
    local DIR="$2"

    if [ -n "$DIR" ] && [ -d "$DIR" ]; then
        LOGGER "INFO" "--- OK: ${DESC} | ${DIR} ---"
        return 0
    fi
    LOGGER "ERROR" "--- FAILURE: ${DESC} | missing directory ${DIR} ---"
    ls -la "$(dirname "$DIR")" 2>&1 | tee -a "$LOG"
    exit 1
}

#   check_macho: Confirms a Mach-O file or archive is TARGET_ARCH, built for TARGET_PLATFORM
#   (LC_BUILD_VERSION platform: 1 macOS, 7 iOS Simulator, 2 iOS device) with exactly TARGET_MIN
#   as its minimum OS, in every member. The platform file (macos.sh, ipados.sh) sets all three.
#   Args:
#     $1 - Human-readable description
#     $2 - Path to the executable, dylib or static archive
function check_macho() {
    local DESC="$1"
    local FILE="$2"

    require_env TARGET_ARCH
    require_env TARGET_PLATFORM
    require_env TARGET_MIN
    require_file "$DESC" "$FILE"
    run_step "${DESC}: architecture" \
        bash -c 'lipo -info "$1" | tee /dev/stderr | grep -qw "$2"' _ "$FILE" "$TARGET_ARCH"
    run_step "${DESC}: platform ${TARGET_PLATFORM}" \
        bash -c 'otool -l "$1" | grep -A4 LC_BUILD_VERSION | tee /dev/stderr | grep -qw "platform $2"' _ "$FILE" "$TARGET_PLATFORM"
    # Every object must carry the same minos; one built for a newer OS would make
    # the final link warn and the app refuse to start on older systems.
    run_step "${DESC}: minos ${TARGET_MIN} only" \
        bash -c 'v=$(otool -l "$1" | grep -A4 LC_BUILD_VERSION | awk "/minos/ {print \$2}" | sort -u) || exit 1
                 printf "minos found: %s\n" "$v" >&2
                 [ "$v" = "$2" ]' _ "$FILE" "$TARGET_MIN"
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
