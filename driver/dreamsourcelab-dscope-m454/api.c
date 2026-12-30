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
#include <stdio.h>
#include <string.h>
#include "protocol.h"

static const uint32_t scanopts[] = {
	SR_CONF_CONN,
};

static const uint32_t drvopts[] = {
	SR_CONF_OSCILLOSCOPE,
	SR_CONF_LOGIC_ANALYZER,
	SR_CONF_SIGNAL_GENERATOR,
};

static const uint32_t devopts[] = {
	SR_CONF_CONTINUOUS | SR_CONF_GET | SR_CONF_SET,
	SR_CONF_DATA_SOURCE | SR_CONF_GET | SR_CONF_SET | SR_CONF_LIST,
	SR_CONF_CONN | SR_CONF_GET,
	SR_CONF_LIMIT_SAMPLES | SR_CONF_GET | SR_CONF_SET | SR_CONF_LIST,
	SR_CONF_SAMPLERATE | SR_CONF_GET | SR_CONF_SET | SR_CONF_LIST,
	SR_CONF_NUM_VDIV | SR_CONF_GET,
	SR_CONF_TRIGGER_SOURCE | SR_CONF_GET | SR_CONF_SET | SR_CONF_LIST,
	SR_CONF_TRIGGER_SLOPE | SR_CONF_GET | SR_CONF_SET | SR_CONF_LIST,
	SR_CONF_TRIGGER_LEVEL | SR_CONF_GET | SR_CONF_SET,
};

static const uint32_t devopts_cg_analog[] = {
	SR_CONF_VDIV | SR_CONF_GET | SR_CONF_SET | SR_CONF_LIST,
	SR_CONF_COUPLING | SR_CONF_GET | SR_CONF_SET | SR_CONF_LIST,
	SR_CONF_FILTER | SR_CONF_GET | SR_CONF_SET,
};

static const uint32_t devopts_cg_logic[] = {
	SR_CONF_VOLTAGE_THRESHOLD | SR_CONF_GET | SR_CONF_SET | SR_CONF_LIST,
};

static const uint32_t devopts_cg_awg[] = {
	SR_CONF_ENABLED | SR_CONF_GET | SR_CONF_SET,
	SR_CONF_PATTERN_MODE | SR_CONF_GET | SR_CONF_SET | SR_CONF_LIST,
	SR_CONF_OUTPUT_FREQUENCY | SR_CONF_GET | SR_CONF_SET | SR_CONF_LIST,
	SR_CONF_AMPLITUDE | SR_CONF_GET | SR_CONF_SET,
	SR_CONF_OFFSET | SR_CONF_GET | SR_CONF_SET,
	SR_CONF_PHASE | SR_CONF_GET | SR_CONF_SET | SR_CONF_LIST,
	SR_CONF_DUTY_CYCLE | SR_CONF_GET | SR_CONF_SET,
};

static const char *awg_wave_names[] = {
	"Sine", "Triangle", "Square", "Noise",
};

static const double awg_freq_min_max_step[] = {
	M454_AWG_MIN_FREQ_HZ, M454_AWG_MAX_FREQ_HZ, 0.1,
};

static const double awg_phase_min_max_step[] = {
	0.0, 360.0, 0.1,
};

static const char *analog_channel_names[M454_NUM_ANALOG_CHANNELS] = {
	"CH1", "CH2", "CH3", "CH4",
};

static const char *data_sources[] = {
	"Buffer", "Stream",
};

static const char *coupling_names[] = {
	"DC", "AC",
};

static const char *trig_sources[] = {
	"None", "CH1", "CH2", "CH3", "CH4",
};

static const char *trig_slopes[] = {
	"r", "f",
};

static int cg_to_analog_idx(const struct dev_context *devc,
		const struct sr_channel_group *cg)
{
	unsigned int i;

	for (i = 0; i < M454_NUM_ANALOG_CHANNELS; i++) {
		if (devc->analog_cg[i] == cg)
			return (int)i;
	}

	return -1;
}

