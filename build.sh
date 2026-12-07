#!/usr/bin/env bash
# =============================================================================
# build.sh — Master build script for yecwallet
# =============================================================================
#
# SYNOPSIS
#   bash build.sh [OPTIONS] [TARGET]
#
# TARGET (default: auto-detect host)
#   linux-x86_64        Native Linux build
#   windows-x86_64      Cross-compile to Windows from Linux (llvm-mingw)
#   macos-x86_64        Native macOS Intel
#   macos-arm64         Native macOS Apple Silicon
#   macos-universal     Fat binary (x86_64 + arm64), macOS host only
#
# OPTIONS
#   --deps-only         Build Qt only; skip yecwallet compilation
#   --app-only          Skip dependency builds; only build yecwallet
#                       (assumes Qt is already installed)
#   --build-type TYPE   cmake build type: Release (default) | Debug | RelWithDebInfo
#   --qt-version VER    Qt version to fetch/build (default: 6.5.8)
#   --prefix DIR        Override install prefix for deps (./deps)
#   --jobs N            Parallel jobs              (default: nproc)
#   --package           Create distributable archive / .dmg / .zip after build
#   --ycashd PATH       Bundle this ycashd binary with the package (macOS: inside
#                       yecwallet.app/Contents/MacOS; Linux/Windows: beside the
#                       executable). The wallet starts the ycashd found beside its
#                       own executable, so a package without one ships no node.
#   --attest PATH       Bundle this yellowback-attest binary beside ycashd (built with
#                       cargo from ycash-dd/contrib/yellowback/attest). The wallet's
#                       Settings page launches `yellowback-attest subscribe` from
#                       beside its own executable; without it the launcher is disabled.
#   --yugen-helpers DIR Bundle the three Yugen helpers from DIR beside ycashd:
#                       yugen-leafverify, yugen-sendbuild, yewd-yugen (ycash6 6.23.x
#                       packages ship them with ycashd). The wallet starts ycashd with
#                       -yugenverifier/-yugenbuilder/-yugenprover pointing at them;
#                       without them the bundled node makes no Yugen sends.
#                       System B's root verifier b2verify (ycash6 6.24.x packages)
#                       is bundled too when DIR has it; the wallet passes it as
#                       -yugenb2verify when ycash.conf sets -yugenbplan.
#   -h, --help          Show this help
#
# ENVIRONMENT VARIABLES (override defaults)
#   LLVM_MINGW_ROOT     Required for windows-x86_64 cross-compile
#   QT_STATIC_ROOT      Skip Qt build; point to an existing static Qt
#   WORK_DIR            Download/build cache dir (default: ~/.cache/yecwallet-build)
#
# PREREQUISITES
#   Linux  : cmake ninja-build clang libssl-dev  (apt install cmake ninja-build clang libssl-dev)
#   macOS  : brew install cmake ninja   (Xcode CLT required)
#   Windows: cross-compile from Linux with LLVM_MINGW_ROOT set
#
# EXAMPLES
#   # Full build on Linux (builds Qt, then yecwallet)
#   bash build.sh linux-x86_64
#
#   # Full cross-compile to Windows from Linux
#   LLVM_MINGW_ROOT=/opt/llvm-mingw bash build.sh windows-x86_64
#
#   # macOS universal binary
#   bash build.sh macos-universal

#   # macOS release: static Qt, the app, the node inside the bundle, a .dmg under artifacts/
#   bash build.sh macos-arm64 --package --ycashd ../ycash-dd/src/ycashd \
#       --attest ../ycash-dd/target/release/yellowback-attest
#
#   # Yugen line (6.23.x): node and helpers from an unpacked ycash6 package
#   bash build.sh macos-arm64 --package --ycashd pkg/ycashd --yugen-helpers pkg
#
#   # Use a pre-built Qt, only compile the app
#   QT_STATIC_ROOT=/opt/myqt bash build.sh --app-only linux-x86_64
# =============================================================================
set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"

