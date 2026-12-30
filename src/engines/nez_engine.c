#include "engine.h"

#include "nezplug.h"
#include "format/songinfo.h"

#include <stdlib.h>
#include <string.h>
#include <stdio.h>

extern unsigned char chmask[0x80];
extern Uint32 (*ioview_ioread_DEV_DMG)(Uint32 a);
extern Uint32 (*ioview_ioread_DEV_HUC6230)(Uint32 a);
extern Uint32 (*ioview_ioread_DEV_AY8910)(Uint32 a);
extern Uint32 (*ioview_ioread_DEV_SCC)(Uint32 a);
extern Uint32 (*ioview_ioread_DEV_SN76489)(Uint32 a);
extern Uint32 (*ioview_ioread_DEV_OPLL)(Uint32 a);
extern Uint32 (*ioview_ioread_DEV_OPL)(Uint32 a);
extern struct {
	char *title;
	char *artist;
	char *copyright;
	char detail[1024];
} songinfodata;

int gc_nez_gbs_force_int;

typedef struct {
	NEZ_PLAY *nez;
	int rate;
	int track;
	int frames_played;
	int length_ms;
	float last_pk;
	char chips_str[160];
} nez_state;

static int nez_can(gc_format fmt)
{
	switch (fmt) {
	case GC_FMT_AY:
	case GC_FMT_GBS:
	case GC_FMT_GBR:
	case GC_FMT_HES:
	case GC_FMT_KSS:
	case GC_FMT_NSF:
	case GC_FMT_NSFE:
	case GC_FMT_NSD:
	case GC_FMT_SGC:
	case GC_FMT_CPC:
	case GC_FMT_NEZ:
	case GC_FMT_NSZ:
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

static gc_eng_state *nez_open(const unsigned char *data, size_t len, int rate,
                              const gc_config *cfg)
{
	nez_state *s;
	NEZ_PLAY *z;
	unsigned char *copy;
	gc_nez_gbs_force_int = cfg && cfg->gbs_use_int;
	if (!data || len < 8)
		return NULL;
	copy = (unsigned char *)malloc(len);
	if (!copy)
		return NULL;
	memcpy(copy, data, len);
	z = NEZNew();
	if (!z) {
		free(copy);
		return NULL;
	}
	if (NEZLoad(z, copy, (unsigned)len) != 0) {
		NEZDelete(z);
		free(copy);
		return NULL;
	}
	free(copy);
	if (rate < 8000)
		rate = 48000;
	NEZSetFrequency(z, (unsigned)rate);
	NEZSetChannel(z, 2);
	NEZReset(z);
	s = (nez_state *)calloc(1, sizeof *s);
	if (!s) {
		NEZDelete(z);
		return NULL;
	}
	s->nez = z;
	s->rate = rate;
	s->track = (int)NEZGetSongStart(z);
	if (s->track > 0)
		s->track -= 1;
	if (s->track < 0)
		s->track = 0;
	NEZSetSongNo(z, (unsigned)(s->track + 1));
	NEZReset(z);
	s->length_ms = 0;
	{
		int p = 0;
		s->chips_str[0] = '\0';
		if (z->gbrdmg)
			p += snprintf(s->chips_str + p, sizeof s->chips_str - (size_t)p, "%sGB DMG", p ? " + " : "");
		if (z->heshes)
			p += snprintf(s->chips_str + p, sizeof s->chips_str - (size_t)p, "%sHuC6280", p ? " + " : "");
		if (z->zxay)
			p += snprintf(s->chips_str + p, sizeof s->chips_str - (size_t)p, "%sAY-3-8910", p ? " + " : "");
		if (z->sgcseq) {
			p += snprintf(s->chips_str + p, sizeof s->chips_str - (size_t)p, "%sSN76489", p ? " + " : "");
			if (ioview_ioread_DEV_OPLL)
				p += snprintf(s->chips_str + p, sizeof s->chips_str - (size_t)p, " + YM2413");
		}
		if (z->kssseq) {
			if (ioview_ioread_DEV_AY8910)
				p += snprintf(s->chips_str + p, sizeof s->chips_str - (size_t)p, "%sAY-3-8910", p ? " + " : "");
			if (ioview_ioread_DEV_SN76489)
				p += snprintf(s->chips_str + p, sizeof s->chips_str - (size_t)p, "%sSN76489", p ? " + " : "");
			if (ioview_ioread_DEV_SCC)
				p += snprintf(s->chips_str + p, sizeof s->chips_str - (size_t)p, "%sSCC", p ? " + " : "");
			if (ioview_ioread_DEV_OPLL)
				p += snprintf(s->chips_str + p, sizeof s->chips_str - (size_t)p, "%sYM2413", p ? " + " : "");
			if (ioview_ioread_DEV_OPL)
				p += snprintf(s->chips_str + p, sizeof s->chips_str - (size_t)p, "%sY8950", p ? " + " : "");
		}
		if (z->nsf)
			p += snprintf(s->chips_str + p, sizeof s->chips_str - (size_t)p, "%s2A03", p ? " + " : "");
	}
	return (gc_eng_state *)s;
}

static void nez_close(gc_eng_state *st)
{
	nez_state *s = (nez_state *)st;
	if (!s)
		return;
	if (s->nez)
		NEZDelete(s->nez);
	free(s);
}

static int nez_info(gc_eng_state *st, gc_info *out)
{
	nez_state *s = (nez_state *)st;
	int n, i;
	if (!s || !s->nez || !out)
		return 0;
	memset(out, 0, sizeof *out);
	n = (int)NEZGetSongMax(s->nez);
	if (n < 1)
		n = 1;
	if (n > GC_MAX_TRACKS)
		n = GC_MAX_TRACKS;
	out->track_count = n;
	out->start_track = (int)NEZGetSongStart(s->nez);
	if (out->start_track > 0)
		out->start_track -= 1;
	copy_field(out->game, sizeof out->game, songinfodata.title);
	copy_field(out->artist, sizeof out->artist, songinfodata.artist);
	copy_field(out->copyright, sizeof out->copyright, songinfodata.copyright);
	copy_field(out->extra, sizeof out->extra, songinfodata.detail);
	if (s->chips_str[0])
		copy_field(out->chips, sizeof out->chips, s->chips_str);
	for (i = 0; i < n; ++i)
		out->tracks[i].duration_ms = 0;
	return 1;
}

static int nez_set_track(gc_eng_state *st, int track0)
{
	nez_state *s = (nez_state *)st;
	int max;
	if (!s || !s->nez)
		return -1;
	max = (int)NEZGetSongMax(s->nez);
	if (max < 1)
		max = 1;
	if (track0 < 0 || track0 >= max)
		return -1;
	s->track = track0;
	s->frames_played = 0;
	NEZSetSongNo(s->nez, (unsigned)(track0 + 1));
	NEZReset(s->nez);
	return 0;
}

static int nez_render(gc_eng_state *st, float *stereo, int frames)
{
	nez_state *s = (nez_state *)st;
	short *tmp;
	int i;
	if (!s || !s->nez || !stereo || frames <= 0)
		return 0;
	/* Always stereo: NEZSetChannel(2) drives NESAudioRender. SONGINFO_GetChannel
	   can stay 1 (KSS/AY); using that for the buffer size overflows the heap. */
	tmp = (short *)malloc((size_t)frames * 2u * sizeof(short));
	if (!tmp)
		return 0;
	NEZRender(s->nez, tmp, (unsigned)frames);
	{
		float pk = 0.0f;
		for (i = 0; i < frames; ++i) {
			float l = (float)tmp[i * 2] / 32768.0f;
			float r = (float)tmp[i * 2 + 1] / 32768.0f;
			float al = l < 0.0f ? -l : l;
			float ar = r < 0.0f ? -r : r;
			stereo[i * 2] = l;
			stereo[i * 2 + 1] = r;
			if (al > pk) pk = al;
			if (ar > pk) pk = ar;
		}
		s->last_pk = pk;
	}
	free(tmp);
	s->frames_played += frames;
	return frames;
}

static int nez_seek(gc_eng_state *st, int ms)
{
	nez_state *s = (nez_state *)st;
	int frames, left, got;
	float dump[1024];
	if (!s || !s->nez)
		return -1;
	NEZReset(s->nez);
	s->frames_played = 0;
	if (ms <= 0)
		return 0;
	frames = (int)((int64_t)ms * s->rate / 1000);
	left = frames;
	while (left > 0) {
		int n = left > 512 ? 512 : left;
		got = nez_render(st, dump, n);
		if (got <= 0)
			break;
		left -= got;
	}
	return ms;
}

static int nez_len(gc_eng_state *st, int track0)
{
	(void)st;
	(void)track0;
	return 0;
}

static int nez_mute(gc_eng_state *st, const unsigned char mute[GC_MAX_CHANNELS],
                    const float level[GC_MAX_CHANNELS])
{
	int i;
	(void)st;
	(void)level;
	if (!mute)
		return 0;
	for (i = 0; i < 0x80 && i < GC_MAX_CHANNELS; ++i)
		chmask[i] = mute[i] ? 0 : 1;
	return 1;
}

static int nez_voices(gc_eng_state *st)
{
	(void)st;
	return 8;
}

static const char *nez_vname(gc_eng_state *st, int i)
{
	static const char *n[] = { "PSG", "SCC", "YM2413", "Y8950", "CH5", "CH6", "CH7", "CH8" };
	(void)st;
	if (i < 0 || i >= 8)
		return "";
	return n[i];
}

static int nez_add_chip(gc_live_state *out, const char *name, uint8_t col)
{
	int ci;
	if (!out || out->chip_count >= GC_MAX_CHIPS)
		return -1;
	ci = out->chip_count++;
	snprintf(out->chips[ci].name, sizeof out->chips[ci].name, "%s", name);
	out->chips[ci].color_id = col;
	out->chips[ci].ch_count = 0;
	return ci;
}

static void nez_add_ch(gc_live_state *out, int ci, const char *name, int8_t mute_slot,
                       uint8_t kind, int key, double hz, int vol255, int vraw, int inst)
{
	gc_ch_status *c;
	if (!out || ci < 0 || out->ch_count >= GC_MAX_LIVE_CH)
		return;
	c = &out->ch[out->ch_count++];
	memset(c, 0, sizeof *c);
	snprintf(c->name, sizeof c->name, "%s", name);
	c->chip_idx = (uint8_t)ci;
	c->mute_slot = mute_slot;
	c->kind = kind;
	c->key_on = key ? 1 : 0;
	c->inst = (int16_t)inst;
	c->vol_raw = (vraw >= 0 && vraw <= 127) ? (uint8_t)vraw : 0xFF;
	if (kind == GC_CH_KIND_TONE && key && hz >= 16.0) {
		c->note = (int16_t)gc_hz_to_note(hz);
		c->freq_hz = (hz < 65535.0) ? (uint16_t)(hz + 0.5) : 0;
	}
	if (vol255 < 0) vol255 = 0;
	if (vol255 > 255) vol255 = 255;
	c->vol = key ? (uint8_t)vol255 : 0;
	c->vu = c->vol;
	out->chips[ci].ch_count++;
}

static int nez_live(gc_eng_state *st, gc_live_state *out)
{
	nez_state *s = (nez_state *)st;
	NEZ_PLAY *z;
	int i;
	if (!s || !s->nez || !out)
		return 0;
	z = s->nez;

	/* Game Boy DMG */
	if (z->gbrdmg && ioview_ioread_DEV_DMG) {
		int ci = nez_add_chip(out, "GB DMG", 0);
		Uint32 nr52 = ioview_ioread_DEV_DMG(0x16);
		int mon = (nr52 & 0x80) != 0;
		/* Sq1 */
		{
			int raw = (int)(ioview_ioread_DEV_DMG(0x03) & 0xFF) |
			          ((int)(ioview_ioread_DEV_DMG(0x04) & 7) << 8);
			int vol = (int)((ioview_ioread_DEV_DMG(0x02) >> 4) & 15);
			int duty = (int)((ioview_ioread_DEV_DMG(0x01) >> 6) & 3);
			int on = mon && vol > 0 && raw > 0;
			double hz = raw < 2048 ? (131072.0 / (double)(2048 - raw)) : 0.0;
			nez_add_ch(out, ci, "Sq1", 0, GC_CH_KIND_TONE, on, hz, vol * 17, vol, duty);
		}
		/* Sq2 */
		{
			int raw = (int)(ioview_ioread_DEV_DMG(0x08) & 0xFF) |
			          ((int)(ioview_ioread_DEV_DMG(0x09) & 7) << 8);
			int vol = (int)((ioview_ioread_DEV_DMG(0x07) >> 4) & 15);
			int duty = (int)((ioview_ioread_DEV_DMG(0x06) >> 6) & 3);
			int on = mon && vol > 0 && raw > 0;
			double hz = raw < 2048 ? (131072.0 / (double)(2048 - raw)) : 0.0;
			nez_add_ch(out, ci, "Sq2", 1, GC_CH_KIND_TONE, on, hz, vol * 17, vol, duty);
		}
		/* Wave */
		{
			static const int wv[4] = { 0, 15, 8, 4 };
			int raw = (int)(ioview_ioread_DEV_DMG(0x0D) & 0xFF) |
			          ((int)(ioview_ioread_DEV_DMG(0x0E) & 7) << 8);
			int vc = (int)((ioview_ioread_DEV_DMG(0x0C) >> 5) & 3);
			int vol = wv[vc];
			int on = mon && (ioview_ioread_DEV_DMG(0x0A) & 0x80) && vol > 0 && raw > 0;
			double hz = raw < 2048 ? (65536.0 / (double)(2048 - raw)) : 0.0;
			nez_add_ch(out, ci, "Wav", 2, GC_CH_KIND_TONE, on, hz, vol * 17, vol, vc);
		}
		/* Noise */
		{
			int vol = (int)((ioview_ioread_DEV_DMG(0x11) >> 4) & 15);
			int nr43 = (int)(ioview_ioread_DEV_DMG(0x12) & 0xFF);
			int on = mon && vol > 0;
			nez_add_ch(out, ci, "Noi", 3, GC_CH_KIND_NOISE, on, 0.0, vol * 17, vol, nr43);
		}
		return 1;
	}

	/* PC Engine HuC6280 */
	if (z->heshes && ioview_ioread_DEV_HUC6230) {
		int ci = nez_add_chip(out, "HuC6280", 1);
		for (i = 0; i < 6; ++i) {
			Uint32 base = (Uint32)(0x20 + i * 0x10);
			int r2 = (int)(ioview_ioread_DEV_HUC6230(base + 2) & 0xFF);
			int r3 = (int)(ioview_ioread_DEV_HUC6230(base + 3) & 0x0F);
			int r4 = (int)(ioview_ioread_DEV_HUC6230(base + 4) & 0xFF);
			int r7 = (int)(ioview_ioread_DEV_HUC6230(base + 7) & 0xFF);
			int per = r2 | (r3 << 8);
			int vol = r4 & 0x1F;
			int on = (r4 & 0x80) != 0 && vol > 0;
			int is_noise = (i >= 4) && ((r7 & 0x80) != 0);
			double hz = per > 0 ? (3579545.0 / (32.0 * (double)per)) : 0.0;
			char nm[8];
			snprintf(nm, sizeof nm, "PSG%d", i + 1);
			nez_add_ch(out, ci, nm, (int8_t)i,
			           is_noise ? GC_CH_KIND_NOISE : GC_CH_KIND_TONE,
			           on, hz, (vol * 255) / 31, vol, is_noise ? (r7 & 0x1F) : -1);
		}
		return 1;
	}

	/* AY-3-8910 (ZX/CPC AY or MSX KSS) */
	if ((z->zxay || z->kssseq) && ioview_ioread_DEV_AY8910) {
		int ci = nez_add_chip(out, "AY-3-8910", 0);
		int mix = (int)(ioview_ioread_DEV_AY8910(7) & 0xFF);
		for (i = 0; i < 3; ++i) {
			int lo = (int)(ioview_ioread_DEV_AY8910((Uint32)(i * 2)) & 0xFF);
			int hi = (int)(ioview_ioread_DEV_AY8910((Uint32)(i * 2 + 1)) & 0x0F);
			int vr = (int)(ioview_ioread_DEV_AY8910((Uint32)(8 + i)) & 0x1F);
			int per = lo | (hi << 8);
			int tone_on = (mix & (1 << i)) == 0;
			int noi_on = (mix & (8 << i)) == 0;
			int vol = (vr & 0x10) ? 12 : (vr & 15);
			int on = (tone_on || noi_on) && vol > 0 && (tone_on ? per > 0 : 1);
			double hz = (tone_on && per > 0) ? (1789772.5 / (16.0 * (double)per)) : 0.0;
			char nm[8];
			snprintf(nm, sizeof nm, "AY%c", 'A' + i);
			nez_add_ch(out, ci, nm, (int8_t)i,
			           (!tone_on && noi_on) ? GC_CH_KIND_NOISE : GC_CH_KIND_TONE,
			           on, hz, vol * 17, vol, -1);
		}
	}

	/* Konami SCC (KSS) */
	if (z->kssseq && ioview_ioread_DEV_SCC) {
		int ci = nez_add_chip(out, "SCC", 2);
		int en = (int)(ioview_ioread_DEV_SCC(0xBF) & 0x1F);
		for (i = 0; i < 5; ++i) {
			int lo = (int)(ioview_ioread_DEV_SCC((Uint32)(0xB0 + i * 2)) & 0xFF);
			int hi = (int)(ioview_ioread_DEV_SCC((Uint32)(0xB1 + i * 2)) & 0x0F);
			int vol = (int)(ioview_ioread_DEV_SCC((Uint32)(0xBA + i)) & 0x0F);
			int per = lo | (hi << 8);
			int on = ((en & (1 << i)) != 0) && vol > 0 && per > 8;
			double hz = per > 0 ? (3579545.0 / (32.0 * (double)(per + 1))) : 0.0;
			char nm[8];
			snprintf(nm, sizeof nm, "SCC%d", i + 1);
			nez_add_ch(out, ci, nm, 1, GC_CH_KIND_TONE, on, hz, vol * 17, vol, -1);
		}
	}

	/* SN76489 (SGC / KSS) */
	if ((z->sgcseq || z->kssseq) && ioview_ioread_DEV_SN76489) {
		int ci = nez_add_chip(out, "SN76489", 4);
		static const Uint32 vreg[4] = { 9, 0xB, 0xD, 0xF };
		for (i = 0; i < 3; ++i) {
			int rlo = (int)(ioview_ioread_DEV_SN76489((Uint32)(i * 2)) & 0x0F);
			int rhi = (int)(ioview_ioread_DEV_SN76489((Uint32)(i * 2 + 1)) & 0x3F);
			int att = (int)(ioview_ioread_DEV_SN76489(vreg[i]) & 0x0F);
			int per = rlo | (rhi << 4);
			int vol = 15 - att;
			int on = vol > 0 && per > 1;
			double hz = per > 0 ? (3579545.0 / (32.0 * (double)per)) : 0.0;
			char nm[8];
			snprintf(nm, sizeof nm, "PSG%d", i + 1);
			nez_add_ch(out, ci, nm, (int8_t)i, GC_CH_KIND_TONE, on, hz, vol * 17, vol, -1);
		}
		{
			int att = (int)(ioview_ioread_DEV_SN76489(0xF) & 0x0F);
			int vol = 15 - att;
			int nr = (int)(ioview_ioread_DEV_SN76489(0xE) & 0x0F);
			nez_add_ch(out, ci, "Noi", 3, GC_CH_KIND_NOISE, vol > 0, 0.0, vol * 17, vol, nr);
		}
	}

	/* YM2413 OPLL (KSS MSX-MUSIC / SGC FM) */
	if ((z->kssseq || z->sgcseq) && ioview_ioread_DEV_OPLL) {
		int ci = nez_add_chip(out, "YM2413", 5);
		int rhythm = (ioview_ioread_DEV_OPLL(0x0E) & 0x20) != 0;
		int nch = rhythm ? 6 : 9;
		for (i = 0; i < nch; ++i) {
			int r10 = (int)(ioview_ioread_DEV_OPLL((Uint32)(0x10 + i)) & 0xFF);
			int r20 = (int)(ioview_ioread_DEV_OPLL((Uint32)(0x20 + i)) & 0xFF);
			int r30 = (int)(ioview_ioread_DEV_OPLL((Uint32)(0x30 + i)) & 0xFF);
			int fnum = r10 | ((r20 & 1) << 8);
			int blk = (r20 >> 1) & 7;
			int key = (r20 & 0x10) != 0;
			int vol = 15 - (r30 & 15);
			int inst = (r30 >> 4) & 15;
			double hz = (fnum > 0) ? ((3579545.0 / 72.0) * (double)fnum / (double)(1 << (19 - blk))) : 0.0;
			char nm[8];
			snprintf(nm, sizeof nm, "FM%d", i + 1);
			nez_add_ch(out, ci, nm, 2, GC_CH_KIND_TONE, key && vol > 0, hz, vol * 17, vol, inst);
		}
	}

	if (out->chip_count > 0)
		return 1;
	return 0;
}

static const gc_eng_ops ops = {
	"NEZplug++",
	GC_ENG_NEZ,
	nez_can,
	nez_open,
	nez_close,
	nez_info,
	nez_set_track,
	nez_render,
	nez_seek,
	nez_len,
	nez_mute,
	NULL,
	nez_voices,
	nez_vname,
	NULL,
	NULL,
	NULL,
	NULL,
	nez_live
};

const gc_eng_ops *gc_eng_nez(void)
{
	return &ops;
}
