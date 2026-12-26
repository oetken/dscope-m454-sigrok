#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-3.0-or-later
set -euo pipefail

# Build a drop-in replacement Debian package (libsigrok-ds454) that provides
# and replaces distro libsigrok4/libsigrok4t64 and libsigrokcxx4/libsigrokcxx4t64
# so stock distro `sigrok-cli` and `pulseview` support DreamSourceLab DSCope M454.
#
# Usage:
#   ./packaging/build-libsigrok-deb.sh <libsigrok-prefix-or-build-dir> [version] [out-dir] [libsigrok-src-dir]

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO_ROOT="$(cd "${SCRIPT_DIR}/.." && pwd)"

LIB_SRC="${1:-/opt/dscope-m454-sigrok}"
PKG_VERSION="${2:-0.6.0-1}"
OUT_DIR="${3:-${REPO_ROOT}/dist}"
SR_SRC="${4:-}"

PKG_NAME="libsigrok-ds454"
ARCH="$(dpkg --print-architecture)"
MULTIARCH="$(dpkg-architecture -qDEB_HOST_MULTIARCH 2>/dev/null || echo "${ARCH}-linux-gnu")"
COMPAT_VER="0.6.0"

# Locate libsigrok.so.4* and libsigrokcxx.so.4* from either an installed prefix
# (<prefix>/lib) or a local libsigrok build tree (.libs & bindings/cxx/.libs).
find_lib() {
    local base="$1"
    local f
    for f in \
        "${LIB_SRC}/lib/${base}".so.4.* \
        "${LIB_SRC}/lib/${base}.so.4" \
        "${LIB_SRC}/.libs/${base}".so.4.* \
        "${LIB_SRC}/.libs/${base}.so.4" \
        "${LIB_SRC}/bindings/cxx/.libs/${base}".so.4.* \
        "${LIB_SRC}/bindings/cxx/.libs/${base}.so.4"; do
        if [ -f "$f" ] && [ ! -L "$f" ]; then
            echo "$f"
            return 0
        fi
    done
    return 1
}

LIBSIGROK_SO="$(find_lib libsigrok || true)"
LIBSIGROKCXX_SO="$(find_lib libsigrokcxx || true)"

if [ -z "${LIBSIGROK_SO}" ] || [ -z "${LIBSIGROKCXX_SO}" ]; then
    echo "Error: could not locate libsigrok.so.4* and libsigrokcxx.so.4* under ${LIB_SRC}" >&2
    exit 1
fi

STAGE="$(mktemp -d)"
WORK="$(mktemp -d)"
trap 'rm -rf "${STAGE}" "${WORK}"' EXIT

LIBDIR="${STAGE}/usr/lib/${MULTIARCH}"
mkdir -p \
    "${STAGE}/DEBIAN" \
    "${LIBDIR}" \
    "${STAGE}/usr/lib/udev/rules.d" \
    "${STAGE}/usr/bin" \
    "${STAGE}/usr/share/doc/${PKG_NAME}"

# Install libsigrok.so.4 and libsigrokcxx.so.4 with standard SONAME symlinks
SR_REAL="$(basename "${LIBSIGROK_SO}")"
CXX_REAL="$(basename "${LIBSIGROKCXX_SO}")"
install -m 0644 "${LIBSIGROK_SO}" "${LIBDIR}/${SR_REAL}"
if [ "${SR_REAL}" != "libsigrok.so.4" ]; then
    ln -sf "${SR_REAL}" "${LIBDIR}/libsigrok.so.4"
fi
install -m 0644 "${LIBSIGROKCXX_SO}" "${LIBDIR}/${CXX_REAL}"
if [ "${CXX_REAL}" != "libsigrokcxx.so.4" ]; then
    ln -sf "${CXX_REAL}" "${LIBDIR}/libsigrokcxx.so.4"
fi

