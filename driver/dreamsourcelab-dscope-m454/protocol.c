/*
 * This file is part of the libsigrok project.
 *
 * Copyright (C) 2026 oetken <oetken@users.noreply.github.com>
 *
 * This program is free software: you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation, either version 3 of the License, or
 * (at your option) any later version.
 *
 * This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License
 * along with this program.  If not, see <http://www.gnu.org/licenses/>.
 */

#include <config.h>
#include <math.h>
#include <string.h>
#include "protocol.h"

SR_PRIV const uint64_t m454_samplerates[] = {
	SR_KHZ(1),   SR_KHZ(2),   SR_KHZ(5),
	SR_KHZ(10),  SR_KHZ(20),  SR_KHZ(50),
	SR_KHZ(100), SR_KHZ(200), SR_KHZ(500),
	SR_MHZ(1),   SR_MHZ(2),   SR_MHZ(5),
	SR_MHZ(10),  SR_MHZ(20),  SR_MHZ(25),
	SR_MHZ(50),  SR_MHZ(100),
};
SR_PRIV const size_t m454_num_samplerates = ARRAY_SIZE(m454_samplerates);

/* Verified M454 V/div table (1 mV/div .. 5 V/div) from DSWave v1.3.0 */
SR_PRIV const struct m454_vdiv_entry m454_vdivs[] = {
	{ 1, 1000, 0x0031 },	/* 1 mV/div */
	{ 2, 1000, 0x0011 },	/* 2 mV/div */
	{ 5, 1000, 0x0010 },	/* 5 mV/div */
	{ 10, 1000, 0x0000 },	/* 10 mV/div */
	{ 20, 1000, 0x0018 },	/* 20 mV/div */
	{ 50, 1000, 0x0002 },	/* 50 mV/div */
	{ 100, 1000, 0x001A },	/* 100 mV/div */
	{ 200, 1000, 0x8001 },	/* 200 mV/div */
	{ 500, 1000, 0x8000 },	/* 500 mV/div */
	{ 1, 1, 0x8018 },	/* 1 V/div */
	{ 2, 1, 0x8008 },	/* 2 V/div */
	{ 5, 1, 0x801A },	/* 5 V/div */
};
SR_PRIV const size_t m454_num_vdivs = ARRAY_SIZE(m454_vdivs);

/* Verified MSO_VERT_ACROSS (0x29) lookup table indexed by 4-bit channel mask */
static const uint16_t across_table[16] = {
	0x000F, 0x000F, 0x000F, 0x000A,
	0x000F, 0x0005, 0x0005, 0x0000,
	0x000F, 0x0005, 0x000A, 0x0000,
	0x000A, 0x0000, 0x0000, 0x0000,
};

SR_PRIV int m454_reg_write(const struct sr_dev_inst *sdi, uint8_t addr, uint16_t val)
{
	struct sr_usb_dev_inst *usb = sdi->conn;
	uint8_t buf[3];
	int ret;

	buf[0] = addr;
	buf[1] = (uint8_t)(val & 0xFF);
	buf[2] = (uint8_t)((val >> 8) & 0xFF);

	ret = libusb_control_transfer(usb->devhdl,
			LIBUSB_REQUEST_TYPE_VENDOR | LIBUSB_ENDPOINT_OUT,
			M454_REQ_REG_WRITE, 0, 0, buf, sizeof(buf),
			M454_USB_TIMEOUT_MS);
	if (ret != (int)sizeof(buf)) {
		sr_err("Register write 0x%02X=0x%04X failed: %s.",
			addr, val, (ret < 0) ? libusb_error_name(ret) : "short write");
		return SR_ERR;
	}

	return SR_OK;
}

SR_PRIV int m454_reg_read(const struct sr_dev_inst *sdi, uint8_t addr,
		uint8_t *buf, uint8_t size, uint8_t param)
{
	struct sr_usb_dev_inst *usb = sdi->conn;
	uint8_t cmd[3];
	int ret;

	cmd[0] = addr;
	cmd[1] = size;
	cmd[2] = param;

	ret = libusb_control_transfer(usb->devhdl,
			LIBUSB_REQUEST_TYPE_VENDOR | LIBUSB_ENDPOINT_OUT,
			M454_REQ_REG_READ_SETUP, 0, 0, cmd, sizeof(cmd),
			M454_USB_TIMEOUT_MS);
	if (ret != (int)sizeof(cmd)) {
		sr_err("Register read setup 0x%02X failed: %s.",
			addr, (ret < 0) ? libusb_error_name(ret) : "short write");
		return SR_ERR;
	}

	/* UsbBsp3x::RegRead waits 10 ms between 0xB1 setup and 0xB2 IN read. */
	g_usleep(10 * 1000);

	ret = libusb_control_transfer(usb->devhdl,
			LIBUSB_REQUEST_TYPE_VENDOR | LIBUSB_ENDPOINT_IN,
			M454_REQ_REG_READ_DATA, 0, 0, buf, size,
			M454_USB_TIMEOUT_MS);
	if (ret != (int)size) {
		sr_err("Register read data 0x%02X (%u B) failed: %s.",
			addr, size, (ret < 0) ? libusb_error_name(ret) : "short read");
		return SR_ERR;
	}

	return SR_OK;
}

SR_PRIV int m454_reg_read_u16(const struct sr_dev_inst *sdi, uint8_t addr,
		uint16_t *val, uint8_t param)
{
	uint8_t buf[2];
	int ret;

	ret = m454_reg_read(sdi, addr, buf, sizeof(buf), param);
	if (ret != SR_OK)
		return ret;

	*val = RL16(buf);
	return SR_OK;
}

/*
 * Cleanly abort any active FPGA acquisition and flush residual USB bulk data:
 * CTRL=0 -> 2 ms -> ACTION=8 (flow stop) -> 2 ms -> ACTION=4 (abort),
 * followed by draining residual EP 0x86 blocks and FLUSH_DATA (0xF9=0).
 * Must ONLY be called outside libusb transfer callbacks.
 */
SR_PRIV void m454_abort_hardware(const struct sr_dev_inst *sdi)
{
	struct sr_usb_dev_inst *usb = sdi->conn;
	uint8_t *drain;
	int i, transferred = 0, ret;

	if (!usb || !usb->devhdl)
		return;

	/*
	 * Cleanly stop both Hardware Stream Mode (ACTION=0x0008) and Buffer Mode
	 * (ACTION=0x0004), matching UsbBsp3x::AbortAcquire / FlowStop.
	 */
	m454_reg_write(sdi, M454_REG_BASE_CTRL, 0x0000);
	g_usleep(2000);
	m454_reg_write(sdi, M454_REG_BASE_ACTION, 0x0008);
	g_usleep(2000);
	m454_reg_write(sdi, M454_REG_BASE_ACTION, 0x0004);
	g_usleep(5000);

	drain = g_try_malloc(M454_DATA_URB_SIZE);
	if (drain) {
		for (i = 0; i < 64; i++) {
			transferred = 0;
			ret = libusb_bulk_transfer(usb->devhdl, M454_EP_BULK_IN_DATA,
					drain, M454_DATA_URB_SIZE, &transferred, 10);
			if (ret == LIBUSB_ERROR_PIPE) {
				libusb_clear_halt(usb->devhdl, M454_EP_BULK_IN_DATA);
				break;
			}
			if (ret != 0 || transferred == 0)
				break;
		}
		g_free(drain);
	}

	m454_reg_write(sdi, M454_REG_FLUSH_DATA, 0x0000);
	m454_reg_write(sdi, M454_REG_BASE_CTRL, 0x0000);
}