static size_t m454_stream_samplerate_count(const struct sr_dev_inst *sdi)
{
	const struct dev_context *devc = sdi ? sdi->priv : NULL;
	const GSList *l;
	uint64_t bits_per_sample = 0, max_bps;
	size_t i, count = 0;

	if (sdi) {
		for (l = sdi->channels; l; l = l->next) {
			struct sr_channel *ch = l->data;
			if (!ch->enabled)
				continue;
			if (ch->type == SR_CHANNEL_ANALOG)
				bits_per_sample += 8;
			else if (ch->type == SR_CHANNEL_LOGIC)
				bits_per_sample += 1;
		}
	}
	if (bits_per_sample == 0)
		bits_per_sample = 8;

	max_bps = (devc && devc->usb_speed >= LIBUSB_SPEED_SUPER)
		? (M454_USB3_STREAM_MBPS * 1000000ULL)
		: (M454_USB2_STREAM_MBPS * 1000000ULL);

	for (i = 0; i < m454_num_samplerates; i++) {
		if (m454_samplerates[i] * bits_per_sample <= max_bps)
			count = i + 1;
		else
			break;
	}

	return (count > 0) ? count : 1;
}

static struct sr_dev_inst *m454_dev_new(void)
{
	struct sr_dev_inst *sdi;
	struct dev_context *devc;
	struct sr_channel *ch;
	struct sr_channel_group *cg;
	char name[8];
	unsigned int i;

	sdi = g_malloc0(sizeof(*sdi));
	sdi->status = SR_ST_INACTIVE;
	sdi->vendor = g_strdup("DreamSourceLab");
	sdi->model = g_strdup("DSCope M454");
	sdi->inst_type = SR_INST_USB;

	devc = g_malloc0(sizeof(*devc));
	devc->samplerate = M454_DEFAULT_SAMPLERATE;
	devc->limit_samples = 0;
	devc->continuous_mode = FALSE;
	devc->logic_threshold_v = M454_DEFAULT_LOGIC_THR_V;
	devc->trig_source = M454_TRIG_NONE;
	devc->trig_slope = M454_TRIG_RISING;
	devc->trig_level_v = 0.0f;
	devc->state = M454_STATE_IDLE;

	/* 8 digital logic channels (D0..D7, indices 0..7) in one "Logic" group. */
	cg = sr_channel_group_new(sdi, "Logic", NULL);
	devc->logic_cg = cg;
	for (i = 0; i < M454_NUM_LOGIC_CHANNELS; i++) {
		snprintf(name, sizeof(name), "D%u", i);
		ch = sr_channel_new(sdi, i, SR_CHANNEL_LOGIC, TRUE, name);
		cg->channels = g_slist_append(cg->channels, ch);
	}

	/* 4 analog BNC channels (CH1..CH4, indices 8..11), each in its own group. */
	for (i = 0; i < M454_NUM_ANALOG_CHANNELS; i++) {
		ch = sr_channel_new(sdi, M454_NUM_LOGIC_CHANNELS + i,
				SR_CHANNEL_ANALOG, TRUE, analog_channel_names[i]);
		cg = sr_channel_group_new(sdi, analog_channel_names[i], NULL);
		cg->channels = g_slist_append(cg->channels, ch);
		devc->analog_cg[i] = cg;

		devc->vdiv_idx[i] = M454_DEFAULT_VDIV_IDX;
		devc->coupling[i] = M454_COUPLING_DC;
		devc->bw_limit[i] = FALSE;
		devc->vpwm[i] = 0x0200;
	}

	/* 1-channel built-in Signal Generator (AWG, MCX jack). */
	devc->awg_cg = sr_channel_group_new(sdi, "AWG", NULL);
	devc->awg_enabled = FALSE;
	devc->awg_wave = M454_AWG_WAVE_SINE;
	devc->awg_freq_hz = M454_AWG_DEFAULT_FREQ_HZ;
	devc->awg_amp_v = M454_AWG_DEFAULT_AMP_V;
	devc->awg_offset_v = M454_AWG_DEFAULT_OFF_V;
	devc->awg_phase_deg = M454_AWG_DEFAULT_PHASE;
	devc->awg_duty_pct = M454_AWG_DEFAULT_DUTY;