# Install udev rules (keep upstream libsigrok rules if source tree is provided + M454 rule)
if [ -n "${SR_SRC}" ] && [ -d "${SR_SRC}/contrib" ]; then
    for r in 60-libsigrok.rules 61-libsigrok-plugdev.rules 61-libsigrok-uaccess.rules; do
        if [ -f "${SR_SRC}/contrib/${r}" ]; then
            install -m 0644 "${SR_SRC}/contrib/${r}" "${STAGE}/usr/lib/udev/rules.d/${r}"
        fi
    done
fi
install -m 0644 "${REPO_ROOT}/udev/60-dreamsourcelab-m454.rules" \
    "${STAGE}/usr/lib/udev/rules.d/60-dreamsourcelab-m454.rules"

# Install turnkey firmware extractor CLI (Debian Policy: /usr/bin, not /usr/local/bin)
install -m 0755 "${REPO_ROOT}/tools/sigrok-fwextract-dreamsourcelab-dscope-m454" \
    "${STAGE}/usr/bin/sigrok-fwextract-dreamsourcelab-dscope-m454"

# Documentation & copyright
install -m 0644 "${REPO_ROOT}/LICENSE" "${STAGE}/usr/share/doc/${PKG_NAME}/LICENSE"
install -m 0644 "${REPO_ROOT}/README.md" "${STAGE}/usr/share/doc/${PKG_NAME}/README.md"
if [ -f "${LIB_SRC}/THIRD-PARTY-SOURCES.txt" ]; then
    install -m 0644 "${LIB_SRC}/THIRD-PARTY-SOURCES.txt" \
        "${STAGE}/usr/share/doc/${PKG_NAME}/THIRD-PARTY-SOURCES.txt"
fi

cat > "${STAGE}/usr/share/doc/${PKG_NAME}/copyright" <<'EOF'
Format: https://www.debian.org/doc/packaging-manuals/copyright-format/1.0/
Upstream-Name: libsigrok-ds454
Source: https://github.com/oetken/dscope-m454-sigrok

Files: *
Copyright: 2026 oetken <oetken@users.noreply.github.com>
           The sigrok project contributors
License: GPL-3.0+
 This package is free software; you can redistribute it and/or modify
 it under the terms of the GNU General Public License as published by
 the Free Software Foundation; either version 3 of the License, or
 (at your option) any later version.
 .
 On Debian systems, the complete text of the GNU General Public License
 version 3 can be found in /usr/share/common-licenses/GPL-3 and in
 /usr/share/doc/libsigrok-ds454/LICENSE.
EOF
chmod 0644 "${STAGE}/usr/share/doc/${PKG_NAME}/copyright"

# Provide shlibs metadata for reverse-dependencies
cat > "${STAGE}/DEBIAN/shlibs" <<EOF
libsigrok 4 ${PKG_NAME} (>= ${PKG_VERSION})
libsigrokcxx 4 ${PKG_NAME} (>= ${PKG_VERSION})
EOF
chmod 0644 "${STAGE}/DEBIAN/shlibs"

# Compute exact shared-library Depends using dpkg-shlibdeps
SHLIB_DEPS=""
if command -v dpkg-shlibdeps >/dev/null 2>&1; then
    mkdir -p "${WORK}/debian"
    cat > "${WORK}/debian/control" <<EOF
Source: ${PKG_NAME}

Package: ${PKG_NAME}
Architecture: ${ARCH}
EOF
    cat > "${WORK}/debian/shlibs.local" <<'EOF'
libsigrok 4
libsigrokcxx 4
EOF
    SHLIB_DEPS="$(
        cd "${WORK}" && \
        dpkg-shlibdeps -O -l"${LIBDIR}" "${LIBDIR}/${SR_REAL}" "${LIBDIR}/${CXX_REAL}" 2>/dev/null \
            | sed -n 's/^shlibs:Depends=//p'
    )"
fi