static int m454_fpga_upload(const struct sr_dev_inst *sdi)
{
	struct drv_context *drvc = sdi->driver->context;
	struct sr_usb_dev_inst *usb = sdi->conn;
	unsigned char *bitstream;
	size_t fw_size = 0;
	uint16_t status = 0;
	int transferred = 0;
	int ret, attempt;

	sr_info("Loading FPGA bitstream '%s'.", M454_FIRMWARE_FILE);
	bitstream = sr_resource_load(drvc->sr_ctx, SR_RESOURCE_FIRMWARE,
			M454_FIRMWARE_FILE, &fw_size, M454_MAX_FIRMWARE_SIZE);
	if (!bitstream || fw_size == 0) {
		sr_err("Failed to load FPGA bitstream '%s'.", M454_FIRMWARE_FILE);
		g_free(bitstream);
		return SR_ERR;
	}

	if (m454_reg_write(sdi, M454_REG_PROG_B, 0xFFFE) != SR_OK) {
		g_free(bitstream);
		return SR_ERR;
	}
	g_usleep(1000);
	if (m454_reg_write(sdi, M454_REG_PROG_B, 0x0001) != SR_OK) {
		g_free(bitstream);
		return SR_ERR;
	}

	for (attempt = 0; attempt < 50; attempt++) {
		if (m454_reg_read_u16(sdi, M454_REG_HW_STATUS, &status, 0) != SR_OK) {
			g_free(bitstream);
			return SR_ERR;
		}
		if (status & M454_HW_STATUS_INIT_B)
			break;
		g_usleep(5 * 1000);
	}
	if (!(status & M454_HW_STATUS_INIT_B)) {
		sr_err("Timeout waiting for FPGA INIT_B (HW_STATUS=0x%04X).", status);
		g_free(bitstream);
		return SR_ERR_TIMEOUT;
	}

	if (m454_reg_write(sdi, M454_REG_BULK_SIZE_LO, (uint16_t)(fw_size & 0xFFFF)) != SR_OK ||
	    m454_reg_write(sdi, M454_REG_BULK_SIZE_HI, (uint16_t)((fw_size >> 16) & 0xFFFF)) != SR_OK) {
		g_free(bitstream);
		return SR_ERR;
	}

	ret = libusb_bulk_transfer(usb->devhdl, M454_EP_BULK_OUT,
			bitstream, (int)fw_size, &transferred, 3000);
	g_free(bitstream);
	if (ret != 0 || (size_t)transferred != fw_size) {
		sr_err("FPGA bitstream bulk upload failed: %s (%d/%zu bytes).",
			libusb_error_name(ret), transferred, fw_size);
		return SR_ERR;
	}

	for (attempt = 0; attempt < 11; attempt++) {
		if (m454_reg_read_u16(sdi, M454_REG_HW_STATUS, &status, 0) != SR_OK)
			return SR_ERR;
		if (status & M454_HW_STATUS_FPGA_DONE) {
			sr_info("FPGA configured successfully (HW_STATUS=0x%04X).", status);
			return SR_OK;
		}
		g_usleep(50 * 1000);
	}

	sr_err("Timeout waiting for FPGA_DONE (HW_STATUS=0x%04X).", status);
	return SR_ERR_TIMEOUT;
}

static int m454_sec_unlock(const struct sr_dev_inst *sdi)
{
	uint16_t ctrl = 0;
	uint8_t key_buf[16];
	int i, attempt;

	if (m454_reg_read_u16(sdi, M454_REG_BASE_CTRL, &ctrl, 0) != SR_OK)
		return SR_ERR;
	if (ctrl & (1u << 2))
		return SR_OK;

	if (m454_reg_write(sdi, M454_REG_EEPROM, M454_EEPROM_SEC_ADDR) != SR_OK ||
	    m454_reg_read(sdi, M454_REG_EEPROM, key_buf, sizeof(key_buf), 0) != SR_OK) {
		memset(key_buf, 0, sizeof(key_buf));
		return SR_ERR;
	}

	if (m454_reg_write(sdi, M454_REG_SECU_ADDR, 0x0000) != SR_OK)
		goto err_clear;
	g_usleep(10 * 1000);
	if (m454_reg_write(sdi, M454_REG_SECU_ADDR, 0x0001) != SR_OK)
		goto err_clear;
	g_usleep(5 * 1000);

	if (m454_reg_write(sdi, M454_REG_SECU_DATA, 0x0000) != SR_OK ||
	    m454_reg_write(sdi, M454_REG_SECU_ADDR, 0x0513) != SR_OK)
		goto err_clear;

	for (i = 7; i >= 0; i--) {
		uint16_t word = RL16(key_buf + i * 2);

		for (attempt = 0; attempt < 50; attempt++) {
			if (m454_reg_read_u16(sdi, M454_REG_BASE_CTRL, &ctrl, 0) != SR_OK)
				goto err_clear;
			if (ctrl & (1u << 1))
				break;
			g_usleep(2 * 1000);
		}
		if (!(ctrl & (1u << 1))) {
			sr_err("Security handshake ready timeout at word %d.", i);
			goto err_clear;
		}
		if (m454_reg_write(sdi, M454_REG_SECU_DATA, word) != SR_OK ||
		    m454_reg_write(sdi, M454_REG_SECU_ADDR, 0x0219) != SR_OK)
			goto err_clear;
	}

	memset(key_buf, 0, sizeof(key_buf));

	for (attempt = 0; attempt < 50; attempt++) {
		if (m454_reg_read_u16(sdi, M454_REG_BASE_CTRL, &ctrl, 0) != SR_OK)
			return SR_ERR;
		if (ctrl & (1u << 2)) {
			sr_dbg("FPGA security unlock succeeded.");
			return SR_OK;
		}
		g_usleep(5 * 1000);
	}

	sr_err("FPGA security unlock failed (SEC_PASS not asserted).");
	return SR_ERR;

err_clear:
	memset(key_buf, 0, sizeof(key_buf));
	return SR_ERR;
}

static int m454_init_cross_luts(const struct sr_dev_inst *sdi)
{
	unsigned int ch, i;

	if (m454_reg_write(sdi, M454_REG_BASE_CTRL, 0x0000) != SR_OK)
		return SR_ERR;

	for (ch = 0; ch < M454_NUM_ANALOG_CHANNELS; ch++) {
		uint8_t reg = M454_REG_ANA_CROSS(ch);

		if (m454_reg_write(sdi, reg, 0xFFFF) != SR_OK)
			return SR_ERR;
		for (i = 0; i < 256; i++) {
			if (m454_reg_write(sdi, reg, (uint16_t)i) != SR_OK)
				return SR_ERR;
		}
	}

	return SR_OK;
}