	sdi->priv = devc;
	return sdi;
}

static void clear_helper(struct dev_context *devc)
{
	unsigned int i;

	for (i = 0; i < M454_NUM_ANALOG_CHANNELS; i++) {
		g_free(devc->ana_conv_buf[i]);
		devc->ana_conv_buf[i] = NULL;
	}
	g_free(devc->dig_conv_buf);
	devc->dig_conv_buf = NULL;
	devc->conv_buf_cap = 0;
	g_free(devc->rx_scratch);
	devc->rx_scratch = NULL;
	devc->rx_scratch_cap = 0;
	g_free(devc->transfers);
	devc->transfers = NULL;
}

static int dev_clear(const struct sr_dev_driver *di)
{
	return std_dev_clear_with_callback(di, (std_dev_clear_callback)clear_helper);
}

static GSList *scan(struct sr_dev_driver *di, GSList *options)
{
	struct drv_context *drvc = di->context;
	struct sr_dev_inst *sdi;
	struct sr_usb_dev_inst *usb;
	struct sr_config *src;
	GSList *l, *devices = NULL, *conn_devices = NULL;
	struct libusb_device_descriptor des;
	libusb_device **devlist;
	const char *conn = NULL;
	char connection_id[64];
	int i;

	for (l = options; l; l = l->next) {
		src = l->data;
		if (src->key == SR_CONF_CONN) {
			conn = g_variant_get_string(src->data, NULL);
			break;
		}
	}

	if (conn)
		conn_devices = sr_usb_find(drvc->sr_ctx->libusb_ctx, conn);

	if (libusb_get_device_list(drvc->sr_ctx->libusb_ctx, &devlist) < 0) {
		g_slist_free_full(conn_devices, (GDestroyNotify)sr_usb_dev_inst_free);
		return NULL;
	}

	for (i = 0; devlist[i]; i++) {
		if (conn) {
			for (l = conn_devices; l; l = l->next) {
				usb = l->data;
				if (usb->bus == libusb_get_bus_number(devlist[i]) &&
				    usb->address == libusb_get_device_address(devlist[i]))
					break;
			}
			if (!l)
				continue;
		}

		if (libusb_get_device_descriptor(devlist[i], &des) != 0)
			continue;
		if (des.idVendor != M454_USB_VID || des.idProduct != M454_USB_PID)
			continue;
		if (usb_get_port_path(devlist[i], connection_id, sizeof(connection_id)) < 0)
			continue;

		sr_dbg("Found DreamSourceLab DSCope M454 on %s.", connection_id);
		sdi = m454_dev_new();
		sdi->connection_id = g_strdup(connection_id);
		sdi->conn = sr_usb_dev_inst_new(
				libusb_get_bus_number(devlist[i]),
				libusb_get_device_address(devlist[i]), NULL);
		devices = g_slist_append(devices, sdi);
	}

	libusb_free_device_list(devlist, 1);
	g_slist_free_full(conn_devices, (GDestroyNotify)sr_usb_dev_inst_free);

	return std_scan_complete(di, devices);
}

static int dev_open(struct sr_dev_inst *sdi)
{
	struct drv_context *drvc = sdi->driver->context;
	struct sr_usb_dev_inst *usb = sdi->conn;
	int ret;

	if (sr_usb_open(drvc->sr_ctx->libusb_ctx, usb) != SR_OK)
		return SR_ERR;

	ret = libusb_claim_interface(usb->devhdl, M454_USB_INTERFACE);
	if (ret != 0) {
		sr_err("Failed to claim USB interface %d: %s.",
			M454_USB_INTERFACE, libusb_error_name(ret));
		sr_usb_close(usb);
		return SR_ERR;
	}

	if (m454_ensure_booted(sdi) != SR_OK) {
		libusb_release_interface(usb->devhdl, M454_USB_INTERFACE);
		sr_usb_close(usb);
		return SR_ERR;
	}

	((struct dev_context *)sdi->priv)->usb_speed =
		(enum libusb_speed)libusb_get_device_speed(libusb_get_device(usb->devhdl));

	if (((struct dev_context *)sdi->priv)->awg_enabled)
		m454_awg_apply(sdi);

	return SR_OK;
}

