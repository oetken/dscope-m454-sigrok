#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-3.0-or-later
set -euo pipefail

if [ "$#" -ne 1 ]; then
    echo "Usage: $0 <path-to-libsigrok-source-dir>" >&2
    exit 1
fi

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO_ROOT="$(cd "${SCRIPT_DIR}/.." && pwd)"
SIGROK_DIR="$(cd "$1" && pwd)"

if [ ! -f "${SIGROK_DIR}/configure.ac" ] || [ ! -f "${SIGROK_DIR}/Makefile.am" ]; then
    echo "Error: ${SIGROK_DIR} does not look like a libsigrok source tree." >&2
    exit 1
fi

DRIVER_SRC="${REPO_ROOT}/driver/dreamsourcelab-dscope-m454"
DRIVER_DST="${SIGROK_DIR}/src/hardware/dreamsourcelab-dscope-m454"

mkdir -p "${DRIVER_DST}"
cp -f "${DRIVER_SRC}/protocol.h" "${DRIVER_SRC}/protocol.c" "${DRIVER_SRC}/api.c" "${DRIVER_DST}/"

python3 - "${SIGROK_DIR}" <<'PY'
import pathlib
import sys

root = pathlib.Path(sys.argv[1])

# 1. Patch configure.ac
cfg_path = root / "configure.ac"
cfg = cfg_path.read_text(encoding="utf-8")
cfg_line = "SR_DRIVER([DreamSourceLab DSCope M454], [dreamsourcelab-dscope-m454], [libusb])"
if cfg_line not in cfg:
    anchor = "SR_DRIVER([DreamSourceLab DSLogic], [dreamsourcelab-dslogic], [libusb])"
    if anchor not in cfg:
        raise SystemExit(f"Anchor not found in {cfg_path}")
    cfg = cfg.replace(anchor, f"{cfg_line}\n{anchor}", 1)
    cfg_path.write_text(cfg, encoding="utf-8")
    print(f"Patched {cfg_path}")
else:
    print(f"Already patched: {cfg_path}")

# 2. Patch Makefile.am
mk_path = root / "Makefile.am"
mk = mk_path.read_text(encoding="utf-8")
mk_block = (
    "if HW_DREAMSOURCELAB_DSCOPE_M454\n"
    "src_libdrivers_la_SOURCES += \\\n"
    "\tsrc/hardware/dreamsourcelab-dscope-m454/protocol.h \\\n"
    "\tsrc/hardware/dreamsourcelab-dscope-m454/protocol.c \\\n"
    "\tsrc/hardware/dreamsourcelab-dscope-m454/api.c\n"
    "endif"
)
if "HW_DREAMSOURCELAB_DSCOPE_M454" not in mk:
    anchor = "if HW_DREAMSOURCELAB_DSLOGIC"
    if anchor not in mk:
        raise SystemExit(f"Anchor not found in {mk_path}")
    mk = mk.replace(anchor, f"{mk_block}\n{anchor}", 1)
    mk_path.write_text(mk, encoding="utf-8")
    print(f"Patched {mk_path}")
else:
    print(f"Already patched: {mk_path}")
PY

echo "Successfully applied dreamsourcelab-dscope-m454 driver to ${SIGROK_DIR}."