static void m454_load_zero_cal(const struct sr_dev_inst *sdi)
{
	struct dev_context *devc = sdi->priv;
	unsigned int ch, i;
	uint8_t buf[96];

	for (ch = 0; ch < M454_NUM_ANALOG_CHANNELS; ch++) {
		uint16_t base = (uint16_t)(ch * 0x80u);
		uint16_t magic, span;

		if (m454_reg_write(sdi, M454_REG_EEPROM, base) != SR_OK ||
		    m454_reg_read(sdi, M454_REG_EEPROM, buf, 64, 0) != SR_OK ||
		    m454_reg_write(sdi, M454_REG_EEPROM, (uint16_t)(base + 64u)) != SR_OK ||
		    m454_reg_read(sdi, M454_REG_EEPROM, buf + 64, 32, 0) != SR_OK) {
			sr_warn("Failed to read EEPROM zero-cal for CH%u; using defaults.", ch + 1);
			return;
		}
		magic = RL16(buf);
		span = RL16(buf + 5);
		if (magic != 0x0CABu || span == 0 || span > 1023) {
			sr_warn("Invalid EEPROM zero-cal magic 0x%04X for CH%u; using defaults.",
				magic, ch + 1);
			return;
		}
		devc->cal_span[ch] = span;
		for (i = 0; i < 12; i++)
			devc->cal_preoff[ch][i] = RL16(buf + 10 + i * 6);
		sr_dbg("Loaded CH%u EEPROM zero-cal: span=%u, preoff[1V]=%u.",
			ch + 1, span, devc->cal_preoff[ch][M454_DEFAULT_VDIV_IDX]);
	}

	devc->cal_loaded = TRUE;
}

static uint16_t m454_calc_vpwm(const struct dev_context *devc, unsigned int ch)
{
	unsigned int vidx = devc->vdiv_idx[ch];
	long vpwm;

	if (!devc->cal_loaded || vidx >= 12)
		return devc->vpwm[ch] & 0x3FFu;

	vpwm = lround((127.0 / 255.0) * (double)devc->cal_span[ch]) +
		(long)devc->cal_preoff[ch][vidx];
	if (vpwm < 0)
		vpwm = 0;
	if (vpwm > 1023)
		vpwm = 1023;
	return (uint16_t)vpwm;
}

static uint16_t m454_calc_dthr(double thr_v)
{
	long val;

	if (thr_v < 0.0)
		thr_v = 0.0;
	if (thr_v > 5.0)
		thr_v = 5.0;
	val = lround((thr_v / 5.0) * 1023.0);
	if (val < 0)
		val = 0;
	if (val > 1023)
		val = 1023;
	return (uint16_t)val;
}

SR_PRIV int m454_ensure_booted(const struct sr_dev_inst *sdi)
{
	struct dev_context *devc = sdi->priv;
	uint16_t status = 0, fw_ver = 0, bin_ver = 0;

	/* Read MCU registers first before touching FPGA registers (safe on cold boot). */
	if (m454_reg_read_u16(sdi, M454_REG_FW_VERSION, &fw_ver, 0) != SR_OK ||
	    m454_reg_read_u16(sdi, M454_REG_HW_STATUS, &status, 0) != SR_OK)
		return SR_ERR;

	/* If CH569 was left streaming from a hard crash, abort/flush and re-read. */
	if (fw_ver != M454_EXPECTED_FW_VERSION) {
		sr_warn("Unexpected FW_VERSION=0x%04X; retrying hardware abort/flush.", fw_ver);
		m454_abort_hardware(sdi);
		g_usleep(20 * 1000);
		if (m454_reg_read_u16(sdi, M454_REG_FW_VERSION, &fw_ver, 0) != SR_OK ||
		    m454_reg_read_u16(sdi, M454_REG_HW_STATUS, &status, 0) != SR_OK)
			return SR_ERR;
	}

	sr_dbg("FW_VERSION=0x%04X HW_STATUS=0x%04X", fw_ver, status);

	if (!(status & M454_HW_STATUS_FPGA_DONE)) {
		if (m454_fpga_upload(sdi) != SR_OK)
			return SR_ERR;
		/* Wait for Spartan-6 DCM/PLL and security engine to lock after FPGA_DONE. */
		g_usleep(200 * 1000);
	} else {
		/* FPGA is already configured; ensure any prior capture is cleanly aborted. */
		m454_abort_hardware(sdi);
	}
	devc->fpga_configured = TRUE;

	if (m454_reg_read_u16(sdi, M454_REG_BIN_VERSION, &bin_ver, 0) == SR_OK)
		sr_dbg("BIN_VERSION=0x%04X", bin_ver);

	if (!devc->sec_unlocked) {
		if (m454_sec_unlock(sdi) != SR_OK) {
			/* Retry once after a brief settle if FPGA just booted. */
			g_usleep(150 * 1000);
			if (m454_sec_unlock(sdi) != SR_OK)
				return SR_ERR;
		}
		devc->sec_unlocked = TRUE;
	}

	if (!devc->cal_loaded)
		m454_load_zero_cal(sdi);

	if (!devc->lut_initialized) {
		if (m454_init_cross_luts(sdi) != SR_OK)
			return SR_ERR;
		devc->lut_initialized = TRUE;
	}

	return SR_OK;
}

static uint8_t volts_to_trig_code(const struct dev_context *devc, unsigned int ch, float volts)
{
	const struct m454_vdiv_entry *vd = &m454_vdivs[devc->vdiv_idx[ch]];
	float vdiv_v = (float)vd->num / (float)vd->den;
	float span_v = vdiv_v * M454_VERT_DIVS;
	float code = M454_ADC_MID - (volts / span_v) * (M454_ADC_REF_MAX - M454_ADC_REF_MIN);

	if (code < 0.0f)
		return 0;
	if (code > 255.0f)
		return 255;
	return (uint8_t)lroundf(code);
}

static uint64_t m454_gcd(uint64_t a, uint64_t b)
{
	while (b != 0) {
		uint64_t t = a % b;
		a = b;
		b = t;
	}
	return a ? a : 1;
}

static size_t m454_calc_stream_urb_bytes(uint64_t block_bytes, gboolean slow_stream)
{
	uint64_t lcm, mult;

	if (slow_stream)
		return M454_BLOCK_SIZE;

	lcm = (block_bytes / m454_gcd(block_bytes, M454_BLOCK_SIZE)) * M454_BLOCK_SIZE;
	if (lcm == 0 || lcm > M454_DATA_URB_SIZE)
		return M454_DATA_URB_SIZE;

	mult = M454_DATA_URB_SIZE / lcm;
	return (size_t)(lcm * (mult ? mult : 1));
}

static int m454_write_awg_reg(const struct sr_dev_inst *sdi, uint8_t sub_addr, uint16_t val)
{
	int ret;

	ret = m454_reg_write(sdi, M454_REG_AWG_ADDR, sub_addr);
	if (ret != SR_OK)
		return ret;

	return m454_reg_write(sdi, M454_REG_AWG_DATA, val);
}

static uint16_t m454_awg_volt_to_dac(double v)
{
	double clamped = v;
	long code;

	if (clamped < 0.0)
		clamped = 0.0;
	if (clamped > M454_AWG_MAX_VOLT)
		clamped = M454_AWG_MAX_VOLT;

	code = lround((clamped / M454_AWG_MAX_VOLT) * M454_AWG_DAC_SCALE * 1023.0);
	if (code < 0)
		code = 0;
	if (code > 1023)
		code = 1023;
	return (uint16_t)code;
}