static int dev_close(struct sr_dev_inst *sdi)
{
	struct dev_context *devc = sdi->priv;
	struct sr_usb_dev_inst *usb = sdi->conn;

	if (!usb || !usb->devhdl)
		return SR_OK;

	if (devc && devc->fpga_configured)
		m454_abort_hardware(sdi);
	libusb_release_interface(usb->devhdl, M454_USB_INTERFACE);
	sr_usb_close(usb);

	return SR_OK;
}

static int config_get(uint32_t key, GVariant **data,
		const struct sr_dev_inst *sdi, const struct sr_channel_group *cg)
{
	struct dev_context *devc;
	struct sr_usb_dev_inst *usb;
	int ch_idx;

	if (!sdi)
		return SR_ERR_ARG;

	devc = sdi->priv;

	if (!cg) {
		switch (key) {
		case SR_CONF_CONTINUOUS:
			*data = g_variant_new_boolean(devc->continuous_mode);
			break;
		case SR_CONF_DATA_SOURCE:
			*data = g_variant_new_string(
				data_sources[devc->continuous_mode ? 1 : 0]);
			break;
		case SR_CONF_CONN:
			usb = sdi->conn;
			if (!usb)
				return SR_ERR_ARG;
			*data = g_variant_new_printf("%d.%d", usb->bus, usb->address);
			break;
		case SR_CONF_SAMPLERATE:
			*data = g_variant_new_uint64(devc->samplerate);
			break;
		case SR_CONF_LIMIT_SAMPLES:
			*data = g_variant_new_uint64(devc->limit_samples);
			break;
		case SR_CONF_NUM_VDIV:
			*data = g_variant_new_int32((int32_t)M454_VERT_DIVS);
			break;
		case SR_CONF_TRIGGER_SOURCE:
			*data = g_variant_new_string(trig_sources[devc->trig_source]);
			break;
		case SR_CONF_TRIGGER_SLOPE:
			*data = g_variant_new_string(trig_slopes[devc->trig_slope]);
			break;
		case SR_CONF_TRIGGER_LEVEL:
			*data = g_variant_new_double(devc->trig_level_v);
			break;
		default:
			return SR_ERR_NA;
		}
	} else if (cg == devc->logic_cg) {
		switch (key) {
		case SR_CONF_VOLTAGE_THRESHOLD:
			*data = std_gvar_tuple_double(devc->logic_threshold_v,
					devc->logic_threshold_v);
			break;
		default:
			return SR_ERR_NA;
		}
	} else if (cg == devc->awg_cg) {
		switch (key) {
		case SR_CONF_ENABLED:
			*data = g_variant_new_boolean(devc->awg_enabled);
			break;
		case SR_CONF_PATTERN_MODE:
			*data = g_variant_new_string(awg_wave_names[devc->awg_wave]);
			break;
		case SR_CONF_OUTPUT_FREQUENCY:
			*data = g_variant_new_double(devc->awg_freq_hz);
			break;
		case SR_CONF_AMPLITUDE:
			*data = g_variant_new_double(devc->awg_amp_v);
			break;
		case SR_CONF_OFFSET:
			*data = g_variant_new_double(devc->awg_offset_v);
			break;
		case SR_CONF_PHASE:
			*data = g_variant_new_double(devc->awg_phase_deg);
			break;
		case SR_CONF_DUTY_CYCLE:
			*data = g_variant_new_double(devc->awg_duty_pct);
			break;
		default:
			return SR_ERR_NA;
		}
	} else {
		ch_idx = cg_to_analog_idx(devc, cg);
		if (ch_idx < 0)
			return SR_ERR_ARG;

		switch (key) {
		case SR_CONF_VDIV: {
			const struct m454_vdiv_entry *vd = &m454_vdivs[devc->vdiv_idx[ch_idx]];
			*data = g_variant_new("(tt)", vd->num, vd->den);
			break;
		}
		case SR_CONF_COUPLING:
			*data = g_variant_new_string(coupling_names[devc->coupling[ch_idx]]);
			break;
		case SR_CONF_FILTER:
			*data = g_variant_new_boolean(devc->bw_limit[ch_idx]);
			break;
		default:
			return SR_ERR_NA;
		}
	}

	return SR_OK;
}