# ── Defaults ──────────────────────────────────────────────────────────────────
TARGET=""
BUILD_TYPE="Release"
QT_VERSION="${QT_VERSION:-6.5.8}"
LLVM_MINGW_VERSION="${LLVM_MINGW_VERSION:-20250114}"
DEPS_PREFIX="${DEPS_PREFIX:-${SCRIPT_DIR}/deps}"
JOBS="${JOBS:-$(nproc 2>/dev/null || sysctl -n hw.logicalcpu 2>/dev/null || echo 4)}"
WORK_DIR="${WORK_DIR:-${HOME}/.cache/yecwallet-build}"
DEPS_ONLY=false
APP_ONLY=false
DO_PACKAGE=false
REBUILD_QT=false
YCASHD_BIN=""
ATTEST_BIN=""
YUGEN_DIR=""
YUGEN_HELPERS=(yugen-leafverify yugen-sendbuild yewd-yugen)

# ── Helpers ───────────────────────────────────────────────────────────────────
info()    { echo ""; echo "━━━ $* ━━━"; }
step()    { echo "  » $*"; }
die()     { echo "ERROR: $*" >&2; exit 1; }
need()    { command -v "$1" >/dev/null 2>&1 || die "Required tool not found: $1. Please install it."; }

# ── Argument parsing ──────────────────────────────────────────────────────────
while [[ $# -gt 0 ]]; do
    case "$1" in
        --deps-only)       DEPS_ONLY=true ;;
        --app-only)        APP_ONLY=true ;;
        --rebuild-qt)      REBUILD_QT=true ;;
        --package)         DO_PACKAGE=true ;;
        --ycashd)          YCASHD_BIN="$2"; shift ;;
        --attest)          ATTEST_BIN="$2"; shift ;;
        --yugen-helpers)   YUGEN_DIR="$2"; shift ;;
        --build-type)      BUILD_TYPE="$2"; shift ;;
        --qt-version)      QT_VERSION="$2"; shift ;;
        --prefix)          DEPS_PREFIX="$2"; shift ;;
        --jobs)            JOBS="$2"; shift ;;
        -h|--help)
            sed -n '/^# SYNOPSIS/,/^# ={10}/p' "${BASH_SOURCE[0]}" | grep '^#' | sed 's/^# \?//'
            exit 0
            ;;
        linux-x86_64|windows-x86_64|macos-x86_64|macos-arm64|macos-universal)
            TARGET="$1" ;;
        *)
            die "Unknown argument: $1" ;;
    esac
    shift
done

# ── Auto-detect target ────────────────────────────────────────────────────────
if [[ -z "$TARGET" ]]; then
    OS="$(uname -s)"
    ARCH="$(uname -m)"
    if [[ "$OS" == "Linux"  && "$ARCH" == "x86_64" ]]; then TARGET="linux-x86_64"
    elif [[ "$OS" == "Darwin" && "$ARCH" == "x86_64" ]]; then TARGET="macos-x86_64"
    elif [[ "$OS" == "Darwin" && "$ARCH" == "arm64"  ]]; then TARGET="macos-arm64"
    else die "Cannot auto-detect target for OS=$OS ARCH=$ARCH. Pass TARGET explicitly."
    fi
    step "Auto-detected target: $TARGET"
fi

# ── Derived paths ─────────────────────────────────────────────────────────────
QT_STATIC_ROOT="${QT_STATIC_ROOT:-${DEPS_PREFIX}/qt-${QT_VERSION}/${TARGET}}"
BUILD_DIR="${SCRIPT_DIR}/build/${TARGET}"
ARTIFACTS_DIR="${SCRIPT_DIR}/artifacts"

