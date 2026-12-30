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

#ifndef LIBSIGROK_HARDWARE_DREAMSOURCELAB_DSCOPE_M454_PROTOCOL_H
#define LIBSIGROK_HARDWARE_DREAMSOURCELAB_DSCOPE_M454_PROTOCOL_H

#include <stdint.h>
#include <glib.h>
#include <libusb.h>
#include <libsigrok/libsigrok.h>
#include "libsigrok-internal.h"

#define LOG_PREFIX "dreamsourcelab-dscope-m454"

#define M454_USB_VID		0x2A0E
#define M454_USB_PID		0x0080
#define M454_USB_INTERFACE	0

#define M454_EP_BULK_OUT	0x02
#define M454_EP_BULK_IN_CTRL	0x84
#define M454_EP_BULK_IN_DATA	0x86

#define M454_REQ_REG_WRITE	0xB0
#define M454_REQ_REG_READ_SETUP	0xB1
#define M454_REQ_REG_READ_DATA	0xB2

#define M454_FIRMWARE_FILE	"dreamsourcelab-dscope-m454.bin"
#define M454_MAX_FIRMWARE_SIZE	(1024 * 1024)
#define M454_EXPECTED_FW_VERSION	0x3110u

#define M454_NUM_LOGIC_CHANNELS		8
#define M454_NUM_ANALOG_CHANNELS	4
#define M454_BASE_CLOCK_HZ		100000000ULL
#define M454_BLOCK_SIZE			4096
#define M454_DATA_URB_SIZE		(16 * M454_BLOCK_SIZE)
#define M454_SAMPLES_PER_MSO_BLOCK	64
#define M454_INTERLEAVE_CHUNK		8
#define M454_MAX_MSO_BLOCK_BYTES	(M454_NUM_ANALOG_CHANNELS * 64 + M454_NUM_LOGIC_CHANNELS * 8)
#define M454_MAX_INFLIGHT_URBS		8
#define M454_USB_TIMEOUT_MS		2000
#define M454_DEFAULT_SAMPLERATE		SR_MHZ(10)
#define M454_DEFAULT_SAMPLES		8192
#define M454_MIN_SAMPLES		64
#define M454_MAX_BUFFER_BYTES		(16ULL * 1024ULL * 1024ULL)
#define M454_MAX_SAMPLES		4000000ULL
#define M454_MAX_STREAM_SAMPLES		1000000000ULL
#define M454_USB2_STREAM_MBPS		300ULL
#define M454_USB3_STREAM_MBPS		1600ULL
#define M454_DEFAULT_VDIV_IDX		9	/* 1 V/div */
#define M454_DEFAULT_LOGIC_THR_V	1.4

/* Vertical ADC scaling constants from M454 device profile */
#define M454_ADC_REF_MIN	10.0f
#define M454_ADC_REF_MAX	245.0f
#define M454_ADC_MID		128.0f
#define M454_VERT_DIVS		8.0f

/* UsbBsp3x MCU / FPGA system registers (0xF0..0xFF) */
#define M454_REG_FW_VERSION	0xF0
#define M454_REG_BIN_VERSION	0xF1
#define M454_REG_PANEL_VERSION	0xF2
#define M454_REG_FLUSH_DATA	0xF9
#define M454_REG_RATIO_INFO	0xFA
#define M454_REG_EEPROM		0xFB
#define M454_REG_BULK_SIZE_LO	0xFC
#define M454_REG_BULK_SIZE_HI	0xFD
#define M454_REG_PROG_B		0xFE
#define M454_REG_HW_STATUS	0xFF

#define M454_HW_STATUS_INIT_B		(1u << 1)
#define M454_HW_STATUS_FPGA_DONE	(1u << 7)
#define M454_EEPROM_SEC_ADDR		0x1000

/* Verified MsoRegAddr FPGA registers (0x00..0x74) */
#define M454_REG_HW_BASE_MODE	0x00
#define M454_REG_BASE_CTRL	0x01
#define M454_REG_BASE_ACTION	0x02
#define M454_REG_BASE_SYNC	0x03
#define M454_REG_AWG_DATA	0x07
#define M454_REG_AWG_ADDR	0x08
#define M454_REG_TRIG_LUT_ADDR	0x09
#define M454_REG_TRIG_LUT_DATA	0x0A
#define M454_REG_TRIG_LUT_SHFT	0x0B
#define M454_REG_SECU_ADDR	0x0E
#define M454_REG_SECU_DATA	0x0F