SR_PRIV int m454_awg_apply(const struct sr_dev_inst *sdi)
{
	struct dev_context *devc = sdi->priv;
	struct sr_usb_dev_inst *usb = sdi->conn;
	double v_high, v_low, phase_norm, duty_norm;
	uint32_t fcw, phase, duty;
	uint16_t high_dac, low_dac;
	int ret;

	if (!usb || !usb->devhdl || !devc->fpga_configured)
		return SR_OK;

	v_high = devc->awg_offset_v + (devc->awg_amp_v * 0.5);
	v_low = devc->awg_offset_v - (devc->awg_amp_v * 0.5);
	high_dac = m454_awg_volt_to_dac(v_high);
	low_dac = m454_awg_volt_to_dac(v_low);
	if (high_dac < low_dac)
		high_dac = low_dac;

	fcw = (uint32_t)llround(devc->awg_freq_hz * 40.0);

	phase_norm = fmod(devc->awg_phase_deg, 360.0);
	if (phase_norm < 0.0)
		phase_norm += 360.0;
	phase = (uint32_t)llround((phase_norm / 360.0) * 4000000000.0);

	duty_norm = devc->awg_duty_pct;
	if (duty_norm < 0.0)
		duty_norm = 0.0;
	if (duty_norm > 100.0)
		duty_norm = 100.0;
	duty = (uint32_t)llround((duty_norm / 100.0) * 4000000000.0);

	/* Pause shadow-register updates while programming AWG parameters. */
	ret = m454_write_awg_reg(sdi, M454_AWG_SWITCH, 1);
	if (ret != SR_OK)
		return ret;

	if ((ret = m454_write_awg_reg(sdi, M454_AWG_MODE, 0)) != SR_OK ||
	    (ret = m454_write_awg_reg(sdi, M454_AWG_WAVE, (uint16_t)devc->awg_wave)) != SR_OK ||
	    (ret = m454_write_awg_reg(sdi, M454_AWG_FCW0, (uint16_t)(fcw & 0xFFFF))) != SR_OK ||
	    (ret = m454_write_awg_reg(sdi, M454_AWG_FCW1, (uint16_t)((fcw >> 16) & 0xFFFF))) != SR_OK ||
	    (ret = m454_write_awg_reg(sdi, M454_AWG_PHASE0, (uint16_t)(phase & 0xFFFF))) != SR_OK ||
	    (ret = m454_write_awg_reg(sdi, M454_AWG_PHASE1, (uint16_t)((phase >> 16) & 0xFFFF))) != SR_OK ||
	    (ret = m454_write_awg_reg(sdi, M454_AWG_DUTY0, (uint16_t)(duty & 0xFFFF))) != SR_OK ||
	    (ret = m454_write_awg_reg(sdi, M454_AWG_DUTY1, (uint16_t)((duty >> 16) & 0xFFFF))) != SR_OK ||
	    (ret = m454_write_awg_reg(sdi, M454_AWG_HIGH, high_dac)) != SR_OK ||
	    (ret = m454_write_awg_reg(sdi, M454_AWG_LOW, low_dac)) != SR_OK ||
	    (ret = m454_write_awg_reg(sdi, M454_AWG_ENABLE, devc->awg_enabled ? 0x0003 : 0x0000)) != SR_OK)
		return ret;

	return m454_write_awg_reg(sdi, M454_AWG_SWITCH, 0);
}