APP_VERSION="$(sed -n 's/^#define APP_VERSION "\([^"]*\)".*/\1/p' "${SCRIPT_DIR}/src/version.h" 2>/dev/null | head -n1)"
APP_VERSION="${APP_VERSION:-dev}"

export WORK_DIR

# ── Auto-fetch llvm-mingw for Windows cross-compile ───────────────────────────
if [[ "$TARGET" == "windows-x86_64" ]]; then
    if [[ -z "${LLVM_MINGW_ROOT:-}" ]]; then
        info "Fetching llvm-mingw ${LLVM_MINGW_VERSION}..."
        LLVM_MINGW_ROOT="$(
            LLVM_MINGW_VERSION="${LLVM_MINGW_VERSION}" \
            INSTALL_PREFIX="${DEPS_PREFIX}/llvm-mingw-${LLVM_MINGW_VERSION}" \
            WORK_DIR="${WORK_DIR}" \
                bash "${SCRIPT_DIR}/scripts/fetch-llvm-mingw.sh"
        )"
    fi
    [[ -x "${LLVM_MINGW_ROOT}/bin/x86_64-w64-mingw32-clang" ]] || \
        die "llvm-mingw not found at LLVM_MINGW_ROOT=${LLVM_MINGW_ROOT}"
    step "llvm-mingw: ${LLVM_MINGW_ROOT}"
fi
export LLVM_MINGW_ROOT="${LLVM_MINGW_ROOT:-}"

if [[ "$TARGET" == macos-* && "$(uname)" != "Darwin" ]]; then
    die "macOS targets must be built on a macOS host."
fi

# ── macOS SDK selection ──────────────────────────────────────────────────────
# Qt 6.5 links the AGL framework on macOS and Apple removed AGL from the macOS 26 SDK, so a build
# against the default SDK fails at link ("ld: framework 'AGL' not found"). Build against the newest
# installed SDK that still ships AGL. SDKROOT in the environment overrides this choice.
sdk_version() { basename "$1" | sed -E 's/^MacOSX([0-9.]+)\.sdk$/\1/'; }
if [[ "$TARGET" == macos-* ]]; then
    if [[ -n "${SDKROOT:-}" ]]; then
        step "macOS SDK: ${SDKROOT} (from environment)"
    else
        _default_sdk="$(xcrun --sdk macosx --show-sdk-path 2>/dev/null || true)"
        if [[ -n "$_default_sdk" && ! -d "${_default_sdk}/System/Library/Frameworks/AGL.framework" ]]; then
            _pick=""
            # Next to the default SDK, and in the Command Line Tools: once xcode-select points at a
            # full Xcode (26.x ships only the 26 SDKs), the 15.x SDK with AGL lives only there.
            for _cand in "$(dirname "$_default_sdk")"/MacOSX[0-9]*.sdk /Library/Developer/CommandLineTools/SDKs/MacOSX[0-9]*.sdk; do
                [[ -d "${_cand}/System/Library/Frameworks/AGL.framework" ]] || continue
                if [[ -z "$_pick" ]] || [[ "$(printf '%s\n%s\n' "$(sdk_version "$_pick")" "$(sdk_version "$_cand")" | sort -t. -k1,1n -k2,2n | tail -n1)" == "$(sdk_version "$_cand")" ]]; then
                    _pick="$_cand"
                fi
            done
            [[ -n "$_pick" ]] || die "The default macOS SDK (${_default_sdk}) has no AGL.framework, which Qt ${QT_VERSION} links, and no other installed SDK has it. Install an older SDK (macOS 15) or set SDKROOT."
            export SDKROOT="$_pick"
            step "macOS SDK: ${SDKROOT} (the default SDK $(xcrun --sdk macosx --show-sdk-version 2>/dev/null) lacks AGL.framework, needed by Qt ${QT_VERSION})"
        fi
    fi
fi

# ── Node binary to bundle (--ycashd) ─────────────────────────────────────────
if [[ -n "$YCASHD_BIN" ]]; then
    [[ -f "$YCASHD_BIN" && -x "$YCASHD_BIN" ]] || die "--ycashd: not an executable file: $YCASHD_BIN"
    YCASHD_BIN="$(cd "$(dirname "$YCASHD_BIN")" && pwd)/$(basename "$YCASHD_BIN")"
    if [[ "$TARGET" == macos-* ]]; then
        # The node must run on the same architecture(s) as the wallet that starts it.
        _archs="$(lipo -archs "$YCASHD_BIN" 2>/dev/null || echo unknown)"
        case "$TARGET" in
            macos-arm64)      [[ "$_archs" == *arm64*  ]] || die "--ycashd: $YCASHD_BIN is [$_archs], need arm64" ;;
            macos-x86_64)     [[ "$_archs" == *x86_64* ]] || die "--ycashd: $YCASHD_BIN is [$_archs], need x86_64" ;;
            macos-universal)  [[ "$_archs" == *arm64* && "$_archs" == *x86_64* ]] || die "--ycashd: $YCASHD_BIN is [$_archs], need x86_64 and arm64" ;;
        esac
    fi
