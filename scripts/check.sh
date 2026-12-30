#!/bin/sh
# One-command verification for GladLLM: configure -> build -> test -> format.
#
#   scripts/check.sh                  build + test (+ format if available)
#   scripts/check.sh --configure      re-configure the build tree first
#   scripts/check.sh --no-tests       build only
#   scripts/check.sh --no-format      skip the clang-format check
#   scripts/check.sh --format-only    format check only, no Qt needed
#
# Environment:
#   BUILD_DIR   build tree to use            (default: build)
#   JOBS        parallel build/test jobs     (default: 8, or nproc)
#   QT_PREFIX   CMAKE_PREFIX_PATH for a fresh configure
#                                        (default: ~/Qt/6.10.3/macos)
#   BUILD_TYPE  CMAKE_BUILD_TYPE             (default: Debug)

set -eu

SCRIPT_DIR=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
ROOT=$(CDPATH= cd -- "$SCRIPT_DIR/.." && pwd)

BUILD_DIR=${BUILD_DIR:-"$ROOT/build"}
BUILD_TYPE=${BUILD_TYPE:-Debug}
QT_PREFIX=${QT_PREFIX:-"$HOME/Qt/6.10.3/macos"}

if command -v nproc >/dev/null 2>&1; then
    JOBS=${JOBS:-$(nproc)}
else
    JOBS=${JOBS:-8}
fi

DO_CONFIGURE=0
DO_BUILD=1
DO_TESTS=1
DO_FORMAT=1
FORMAT_ONLY=0

for arg in "$@"; do
    case "$arg" in
        --configure)   DO_CONFIGURE=1 ;;
        --no-tests)    DO_TESTS=0 ;;
        --no-format)   DO_FORMAT=0 ;;
        --format-only) DO_CONFIGURE=0; DO_BUILD=0; DO_TESTS=0; FORMAT_ONLY=1 ;;
        -h|--help)     sed -n '2,/^$/p' "$0"; exit 0 ;;
        *)             echo "check.sh: unknown option '$arg' (try --help)" >&2; exit 2 ;;
    esac
done

say() { printf '\n=== %s\n' "$*"; }

if [ "$DO_CONFIGURE" -eq 1 ] || { [ "$DO_BUILD" -eq 1 ] && [ ! -f "$BUILD_DIR/CMakeCache.txt" ]; }; then
    say "Configuring $BUILD_DIR ($BUILD_TYPE, Qt: $QT_PREFIX)"
    if [ -d "$QT_PREFIX" ]; then
        cmake -S "$ROOT" -B "$BUILD_DIR" -DCMAKE_BUILD_TYPE="$BUILD_TYPE" \
              -DCMAKE_PREFIX_PATH="$QT_PREFIX" -DCMAKE_EXPORT_COMPILE_COMMANDS=ON
    else
        echo "check.sh: QT_PREFIX '$QT_PREFIX' does not exist; configuring with" \
             "Qt from the system (set QT_PREFIX to override)" >&2
        cmake -S "$ROOT" -B "$BUILD_DIR" -DCMAKE_BUILD_TYPE="$BUILD_TYPE" \
              -DCMAKE_EXPORT_COMPILE_COMMANDS=ON
    fi
else
    say "Reusing configured build tree: $BUILD_DIR"
fi

if [ "$DO_BUILD" -eq 1 ]; then
    say "Building (jobs: $JOBS)"
    cmake --build "$BUILD_DIR" -j "$JOBS"
fi

if [ "$DO_TESTS" -eq 1 ]; then
    say "Running tests"
    ctest --test-dir "$BUILD_DIR" -j "$JOBS" --output-on-failure
else
    say "Tests skipped"
fi

if [ "$DO_FORMAT" -eq 1 ]; then
    say "Checking formatting"
    if command -v clang-format >/dev/null 2>&1; then
        find "$ROOT/gladllm" "$ROOT/tests" \( -name '*.cpp' -o -name '*.h' -o -name '*.mm' \) -print0 \
            | xargs -0 clang-format --dry-run --Werror
        echo "clang-format: clean"
    elif [ "$FORMAT_ONLY" -eq 1 ]; then
        echo "check.sh: clang-format is required for --format-only" >&2
        exit 1
    else
        echo "clang-format not installed — SKIPPED (install LLVM to gate this)" >&2
    fi
fi