static int config_set(uint32_t key, GVariant *data,
		const struct sr_dev_inst *sdi, const struct sr_channel_group *cg)
{
	struct dev_context *devc = sdi->priv;
	int ch_idx, idx;
	uint64_t val;

	if (!cg) {
		size_t n_stream_rates = m454_stream_samplerate_count(sdi);
		uint64_t max_stream_rate = m454_samplerates[n_stream_rates - 1];

		switch (key) {
		case SR_CONF_CONTINUOUS:
			devc->continuous_mode = g_variant_get_boolean(data);
			if (devc->continuous_mode && devc->samplerate > max_stream_rate)
				devc->samplerate = max_stream_rate;
			else if (!devc->continuous_mode && devc->limit_samples > M454_MAX_SAMPLES)
				devc->limit_samples = M454_MAX_SAMPLES;
			break;
		case SR_CONF_DATA_SOURCE:
			idx = std_str_idx(data, ARRAY_AND_SIZE(data_sources));
			if (idx < 0)
				return SR_ERR_ARG;
			devc->continuous_mode = (idx == 1);
			if (devc->continuous_mode && devc->samplerate > max_stream_rate)
				devc->samplerate = max_stream_rate;
			else if (!devc->continuous_mode && devc->limit_samples > M454_MAX_SAMPLES)
				devc->limit_samples = M454_MAX_SAMPLES;
			break;
		case SR_CONF_SAMPLERATE: {
			unsigned int i, best = 0;
			size_t n_rates = devc->continuous_mode
				? n_stream_rates
				: m454_num_samplerates;
			uint64_t best_diff = UINT64_MAX;
			val = g_variant_get_uint64(data);
			for (i = 0; i < n_rates; i++) {
				uint64_t diff = (m454_samplerates[i] > val)
					? (m454_samplerates[i] - val)
					: (val - m454_samplerates[i]);
				if (diff < best_diff) {
					best_diff = diff;
					best = i;
				}
			}
			devc->samplerate = m454_samplerates[best];
			break;
		}
		case SR_CONF_LIMIT_SAMPLES:
			val = g_variant_get_uint64(data);
			if (val > 0 && val < M454_MIN_SAMPLES)
				val = M454_MIN_SAMPLES;
			if (!devc->continuous_mode && val > M454_MAX_SAMPLES)
				val = M454_MAX_SAMPLES;
			else if (devc->continuous_mode && val > M454_MAX_STREAM_SAMPLES)
				val = M454_MAX_STREAM_SAMPLES;
			devc->limit_samples = val;
			break;
		case SR_CONF_TRIGGER_SOURCE:
			idx = std_str_idx(data, ARRAY_AND_SIZE(trig_sources));
			if (idx < 0)
				return SR_ERR_ARG;
			devc->trig_source = (enum m454_trig_source)idx;
			break;
		case SR_CONF_TRIGGER_SLOPE:
			idx = std_str_idx(data, ARRAY_AND_SIZE(trig_slopes));
			if (idx < 0)
				return SR_ERR_ARG;
			devc->trig_slope = (enum m454_trig_slope)idx;
			break;
		case SR_CONF_TRIGGER_LEVEL:
			devc->trig_level_v = (float)g_variant_get_double(data);
			break;
		default:
			return SR_ERR_NA;
		}
	} else if (cg == devc->logic_cg) {
		switch (key) {
		case SR_CONF_VOLTAGE_THRESHOLD: {
			gdouble low = 0.0, high = 0.0;
			g_variant_get(data, "(dd)", &low, &high);
			if (low < 0.0)
				low = 0.0;
			if (low > 5.0)
				low = 5.0;
			devc->logic_threshold_v = low;
			break;
		}
		default:
			return SR_ERR_NA;
		}
	} else if (cg == devc->awg_cg) {
		double dval;
		switch (key) {
		case SR_CONF_ENABLED:
			devc->awg_enabled = g_variant_get_boolean(data);
			break;
		case SR_CONF_PATTERN_MODE:
			idx = std_str_idx(data, ARRAY_AND_SIZE(awg_wave_names));
			if (idx < 0)
				return SR_ERR_ARG;
			devc->awg_wave = (enum m454_awg_wave)idx;
			break;
		case SR_CONF_OUTPUT_FREQUENCY:
			dval = g_variant_get_double(data);
			if (dval < M454_AWG_MIN_FREQ_HZ || dval > M454_AWG_MAX_FREQ_HZ)
				return SR_ERR_ARG;
			devc->awg_freq_hz = dval;
			break;
		case SR_CONF_AMPLITUDE:
			dval = g_variant_get_double(data);
			if (dval < 0.0 || dval > M454_AWG_MAX_VOLT)
				return SR_ERR_ARG;
			devc->awg_amp_v = dval;
			break;
		case SR_CONF_OFFSET:
			dval = g_variant_get_double(data);
			if (dval < 0.0 || dval > M454_AWG_MAX_VOLT)
				return SR_ERR_ARG;
			devc->awg_offset_v = dval;
			break;
		case SR_CONF_PHASE:
			devc->awg_phase_deg = g_variant_get_double(data);
			break;
		case SR_CONF_DUTY_CYCLE:
			dval = g_variant_get_double(data);
			if (dval < 0.0 || dval > 100.0)
				return SR_ERR_ARG;
			devc->awg_duty_pct = dval;
			break;
		default:
			return SR_ERR_NA;
		}
		return m454_awg_apply(sdi);
	} else {
		ch_idx = cg_to_analog_idx(devc, cg);
		if (ch_idx < 0)
			return SR_ERR_ARG;

		switch (key) {
		case SR_CONF_VDIV: {
			uint64_t num, den;
			unsigned int i, best = M454_DEFAULT_VDIV_IDX;
			double req_v, best_diff = 1e9;

			g_variant_get(data, "(tt)", &num, &den);
			if (den == 0)
				return SR_ERR_ARG;
			req_v = (double)num / (double)den;
			for (i = 0; i < m454_num_vdivs; i++) {
				double v = (double)m454_vdivs[i].num / (double)m454_vdivs[i].den;
				double diff = (v > req_v) ? (v - req_v) : (req_v - v);
				if (diff < best_diff) {
					best_diff = diff;
					best = i;
				}
			}
			devc->vdiv_idx[ch_idx] = best;
			break;
		}
		case SR_CONF_COUPLING:
			idx = std_str_idx(data, ARRAY_AND_SIZE(coupling_names));
			if (idx < 0)
				return SR_ERR_ARG;
			devc->coupling[ch_idx] = (enum m454_coupling)idx;
			break;
		case SR_CONF_FILTER:
			devc->bw_limit[ch_idx] = g_variant_get_boolean(data);
			break;
		default:
			return SR_ERR_NA;
		}
	}

	return SR_OK;
}