elif $DO_PACKAGE; then
    echo "WARNING: --package without --ycashd: the package will not contain a node; the wallet" >&2
    echo "         will only work against an already running ycashd (or --no-embedded)." >&2
fi

# Copy the node beside the wallet executable: strip a copy, never the original. On Windows the
# wallet starts ycashd.exe (src/connection.cpp embeddedZcashdProgram), elsewhere ycashd.
bundle_ycashd() {
    local dest_dir="$1"
    [[ -n "$YCASHD_BIN" ]] || return 0
    local name="ycashd"
    [[ "$TARGET" == windows-* ]] && name="ycashd.exe"
    mkdir -p "${dest_dir}"
    cp "$YCASHD_BIN" "${dest_dir}/${name}"
    chmod 755 "${dest_dir}/${name}"
    strip "${dest_dir}/${name}" 2>/dev/null || true
    step "Bundled ycashd: ${dest_dir}/${name} ($(du -h "${dest_dir}/${name}" | cut -f1))"
}

# ── Attestation subscriber binary to bundle (--attest) ───────────────────────
# Checked the way --ycashd is; it lands beside ycashd, where the wallet's launcher looks.
if [[ -n "$ATTEST_BIN" ]]; then
    [[ -f "$ATTEST_BIN" && -x "$ATTEST_BIN" ]] || die "--attest: not an executable file: $ATTEST_BIN"
    ATTEST_BIN="$(cd "$(dirname "$ATTEST_BIN")" && pwd)/$(basename "$ATTEST_BIN")"
    if [[ "$TARGET" == macos-* ]]; then
        _archs="$(lipo -archs "$ATTEST_BIN" 2>/dev/null || echo unknown)"
        case "$TARGET" in
            macos-arm64)      [[ "$_archs" == *arm64*  ]] || die "--attest: $ATTEST_BIN is [$_archs], need arm64" ;;
            macos-x86_64)     [[ "$_archs" == *x86_64* ]] || die "--attest: $ATTEST_BIN is [$_archs], need x86_64" ;;
            macos-universal)  [[ "$_archs" == *arm64* && "$_archs" == *x86_64* ]] || die "--attest: $ATTEST_BIN is [$_archs], need x86_64 and arm64" ;;
        esac
    fi
    step "Attestation subscriber to bundle: ${ATTEST_BIN}"
elif $DO_PACKAGE && [[ -n "$YCASHD_BIN" ]]; then
    echo "WARNING: --package without --attest: the package will not contain yellowback-attest; the" >&2
    echo "         wallet's subscriber launcher will be disabled (run the subscriber by hand)." >&2
fi

# ── Yugen helpers to bundle (--yugen-helpers) ────────────────────────────────
# All three or none: the node's Yugen sends need the builder, the prover and the verifier together.
if [[ -n "$YUGEN_DIR" ]]; then
    [[ -d "$YUGEN_DIR" ]] || die "--yugen-helpers: not a directory: $YUGEN_DIR"
    YUGEN_DIR="$(cd "$YUGEN_DIR" && pwd)"
    [[ "$TARGET" == windows-* ]] && die "--yugen-helpers: ycash6 publishes no Windows Yugen helpers"
    # b2verify, System B's root verifier, ships in ycash6 6.24.x packages beside the three helpers.
    [[ -f "$YUGEN_DIR/b2verify" && -x "$YUGEN_DIR/b2verify" ]] && YUGEN_HELPERS+=(b2verify)
    for _h in "${YUGEN_HELPERS[@]}"; do
        [[ -f "$YUGEN_DIR/$_h" && -x "$YUGEN_DIR/$_h" ]] || die "--yugen-helpers: no executable $_h in $YUGEN_DIR"
        if [[ "$TARGET" == macos-* ]]; then
            _archs="$(lipo -archs "$YUGEN_DIR/$_h" 2>/dev/null || echo unknown)"
            case "$TARGET" in
                macos-arm64)      [[ "$_archs" == *arm64*  ]] || die "--yugen-helpers: $_h is [$_archs], need arm64" ;;
                macos-x86_64)     [[ "$_archs" == *x86_64* ]] || die "--yugen-helpers: $_h is [$_archs], need x86_64" ;;
                macos-universal)  [[ "$_archs" == *arm64* && "$_archs" == *x86_64* ]] || die "--yugen-helpers: $_h is [$_archs], need x86_64 and arm64" ;;
            esac
        fi
    done
    [[ -n "$YCASHD_BIN" ]] || die "--yugen-helpers needs --ycashd: the helpers run under the bundled node"
    step "Yugen helpers to bundle: ${YUGEN_DIR} (${YUGEN_HELPERS[*]})"
