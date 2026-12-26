#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-3.0-or-later
set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO_ROOT="$(cd "${SCRIPT_DIR}/.." && pwd)"

PREFIX_SRC="${1:-/opt/dscope-m454-sigrok}"
PKG_VERSION="${2:-0.6.0-1}"
OUT_DIR="${3:-${REPO_ROOT}/dist}"

PKG_NAME="dscope-m454-sigrok"
INSTALL_PREFIX="/opt/dscope-m454-sigrok"
ARCH="$(dpkg --print-architecture)"

if [ ! -d "${PREFIX_SRC}/lib" ]; then
    echo "Error: built prefix directory not found at ${PREFIX_SRC} (expected ${PREFIX_SRC}/lib)" >&2
    exit 1
fi

STAGE="$(mktemp -d)"
WORK="$(mktemp -d)"
trap 'rm -rf "${STAGE}" "${WORK}"' EXIT

mkdir -p \
    "${STAGE}/DEBIAN" \
    "${STAGE}${INSTALL_PREFIX}" \
    "${STAGE}/usr/local/bin" \
    "${STAGE}/etc/udev/rules.d" \
    "${STAGE}/usr/share/applications" \
    "${STAGE}/usr/share/doc/${PKG_NAME}"

# Copy built sigrok + PulseView prefix (drop static/libtool archives & headers to keep runtime package lean)
cp -a "${PREFIX_SRC}/." "${STAGE}${INSTALL_PREFIX}/"
rm -rf "${STAGE}${INSTALL_PREFIX}/include" "${STAGE}${INSTALL_PREFIX}/lib/pkgconfig"
find "${STAGE}${INSTALL_PREFIX}/lib" -maxdepth 1 \( -name '*.a' -o -name '*.la' \) -delete || true

# Ensure tools & udev rule are present
mkdir -p "${STAGE}${INSTALL_PREFIX}/share/m454-tools"
install -m 0755 "${REPO_ROOT}/tools/sigrok-fwextract-dreamsourcelab-dscope-m454" \
    "${STAGE}${INSTALL_PREFIX}/share/m454-tools/"
install -m 0644 "${REPO_ROOT}/tools/extract_dslz_lz4.py" \
    "${REPO_ROOT}/tools/m454_probe.py" \
    "${REPO_ROOT}/tools/m454_capture.py" \
    "${STAGE}${INSTALL_PREFIX}/share/m454-tools/"
install -m 0644 "${REPO_ROOT}/udev/60-dreamsourcelab-m454.rules" \
    "${STAGE}/etc/udev/rules.d/60-dreamsourcelab-m454.rules"

# Install non-conflicting wrapper commands in /usr/local/bin
if [ -x "${STAGE}${INSTALL_PREFIX}/bin/sigrok-cli" ]; then
    cat > "${STAGE}/usr/local/bin/dscope-m454-sigrok-cli" <<EOF
#!/bin/sh
export LD_LIBRARY_PATH="${INSTALL_PREFIX}/lib\${LD_LIBRARY_PATH:+:\$LD_LIBRARY_PATH}"
exec "${INSTALL_PREFIX}/bin/sigrok-cli" "\$@"
EOF
    chmod 0755 "${STAGE}/usr/local/bin/dscope-m454-sigrok-cli"
fi

if [ -x "${STAGE}${INSTALL_PREFIX}/bin/pulseview" ]; then
    cat > "${STAGE}/usr/local/bin/dscope-m454-pulseview" <<EOF
#!/bin/sh
export LD_LIBRARY_PATH="${INSTALL_PREFIX}/lib\${LD_LIBRARY_PATH:+:\$LD_LIBRARY_PATH}"
exec "${INSTALL_PREFIX}/bin/pulseview" "\$@"
EOF
    chmod 0755 "${STAGE}/usr/local/bin/dscope-m454-pulseview"

    cat > "${STAGE}/usr/share/applications/dscope-m454-pulseview.desktop" <<'EOF'
[Desktop Entry]
Type=Application
Name=PulseView (DSCope M454)
Comment=Oscilloscope and Logic Analyzer GUI for DreamSourceLab DSCope M454
Exec=dscope-m454-pulseview -d dreamsourcelab-dscope-m454
Icon=pulseview
Terminal=false
Categories=Development;Electronics;Engineering;
EOF
    chmod 0644 "${STAGE}/usr/share/applications/dscope-m454-pulseview.desktop"
fi

ln -s "${INSTALL_PREFIX}/share/m454-tools/sigrok-fwextract-dreamsourcelab-dscope-m454" \
    "${STAGE}/usr/local/bin/sigrok-fwextract-dreamsourcelab-dscope-m454"