static int config_list(uint32_t key, GVariant **data,
		const struct sr_dev_inst *sdi, const struct sr_channel_group *cg)
{
	struct dev_context *devc = sdi ? sdi->priv : NULL;

	if (!cg) {
		switch (key) {
		case SR_CONF_SCAN_OPTIONS:
		case SR_CONF_DEVICE_OPTIONS:
			return STD_CONFIG_LIST(key, data, sdi, cg, scanopts, drvopts, devopts);
		case SR_CONF_DATA_SOURCE:
			*data = g_variant_new_strv(ARRAY_AND_SIZE(data_sources));
			break;
		case SR_CONF_LIMIT_SAMPLES:
			*data = std_gvar_tuple_u64(0, (devc && devc->continuous_mode)
				? M454_MAX_STREAM_SAMPLES
				: M454_MAX_SAMPLES);
			break;
		case SR_CONF_SAMPLERATE:
			*data = std_gvar_samplerates(m454_samplerates,
				(devc && devc->continuous_mode)
					? m454_stream_samplerate_count(sdi)
					: m454_num_samplerates);
			break;
		case SR_CONF_TRIGGER_SOURCE:
			*data = g_variant_new_strv(ARRAY_AND_SIZE(trig_sources));
			break;
		case SR_CONF_TRIGGER_SLOPE:
			*data = g_variant_new_strv(ARRAY_AND_SIZE(trig_slopes));
			break;
		default:
			return SR_ERR_NA;
		}
	} else if (devc && cg == devc->logic_cg) {
		switch (key) {
		case SR_CONF_DEVICE_OPTIONS:
			*data = std_gvar_array_u32(ARRAY_AND_SIZE(devopts_cg_logic));
			break;
		case SR_CONF_VOLTAGE_THRESHOLD:
			*data = std_gvar_min_max_step_thresholds(0.0, 5.0, 0.1);
			break;
		default:
			return SR_ERR_NA;
		}
	} else if (devc && cg == devc->awg_cg) {
		switch (key) {
		case SR_CONF_DEVICE_OPTIONS:
			*data = std_gvar_array_u32(ARRAY_AND_SIZE(devopts_cg_awg));
			break;
		case SR_CONF_PATTERN_MODE:
			*data = g_variant_new_strv(ARRAY_AND_SIZE(awg_wave_names));
			break;
		case SR_CONF_OUTPUT_FREQUENCY:
			*data = std_gvar_min_max_step_array(awg_freq_min_max_step);
			break;
		case SR_CONF_PHASE:
			*data = std_gvar_min_max_step_array(awg_phase_min_max_step);
			break;
		default:
			return SR_ERR_NA;
		}
	} else {
		switch (key) {
		case SR_CONF_DEVICE_OPTIONS:
			*data = std_gvar_array_u32(ARRAY_AND_SIZE(devopts_cg_analog));
			break;
		case SR_CONF_COUPLING:
			*data = g_variant_new_strv(ARRAY_AND_SIZE(coupling_names));
			break;
		case SR_CONF_VDIV: {
			uint64_t tuples[12][2];
			unsigned int i;

			for (i = 0; i < m454_num_vdivs && i < ARRAY_SIZE(tuples); i++) {
				tuples[i][0] = m454_vdivs[i].num;
				tuples[i][1] = m454_vdivs[i].den;
			}
			*data = std_gvar_tuple_array(tuples, m454_num_vdivs);
			break;
		}
		default:
			return SR_ERR_NA;
		}
	}

	return SR_OK;
}