SR_PRIV int m454_configure_acquisition(const struct sr_dev_inst *sdi)
{
	struct dev_context *devc = sdi->priv;
	const GSList *l;
	unsigned int ch, ana_mask = 0, dig_mask = 0;
	uint64_t depth, max_depth, hw_samples, ana_blk_bytes, dig_blk_bytes;
	uint64_t block_bytes, hw_rd_bytes, rwords, div;
	uint16_t hori_base, base_mode;
	gboolean trig_en, bit1, bit2, use_stream, slow_stream;
	unsigned int trig_ch = 0;
	uint8_t trig_level = 0x80;

	devc->enabled_ana_count = 0;
	devc->enabled_dig_count = 0;
	for (l = sdi->channels; l; l = l->next) {
		struct sr_channel *c = l->data;
		if (!c->enabled)
			continue;
		if (c->type == SR_CHANNEL_LOGIC &&
		    c->index >= 0 && c->index < M454_NUM_LOGIC_CHANNELS) {
			devc->enabled_dig_map[devc->enabled_dig_count++] = (unsigned int)c->index;
			dig_mask |= (1u << c->index);
		} else if (c->type == SR_CHANNEL_ANALOG &&
		           c->index >= M454_NUM_LOGIC_CHANNELS &&
		           c->index < M454_NUM_LOGIC_CHANNELS + M454_NUM_ANALOG_CHANNELS) {
			unsigned int ach = (unsigned int)(c->index - M454_NUM_LOGIC_CHANNELS);
			devc->enabled_ana_map[devc->enabled_ana_count] = ach;
			devc->enabled_ana_ch[devc->enabled_ana_count] = c;
			devc->enabled_ana_count++;
			ana_mask |= (1u << ach);
		}
	}

	if (devc->enabled_ana_count == 0 && devc->enabled_dig_count == 0) {
		sr_err("No channels enabled.");
		return SR_ERR;
	}

	/* Calculate exact MSO 64-sample block size (analog: 64B/ch, digital: 8B/ch). */
	ana_blk_bytes = (uint64_t)devc->enabled_ana_count * 64ULL;
	dig_blk_bytes = (uint64_t)devc->enabled_dig_count * 8ULL;
	block_bytes = ana_blk_bytes + dig_blk_bytes;
	devc->mso_block_bytes = (size_t)block_bytes;

	use_stream = (devc->continuous_mode || devc->limit_samples == 0);
	devc->stream_active = use_stream;

	div = M454_BASE_CLOCK_HZ / devc->samplerate;
	if (div == 0)
		div = 1;

	if (use_stream) {
		double rate_bps = ((double)devc->samplerate / (double)M454_SAMPLES_PER_MSO_BLOCK) *
			(double)block_bytes;
		slow_stream = (rate_bps < 100000.0);
		devc->slow_stream = slow_stream;
		devc->stream_urb_bytes = m454_calc_stream_urb_bytes(block_bytes, slow_stream);
		/* Endless hardware stream (HW_BASE_MODE = bit 2 hw_endless | bit 1 stream). */
		hw_samples = 0x3FFFFFFFFFC0ULL;
		hw_rd_bytes = devc->stream_urb_bytes;
		rwords = (hw_rd_bytes / 4ULL) - 1ULL;
		depth = devc->limit_samples; /* 0 = unbounded continuous stream */
		base_mode = 0x0006; /* HW_BASE_MODE: bit 2 (hw_endless) | bit 1 (stream) */
	} else {
		slow_stream = FALSE;
		devc->slow_stream = FALSE;
		devc->stream_urb_bytes = M454_DATA_URB_SIZE;
		/* Clamp requested sample depth to safe hardware buffer capacity. */
		max_depth = ((M454_MAX_BUFFER_BYTES / block_bytes) - 2ULL) * 64ULL;
		depth = devc->limit_samples;
		if (depth < M454_MIN_SAMPLES)
			depth = M454_MIN_SAMPLES;
		if (depth > max_depth) {
			sr_warn("Clamping depth %" PRIu64 " to hardware buffer limit %" PRIu64 " samples.",
				depth, max_depth);
			depth = max_depth;
		}
		depth = (depth + 63ULL) & ~63ULL;
		if (depth > max_depth)
			depth = max_depth & ~63ULL;

		hw_samples = depth + 64ULL;
		hw_rd_bytes = ((depth / 64ULL) + 2ULL) * block_bytes;
		rwords = (hw_rd_bytes / 4ULL) - 1ULL;
		base_mode = 0x0000; /* HW_BASE_MODE = Buffer Mode */
	}

	devc->acq_depth = depth;
	devc->hw_rd_bytes = hw_rd_bytes;
	devc->total_data_blocks = (hw_rd_bytes + M454_BLOCK_SIZE - 1) / M454_BLOCK_SIZE;
	devc->total_data_bytes = devc->total_data_blocks * M454_BLOCK_SIZE;

	/* Cleanly abort any prior run before reconfiguring. */
	m454_abort_hardware(sdi);

	/* 1. Configure analog front-end for CH1..CH4. */
	for (ch = 0; ch < M454_NUM_ANALOG_CHANNELS; ch++) {
		uint16_t en = (ana_mask & (1u << ch)) ? 1u : 0u;
		uint16_t dc = (devc->coupling[ch] == M454_COUPLING_DC) ? 1u : 0u;
		uint16_t bw = devc->bw_limit[ch] ? 1u : 0u;
		uint16_t base_val = en | (dc << 2) | (bw << 3);
		uint16_t vert_val = m454_vdivs[devc->vdiv_idx[ch]].vert_reg;

		if (m454_reg_write(sdi, M454_REG_ANA_BASE(ch), base_val) != SR_OK ||
		    m454_reg_write(sdi, M454_REG_VERT_AFOLD, (uint16_t)(devc->enabled_ana_count << 8)) != SR_OK ||
		    m454_reg_write(sdi, M454_REG_VERT_AWR, 0x0000) != SR_OK ||
		    m454_reg_write(sdi, M454_REG_ANA_VERT(ch), vert_val) != SR_OK ||
		    m454_reg_write(sdi, M454_REG_VERT_AWR, 0x0000) != SR_OK ||
		    m454_reg_write(sdi, M454_REG_ANA_VOFF(ch), 0x0080) != SR_OK ||
		    m454_reg_write(sdi, M454_REG_ANA_VPWM(ch), m454_calc_vpwm(devc, ch)) != SR_OK)
			return SR_ERR;
	}

	/* Analog fold/cross & 8-channel digital vertical registers. */
	if (m454_reg_write(sdi, M454_REG_VERT_AFOLD, (uint16_t)(devc->enabled_ana_count << 8)) != SR_OK ||
	    m454_reg_write(sdi, M454_REG_VERT_ACROSS, across_table[ana_mask & 0x0F]) != SR_OK ||
	    m454_reg_write(sdi, M454_REG_VERT_ABRH_INV, 0x0000) != SR_OK ||
	    m454_reg_write(sdi, M454_REG_VERT_DEN0, (uint16_t)(dig_mask & 0xFFu)) != SR_OK ||
	    m454_reg_write(sdi, M454_REG_VERT_DFOLD, (uint16_t)(devc->enabled_dig_count << 8)) != SR_OK ||
	    m454_reg_write(sdi, M454_REG_VERT_DUP, 0x0000) != SR_OK ||
	    m454_reg_write(sdi, M454_REG_VERT_DTHR, m454_calc_dthr(devc->logic_threshold_v)) != SR_OK)
		return SR_ERR;

	/* 2. Horizontal clocks (matched ADIV & DDIV) and MSO_HORI_BASE. */
	trig_en = (!use_stream && devc->trig_source != M454_TRIG_NONE &&
			devc->enabled_ana_count > 0);
	if (trig_en) {
		trig_ch = (unsigned int)(devc->trig_source - M454_TRIG_CH1);
		if (!(ana_mask & (1u << trig_ch)))
			trig_ch = devc->enabled_ana_map[0];
		trig_level = volts_to_trig_code(devc, trig_ch, devc->trig_level_v);
	}

	/* Horizontal mode register (MSO_HORI_BASE, keep bit 3 = 0 for packed stream). */
	bit1 = (ana_blk_bytes >= dig_blk_bytes);
	bit2 = !(((devc->enabled_dig_count != 0) && bit1) || (devc->enabled_ana_count == 0));
	hori_base = (trig_en ? 1u : 0u) | (bit1 ? 2u : 0u) | (bit2 ? 4u : 0u);

	if (m454_reg_write(sdi, M454_REG_HORI_ADIVL, (uint16_t)(div & 0xFFFF)) != SR_OK ||
	    m454_reg_write(sdi, M454_REG_HORI_ADIVH, (uint16_t)((div >> 16) & 0xFFFF)) != SR_OK ||
	    m454_reg_write(sdi, M454_REG_HORI_DDIVL, (uint16_t)(div & 0xFFFF)) != SR_OK ||
	    m454_reg_write(sdi, M454_REG_HORI_DDIVH, (uint16_t)((div >> 16) & 0xFFFF)) != SR_OK ||
	    m454_reg_write(sdi, M454_REG_HORI_AMTXS, 0x0000) != SR_OK ||
	    m454_reg_write(sdi, M454_REG_HORI_DMTXS, 0x0000) != SR_OK ||
	    m454_reg_write(sdi, M454_REG_HORI_BASE, hori_base) != SR_OK ||
	    m454_reg_write(sdi, M454_REG_HORI_SLOWCNT, (uint16_t)((0x1000ULL - block_bytes) >> 2)) != SR_OK ||
	    m454_reg_write(sdi, M454_REG_HORI_DEPTH0, (uint16_t)((hw_samples >> 6) & 0xFFFF)) != SR_OK ||
	    m454_reg_write(sdi, M454_REG_HORI_DEPTH1, (uint16_t)((hw_samples >> 22) & 0xFFFF)) != SR_OK ||
	    m454_reg_write(sdi, M454_REG_HORI_RWORDS0, (uint16_t)(rwords & 0xFFFF)) != SR_OK ||
	    m454_reg_write(sdi, M454_REG_HORI_RWORDS1, (uint16_t)((rwords >> 16) & 0xFFFF)) != SR_OK)
		return SR_ERR;

	/* 3. Trigger registers & trigger LUT. */
	if (m454_reg_write(sdi, M454_REG_TRIG_BASE, trig_en ? 0x0001 : 0x0000) != SR_OK ||
	    m454_reg_write(sdi, M454_REG_TRIG_LUT_ADDR, 0x0000) != SR_OK ||
	    m454_reg_write(sdi, M454_REG_TRIG_PULSE, 0x0000) != SR_OK ||
	    m454_reg_write(sdi, M454_REG_TRIG_INDEX, trig_en ? (uint16_t)(0x8000u | trig_ch) : 0x0000) != SR_OK)
		return SR_ERR;

	{
		const uint16_t lut_addrs[6] = { 0x0000, 0x0010, 0x0100, 0x0200, 0x0400, 0x0401 };
		uint16_t lut_vals[6] = { 0xFFFF, 0xFFFF, 0x0000, 0x0000, 0x0000, 0x0000 };
		unsigned int i;

		if (trig_en) {
			/* Inverted ADC: rising input voltage corresponds to falling ADC edge. */
			lut_vals[0] = 0xFFFE;
			lut_vals[2] = 0x0001;
			lut_vals[3] = (devc->trig_slope == M454_TRIG_RISING) ? 0x0000 : 0x0001;
		}
		for (i = 0; i < ARRAY_SIZE(lut_addrs); i++) {
			if (m454_reg_write(sdi, M454_REG_TRIG_LUT_ADDR, lut_addrs[i]) != SR_OK ||
			    m454_reg_write(sdi, M454_REG_TRIG_LUT_DATA, lut_vals[i]) != SR_OK)
				return SR_ERR;
		}
		if (m454_reg_write(sdi, M454_REG_TRIG_LUT_SHFT, 0x0000) != SR_OK)
			return SR_ERR;
	}

	if (m454_reg_write(sdi, M454_REG_TRIG_PRES0, 64) != SR_OK ||
	    m454_reg_write(sdi, M454_REG_TRIG_PRES1, 0) != SR_OK ||
	    m454_reg_write(sdi, M454_REG_TRIG_PREW0, 16) != SR_OK ||
	    m454_reg_write(sdi, M454_REG_TRIG_PREW1, 0) != SR_OK ||
	    m454_reg_write(sdi, M454_REG_TRIG_LEVEL, trig_level) != SR_OK ||
	    m454_reg_write(sdi, M454_REG_TRIG_MARGIN, 2) != SR_OK ||
	    m454_reg_write(sdi, M454_REG_TRIG_HOLD0, 0) != SR_OK ||
	    m454_reg_write(sdi, M454_REG_TRIG_HOLD1, 0) != SR_OK ||
	    m454_reg_write(sdi, M454_REG_HW_BASE_MODE, base_mode) != SR_OK ||
	    m454_reg_write(sdi, M454_REG_FLUSH_DATA, 0x0000) != SR_OK)
		return SR_ERR;

	/* Allow analog front-end relays & offset/threshold PWM to settle. */
	g_usleep(40 * 1000);

	sr_dbg("Configured M454 (%s): %uA (0x%X) + %uD (0x%02X), base_mode=0x%X, hori_base=0x%X, "
	       "%" PRIu64 " Hz, depth=%" PRIu64 ", blk=%" PRIu64 "B, urb=%zuB.",
	       use_stream ? (slow_stream ? "slow-stream" : "stream") : "buffer",
	       devc->enabled_ana_count, ana_mask, devc->enabled_dig_count, dig_mask,
	       base_mode, hori_base, devc->samplerate, depth, block_bytes,
	       devc->stream_urb_bytes);

	return SR_OK;
}