#define M454_REG_HORI_BASE	0x10
#define M454_REG_HORI_DEPTH0	0x11
#define M454_REG_HORI_DEPTH1	0x12
#define M454_REG_HORI_RWORDS0	0x13
#define M454_REG_HORI_RWORDS1	0x14
#define M454_REG_HORI_ADIVL	0x15
#define M454_REG_HORI_ADIVH	0x16
#define M454_REG_HORI_DDIVL	0x17
#define M454_REG_HORI_DDIVH	0x18
#define M454_REG_HORI_AMTXS	0x19
#define M454_REG_HORI_DMTXS	0x1A
#define M454_REG_HORI_SLOWCNT	0x1B

#define M454_REG_VERT_DFOLD	0x20
#define M454_REG_VERT_DTHR	0x21
#define M454_REG_VERT_DUP	0x22
#define M454_REG_VERT_DEN0	0x23
#define M454_REG_VERT_AFOLD	0x28
#define M454_REG_VERT_ACROSS	0x29
#define M454_REG_VERT_ABRH_INV	0x2A
#define M454_REG_VERT_AWR	0x2B
#define M454_REG_VERT_ABRH_MASK	0x2C

#define M454_REG_TRIG_BASE	0x30
#define M454_REG_TRIG_PRES0	0x31
#define M454_REG_TRIG_PRES1	0x32
#define M454_REG_TRIG_PREW0	0x33
#define M454_REG_TRIG_PREW1	0x34
#define M454_REG_TRIG_LEVEL	0x35
#define M454_REG_TRIG_INDEX	0x36
#define M454_REG_TRIG_MARGIN	0x37
#define M454_REG_TRIG_HOLD0	0x38
#define M454_REG_TRIG_HOLD1	0x39
#define M454_REG_TRIG_PULSE	0x3A

#define M454_REG_ANA_BASE(ch)	(0x40 + ((ch) * 0x10))
#define M454_REG_ANA_VERT(ch)	(0x41 + ((ch) * 0x10))
#define M454_REG_ANA_VOFF(ch)	(0x42 + ((ch) * 0x10))
#define M454_REG_ANA_VPWM(ch)	(0x43 + ((ch) * 0x10))
#define M454_REG_ANA_CROSS(ch)	(0x44 + ((ch) * 0x10))

/* Verified AWG indirect sub-registers (written via 0x08 addr, 0x07 data) */
#define M454_AWG_WAVE		0x00
#define M454_AWG_MODE		0x01
#define M454_AWG_SWITCH		0x02
#define M454_AWG_ENABLE		0x03
#define M454_AWG_FCW0		0x04
#define M454_AWG_FCW1		0x05
#define M454_AWG_PHASE0		0x06
#define M454_AWG_PHASE1		0x07
#define M454_AWG_HIGH		0x08
#define M454_AWG_LOW		0x09
#define M454_AWG_DUTY0		0x0A
#define M454_AWG_DUTY1		0x0B

#define M454_AWG_MIN_FREQ_HZ	0.1
#define M454_AWG_MAX_FREQ_HZ	20000000.0
#define M454_AWG_DEFAULT_FREQ_HZ 1000.0
#define M454_AWG_MAX_VOLT	3.0
#define M454_AWG_DAC_SCALE	0.91525
#define M454_AWG_DEFAULT_AMP_V	3.0
#define M454_AWG_DEFAULT_OFF_V	1.5
#define M454_AWG_DEFAULT_PHASE	0.0
#define M454_AWG_DEFAULT_DUTY	50.0

#define M454_HEAD_MAGIC		0x55555555u
#define M454_TAIL_MAGIC		0xA500u

enum m454_coupling {
	M454_COUPLING_DC = 0,
	M454_COUPLING_AC = 1,
};

enum m454_trig_source {
	M454_TRIG_NONE = 0,
	M454_TRIG_CH1 = 1,
	M454_TRIG_CH2 = 2,
	M454_TRIG_CH3 = 3,
	M454_TRIG_CH4 = 4,
};

enum m454_trig_slope {
	M454_TRIG_RISING = 0,
	M454_TRIG_FALLING = 1,
};

enum m454_awg_wave {
	M454_AWG_WAVE_SINE = 0,
	M454_AWG_WAVE_TRIANGLE = 1,
	M454_AWG_WAVE_SQUARE = 2,
	M454_AWG_WAVE_NOISE = 3,
};

enum m454_acq_state {
	M454_STATE_IDLE = 0,
	M454_STATE_WAIT_HEAD,
	M454_STATE_RECV_DATA,
	M454_STATE_WAIT_TAIL,
	M454_STATE_STREAM_DATA,
	M454_STATE_STOPPING,
};

struct m454_vdiv_entry {
	uint64_t num;
	uint64_t den;
	uint16_t vert_reg;
};