static int dev_acquisition_start(const struct sr_dev_inst *sdi)
{
	int ret;

	ret = m454_configure_acquisition(sdi);
	if (ret != SR_OK)
		return ret;

	std_session_send_df_header(sdi);

	ret = m454_start_acquisition(sdi);
	if (ret != SR_OK) {
		std_session_send_df_end(sdi);
		return ret;
	}

	return SR_OK;
}

static int dev_acquisition_stop(struct sr_dev_inst *sdi)
{
	return m454_stop_acquisition(sdi);
}

static struct sr_dev_driver dreamsourcelab_dscope_m454_driver_info = {
	.name = "dreamsourcelab-dscope-m454",
	.longname = "DreamSourceLab DSCope M454",
	.api_version = 1,
	.init = std_init,
	.cleanup = std_cleanup,
	.scan = scan,
	.dev_list = std_dev_list,
	.dev_clear = dev_clear,
	.config_get = config_get,
	.config_set = config_set,
	.config_list = config_list,
	.dev_open = dev_open,
	.dev_close = dev_close,
	.dev_acquisition_start = dev_acquisition_start,
	.dev_acquisition_stop = dev_acquisition_stop,
	.context = NULL,
};
SR_REGISTER_DEV_DRIVER(dreamsourcelab_dscope_m454_driver_info);