static gboolean ensure_conv_buffers(struct dev_context *devc, size_t max_samples)
{
	unsigned int c;

	if (devc->conv_buf_cap >= max_samples)
		return TRUE;

	for (c = 0; c < M454_NUM_ANALOG_CHANNELS; c++) {
		g_free(devc->ana_conv_buf[c]);
		devc->ana_conv_buf[c] = g_try_malloc(max_samples * sizeof(float));
		if (!devc->ana_conv_buf[c])
			goto oom;
	}
	g_free(devc->dig_conv_buf);
	devc->dig_conv_buf = g_try_malloc(max_samples);
	if (!devc->dig_conv_buf)
		goto oom;

	devc->conv_buf_cap = max_samples;
	return TRUE;

oom:
	devc->conv_buf_cap = 0;
	sr_err("Failed to allocate MSO conversion buffers.");
	return FALSE;
}

static void emit_mso_blocks(const struct sr_dev_inst *sdi,
		const uint8_t *data, size_t len)
{
	struct dev_context *devc = sdi->priv;
	const unsigned int n_a = devc->enabled_ana_count;
	const unsigned int n_d = devc->enabled_dig_count;
	const size_t blk_bytes = devc->mso_block_bytes;
	const size_t ana_bytes = (size_t)n_a * 64;
	size_t total_len, n_blocks, avail_samples, skip_now = 0, to_send;
	size_t b_idx, out_pos = 0, sample_idx = 0;
	unsigned int c, d;
	float scales[M454_NUM_ANALOG_CHANNELS];
	uint8_t *combined;

	if ((devc->acq_depth > 0 && devc->samples_sent >= devc->acq_depth) ||
	    len == 0 || blk_bytes == 0)
		return;

	total_len = devc->block_rem_len + len;
	if (devc->rx_scratch_cap < total_len) {
		uint8_t *tmp = g_try_realloc(devc->rx_scratch, total_len);
		if (!tmp) {
			sr_err("Failed to allocate MSO scratch buffer (%zu B).", total_len);
			devc->state = M454_STATE_STOPPING;
			return;
		}
		devc->rx_scratch = tmp;
		devc->rx_scratch_cap = total_len;
	}
	combined = devc->rx_scratch;

	if (devc->block_rem_len > 0)
		memcpy(combined, devc->block_rem, devc->block_rem_len);
	memcpy(combined + devc->block_rem_len, data, len);

	n_blocks = total_len / blk_bytes;
	devc->block_rem_len = total_len % blk_bytes;
	if (devc->block_rem_len > 0)
		memcpy(devc->block_rem, combined + n_blocks * blk_bytes, devc->block_rem_len);

	if (n_blocks == 0)
		return;

	avail_samples = n_blocks * M454_SAMPLES_PER_MSO_BLOCK;
	if (devc->skip_samples > 0) {
		skip_now = (size_t)MIN((uint64_t)avail_samples, devc->skip_samples);
		devc->skip_samples -= skip_now;
		avail_samples -= skip_now;
		if (avail_samples == 0)
			return;
	}

	to_send = (devc->acq_depth > 0)
		? (size_t)MIN((uint64_t)avail_samples, devc->acq_depth - devc->samples_sent)
		: avail_samples;
	if (to_send == 0)
		return;

	if (!ensure_conv_buffers(devc, to_send)) {
		devc->state = M454_STATE_STOPPING;
		return;
	}

	/* Precompute per-channel analog scales. */
	for (c = 0; c < n_a; c++) {
		unsigned int hw_ch = devc->enabled_ana_map[c];
		const struct m454_vdiv_entry *vd = &m454_vdivs[devc->vdiv_idx[hw_ch]];
		float vdiv_v = (float)vd->num / (float)vd->den;
		scales[c] = (vdiv_v * M454_VERT_DIVS) / (M454_ADC_REF_MAX - M454_ADC_REF_MIN);
	}

	/* Unpack each 64-sample MSO block into per-channel analog + packed logic buffers. */
	for (b_idx = 0; b_idx < n_blocks && out_pos < to_send; b_idx++) {
		const uint8_t *blk = combined + b_idx * blk_bytes;
		const uint8_t *dig_ptr = blk + ana_bytes;
		unsigned int s;

		for (s = 0; s < M454_SAMPLES_PER_MSO_BLOCK && out_pos < to_send; s++, sample_idx++) {
			if (sample_idx < skip_now)
				continue;

			if (n_a > 0) {
				unsigned int sub = s >> 3;	/* 0..7 */
				unsigned int lane = s & 7u;	/* 0..7 */
				const uint8_t *sub_base = blk + sub * (n_a * M454_INTERLEAVE_CHUNK);
				for (c = 0; c < n_a; c++) {
					uint8_t raw = sub_base[c * M454_INTERLEAVE_CHUNK + lane];
					devc->ana_conv_buf[c][out_pos] = (M454_ADC_MID - (float)raw) * scales[c];
				}
			}

			if (n_d > 0) {
				uint8_t logic_byte = 0;
				unsigned int byte_off = s >> 3;
				uint8_t bit_mask = (uint8_t)(1u << (s & 7u));
				for (d = 0; d < n_d; d++) {
					if (dig_ptr[d * 8 + byte_off] & bit_mask)
						logic_byte |= (uint8_t)(1u << devc->enabled_dig_map[d]);
				}
				devc->dig_conv_buf[out_pos] = logic_byte;
			}

			out_pos++;
		}
	}

	if (out_pos == 0)
		return;

	/* Emit analog packets (one per enabled analog channel). */
	if (n_a > 0) {
		struct sr_datafeed_packet packet;
		struct sr_datafeed_analog analog;
		struct sr_analog_encoding encoding;
		struct sr_analog_meaning meaning;
		struct sr_analog_spec spec;

		sr_analog_init(&analog, &encoding, &meaning, &spec, 0);
		packet.type = SR_DF_ANALOG;
		packet.payload = &analog;
		analog.num_samples = out_pos;
		analog.meaning->mq = SR_MQ_VOLTAGE;
		analog.meaning->unit = SR_UNIT_VOLT;
		analog.meaning->mqflags = 0;

		for (c = 0; c < n_a; c++) {
			float vdivlog = log10f(scales[c]);
			int digits = -(int)vdivlog + (vdivlog < 0.0f ? 1 : 0);

			analog.encoding->digits = digits;
			analog.spec->spec_digits = digits;
			analog.meaning->channels = g_slist_append(NULL, devc->enabled_ana_ch[c]);
			analog.data = devc->ana_conv_buf[c];

			sr_session_send(sdi, &packet);
			g_slist_free(analog.meaning->channels);
		}
	}

	/* Emit packed 8-bit logic packet (unitsize = 1 byte per sample). */
	if (n_d > 0) {
		struct sr_datafeed_packet packet;
		struct sr_datafeed_logic logic;

		packet.type = SR_DF_LOGIC;
		packet.payload = &logic;
		logic.length = out_pos;
		logic.unitsize = 1;
		logic.data = devc->dig_conv_buf;
		sr_session_send(sdi, &packet);
	}

	devc->samples_sent += out_pos;
}

