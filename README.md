# DreamSourceLab DSCope M454 — Native `libsigrok` Driver

Native **libsigrok** hardware driver (`dreamsourcelab-dscope-m454`) and standalone Python diagnostic tools for the **DreamSourceLab DSCope M454** (`VID 0x2A0E`, `PID 0x0080`, WCH CH569 + Xilinx Spartan-6 `XC6SLX16`, 4 analog BNC channels + 8 digital logic channels).

## Supported Features

- **12 MSO Channels:**
  - `D0..D7` (`Logic` channel group, configurable threshold `0.0–5.0 V`, default `1.4 V`)
  - `CH1..CH4` (individual analog channel groups, 12 `V/div` ranges from `1 mV/div` to `5 V/div`, `DC`/`AC` coupling, `20 MHz` bandwidth limit)
- **Sample Rates:** 17 rates from `1 kHz` to `100 MHz` (matched `ADIV`/`DDIV` dividers)
- **Acquisition Modes:**
  - **Buffer Mode** (`data_source=Buffer`, `HW_BASE_MODE = 0x0000`): Up to `100 MHz` on-board SDRAM capture (up to `16 MB` / `4M` samples with `64 KB` chunked async URBs) with rising/falling analog edge trigger on `CH1..CH4`
  - **Continuous / Hardware Stream Mode** (`data_source=Stream` / `SR_CONF_CONTINUOUS`, `HW_BASE_MODE = 0x0006`): Unbounded real-time USB streaming up to `10 MHz` / `1G` samples (verified live up to `5 MHz` on all 12 channels = `25 MB/s`, and `10 kHz..100 kHz` with `4 KB`/`60 KB` low-latency URBs)
- **Factory Zero Calibration:** Automatically reads per-channel zero-offset calibration (`0x0CAB`) from on-board EEPROM
- **FPGA Boot & Security Handshake:** Automatic bitstream upload (`dreamsourcelab-dscope-m454.bin`) and EEPROM→FPGA security unlock (`SEC_PASS`)
- **Robust Stop & Recovery:** Clean stream/buffer stop (`0x01=0x0000` → `0x02=0x0008` → `0x02=0x0004`), `64 KB` `EP 0x86` drain, `EP 0x84` arbitration stall recovery, and out-of-range setting clamping

## Repository Layout

| Path | Description |
|---|---|
| `driver/dreamsourcelab-dscope-m454/` | Native `libsigrok` C driver (`protocol.h`, `protocol.c`, `api.c`) |
| `scripts/apply-to-libsigrok.sh` | Applies the driver to any upstream `sigrokproject/libsigrok` checkout |
| `packaging/build-libsigrok-deb.sh` | Builds `libsigrok-ds454_*.deb` (drop-in replacement for distro `libsigrok4(t64)` & `libsigrokcxx4(t64)`) |
| `packaging/build-deb.sh` | Packages a standalone `/opt/dscope-m454-sigrok` prefix + udev rules into `dscope-m454-sigrok_*.deb` |
| `tools/sigrok-fwextract-dreamsourcelab-dscope-m454` | Turnkey extractor that locates & installs `dreamsourcelab-dscope-m454.bin` from a local `DSWave.exe` |
| `tools/extract_dslz_lz4.py` | Generic `DSLZ` payload inspector/extractor for `DSWave.exe` |
| `tools/m454_probe.py` | Standalone `libusb-1.0` probe, FPGA boot & `SEC_PASS` verification tool |
| `tools/m454_capture.py` | Standalone multi-channel capture script with CSV export |
| `udev/60-dreamsourcelab-m454.rules` | Linux / WSL2 udev rule for non-root USB access |
| `.github/workflows/build.yml` | GitHub Actions CI building **Linux** and **Windows (MSYS2 UCRT64)** artifacts |

---

## Firmware Setup (Required Once)

The proprietary Spartan-6 (`XC6SLX16`) FPGA bitstream is **not** redistributed in this repository. Extract it directly from the official DreamSourceLab **DSWave** installer (downloaded automatically, from a local setup `.exe`, or from an existing `DSWave.exe` install — unpacking the NSIS setup `.exe` requires `7z`/`p7zip-full`):

```bash
# Download the official DSWave installer from DreamSourceLab, extract & install automatically:
python3 tools/sigrok-fwextract-dreamsourcelab-dscope-m454 --download --install

# Or extract from an already downloaded DSWave setup installer (no installation needed):
python3 tools/sigrok-fwextract-dreamsourcelab-dscope-m454 DSWave_v1.3.0_x64_setup.exe --install

# Or auto-detect an already installed DSWave.exe:
python3 tools/sigrok-fwextract-dreamsourcelab-dscope-m454 --install
```

Expected output: `dreamsourcelab-dscope-m454.bin` (`466,408` bytes, Xilinx Spartan-6 `XC6SLX16`, `IDCODE 0x04002093`, SHA-256 `f45a97ea44ffda110cffc659eaba250d191985f7e60fdfcbd153b57372e9cfa1`).

Firmware search paths used by `libsigrok`:
- **Linux / WSL2:** `~/.local/share/sigrok-firmware/dreamsourcelab-dscope-m454.bin` (or `/usr/local/share/sigrok-firmware/dreamsourcelab-dscope-m454.bin`)
- **Windows:** `C:\ProgramData\sigrok-firmware\dreamsourcelab-dscope-m454.bin` (or `<install-dir>\share\sigrok-firmware\dreamsourcelab-dscope-m454.bin`)

---

## Installing via Debian Packages (`.deb`)