fi

bundle_yugen() {
    local dest_dir="$1"
    [[ -n "$YUGEN_DIR" ]] || return 0
    mkdir -p "${dest_dir}"
    for _h in "${YUGEN_HELPERS[@]}"; do
        cp "$YUGEN_DIR/$_h" "${dest_dir}/$_h"
        chmod 755 "${dest_dir}/$_h"
        strip "${dest_dir}/$_h" 2>/dev/null || true
        step "Bundled $_h: ${dest_dir}/$_h ($(du -h "${dest_dir}/$_h" | cut -f1))"
    done
}

bundle_attest() {
    local dest_dir="$1"
    [[ -n "$ATTEST_BIN" ]] || return 0
    local name="yellowback-attest"
    [[ "$TARGET" == windows-* ]] && name="yellowback-attest.exe"
    mkdir -p "${dest_dir}"
    cp "$ATTEST_BIN" "${dest_dir}/${name}"
    chmod 755 "${dest_dir}/${name}"
    strip "${dest_dir}/${name}" 2>/dev/null || true
    step "Bundled yellowback-attest: ${dest_dir}/${name} ($(du -h "${dest_dir}/${name}" | cut -f1))"
}


echo ""
echo "╔══════════════════════════════════════════════════════╗"
echo "║              yecwallet build system                  ║"
echo "╠══════════════════════════════════════════════════════╣"
printf "║  Target       : %-35s  ║\n" "$TARGET"
printf "║  Build type   : %-35s  ║\n" "$BUILD_TYPE"
printf "║  Qt version   : %-35s  ║\n" "$QT_VERSION"
printf "║  App version  : %-35s  ║\n" "$APP_VERSION"
printf "║  Jobs         : %-35s  ║\n" "$JOBS"
printf "║  Qt root      : %-35s  ║\n" "$(basename "$QT_STATIC_ROOT")"
echo "╚══════════════════════════════════════════════════════╝"
echo ""

need cmake

# ── Step 1: Build Qt ──────────────────────────────────────────────────────────
if ! $APP_ONLY; then
    if [[ ( -f "${QT_STATIC_ROOT}/bin/qmake" || -f "${QT_STATIC_ROOT}/bin/qt-cmake" ) ]] && ! $REBUILD_QT; then
        step "Qt already built at ${QT_STATIC_ROOT} — skipping."
    else
        $REBUILD_QT && rm -rf "${QT_STATIC_ROOT}" "${WORK_DIR}/qt-build-${TARGET}"
        info "Building Qt ${QT_VERSION} (static) for ${TARGET}"
        step "This will take 30-90 minutes on first run."
        TARGET="$TARGET" \
        QT_VERSION="$QT_VERSION" \
        INSTALL_PREFIX="$QT_STATIC_ROOT" \
        JOBS="$JOBS" \
        WORK_DIR="$WORK_DIR" \
        LLVM_MINGW_ROOT="${LLVM_MINGW_ROOT}" \
            bash "${SCRIPT_DIR}/scripts/build-qt.sh"
    fi
fi

$DEPS_ONLY && { step "Deps-only mode: done."; exit 0; }

# ── Step 2: Configure yecwallet ───────────────────────────────────────────────
info "Configuring yecwallet for ${TARGET}"