static void finish_acquisition(const struct sr_dev_inst *sdi)
{
	struct dev_context *devc = sdi->priv;
	struct drv_context *drvc = sdi->driver->context;
	unsigned int i;

	if (devc->state == M454_STATE_IDLE)
		return;

	for (i = 0; i < devc->num_transfers; i++) {
		if (devc->transfers[i]) {
			g_free(devc->transfers[i]->buffer);
			libusb_free_transfer(devc->transfers[i]);
			devc->transfers[i] = NULL;
		}
	}
	g_free(devc->transfers);
	devc->transfers = NULL;
	devc->num_transfers = 0;

	/* Guarantee FPGA/CH569 bus is cleanly aborted and flushed for next run. */
	m454_abort_hardware(sdi);

	if (devc->use_timer_source) {
		sr_session_source_remove(sdi->session, -1);
		devc->use_timer_source = FALSE;
	} else {
		usb_source_remove(sdi->session, drvc->sr_ctx);
	}
	std_session_send_df_end(sdi);
	devc->state = M454_STATE_IDLE;
}

static size_t m454_next_urb_size(struct dev_context *devc)
{
	if (!devc->head_submitted) {
		devc->head_submitted = TRUE;
		return M454_BLOCK_SIZE;
	}
	if (devc->submitted_data_bytes < devc->total_data_bytes) {
		uint64_t rem = devc->total_data_bytes - devc->submitted_data_bytes;
		size_t sz = (size_t)MIN((uint64_t)M454_DATA_URB_SIZE, rem);
		devc->submitted_data_bytes += sz;
		return sz;
	}
	if (!devc->tail_submitted) {
		devc->tail_submitted = TRUE;
		return M454_BLOCK_SIZE;
	}
	return 0;
}

static void LIBUSB_CALL receive_transfer(struct libusb_transfer *transfer)
{
	const struct sr_dev_inst *sdi = transfer->user_data;
	struct dev_context *devc = sdi->priv;
	const uint8_t *buf = transfer->buffer;
	gboolean resubmit = FALSE;
	int ret;

	if (devc->active_transfers > 0)
		devc->active_transfers--;

	if (devc->state == M454_STATE_STOPPING || devc->state == M454_STATE_IDLE)
		return;

	if (transfer->status != LIBUSB_TRANSFER_COMPLETED) {
		if (transfer->status != LIBUSB_TRANSFER_CANCELLED)
			sr_err("Bulk IN transfer error: %s.",
				libusb_error_name(transfer->status));
		devc->state = M454_STATE_STOPPING;
		m454_abort_transfers(sdi);
		return;
	}

	if (!devc->stream_active && transfer->actual_length != transfer->length) {
		sr_err("Unexpected transfer size: %d (expected %d).",
			transfer->actual_length, transfer->length);
		devc->state = M454_STATE_STOPPING;
		m454_abort_transfers(sdi);
		return;
	}

	switch (devc->state) {
	case M454_STATE_WAIT_HEAD: {
		uint32_t magic = RL32(buf);
		uint32_t sync = RL32(buf + 4);
		uint32_t trig = RL32(buf + 8);

		if (magic != M454_HEAD_MAGIC) {
			sr_err("Invalid HeadPacket magic 0x%08X (expected 0x%08X).",
				magic, M454_HEAD_MAGIC);
			devc->state = M454_STATE_STOPPING;
			m454_abort_transfers(sdi);
			break;
		}
		devc->head_recv_us = g_get_monotonic_time();
		devc->skip_samples = (!devc->stream_active && !(trig & 0x80000000u)) ? 64ULL : 0ULL;
		sr_dbg("HeadPacket OK: sync=0x%04X (exp 0x%04X), triggered=%d, trig_off=%u.",
			sync & 0xFFFF, devc->cur_sync_word,
			!(trig & 0x80000000u), trig & 0x3FFFFFFFu);
		devc->state = devc->stream_active ? M454_STATE_STREAM_DATA : M454_STATE_RECV_DATA;
		resubmit = TRUE;
		break;
	}
	case M454_STATE_RECV_DATA: {
		uint64_t remaining_hw = (devc->raw_bytes_seen < devc->hw_rd_bytes)
			? (devc->hw_rd_bytes - devc->raw_bytes_seen) : 0;
		size_t valid_len = (size_t)MIN((uint64_t)transfer->actual_length, remaining_hw);

		if (valid_len > 0) {
			emit_mso_blocks(sdi, buf, valid_len);
			devc->raw_bytes_seen += valid_len;
		}
		devc->received_data_bytes += (uint64_t)transfer->actual_length;
		if (devc->received_data_bytes >= devc->total_data_bytes)
			devc->state = M454_STATE_WAIT_TAIL;
		if (devc->state != M454_STATE_STOPPING)
			resubmit = TRUE;
		break;
	}
	case M454_STATE_WAIT_TAIL: {
		uint16_t magic = RL16(buf);
		uint16_t t_sync = RL16(buf + 0x400);
		uint32_t t_words = RL32(buf + 0x800);

		if (magic != M454_TAIL_MAGIC) {
			sr_warn("Unexpected TailPacket magic 0x%04X (expected 0x%04X).",
				magic, M454_TAIL_MAGIC);
		} else {
			sr_dbg("TailPacket OK: sync=0x%04X, words=0x%X (%" PRIu64 " B).",
				t_sync, t_words, (uint64_t)t_words * UINT64_C(4));
		}
		devc->state = M454_STATE_STOPPING;
		m454_abort_transfers(sdi);
		break;
	}
	case M454_STATE_STREAM_DATA: {
		if (transfer->actual_length > 0) {
			emit_mso_blocks(sdi, buf, (size_t)transfer->actual_length);
			devc->raw_bytes_seen += (uint64_t)transfer->actual_length;
			devc->received_data_bytes += (uint64_t)transfer->actual_length;
		}
		if (devc->acq_depth > 0 && devc->samples_sent >= devc->acq_depth) {
			devc->state = M454_STATE_STOPPING;
			m454_abort_transfers(sdi);
		} else if (devc->state != M454_STATE_STOPPING) {
			resubmit = TRUE;
		}
		break;
	}
	default:
		break;
	}

	if (resubmit && devc->state != M454_STATE_STOPPING) {
		size_t next_sz = devc->stream_active
			? devc->stream_urb_bytes
			: m454_next_urb_size(devc);
		if (next_sz == 0)
			return;
		transfer->length = (int)next_sz;
		ret = libusb_submit_transfer(transfer);
		if (ret == 0) {
			devc->active_transfers++;
			return;
		}
		sr_err("Failed to resubmit bulk transfer: %s.", libusb_error_name(ret));
		devc->state = M454_STATE_STOPPING;
		m454_abort_transfers(sdi);
	}
}