Separate `.deb` packages are built automatically by **GitHub Actions** for **Ubuntu 24.04 (Noble)** (`*-ubuntu24.04-deb`) and **Debian 13 (Trixie)** (`*-debian-trixie-deb`) so shared library dependencies (e.g. `libzip4t64` vs `libzip5`, Boost, Qt5) match each distribution cleanly:

### Option A — Drop-in library replacement (`libsigrok-ds454`, recommended for distro `pulseview` / `sigrok-cli`)
Download `libsigrok-ds454-ubuntu24.04-deb` (Ubuntu 24.04) or `libsigrok-ds454-debian-trixie-deb` (Debian 13 Trixie). It `Provides` / `Replaces` / `Conflicts` with distro `libsigrok4(t64)` and `libsigrokcxx4(t64)` (including ABI compatibility for distro `pulseview 0.4.2`) and installs udev rules + the firmware extractor:

```bash
sudo apt install ./libsigrok-ds454_*_amd64.deb p7zip-full
sigrok-fwextract-dreamsourcelab-dscope-m454 --download --install
sigrok-cli -d dreamsourcelab-dscope-m454 --show
pulseview -d dreamsourcelab-dscope-m454
```

### Option B — Standalone `/opt` bundle (`dscope-m454-sigrok`)
Download `dscope-m454-sigrok-ubuntu24.04-deb` or `dscope-m454-sigrok-debian-trixie-deb` for a self-contained `/opt/dscope-m454-sigrok` build (with latest `sigrok-cli` and `PulseView`, zero conflicts with distro packages):

```bash
sudo apt install ./dscope-m454-sigrok_*_amd64.deb p7zip-full
sigrok-fwextract-dreamsourcelab-dscope-m454 --download --install
dscope-m454-sigrok-cli -d dreamsourcelab-dscope-m454 --show
dscope-m454-pulseview -d dreamsourcelab-dscope-m454
```

---

## Building from Source (Linux / WSL2)

```bash
git clone --depth 1 https://github.com/sigrokproject/libsigrok.git
./scripts/apply-to-libsigrok.sh ./libsigrok
cd libsigrok
./autogen.sh
./configure --enable-cxx --disable-python --disable-ruby --disable-java
make -j$(nproc)
sudo make install && sudo ldconfig
```

Install the udev rule for non-root USB access:

```bash
sudo install -Dm644 udev/60-dreamsourcelab-m454.rules /etc/udev/rules.d/60-dreamsourcelab-m454.rules
sudo udevadm control --reload-rules && sudo udevadm trigger
```

Quick verification:

```bash
sigrok-cli -d dreamsourcelab-dscope-m454 --show
# Buffer Mode (up to 100 MHz)
sigrok-cli -d dreamsourcelab-dscope-m454 --config samplerate=1M --samples 8192 -o capture.sr
# Continuous / Hardware Stream Mode (real-time streaming)
sigrok-cli -d dreamsourcelab-dscope-m454 --config samplerate=100k --continuous -o stream.sr
sigrok-cli -d dreamsourcelab-dscope-m454 --config data_source=Stream --config samplerate=1M --samples 100000 -o stream.sr
# PulseView (switch Buffer / Stream under Configure Device (wrench) -> Data source)
pulseview -d dreamsourcelab-dscope-m454
```

---

## Running Natively on Windows (CI Artifacts)

1. Download the `dscope-m454-sigrok-windows-x86_64` artifact from **GitHub Actions** and unzip it.
2. **USB Driver (WinUSB — no DSWave required):**
   - `libsigrok` (`libusb-1.0`) uses Microsoft's built-in **WinUSB** driver.
   - If you do **not** have DSWave installed (or Windows shows an unknown USB device for `VID 2A0E / PID 0080`), install the WinUSB driver independently using **[Zadig](https://zadig.akeo.ie/)** (open-source, standard sigrok method):
     1. Plug in the DSCope M454 (if previously attached to WSL2 via `usbipd`, run `usbipd detach` first).
     2. Open **Zadig** → enable **Options → List All Devices**.
     3. Select the DSCope M454 (`USB ID: 2A0E 0080`).
     4. Choose **WinUSB** as the target driver and click **Install Driver** / **Replace Driver**.
   - *(Note: If DreamSourceLab DSWave is already installed, it uses WinUSB as well, so both work seamlessly without switching drivers.)*
3. **Install FPGA Firmware (`dreamsourcelab-dscope-m454.bin`):**
   - Place `dreamsourcelab-dscope-m454.bin` in one of:
     - `<unzipped-folder>\sigrok-win\share\sigrok-firmware\` *(portable)*
     - `C:\ProgramData\sigrok-firmware\` *(system-wide)*
     - `%LOCALAPPDATA%\sigrok-firmware\` *(current user)*
   - Or download & extract automatically (requires [7-Zip](https://www.7-zip.org/)):
     ```powershell
     python share\m454-tools\sigrok-fwextract-dreamsourcelab-dscope-m454 --download --install
     ```
4. Run `bin\sigrok-cli.exe -d dreamsourcelab-dscope-m454 --show` or `bin\pulseview.exe -d dreamsourcelab-dscope-m454`.

---

## License & Disclaimer

- This driver and all accompanying scripts/tools are licensed under the **GNU General Public License v3.0 or later** (`GPL-3.0-or-later`), matching `libsigrok` — see [LICENSE](LICENSE).
- This is an independent open-source interoperability project and is **not affiliated with, endorsed by, or supported by DreamSourceLab**. "DreamSourceLab", "DSCope", and "DSWave" are trademarks of their respective owners.
- No proprietary firmware, bitstreams, or vendor binaries are included in this repository.