# Remove only the final executable so CMake re-links without wiping the build cache.
BIN_EARLY="${BUILD_DIR}/bin/yecwallet"
[[ "$TARGET" == "windows-x86_64" ]] && BIN_EARLY="${BIN_EARLY}.exe"
rm -f "${BIN_EARLY}"
mkdir -p "${BUILD_DIR}"

CMAKE_ARGS=(
    -S "${SCRIPT_DIR}"
    -B "${BUILD_DIR}"
    -G Ninja
    -DCMAKE_BUILD_TYPE="${BUILD_TYPE}"
    -DCMAKE_PREFIX_PATH="${QT_STATIC_ROOT}"
    -DQT_STATIC=ON
)

case "$TARGET" in
linux-x86_64)
    CMAKE_ARGS+=(
        -DCMAKE_TOOLCHAIN_FILE="${SCRIPT_DIR}/cmake/toolchains/linux-x86_64.cmake"
    )
    ;;
windows-x86_64)
    CMAKE_ARGS+=(
        -DCMAKE_TOOLCHAIN_FILE="${SCRIPT_DIR}/cmake/toolchains/windows-x86_64-llvm-mingw.cmake"
        -DLLVM_MINGW_ROOT="${LLVM_MINGW_ROOT}"
    )
    ;;
macos-x86_64|macos-arm64)
    CMAKE_ARGS+=(
        -DCMAKE_TOOLCHAIN_FILE="${SCRIPT_DIR}/cmake/toolchains/macos-universal.cmake"
        # Override to single arch for non-universal builds
        -DCMAKE_OSX_ARCHITECTURES="${TARGET#macos-}"
    )
    ;;
macos-universal)
    CMAKE_ARGS+=(
        -DCMAKE_TOOLCHAIN_FILE="${SCRIPT_DIR}/cmake/toolchains/macos-universal.cmake"
    )
    ;;
esac

need ninja
cmake "${CMAKE_ARGS[@]}"

# ── Step 3: Build ─────────────────────────────────────────────────────────────
info "Building yecwallet"
cmake --build "${BUILD_DIR}" --parallel "${JOBS}"

# ── Step 4: Verify static linkage ────────────────────────────────────────────
info "Verifying static linkage"
BIN="${BUILD_DIR}/bin/yecwallet"
[[ "$TARGET" == "windows-x86_64" ]] && BIN="${BIN}.exe"

if [[ "$TARGET" == "linux-x86_64" ]]; then
    if ldd "${BIN}" 2>/dev/null | grep -qi "qt"; then
        die "Qt appears to be dynamically linked! Check your Qt prefix."
    fi
    step "Qt is statically linked ✓"
    ldd "${BIN}" | grep -v "=>" || true
elif [[ "$TARGET" == macos-* ]]; then
    if otool -L "${BIN}" 2>/dev/null | grep -qi "Qt"; then
        die "Qt appears to be dynamically linked! Check your Qt prefix."
    fi
    step "Qt is statically linked ✓"
fi