static void m454_recover_ep84_if_stalled(const struct sr_dev_inst *sdi)
{
	struct sr_usb_dev_inst *usb = sdi->conn;
	uint8_t byte = 0;
	int transferred = 0;
	int i, ret;

	for (i = 0; i < 4; i++) {
		ret = libusb_bulk_transfer(usb->devhdl, M454_EP_BULK_IN_CTRL,
				&byte, 1, &transferred, 150);
		if (ret != 0 || transferred != 1)
			break;
		sr_dbg("EP 0x84 stall recovery byte[%d] = 0x%02X.", i, byte);
		if (byte == 0x03)
			break;
	}
}

SR_PRIV int m454_handle_events(int fd, int revents, void *cb_data)
{
	const struct sr_dev_inst *sdi = cb_data;
	struct dev_context *devc = sdi->priv;
	struct drv_context *drvc = sdi->driver->context;
	struct timeval tv;

	(void)fd;
	(void)revents;

	tv.tv_sec = 0;
	tv.tv_usec = devc->use_timer_source ? 10000 : 0;
	libusb_handle_events_timeout(drvc->sr_ctx->libusb_ctx, &tv);

	if (devc->state == M454_STATE_RECV_DATA &&
	    devc->received_data_bytes == 0 &&
	    devc->trig_source == M454_TRIG_NONE &&
	    !devc->ep84_recovered &&
	    (g_get_monotonic_time() - devc->head_recv_us) > 250000) {
		devc->ep84_recovered = TRUE;
		sr_warn("EP 0x86 stalled after HeadPacket; attempting EP 0x84 recovery.");
		m454_recover_ep84_if_stalled(sdi);
	}

	if (devc->state == M454_STATE_STOPPING) {
		if (!devc->hw_stopped) {
			devc->hw_stopped = TRUE;
			m454_reg_write(sdi, M454_REG_BASE_CTRL, 0x0000);
			g_usleep(2000);
			m454_reg_write(sdi, M454_REG_BASE_ACTION, 0x0008);
			g_usleep(2000);
			m454_reg_write(sdi, M454_REG_BASE_ACTION, 0x0004);
		}
		if (devc->active_transfers == 0) {
			finish_acquisition(sdi);
			return FALSE;
		}
	}

	return TRUE;
}

SR_PRIV int m454_start_acquisition(const struct sr_dev_inst *sdi)
{
	struct dev_context *devc = sdi->priv;
	struct drv_context *drvc = sdi->driver->context;
	struct sr_usb_dev_inst *usb = sdi->conn;
	unsigned int i;
	int ret;

	devc->transfers = g_malloc0(M454_MAX_INFLIGHT_URBS * sizeof(struct libusb_transfer *));
	devc->num_transfers = 0;
	devc->active_transfers = 0;
	devc->head_submitted = FALSE;
	devc->tail_submitted = FALSE;
	devc->submitted_data_bytes = 0;
	devc->received_data_bytes = 0;
	devc->skip_samples = 0;
	devc->samples_sent = 0;
	devc->raw_bytes_seen = 0;
	devc->block_rem_len = 0;
	devc->ep84_recovered = FALSE;
	devc->hw_stopped = FALSE;
	devc->use_timer_source = FALSE;
	devc->state = M454_STATE_WAIT_HEAD;

	for (i = 0; i < M454_MAX_INFLIGHT_URBS; i++) {
		size_t urb_sz;
		unsigned char *buf;
		struct libusb_transfer *xfer;

		if (devc->stream_active) {
			if (!devc->head_submitted) {
				devc->head_submitted = TRUE;
				urb_sz = M454_BLOCK_SIZE; /* First URB is always 4096 B HeadPacket */
			} else {
				urb_sz = devc->stream_urb_bytes;
			}
		} else {
			urb_sz = m454_next_urb_size(devc);
		}

		if (urb_sz == 0)
			break;

		buf = g_try_malloc(MAX(M454_DATA_URB_SIZE, urb_sz));
		xfer = libusb_alloc_transfer(0);
		if (!buf || !xfer) {
			g_free(buf);
			if (xfer)
				libusb_free_transfer(xfer);
			sr_err("Failed to allocate USB transfer %u.", i);
			m454_abort_transfers(sdi);
			return SR_ERR_MALLOC;
		}
		libusb_fill_bulk_transfer(xfer, usb->devhdl, M454_EP_BULK_IN_DATA,
				buf, (int)urb_sz, receive_transfer,
				(void *)sdi, 0);
		ret = libusb_submit_transfer(xfer);
		if (ret != 0) {
			sr_err("Failed to submit USB transfer %u: %s.",
				i, libusb_error_name(ret));
			g_free(buf);
			libusb_free_transfer(xfer);
			m454_abort_transfers(sdi);
			return SR_ERR;
		}
		devc->transfers[devc->num_transfers++] = xfer;
		devc->active_transfers++;
	}

	ret = usb_source_add(sdi->session, drvc->sr_ctx, 50, m454_handle_events, (void *)sdi);
	if (ret != SR_OK) {
		/*
		 * Upstream libusb on Windows does not support libusb_get_pollfds(),
		 * so usb_source_add() fails. Fall back to a session timer source
		 * that pumps libusb_handle_events_timeout() directly.
		 */
		sr_dbg("usb_source_add() unavailable; using session timer polling fallback.");
		devc->use_timer_source = TRUE;
		ret = sr_session_source_add(sdi->session, -1, 0, 0, m454_handle_events, (void *)sdi);
		if (ret != SR_OK) {
			sr_err("Failed to register session event source.");
			devc->use_timer_source = FALSE;
			m454_abort_transfers(sdi);
			return SR_ERR;
		}
	}

	devc->sync_counter++;
	if (devc->sync_counter == 0)
		devc->sync_counter = 1;
	devc->cur_sync_word = devc->sync_counter;
	devc->acq_start_us = g_get_monotonic_time();

	if (m454_reg_write(sdi, M454_REG_BASE_SYNC, devc->cur_sync_word) != SR_OK ||
	    m454_reg_write(sdi, M454_REG_BASE_ACTION, 0x0000) != SR_OK ||
	    m454_reg_write(sdi, M454_REG_BASE_CTRL, 0x0001) != SR_OK) {
		m454_stop_acquisition(sdi);
		return SR_ERR;
	}

	return SR_OK;
}

SR_PRIV void m454_abort_transfers(const struct sr_dev_inst *sdi)
{
	struct dev_context *devc = sdi->priv;
	unsigned int i;

	if (!devc->transfers)
		return;

	for (i = 0; i < devc->num_transfers; i++) {
		if (devc->transfers[i])
			libusb_cancel_transfer(devc->transfers[i]);
	}
}

SR_PRIV int m454_stop_acquisition(const struct sr_dev_inst *sdi)
{
	struct dev_context *devc = sdi->priv;

	if (devc->state == M454_STATE_IDLE || devc->state == M454_STATE_STOPPING)
		return SR_OK;

	devc->state = M454_STATE_STOPPING;
	m454_abort_transfers(sdi);

	return SR_OK;
}