struct dev_context {
	/* Configuration */
	uint64_t samplerate;
	uint64_t limit_samples;
	gboolean continuous_mode;
	unsigned int vdiv_idx[M454_NUM_ANALOG_CHANNELS];
	enum m454_coupling coupling[M454_NUM_ANALOG_CHANNELS];
	gboolean bw_limit[M454_NUM_ANALOG_CHANNELS];
	uint16_t vpwm[M454_NUM_ANALOG_CHANNELS];
	double logic_threshold_v;
	enum m454_trig_source trig_source;
	enum m454_trig_slope trig_slope;
	float trig_level_v;

	/* Channel groups */
	struct sr_channel_group *logic_cg;
	struct sr_channel_group *analog_cg[M454_NUM_ANALOG_CHANNELS];
	struct sr_channel_group *awg_cg;

	/* Signal Generator (AWG) configuration */
	gboolean awg_enabled;
	enum m454_awg_wave awg_wave;
	double awg_freq_hz;
	double awg_amp_v;
	double awg_offset_v;
	double awg_phase_deg;
	double awg_duty_pct;

	/* Device boot & factory zero-calibration state */
	enum libusb_speed usb_speed;
	gboolean fpga_configured;
	gboolean sec_unlocked;
	gboolean lut_initialized;
	gboolean cal_loaded;
	uint16_t cal_span[M454_NUM_ANALOG_CHANNELS];
	uint16_t cal_preoff[M454_NUM_ANALOG_CHANNELS][12];
	uint16_t sync_counter;

	/* Active acquisition plan & streaming state */
	enum m454_acq_state state;
	unsigned int enabled_ana_count;
	unsigned int enabled_ana_map[M454_NUM_ANALOG_CHANNELS];
	struct sr_channel *enabled_ana_ch[M454_NUM_ANALOG_CHANNELS];
	unsigned int enabled_dig_count;
	unsigned int enabled_dig_map[M454_NUM_LOGIC_CHANNELS];
	size_t mso_block_bytes;
	gboolean stream_active;
	gboolean slow_stream;
	size_t stream_urb_bytes;
	uint64_t acq_depth;
	uint64_t hw_rd_bytes;
	uint64_t total_data_blocks;
	uint64_t total_data_bytes;
	uint64_t submitted_data_bytes;
	uint64_t received_data_bytes;
	gboolean head_submitted;
	gboolean tail_submitted;
	uint64_t skip_samples;
	uint64_t samples_sent;
	uint64_t raw_bytes_seen;
	uint16_t cur_sync_word;

	/* Residual buffer & combined scratch for partial 64-sample MSO blocks */
	uint8_t block_rem[M454_MAX_MSO_BLOCK_BYTES];
	size_t block_rem_len;
	uint8_t *rx_scratch;
	size_t rx_scratch_cap;

	/* Output conversion scratch buffers (64-sample batches) */
	float *ana_conv_buf[M454_NUM_ANALOG_CHANNELS];
	uint8_t *dig_conv_buf;
	size_t conv_buf_cap;

	/* Async libusb transfers */
	struct libusb_transfer **transfers;
	unsigned int num_transfers;
	unsigned int active_transfers;
	int64_t acq_start_us;
	int64_t head_recv_us;
	gboolean ep84_recovered;
	gboolean hw_stopped;
	gboolean use_timer_source;
};

extern SR_PRIV const uint64_t m454_samplerates[];
extern SR_PRIV const size_t m454_num_samplerates;
extern SR_PRIV const struct m454_vdiv_entry m454_vdivs[];
extern SR_PRIV const size_t m454_num_vdivs;

SR_PRIV int m454_reg_write(const struct sr_dev_inst *sdi, uint8_t addr, uint16_t val);
SR_PRIV int m454_reg_read(const struct sr_dev_inst *sdi, uint8_t addr,
		uint8_t *buf, uint8_t size, uint8_t param);
SR_PRIV int m454_reg_read_u16(const struct sr_dev_inst *sdi, uint8_t addr,
		uint16_t *val, uint8_t param);

SR_PRIV void m454_abort_hardware(const struct sr_dev_inst *sdi);
SR_PRIV int m454_ensure_booted(const struct sr_dev_inst *sdi);
SR_PRIV int m454_awg_apply(const struct sr_dev_inst *sdi);
SR_PRIV int m454_configure_acquisition(const struct sr_dev_inst *sdi);
SR_PRIV int m454_start_acquisition(const struct sr_dev_inst *sdi);
SR_PRIV int m454_stop_acquisition(const struct sr_dev_inst *sdi);
SR_PRIV int m454_handle_events(int fd, int revents, void *cb_data);
SR_PRIV void m454_abort_transfers(const struct sr_dev_inst *sdi);

#endif