# ── Step 5: Package ───────────────────────────────────────────────────────────
if $DO_PACKAGE; then
    info "Packaging"
    mkdir -p "${ARTIFACTS_DIR}"

    case "$TARGET" in
    linux-x86_64)
        PKG_DIR="${BUILD_DIR}/pkg/yecwallet-v${APP_VERSION}"
        mkdir -p "${PKG_DIR}"
        cp "${BIN}"             "${PKG_DIR}/"
        cp "${SCRIPT_DIR}/LICENSE" "${PKG_DIR}/"
        bundle_ycashd "${PKG_DIR}"
        bundle_attest "${PKG_DIR}"
        bundle_yugen "${PKG_DIR}"
        TARBALL="${ARTIFACTS_DIR}/linux-x86_64-yecwallet-v${APP_VERSION}.tar.gz"
        tar -czf "${TARBALL}" -C "${BUILD_DIR}/pkg" "yecwallet-v${APP_VERSION}"
        step "Package: ${TARBALL}"
        ;;
    windows-x86_64)
        PKG_DIR="${BUILD_DIR}/pkg/yecwallet-v${APP_VERSION}"
        mkdir -p "${PKG_DIR}"
        cp "${BIN}"             "${PKG_DIR}/"
        cp "${SCRIPT_DIR}/LICENSE" "${PKG_DIR}/"
        bundle_ycashd "${PKG_DIR}"
        bundle_attest "${PKG_DIR}"
        ZIPFILE="${ARTIFACTS_DIR}/windows-x86_64-yecwallet-v${APP_VERSION}.zip"
        (cd "${BUILD_DIR}/pkg" && zip -r "${ZIPFILE}" "yecwallet-v${APP_VERSION}")
        step "Package: ${ZIPFILE}"
        ;;
    macos-*|macos-universal)
        APP_BUNDLE="${BUILD_DIR}/bin/yecwallet.app"
        [[ -d "${APP_BUNDLE}" ]] || die "App bundle not found: ${APP_BUNDLE}"
        bundle_ycashd "${APP_BUNDLE}/Contents/MacOS"
        bundle_attest "${APP_BUNDLE}/Contents/MacOS"
        bundle_yugen "${APP_BUNDLE}/Contents/MacOS"
        step "Running macdeployqt..."
        # Static Qt: macdeployqt finds no frameworks to copy and says so; it still fixes up the
        # bundle's plugin/rpath layout, so keep it. The .dmg is made with hdiutil rather than
        # macdeployqt -dmg, which names the volume after the bundle's full build path.
        "${QT_STATIC_ROOT}/bin/macdeployqt" "${APP_BUNDLE}" 2>&1 | grep -v -E '^WARNING: ?$|Could not find any external Qt frameworks|Perhaps macdeployqt was already used|you will need to rebuild' || true
        # Ad-hoc signatures, no Apple identity (docs/release.md): macOS on Apple Silicon runs no
        # unsigned arm64 binary, and copying, stripping and macdeployqt can invalidate the one the
        # linker added. Sign every Mach-O inside first, then seal the bundle; then check it.
        step "Ad-hoc signing the bundle (codesign --sign -; no Developer ID, not notarized)..."
        while IFS= read -r -d '' _f; do
            [[ "${_f}" == "${APP_BUNDLE}/Contents/MacOS/yecwallet" ]] && continue
            file -b "${_f}" | grep -q 'Mach-O' || continue
            codesign --force --sign - --timestamp=none "${_f}"
        done < <(find "${APP_BUNDLE}/Contents" -type f -print0)
        codesign --force --sign - --timestamp=none "${APP_BUNDLE}"
        _arch_opt=()
        [[ "$TARGET" != macos-universal ]] && _arch_opt=(--arch "${TARGET#macos-}")
        bash "${SCRIPT_DIR}/contrib/yecwallet-release/check-macos-adhoc.sh" "${APP_BUNDLE}" ${_arch_opt[@]+"${_arch_opt[@]}"}
        DMG="${ARTIFACTS_DIR}/${TARGET}-yecwallet-v${APP_VERSION}.dmg"
        STAGE="${BUILD_DIR}/dmg-stage"
        rm -rf "${STAGE}" "${DMG}"
        mkdir -p "${STAGE}"
        cp -R "${APP_BUNDLE}" "${STAGE}/"
        ln -s /Applications "${STAGE}/Applications"
        # hdiutil fails now and then with "Resource busy" on CI runners: three tries.
        for _try in 1 2 3; do
            hdiutil create -quiet -volname "YecWallet ${APP_VERSION}" -srcfolder "${STAGE}" -ov -format UDZO "${DMG}" && break
            [[ $_try -lt 3 ]] || die "hdiutil create failed three times"
            step "hdiutil create failed (try ${_try}); retrying in 10 s"
            sleep 10
        done
        rm -rf "${STAGE}"
        bash "${SCRIPT_DIR}/contrib/yecwallet-release/check-macos-adhoc.sh" "${DMG}" ${_arch_opt[@]+"${_arch_opt[@]}"}
        step "Package: ${DMG} ($(du -h "${DMG}" | cut -f1))"
        ;;
    esac
fi

info "Done"
echo "  Binary : ${BIN}"
[[ $DO_PACKAGE == true ]] && echo "  Artifacts: ${ARTIFACTS_DIR}/"
