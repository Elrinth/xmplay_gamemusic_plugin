#include "engine.h"

#include "gme.h"

#include <stdlib.h>
#include <string.h>
#include <stdio.h>

#ifndef GME_DISABLE_STEREO_DEPTH
#define GME_DISABLE_STEREO_DEPTH 1
#endif

struct gme_state {
	Music_Emu *emu;
	int rate;
	int track;
	int track_count;
	int length_ms;
	int loops;
	int fade_ms;
	int is_spc;
	int is_vgm;
	int chip_count;
	char chip_names[GC_MAX_CHIPS][16];
	char chips_str[160];
	float last_pk;
};

static uint32_t gme_le32(const unsigned char *p)
{
	return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
	       ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static void gme_add_chip(gme_state *s, const char *name)
{
	size_t cl;
	if (!s || !name || !name[0] || s->chip_count >= GC_MAX_CHIPS)
		return;
	snprintf(s->chip_names[s->chip_count++], 16, "%s", name);
	cl = strlen(s->chips_str);
	snprintf(s->chips_str + cl, sizeof s->chips_str - cl, "%s%s", cl ? " + " : "", name);
}

static void gme_detect_chips(gme_state *s, const unsigned char *data, size_t len)
{
	gme_type_t ty;
	if (!s || !s->emu)
		return;
	ty = gme_type(s->emu);
	s->is_spc = (ty == gme_spc_type);
	s->is_vgm = (ty == gme_vgm_type || ty == gme_gym_type);
	if (ty == gme_spc_type) {
		gme_add_chip(s, "SPC700");
		return;
	}
	if (ty == gme_vgm_type && data && len >= 0x40 && memcmp(data, "Vgm ", 4) == 0) {
		uint32_t ver = gme_le32(data + 0x08);
		if (gme_le32(data + 0x2C) != 0) gme_add_chip(s, "YM2612");
		if (gme_le32(data + 0x0C) != 0) gme_add_chip(s, "SN76489");
		if (gme_le32(data + 0x10) != 0) gme_add_chip(s, "YM2413");
		if (gme_le32(data + 0x30) != 0) gme_add_chip(s, "YM2151");
		if (ver >= 0x151 && len >= 0x80) {
			if (gme_le32(data + 0x38) != 0) gme_add_chip(s, "SegaPCM");
			if (gme_le32(data + 0x40) != 0) gme_add_chip(s, "RF5C68");
			if (gme_le32(data + 0x44) != 0) gme_add_chip(s, "YM2203");
			if (gme_le32(data + 0x48) != 0) gme_add_chip(s, "YM2608");
			if (gme_le32(data + 0x4C) != 0) gme_add_chip(s, "YM2610");
			if (gme_le32(data + 0x50) != 0) gme_add_chip(s, "YM3812");
			if (gme_le32(data + 0x54) != 0) gme_add_chip(s, "YM3526");
			if (gme_le32(data + 0x58) != 0) gme_add_chip(s, "Y8950");
			if (gme_le32(data + 0x5C) != 0) gme_add_chip(s, "YMF262");
			if (gme_le32(data + 0x74) != 0) gme_add_chip(s, "AY8910");
		}
		if (ver >= 0x161 && len >= 0xB8) {
			if (gme_le32(data + 0x80) != 0) gme_add_chip(s, "GB DMG");
			if (gme_le32(data + 0x84) != 0) gme_add_chip(s, "NES APU");
			if (gme_le32(data + 0x88) != 0) gme_add_chip(s, "MultiPCM");
			if (gme_le32(data + 0x9C) != 0) gme_add_chip(s, "K051649");
			if (gme_le32(data + 0xA4) != 0) gme_add_chip(s, "HuC6280");
			if (gme_le32(data + 0xB0) != 0) gme_add_chip(s, "QSound");
		}
		if (s->chip_count == 0)
			gme_add_chip(s, "VGM");
		return;
	}
	if (ty == gme_gym_type) {
		gme_add_chip(s, "YM2612");
		gme_add_chip(s, "SN76489");
		return;
	}
	if (ty == gme_gbs_type) { gme_add_chip(s, "GB DMG"); return; }
	if (ty == gme_ay_type)  { gme_add_chip(s, "AY-3-8910"); return; }
	if (ty == gme_hes_type) { gme_add_chip(s, "HuC6280"); return; }
	if (ty == gme_kss_type) { gme_add_chip(s, "PSG"); gme_add_chip(s, "SCC"); return; }
	if (ty == gme_nsf_type || ty == gme_nsfe_type) { gme_add_chip(s, "2A03"); return; }
	gme_add_chip(s, gme_type_system(ty));
}

extern "C" {

static int gme_can(gc_format fmt)
{
	switch (fmt) {
	case GC_FMT_AY:
	case GC_FMT_GBS:
	case GC_FMT_GYM:
	case GC_FMT_HES:
	case GC_FMT_KSS:
	case GC_FMT_NSF:
	case GC_FMT_NSFE:
	case GC_FMT_SGC:
	case GC_FMT_SPC:
	case GC_FMT_VGM:
	case GC_FMT_VGZ:
	case GC_FMT_CPC:
	case GC_FMT_RSN:
		return 1;
	default:
		return 0;
	}
}

static void copy_field(char *dst, size_t cap, const char *src)
{
	size_t n;
	if (!dst || cap == 0)
		return;
	dst[0] = '\0';
	if (!src)
		return;
	n = strlen(src);
	if (n >= cap)
		n = cap - 1;
	memcpy(dst, src, n);
	dst[n] = '\0';
}

static int real_length_ms(gme_info_t *ti, int loop_count, int fade_ms)
{
	if (!ti)
		return 0;
	if (ti->length > 0 && ti->length < GC_CAP_MS &&
	    !gc_is_dummy_length_ms(ti->length))
		return ti->length + (fade_ms > 0 ? fade_ms : 0);
	if (ti->intro_length >= 0 && ti->loop_length > 0) {
		int loops = loop_count < 1 ? 1 : loop_count;
		int ms = ti->intro_length + ti->loop_length * loops;
		if (fade_ms > 0)
			ms += fade_ms;
		if (ms > GC_CAP_MS)
			ms = GC_CAP_MS;
		return ms;
	}
	/* Do not use GME's 150000 play_length dummy. */
	return 0;
}

static gc_eng_state *gme_open_impl(const unsigned char *data, size_t len, int rate,
                                   const gc_config *cfg)
{
	gme_state *s;
	Music_Emu *emu = NULL;
	gme_err_t err;
	int loops, fade;
	if (!data || len < 4)
		return NULL;
	if (rate < 8000)
		rate = 48000;
	/* Reject SAP even if the bytes look like it. */
	if (len >= 4 && data[0] == 'S' && data[1] == 'A' && data[2] == 'P' && data[3] == 0x0D)
		return NULL;
	err = gme_open_data(data, (long)len, &emu, rate);
	if (err || !emu)
		return NULL;
	gme_enable_accuracy(emu, (cfg && cfg->spc_interp == 0) ? 0 : 1);
	/* Never apply GME stereo echo / reverb. */
	gme_set_stereo_depth(emu, 0.0);
	loops = cfg ? cfg->loop_count : 1;
	fade = cfg ? cfg->fade_ms : GC_DEFAULT_FADE_MS;
	s = (gme_state *)calloc(1, sizeof *s);
	if (!s) {
		gme_delete(emu);
		return NULL;
	}
	s->emu = emu;
	s->rate = rate;
	s->loops = loops;
	s->fade_ms = fade;
	gme_detect_chips(s, data, len);
	s->track_count = gme_track_count(emu);
	if (s->track_count < 1)
		s->track_count = 1;
	/* Inclusive last track — the old xmp-gme bug dropped N. */
	s->track = 0;
	{
		gme_info_t *ti = NULL;
		if (!gme_track_info(emu, &ti, 0) && ti) {
			s->length_ms = real_length_ms(ti, loops, fade);
			gme_free_info(ti);
		}
	}
	if (s->length_ms > 0)
		gme_set_fade_msecs(emu, s->length_ms > fade ? s->length_ms - fade : 0, fade);
	err = gme_start_track(emu, 0);
	if (err) {
		gme_delete(emu);
		free(s);
		return NULL;
	}
	return (gc_eng_state *)s;
}

static void gme_close_impl(gc_eng_state *st)
{
	gme_state *s = (gme_state *)st;
	if (!s)
		return;
	if (s->emu)
		gme_delete(s->emu);
	free(s);
}

static int gme_info_impl(gc_eng_state *st, gc_info *out)
{
	gme_state *s = (gme_state *)st;
	int i, n;
	if (!s || !s->emu || !out)
		return 0;
	memset(out, 0, sizeof *out);
	n = gme_track_count(s->emu);
	if (n < 1)
		n = 1;
	if (n > GC_MAX_TRACKS)
		n = GC_MAX_TRACKS;
	out->track_count = n;
	out->start_track = 0;
	for (i = 0; i < n; ++i) {
		gme_info_t *ti = NULL;
		if (gme_track_info(s->emu, &ti, i) || !ti)
			continue;
		if (i == 0) {
			copy_field(out->game, sizeof out->game, ti->game);
			copy_field(out->artist, sizeof out->artist, ti->author);
			copy_field(out->copyright, sizeof out->copyright, ti->copyright);
			copy_field(out->comment, sizeof out->comment, ti->comment);
			copy_field(out->system, sizeof out->system, ti->system);
			copy_field(out->chips, sizeof out->chips, s->chips_str);
		}
		copy_field(out->tracks[i].title, sizeof out->tracks[i].title, ti->song);
		out->tracks[i].duration_ms = real_length_ms(ti, s->loops, s->fade_ms);
		if (i == 0 && out->tracks[i].duration_ms > 0)
			copy_field(out->length_src, sizeof out->length_src, "embedded/tag");
		gme_free_info(ti);
	}
	return 1;
}

static int gme_set_track_impl(gc_eng_state *st, int track0)
{
	gme_state *s = (gme_state *)st;
	int n;
	if (!s || !s->emu)
		return -1;
	n = gme_track_count(s->emu);
	if (n < 1)
		n = 1;
	if (track0 < 0 || track0 >= n)
		return -1;
	s->track = track0;
	if (gme_start_track(s->emu, track0))
		return -1;
	{
		gme_info_t *ti = NULL;
		if (!gme_track_info(s->emu, &ti, track0) && ti) {
			s->length_ms = real_length_ms(ti, s->loops, s->fade_ms);
			gme_free_info(ti);
		}
	}
	if (s->length_ms > 0)
		gme_set_fade_msecs(s->emu,
		                   s->length_ms > s->fade_ms ? s->length_ms - s->fade_ms : 0,
		                   s->fade_ms);
	return 0;
}

static int gme_render_impl(gc_eng_state *st, float *stereo, int frames)
{
	gme_state *s = (gme_state *)st;
	short *tmp;
	int i;
	if (!s || !s->emu || !stereo || frames <= 0)
		return 0;
	if (gme_track_ended(s->emu))
		return 0;
	tmp = (short *)malloc((size_t)frames * 2u * sizeof(short));
	if (!tmp)
		return 0;
	if (gme_play(s->emu, frames * 2, tmp)) {
		free(tmp);
		return 0;
	}
	{
		float pk = 0.0f;
		for (i = 0; i < frames * 2; ++i) {
			float v = (float)tmp[i] / 32768.0f;
			float av = v < 0.0f ? -v : v;
			stereo[i] = v;
			if (av > pk) pk = av;
		}
		s->last_pk = pk;
	}
	free(tmp);
	return frames;
}

static int gme_seek_impl(gc_eng_state *st, int ms)
{
	gme_state *s = (gme_state *)st;
	if (!s || !s->emu)
		return -1;
	if (gme_seek(s->emu, ms < 0 ? 0 : ms))
		return -1;
	return ms < 0 ? 0 : ms;
}

static int gme_len_impl(gc_eng_state *st, int track0)
{
	gme_state *s = (gme_state *)st;
	gme_info_t *ti = NULL;
	int ms;
	if (!s || !s->emu)
		return 0;
	if (gme_track_info(s->emu, &ti, track0) || !ti)
		return s->length_ms;
	ms = real_length_ms(ti, s->loops, s->fade_ms);
	gme_free_info(ti);
	return ms;
}

static int gme_mute_impl(gc_eng_state *st, const unsigned char mute[GC_MAX_CHANNELS],
                         const float level[GC_MAX_CHANNELS])
{
	gme_state *s = (gme_state *)st;
	int i, n, mask = 0;
	(void)level;
	if (!s || !s->emu || !mute)
		return 0;
	n = gme_voice_count(s->emu);
	for (i = 0; i < n && i < GC_MAX_CHANNELS; ++i) {
		if (mute[i])
			mask |= (1 << i);
	}
	gme_mute_voices(s->emu, mask);
	return 1;
}

static int gme_voices_impl(gc_eng_state *st)
{
	gme_state *s = (gme_state *)st;
	if (!s || !s->emu)
		return 0;
	return gme_voice_count(s->emu);
}

static const char *gme_vname_impl(gc_eng_state *st, int i)
{
	gme_state *s = (gme_state *)st;
	if (!s || !s->emu)
		return "";
	return gme_voice_name(s->emu, i);
}

static int gme_live_impl(gc_eng_state *st, gc_live_state *out)
{
	gme_state *s = (gme_state *)st;
	int i, nv;
	if (!s || !s->emu || !out)
		return 0;
	if (s->is_spc) {
		int ci = out->chip_count++;
		snprintf(out->chips[ci].name, sizeof out->chips[ci].name, "SPC700");
		out->chips[ci].color_id = 3;
		out->chips[ci].ch_count = 8;
		for (i = 0; i < 8 && out->ch_count < GC_MAX_LIVE_CH; ++i) {
			gc_ch_status *c = &out->ch[out->ch_count++];
			int pitch = 0, env = 0, srcn = 0, vol = 0, kon = 0;
			memset(c, 0, sizeof *c);
			snprintf(c->name, sizeof c->name, "DSP%d", i + 1);
			c->chip_idx = (uint8_t)ci;
			c->mute_slot = (int8_t)i;
			c->kind = GC_CH_KIND_PCM;
			c->inst = -1;
			c->vol_raw = 0xFF;
			if (gme_spc_voice_state(s->emu, i, &pitch, &env, &srcn, &vol, &kon)) {
				int level = (env * vol) >> 11; /* 0..127 approx */
				int on = kon && env > 8 && vol > 0;
				c->key_on = (uint8_t)on;
				c->inst = (int16_t)(srcn & 0xFF);
				if (on && pitch > 0) {
					/* SPC pitch 0x1000 = 32000 Hz sample rate; relative note around C-4 */
					double hz = 261.625565 * ((double)pitch / 4096.0);
					c->note = (int16_t)gc_hz_to_note(hz);
					double srate = (double)pitch * (32000.0 / 4096.0);
					c->freq_hz = (srate < 65535.0) ? (uint16_t)(srate + 0.5) : 0;
				}
				if (level > 127) level = 127;
				c->vol_raw = (uint8_t)level;
				c->vol = on ? (uint8_t)((level * 255) / 127) : 0;
				c->vu = c->vol;
			}
		}
		return 1;
	}
	/* Other GME formats (VGM/GYM/GBS/AY/HES/KSS/NSF): real chip list + GME voices. */
	for (i = 0; i < s->chip_count && out->chip_count < GC_MAX_CHIPS; ++i) {
		int ci = out->chip_count++;
		snprintf(out->chips[ci].name, sizeof out->chips[ci].name, "%s", s->chip_names[i]);
		out->chips[ci].color_id = (uint8_t)(i % 8);
		out->chips[ci].ch_count = 0;
	}
	if (out->chip_count == 0) {
		out->chip_count = 1;
		snprintf(out->chips[0].name, sizeof out->chips[0].name, "GME");
	}
	nv = gme_voice_count(s->emu);
	if (nv > GC_MAX_LIVE_CH) nv = GC_MAX_LIVE_CH;
	{
		uint8_t lv = (uint8_t)((s->last_pk > 1.0f ? 1.0f : s->last_pk) * 255.0f);
		for (i = 0; i < nv; ++i) {
			gc_ch_status *c = &out->ch[out->ch_count++];
			const char *vn = gme_voice_name(s->emu, i);
			int chip_idx = 0;
			memset(c, 0, sizeof *c);
			snprintf(c->name, sizeof c->name, "%s", (vn && vn[0]) ? vn : "Ch");
			/* Map VGM voices like "FM 1..6" vs "Square/Noise" to chips when >1 chip */
			if (out->chip_count > 1 && vn) {
				if (strstr(vn, "Square") || strstr(vn, "Noise") || strstr(vn, "PSG")) {
					for (int k = 0; k < out->chip_count; ++k)
						if (strstr(out->chips[k].name, "SN76489") || strstr(out->chips[k].name, "PSG"))
							{ chip_idx = k; break; }
				}
			}
			c->chip_idx = (uint8_t)chip_idx;
			out->chips[chip_idx].ch_count++;
			c->mute_slot = (i < GC_MAX_CHANNELS) ? (int8_t)i : -1;
			c->inst = -1;
			c->vol_raw = 0xFF;
			c->kind = GC_CH_KIND_PCM;
			c->key_on = lv > 6 ? 1 : 0;
			c->vol = lv;
			c->vu = lv;
		}
	}
	return 1;
}

static const gc_eng_ops ops = {
	"Game_Music_Emu",
	GC_ENG_GME,
	gme_can,
	gme_open_impl,
	gme_close_impl,
	gme_info_impl,
	gme_set_track_impl,
	gme_render_impl,
	gme_seek_impl,
	gme_len_impl,
	gme_mute_impl,
	NULL,
	gme_voices_impl,
	gme_vname_impl,
	NULL,
	NULL,
	NULL,
	NULL,
	gme_live_impl
};

const gc_eng_ops *gc_eng_gme(void)
{
	return &ops;
}

} /* extern "C" */