DEPENDS_LINE="${SHLIB_DEPS}"
if [ -n "${DEPENDS_LINE}" ]; then
    DEPENDS_LINE="${DEPENDS_LINE}, udev"
else
    DEPENDS_LINE="udev"
fi

INSTALLED_KB="$(du -sk "${STAGE}/usr" | awk '{print $1}')"

cat > "${STAGE}/DEBIAN/control" <<EOF
Package: ${PKG_NAME}
Version: ${PKG_VERSION}
Section: libs
Priority: optional
Architecture: ${ARCH}
Installed-Size: ${INSTALLED_KB}
Maintainer: oetken <oetken@users.noreply.github.com>
Homepage: https://github.com/oetken/dscope-m454-sigrok
Depends: ${DEPENDS_LINE}
Recommends: python3, p7zip-full | 7zip
Suggests: sigrok-firmware-dreamsourcelab-dscope-m454, pulseview, sigrok-cli
Provides: libsigrok4 (= ${COMPAT_VER}), libsigrok4t64 (= ${COMPAT_VER}), libsigrokcxx4 (= ${COMPAT_VER}), libsigrokcxx4t64 (= ${COMPAT_VER})
Replaces: libsigrok4, libsigrok4t64, libsigrokcxx4, libsigrokcxx4t64
Conflicts: libsigrok4, libsigrok4t64, libsigrokcxx4, libsigrokcxx4t64
Description: libsigrok & libsigrokcxx shared libraries with DSCope M454 driver
 Drop-in replacement for Debian/Ubuntu libsigrok4(t64) and libsigrokcxx4(t64)
 built with the native dreamsourcelab-dscope-m454 4-analog + 8-digital MSO
 hardware driver, enabling stock distro sigrok-cli and PulseView to use the
 DreamSourceLab DSCope M454 directly.
 .
 Includes udev rules for VID 2A0E / PID 0080 and the firmware extractor
 sigrok-fwextract-dreamsourcelab-dscope-m454. Proprietary FPGA firmware is not
 bundled; extract it from a local DSWave install or install a firmware package.
EOF
chmod 0644 "${STAGE}/DEBIAN/control"

cat > "${STAGE}/DEBIAN/triggers" <<'EOF'
activate-noawait ldconfig
EOF
chmod 0644 "${STAGE}/DEBIAN/triggers"

cat > "${STAGE}/DEBIAN/postinst" <<'EOF'
#!/bin/sh
set -e
if [ "$1" = "configure" ]; then
    if command -v ldconfig >/dev/null 2>&1; then
        ldconfig || true
    fi
    if command -v udevadm >/dev/null 2>&1; then
        udevadm control --reload-rules >/dev/null 2>&1 || true
        udevadm trigger --subsystem-match=usb --attr-match=idVendor=2a0e --attr-match=idProduct=0080 >/dev/null 2>&1 || true
    fi
fi
exit 0
EOF
chmod 0755 "${STAGE}/DEBIAN/postinst"

cat > "${STAGE}/DEBIAN/postrm" <<'EOF'
#!/bin/sh
set -e
if [ "$1" = "remove" ] || [ "$1" = "purge" ]; then
    if command -v ldconfig >/dev/null 2>&1; then
        ldconfig || true
    fi
    if command -v udevadm >/dev/null 2>&1; then
        udevadm control --reload-rules >/dev/null 2>&1 || true
    fi
fi
exit 0
EOF
chmod 0755 "${STAGE}/DEBIAN/postrm"

find "${STAGE}" -type d -exec chmod 0755 {} +
chmod -R go-w "${STAGE}"

mkdir -p "${OUT_DIR}"
DEB_PATH="${OUT_DIR}/${PKG_NAME}_${PKG_VERSION}_${ARCH}.deb"
dpkg-deb --root-owner-group --build "${STAGE}" "${DEB_PATH}"

echo "Built ${DEB_PATH}"
dpkg-deb --info "${DEB_PATH}"
dpkg-deb --contents "${DEB_PATH}"