# Documentation & copyright
install -m 0644 "${REPO_ROOT}/LICENSE" "${STAGE}/usr/share/doc/${PKG_NAME}/LICENSE"
install -m 0644 "${REPO_ROOT}/README.md" "${STAGE}/usr/share/doc/${PKG_NAME}/README.md"
if [ -f "${PREFIX_SRC}/THIRD-PARTY-SOURCES.txt" ]; then
    install -m 0644 "${PREFIX_SRC}/THIRD-PARTY-SOURCES.txt" \
        "${STAGE}/usr/share/doc/${PKG_NAME}/THIRD-PARTY-SOURCES.txt"
fi

cat > "${STAGE}/usr/share/doc/${PKG_NAME}/copyright" <<'EOF'
Format: https://www.debian.org/doc/packaging-manuals/copyright-format/1.0/
Upstream-Name: dscope-m454-sigrok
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
 /usr/share/doc/dscope-m454-sigrok/LICENSE.
EOF
chmod 0644 "${STAGE}/usr/share/doc/${PKG_NAME}/copyright"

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
libsigrokdecode 4
EOF
    mapfile -t ELF_FILES < <(
        find "${STAGE}${INSTALL_PREFIX}/bin" "${STAGE}${INSTALL_PREFIX}/lib" \
            -maxdepth 2 -type f \( -perm -0111 -o -name '*.so*' \) 2>/dev/null
    )
    if [ "${#ELF_FILES[@]}" -gt 0 ]; then
        SHLIB_DEPS="$(
            cd "${WORK}" && \
            dpkg-shlibdeps -O -l"${STAGE}${INSTALL_PREFIX}/lib" "${ELF_FILES[@]}" 2>/dev/null \
                | sed -n 's/^shlibs:Depends=//p'
        )"
    fi
fi

DEPENDS_LINE="udev"
if [ -n "${SHLIB_DEPS}" ]; then
    DEPENDS_LINE="${SHLIB_DEPS}, udev"
fi

INSTALLED_KB="$(du -sk "${STAGE}/opt" "${STAGE}/usr" "${STAGE}/etc" | awk '{s+=$1} END {print s}')"

cat > "${STAGE}/DEBIAN/control" <<EOF
Package: ${PKG_NAME}
Version: ${PKG_VERSION}
Section: electronics
Priority: optional
Architecture: ${ARCH}
Installed-Size: ${INSTALLED_KB}
Maintainer: oetken <oetken@users.noreply.github.com>
Homepage: https://github.com/oetken/dscope-m454-sigrok
Depends: ${DEPENDS_LINE}
Recommends: python3, p7zip-full | 7zip
Suggests: sigrok-firmware-dreamsourcelab-dscope-m454
Description: DreamSourceLab DSCope M454 driver, sigrok-cli, and PulseView
 Self-contained build of libsigrok (with the native dreamsourcelab-dscope-m454
 4-analog + 8-digital MSO driver), libsigrokdecode, sigrok-cli, and PulseView
 installed under /opt/dscope-m454-sigrok with no conflicts against distro
 sigrok packages.
 .
 Includes udev rules for VID 2A0E / PID 0080 and the turnkey firmware extractor
 sigrok-fwextract-dreamsourcelab-dscope-m454. Proprietary FPGA firmware is not
 bundled; extract it from a local DSWave install or install a firmware package.
EOF
chmod 0644 "${STAGE}/DEBIAN/control"

cat > "${STAGE}/DEBIAN/conffiles" <<'EOF'
/etc/udev/rules.d/60-dreamsourcelab-m454.rules
EOF
chmod 0644 "${STAGE}/DEBIAN/conffiles"

cat > "${STAGE}/DEBIAN/postinst" <<'EOF'
#!/bin/sh
set -e
if [ "$1" = "configure" ] && command -v udevadm >/dev/null 2>&1; then
    udevadm control --reload-rules >/dev/null 2>&1 || true
    udevadm trigger --subsystem-match=usb --attr-match=idVendor=2a0e --attr-match=idProduct=0080 >/dev/null 2>&1 || true
fi
if [ "$1" = "configure" ] && command -v update-desktop-database >/dev/null 2>&1; then
    update-desktop-database -q /usr/share/applications >/dev/null 2>&1 || true
fi
exit 0
EOF
chmod 0755 "${STAGE}/DEBIAN/postinst"

cat > "${STAGE}/DEBIAN/postrm" <<'EOF'
#!/bin/sh
set -e
if [ "$1" = "remove" ] || [ "$1" = "purge" ]; then
    if command -v udevadm >/dev/null 2>&1; then
        udevadm control --reload-rules >/dev/null 2>&1 || true
    fi
    if command -v update-desktop-database >/dev/null 2>&1; then
        update-desktop-database -q /usr/share/applications >/dev/null 2>&1 || true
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
