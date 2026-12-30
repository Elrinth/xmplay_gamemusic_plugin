#include "player.h"
#include "probe.h"
#include "m3u.h"
#include "archive.h"
#include "vfs.h"
#include "measure.h"
#include "lencache.h"

#include <stdlib.h>
#include <string.h>
#include <stdio.h>
#include <math.h>
#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#endif

int gc_nsfplay_has_packed_m666(gc_eng_state *);
int gc_nsfplay_packed_m666_length_ms(gc_eng_state *, int, int);
void *m666_open(const unsigned char *, size_t, int);
void m666_free(void *);
int m666_length_ms(const void *, int, int);
void m666_seek(void *, int);
void m666_mix(void *, float *, int);
void m666_live_state(const void *, gc_live_state *);

int gc_hz_to_note(double hz)
{
	double n;
	int ni;
	if (hz < 16.0 || hz > 14000.0)
		return 0;
	/* MIDI note: A4 (440 Hz) = 69, C4 = 60. */
	n = 69.0 + 12.0 * (log(hz / 440.0) / 0.693147180559945309417);
	ni = (int)floor(n + 0.5);
	if (ni < 1) ni = 1;
	if (ni > 127) ni = 127;
	return ni;
}

void gc_note_name(int note, char out[4])
{
	static const char *names[12] = {
		"C-", "C#", "D-", "D#", "E-", "F-",
		"F#", "G-", "G#", "A-", "A#", "B-"
	};
	int oct, semi;
	if (!out)
		return;
	if (note == -1) {
		out[0] = '='; out[1] = '='; out[2] = '='; out[3] = '\0';
		return;
	}
	if (note <= 0 || note > 127) {
		out[0] = '.'; out[1] = '.'; out[2] = '.'; out[3] = '\0';
		return;
	}
	/* Standard tracker octave convention: MIDI 60 = C-4, MIDI 12 = C-0 */
	oct = (note / 12) - 1;
	semi = note % 12;
	if (oct < 0) oct = 0;
	if (oct > 9) oct = 9;
	out[0] = names[semi][0];
	out[1] = names[semi][1];
	out[2] = (char)('0' + oct);
	out[3] = '\0';
}

void gc_player_format_chips(const gc_info *inf, char *buf, size_t cap)
{
	if (!buf || cap == 0)
		return;
	buf[0] = '\0';
	if (!inf)
		return;
	if (inf->chips[0]) {
		size_t n = strlen(inf->chips);
		if (n >= cap) n = cap - 1;
		memcpy(buf, inf->chips, n);
		buf[n] = '\0';
		return;
	}
	switch (inf->format) {
	case GC_FMT_NSF:
	case GC_FMT_NSFE:
	case GC_FMT_NEZ:
	case GC_FMT_NSZ: {
		int p = snprintf(buf, cap, "2A03");
		if (inf->nsf_exp & GC_NSF_FDS)  p += snprintf(buf + p, cap - (size_t)p, " + FDS");
		if (inf->nsf_exp & GC_NSF_VRC6) p += snprintf(buf + p, cap - (size_t)p, " + VRC6");
		if (inf->nsf_exp & GC_NSF_VRC7) p += snprintf(buf + p, cap - (size_t)p, " + VRC7");
		if (inf->nsf_exp & GC_NSF_MMC5) p += snprintf(buf + p, cap - (size_t)p, " + MMC5");
		if (inf->nsf_exp & GC_NSF_N163) p += snprintf(buf + p, cap - (size_t)p, " + N163");
		if (inf->nsf_exp & GC_NSF_5B)   p += snprintf(buf + p, cap - (size_t)p, " + 5B");
		break;
	}
	case GC_FMT_GBS:
	case GC_FMT_GBR:
		snprintf(buf, cap, "GB DMG (4ch)");
		break;
	case GC_FMT_KSS:
		snprintf(buf, cap, "AY-3-8910 / SCC / YM2413 / Y8950");
		break;
	case GC_FMT_HES:
		snprintf(buf, cap, "HuC6280 PSG (6ch) + ADPCM");
		break;
	case GC_FMT_AY:
	case GC_FMT_CPC:
		snprintf(buf, cap, "AY-3-8910 (3ch)");
		break;
	case GC_FMT_SGC:
		snprintf(buf, cap, "SN76489 / YM2413");
		break;
	case GC_FMT_SPC:
	case GC_FMT_RSN:
		snprintf(buf, cap, "SNES SPC700 (8ch DSP)");
		break;
	case GC_FMT_VGM:
	case GC_FMT_VGZ:
	case GC_FMT_GYM:
		snprintf(buf, cap, inf->system[0] ? inf->system : "YM2612 / SN76489");
		break;
	case GC_FMT_GSF:
	case GC_FMT_MINIGSF:
		snprintf(buf, cap, "GBA PSG (4ch) + DirectSound A/B");
		break;
	case GC_FMT_USF:
	case GC_FMT_MINIUSF:
		snprintf(buf, cap, "N64 RSP + Audio Interface");
		break;
	case GC_FMT_2SF:
	case GC_FMT_MINI2SF:
		snprintf(buf, cap, "NDS ARM7 SPU (16ch)");
		break;
	default:
		snprintf(buf, cap, inf->system[0] ? inf->system : "Chip");
		break;
	}
}
typedef struct gc_live_frame {
	int pos_ms;
	int chip_count;
	gc_chip_status chips[GC_MAX_CHIPS];
	int ch_count;
	gc_ch_status ch[GC_MAX_LIVE_CH];
	float master_l;
	float master_r;
} gc_live_frame;

struct gc_player {
    void *m666;
	const gc_eng_ops *dmc2_ops;
	gc_eng_state *dmc2_eng;
	const gc_eng_ops *ops;
	gc_eng_state *eng;
	gc_format format;
	gc_engine engine;
	gc_info info;
	gc_volume vol;
	int rate;
	int track;
	int frames_played;
	int length_ms;
	int cap_frames;
	int default_fade_ms;
	int fade_ms;
	int silence_ms;          /* post-audio auto-advance only; never TIME */
	int protect_tagged;
	int heard_audio;
	int silent_frames;
	unsigned char track_tagged[GC_MAX_TRACKS];
	unsigned char track_pending_measure[GC_MAX_TRACKS];
	int untagged_fallback_ms;
	int measure_untagged;
	int defer_cap_ms;
	int defer_fade_ms;
	int defer_active;        /* side-engine poll in flight for defer_track */
	int defer_track;         /* 0-based track being measured, or -1 */
	int length_dirty;
	int length_dirty_ms;
	char cache_path[GC_MAX_PATH];
	char cache_key[GC_MAX_PATH];
	uint64_t cache_size;
	int64_t cache_mtime;
	unsigned char cur_mute[GC_MAX_CHANNELS];
	gc_live_state live;
	gc_live_frame *hist;     /* GC_LIVE_HIST ring of 60 Hz audible-sync frames */
	int hist_head;
	int hist_count;
	gc_tracker_row rows[GC_TRACKER_ROWS];
	gc_tracker_row pending_row;
	int row_sub;             /* 0..1: coalesces 2x 60Hz frames -> 30 rows/s */
	gc_ch_status prev_ch[GC_MAX_LIVE_CH];
	int prev_ch_count;
	uint8_t chip_peak[GC_MAX_CHIPS];
	uint8_t ch_peak[GC_MAX_LIVE_CH];
	int row_head;
	int row_count;
	uint32_t row_seq;
	int live_acc_frames;
	float tick_pk_l, tick_pk_r;
	float vu_l, vu_r;
#ifdef _WIN32
	CRITICAL_SECTION live_cs;
	int live_cs_ok;
#endif
};

static void live_lock(gc_player *p)
{
#ifdef _WIN32
	if (p && p->live_cs_ok)
		EnterCriticalSection(&p->live_cs);
#else
	(void)p;
#endif
}

static void live_unlock(gc_player *p)
{
#ifdef _WIN32
	if (p && p->live_cs_ok)
		LeaveCriticalSection(&p->live_cs);
#else
	(void)p;
#endif
}

static void live_reset_tracker(gc_player *p)
{
	if (!p)
		return;
	live_lock(p);
	p->hist_head = 0;
	p->hist_count = 0;
	p->row_head = 0;
	p->row_count = 0;
	p->row_seq = 0;
	p->row_sub = 0;
	p->prev_ch_count = 0;
	p->live_acc_frames = 0;
	p->tick_pk_l = 0.0f;
	p->tick_pk_r = 0.0f;
	p->vu_l = 0.0f;
	p->vu_r = 0.0f;
	memset(&p->pending_row, 0, sizeof p->pending_row);
	memset(p->prev_ch, 0, sizeof p->prev_ch);
	memset(p->chip_peak, 0, sizeof p->chip_peak);
	memset(p->ch_peak, 0, sizeof p->ch_peak);
	live_unlock(p);
}

static void live_build_fallback(gc_player *p, gc_live_state *out, float pk_l, float pk_r)
{
	int nv, i;
	uint8_t lv;
	float pk = pk_l > pk_r ? pk_l : pk_r;
	if (pk > 1.0f) pk = 1.0f;
	lv = (uint8_t)(pk * 255.0f);
	out->chip_count = 1;
	snprintf(out->chips[0].name, sizeof out->chips[0].name, "%s",
	         p->info.chips[0] ? p->info.chips : gc_format_name(p->format));
	out->chips[0].active = lv > 6 ? 1 : 0;
	out->chips[0].level = lv;
	out->chips[0].color_id = 0;
	nv = (p->ops && p->ops->voice_count) ? p->ops->voice_count(p->eng) : 0;
	if (nv > GC_MAX_LIVE_CH) nv = GC_MAX_LIVE_CH;
	if (nv > 0) {
		out->chips[0].ch_count = (uint8_t)nv;
		out->ch_count = nv;
		for (i = 0; i < nv; ++i) {
			const char *vn = p->ops->voice_name ? p->ops->voice_name(p->eng, i) : "";
			snprintf(out->ch[i].name, sizeof out->ch[i].name, "%s",
			         (vn && vn[0]) ? vn : "Ch");
			out->ch[i].chip_idx = 0;
			out->ch[i].mute_slot = (i < GC_MAX_CHANNELS) ? (int8_t)i : -1;
			out->ch[i].inst = -1;
			out->ch[i].vol_raw = 0xFF;
			out->ch[i].key_on = lv > 6 ? 1 : 0;
			out->ch[i].vol = lv;
			out->ch[i].vu = lv;
		}
	} else {
		out->chips[0].ch_count = 2;
		out->ch_count = 2;
		snprintf(out->ch[0].name, sizeof out->ch[0].name, "Out L");
		snprintf(out->ch[1].name, sizeof out->ch[1].name, "Out R");
		for (i = 0; i < 2; ++i) {
			uint8_t v = (uint8_t)((i == 0 ? pk_l : pk_r) * 255.0f);
			out->ch[i].chip_idx = 0;
			out->ch[i].mute_slot = -1;
			out->ch[i].inst = -1;
			out->ch[i].vol_raw = 0xFF;
			out->ch[i].kind = GC_CH_KIND_PCM;
			out->ch[i].key_on = v > 6 ? 1 : 0;
			out->ch[i].vol = v;
			out->ch[i].vu = v;
		}
	}
}

static void live_capture_at(gc_player *p, int pos_ms, float pk_l, float pk_r, int record_hist)
{
	gc_live_state snap;
	gc_tracker_row emit_out;
	int do_emit_row = 0;
	int i, c, have_eng = 0;
	if (!p)
		return;
	memset(&snap, 0, sizeof snap);
	if (p->ops && p->ops->live_state)
		have_eng = p->ops->live_state(p->eng, &snap);
	if (!have_eng || snap.chip_count <= 0)
		live_build_fallback(p, &snap, pk_l, pk_r);
	if (p->m666)
		m666_live_state(p->m666, &snap);
	if (p->dmc2_ops && p->dmc2_eng && snap.chip_count < GC_MAX_CHIPS &&
	    snap.ch_count < GC_MAX_LIVE_CH) {
		gc_live_state sub;
		memset(&sub, 0, sizeof sub);
		if (p->dmc2_ops->live_state && p->dmc2_ops->live_state(p->dmc2_eng, &sub) &&
		    sub.ch_count >= 5) {
			int ci = snap.chip_count++;
			int ch = snap.ch_count++;
			snprintf(snap.chips[ci].name, sizeof snap.chips[ci].name, "DMC2");
			snap.chips[ci].ch_count = 1;
			snap.chips[ci].color_id = 7;
			snap.ch[ch] = sub.ch[4];
			snprintf(snap.ch[ch].name, sizeof snap.ch[ch].name, "DMC2");
			snap.ch[ch].chip_idx = (uint8_t)ci;
			snap.ch[ch].mute_slot = -1;
			snap.chips[ci].active = snap.ch[ch].key_on;
			snap.chips[ci].level = snap.ch[ch].vu;
		}
	}
	if (snap.chip_count > GC_MAX_CHIPS) snap.chip_count = GC_MAX_CHIPS;
	if (snap.ch_count > GC_MAX_LIVE_CH) snap.ch_count = GC_MAX_LIVE_CH;

	/* Apply mute state + compute smoothed per-channel and per-chip VU meters. */
	for (c = 0; c < snap.chip_count; ++c) {
		snap.chips[c].active = 0;
		snap.chips[c].level = 0;
	}
	for (i = 0; i < snap.ch_count; ++i) {
		gc_ch_status *ch = &snap.ch[i];
		uint8_t target_vu;
		int prev_vu = p->ch_peak[i];
		if (ch->mute_slot >= 0 && ch->mute_slot < GC_MAX_CHANNELS &&
		    p->cur_mute[ch->mute_slot])
			ch->muted = 1;
		if (ch->muted) {
			ch->key_on = 0;
			ch->vu = 0;
		}
		target_vu = ch->vu ? ch->vu : (ch->key_on ? (ch->vol ? ch->vol : 180) : 0);
		if (target_vu >= prev_vu)
			ch->vu = target_vu;
		else {
			int dec = prev_vu - 14; /* smooth ~0.3s release at 60 Hz */
			ch->vu = (uint8_t)(dec > (int)target_vu ? dec : (int)target_vu);
		}
		p->ch_peak[i] = ch->vu;
		if (ch->chip_idx < (uint8_t)snap.chip_count) {
			gc_chip_status *cp = &snap.chips[ch->chip_idx];
			if (ch->key_on && !ch->muted)
				cp->active = 1;
			if (ch->vu > cp->level)
				cp->level = ch->vu;
		}
	}
	for (c = 0; c < snap.chip_count; ++c) {
		int prev_c = p->chip_peak[c];
		uint8_t cur_c = snap.chips[c].level;
		if (cur_c < prev_c) {
			int dec = prev_c - 12;
			cur_c = (uint8_t)(dec > (int)cur_c ? dec : (int)cur_c);
		}
		snap.chips[c].level = cur_c;
		p->chip_peak[c] = cur_c;
		if (cur_c > 12)
			snap.chips[c].active = 1;
	}

	snap.valid = 1;
	snap.format = p->format;
	snap.engine = p->engine;
	snap.track = p->track;
	snap.track_count = p->info.track_count;
	snap.pos_ms = pos_ms;
	snap.length_ms = p->length_ms;
	memcpy(snap.game, p->info.game, sizeof snap.game);
	if (p->track >= 0 && p->track < GC_MAX_TRACKS)
		memcpy(snap.track_title, p->info.tracks[p->track].title, sizeof snap.track_title);
	gc_player_format_chips(&p->info, snap.chips_str, sizeof snap.chips_str);
	p->vu_l = pk_l > p->vu_l ? pk_l : p->vu_l * 0.88f + pk_l * 0.12f;
	p->vu_r = pk_r > p->vu_r ? pk_r : p->vu_r * 0.88f + pk_r * 0.12f;
	snap.master_l = p->vu_l;
	snap.master_r = p->vu_r;

	if (record_hist) {
		/* Compute 60 Hz per-frame diff and coalesce 2 frames -> 30 rows/s
		   (33.3 ms/row) while NEVER dropping a note trigger or key-off! */
		if (p->row_sub == 0) {
			memset(&p->pending_row, 0, sizeof p->pending_row);
			p->pending_row.pos_ms = pos_ms;
			p->pending_row.ch_count = snap.ch_count;
			for (i = 0; i < snap.ch_count; ++i) {
				p->pending_row.cells[i].inst = -1;
				p->pending_row.cells[i].vol = 0xFF;
			}
		} else if (snap.ch_count > p->pending_row.ch_count) {
			for (i = p->pending_row.ch_count; i < snap.ch_count; ++i) {
				p->pending_row.cells[i].inst = -1;
				p->pending_row.cells[i].vol = 0xFF;
			}
			p->pending_row.ch_count = snap.ch_count;
		}
		for (i = 0; i < snap.ch_count; ++i) {
			const gc_ch_status *cur = &snap.ch[i];
			const gc_ch_status *prv = (i < p->prev_ch_count) ? &p->prev_ch[i] : NULL;
			gc_tracker_cell *dst = &p->pending_row.cells[i];
			gc_tracker_cell cell;
			int was_on = prv ? prv->key_on : 0;
			uint8_t kflags = 0;
			if (cur->muted) kflags |= GC_CELL_MUTED;
			if (cur->kind == GC_CH_KIND_NOISE) kflags |= GC_CELL_NOISE;
			if (cur->kind == GC_CH_KIND_PCM) kflags |= GC_CELL_PCM;
			cell.note = 0;
			cell.inst = -1;
			cell.vol = 0xFF;
			cell.flags = kflags;
			if (cur->key_on && !cur->muted) {
				int is_new = 0;
				cell.flags |= GC_CELL_KEYON;
				if (!was_on) {
					is_new = 1;
				} else if (cur->kind == GC_CH_KIND_TONE) {
					if (cur->note > 0 && prv && cur->note != prv->note)
						is_new = 1;
				} else {
					if (prv && ((cur->inst >= 0 && cur->inst != prv->inst) ||
					            (int)cur->vol > (int)prv->vol + 28))
						is_new = 1;
				}
				if (is_new) {
					cell.note = (cur->note > 0) ? cur->note : -2;
					cell.inst = cur->inst;
					cell.vol = cur->vol_raw;
					cell.flags |= GC_CELL_TRIGGER;
				} else {
					if (prv && cur->inst >= 0 && cur->inst != prv->inst)
						cell.inst = cur->inst;
					if (prv && cur->vol_raw != 0xFF && cur->vol_raw != prv->vol_raw)
						cell.vol = cur->vol_raw;
				}
			} else if (was_on) {
				cell.note = -1; /* === key-off */
			}
			/* Merge into pending_row: new trigger always wins; else preserve
			   an earlier trigger from sub-frame 0! */
			if (p->row_sub == 0 || (cell.flags & GC_CELL_TRIGGER)) {
				*dst = cell;
			} else if (!(dst->flags & GC_CELL_TRIGGER)) {
				if (cell.note == -1)
					dst->note = -1;
				if (cell.inst >= 0)
					dst->inst = cell.inst;
				if (cell.vol != 0xFF)
					dst->vol = cell.vol;
				dst->flags = (uint8_t)((dst->flags & GC_CELL_TRIGGER) | cell.flags);
			}
			p->prev_ch[i] = *cur;
		}
		p->prev_ch_count = snap.ch_count;
		p->row_sub++;
		if (p->row_sub >= 2) {
			p->pending_row.row_idx = p->row_seq++;
			emit_out = p->pending_row;
			do_emit_row = 1;
			p->row_sub = 0;
		}
	}

	live_lock(p);
	snap.seq = p->live.seq + 1;
	p->live = snap;
	if (record_hist && p->hist) {
		gc_live_frame *hf = &p->hist[p->hist_head];
		hf->pos_ms = pos_ms;
		hf->chip_count = snap.chip_count;
		memcpy(hf->chips, snap.chips, sizeof hf->chips);
		hf->ch_count = snap.ch_count;
		memcpy(hf->ch, snap.ch, sizeof hf->ch);
		hf->master_l = snap.master_l;
		hf->master_r = snap.master_r;
		p->hist_head = (p->hist_head + 1) % GC_LIVE_HIST;
		if (p->hist_count < GC_LIVE_HIST)
			p->hist_count++;
	}
	if (do_emit_row) {
		p->rows[p->row_head] = emit_out;
		p->row_head = (p->row_head + 1) % GC_TRACKER_ROWS;
		if (p->row_count < GC_TRACKER_ROWS)
			p->row_count++;
	}
	live_unlock(p);
}

static const gc_eng_ops *ops_for(gc_engine e)
{
	switch (e) {
	case GC_ENG_NEZ: return gc_eng_nez();
	case GC_ENG_GME: return gc_eng_gme();
	case GC_ENG_NSFPLAY: return gc_eng_nsfplay();
	case GC_ENG_FATSO: return gc_eng_fatso();
	case GC_ENG_GSF: return gc_eng_gsf();
	case GC_ENG_USF: return gc_eng_usf();
	case GC_ENG_HA: return gc_eng_ha();
	case GC_ENG_2SF: return gc_eng_2sf();
	default: return NULL;
	}
}

/* Default try-order. First is the preferred engine for that format. */
static void fallback_list(gc_format fmt, gc_engine forced, gc_engine *out, int *n)
{
	int i = 0;
	if (forced != GC_ENG_AUTO) {
		out[i++] = forced;
		/* still allow soft fallback if forced fails at open */
	}
	switch (fmt) {
	case GC_FMT_GBS:
	case GC_FMT_GBR:
		out[i++] = GC_ENG_NEZ;
		out[i++] = GC_ENG_GME;
		break;
	case GC_FMT_KSS:
		/* Official GME KSS is AY/SCC/SMS PSG only — no OPLL/YM2413/Y8950.
		   Never default and never auto-fallback: FM KSS is empty/wrong on GME. */
		out[i++] = GC_ENG_NEZ;
		break;
	case GC_FMT_AY:
	case GC_FMT_HES:
	case GC_FMT_CPC:
	case GC_FMT_SGC:
	case GC_FMT_NSD:
		out[i++] = GC_ENG_NEZ;
		out[i++] = GC_ENG_GME;
		break;
	case GC_FMT_NSF:
	case GC_FMT_NSFE:
	case GC_FMT_NEZ:
	case GC_FMT_NSZ:
		out[i++] = GC_ENG_NSFPLAY;
		out[i++] = GC_ENG_FATSO;
		out[i++] = GC_ENG_GME;
		out[i++] = GC_ENG_NEZ;
		break;
	case GC_FMT_SPC:
	case GC_FMT_VGM:
	case GC_FMT_VGZ:
	case GC_FMT_GYM:
	case GC_FMT_RSN:
		out[i++] = GC_ENG_GME;
		break;
	case GC_FMT_GSF:
	case GC_FMT_MINIGSF:
		/* kode54 VIOGSF library first — not a wrap of 2004 in_gsf.dll.
		   Highly Advanced 0.11 C core is the optional in_gsf-compat fallback. */
		out[i++] = GC_ENG_GSF;
		out[i++] = GC_ENG_HA;
		break;
	case GC_FMT_USF:
	case GC_FMT_MINIUSF:
		out[i++] = GC_ENG_USF;
		break;
	case GC_FMT_2SF:
	case GC_FMT_MINI2SF:
		out[i++] = GC_ENG_2SF;
		break;
	default:
		out[i++] = GC_ENG_NEZ;
		out[i++] = GC_ENG_GME;
		out[i++] = GC_ENG_NSFPLAY;
		break;
	}
	*n = i;
}

static int dedup_engines(gc_engine *list, int n)
{
	int w = 0, r, k, dup;
	for (r = 0; r < n; ++r) {
		dup = 0;
		for (k = 0; k < w; ++k) {
			if (list[k] == list[r]) {
				dup = 1;
				break;
			}
		}
		if (!dup)
			list[w++] = list[r];
	}
	return w;
}

static int file_has_embedded_nsfe_times(const gc_player *p)
{
	int i;
	if (!p)
		return 0;
	/* Only treat the whole file as fully timed if EVERY track already has a tag.
	   Partial NSFe files (e.g. Akumajou Densetsu.nsfe with 3/28 timed tracks)
	   must still measure their remaining untagged tracks! */
	if (p->format == GC_FMT_NSFE ||
	    (p->info.length_src[0] && strcmp(p->info.length_src, "NSFe") == 0)) {
		for (i = 0; i < p->info.track_count && i < GC_MAX_TRACKS; ++i) {
			if (!p->track_tagged[i])
				return 0;
		}
		return 1;
	}
	return 0;
}

static int chip_needs_default_play(gc_format fmt)
{
	switch (fmt) {
	case GC_FMT_NSF:
	case GC_FMT_NSFE:
	case GC_FMT_NEZ:
	case GC_FMT_NSZ:
	case GC_FMT_GBS:
	case GC_FMT_GBR:
	case GC_FMT_KSS:
	case GC_FMT_AY:
	case GC_FMT_HES:
	case GC_FMT_CPC:
	case GC_FMT_SGC:
	case GC_FMT_NSD:
		return 1;
	default:
		return 0;
	}
}

static int default_chip_play_ms(const gc_config *cfg, const gc_track_info *tr)
{
	int fade = cfg ? cfg->fade_ms : GC_DEFAULT_FADE_MS;
	int loops = cfg && cfg->loop_count > 0 ? cfg->loop_count : 1;
	if (fade < 0)
		fade = 0;
	if (tr && tr->loop_ms > 0) {
		int ms = tr->loop_ms * loops + fade;
		if (ms > GC_CAP_MS)
			ms = GC_CAP_MS;
		if (ms < 1)
			ms = gc_config_untagged_fallback_ms(cfg);
		if (gc_is_dummy_length_ms(ms))
			ms += 1;
		return ms;
	}
	return gc_config_untagged_fallback_ms(cfg);
}

/* Accept only confident measured lengths:
   - one-loop / song (>= 15s), or
   - short SFX silence-end (< 15s, >= 250ms).
   Fragile phrase repeats (<15s) are discarded (keep 10-min default). */
static int length_is_confident(int ms)
{
	if (ms < GC_MEAS_SFX_MIN_MS)
		return 0;
	if (ms < GC_MEAS_SFX_MAX_MS)
		return 1;
	if (ms >= GC_MEAS_MIN_LOOP_MS)
		return 1;
	return 0;
}

static int measure_one_track(gc_player *p, const gc_config *cfg, int track0)
{
	int cap = gc_config_untagged_cap_ms(cfg);
	int fade = cfg ? cfg->fade_ms : GC_DEFAULT_FADE_MS;
	int ms = 0, pcm = 0;
	if (fade < 0)
		fade = 0;
	if (p->ops && p->ops->measure_ms)
		ms = p->ops->measure_ms(p->eng, track0, cap, fade);
	if (ms > 0 && !length_is_confident(ms))
		ms = 0;
	/* Cross-check short APU hits with PCM. A register match can lock onto
	   a phrase (Batman title was 25s; the song loop is ~37s). */
	if (ms <= 0 || ms < 45000)
		pcm = gc_measure_pcm_ms(p->ops, p->eng, track0, p->rate, cap, fade);
	if (pcm > 0 && !length_is_confident(pcm))
		pcm = 0;
	if (pcm > 0 && (ms <= 0 || pcm > ms + 2000))
		ms = pcm;
	if (ms <= 0)
		return 0;
	if (ms > GC_CAP_MS)
		ms = GC_CAP_MS;
	if (gc_is_dummy_length_ms(ms))
		ms += 1;
	return ms;
}

/* Tags / length cache / untagged-max only. Do not emulate here — a GBS
   PCM scan of the start track froze XMPlay on "Opening...". */
static void apply_chip_defaults(gc_player *p, const gc_config *cfg, const gc_len_rec *cache)
{
	int i, fade, did_cache = 0, used_fallback = 0;
	if (!p || !chip_needs_default_play(p->format))
		return;
	fade = cfg ? cfg->fade_ms : GC_DEFAULT_FADE_MS;
	if (fade < 0)
		fade = 0;
	p->measure_untagged = cfg && cfg->measure_untagged ? 1 : 0;
	p->defer_cap_ms = gc_config_untagged_cap_ms(cfg);
	p->defer_fade_ms = fade;
	p->untagged_fallback_ms = gc_config_untagged_fallback_ms(cfg);
	for (i = 0; i < p->info.track_count && i < GC_MAX_TRACKS; ++i) {
		int ms = p->info.tracks[i].duration_ms;
		p->track_pending_measure[i] = 0;
		if (gc_is_dummy_length_ms(ms))
			ms = 0;
		/* Absurd shorts (<250ms) are never trusted as chip TIME (parse junk). */
		if (ms > 0 && ms < GC_M3U_MIN_MS)
			ms = 0;
		if (ms > 0) {
			p->track_tagged[i] = 1;
			p->info.tracks[i].duration_ms = ms;
			continue;
		}
		p->track_tagged[i] = 0;
		if (cache && i < cache->track_count &&
		    length_is_confident(cache->duration_ms[i]) &&
		    !gc_is_dummy_length_ms(cache->duration_ms[i])) {
			p->info.tracks[i].duration_ms = cache->duration_ms[i];
			did_cache = 1;
			continue;
		}
		/* Do not block Open/GetFileInfo on heavy one-loop measure.
		   Advertise ~10 minutes now; measure during Process (NSFPlay) or
		   on first set_track (other engines). */
		p->info.tracks[i].duration_ms = default_chip_play_ms(cfg, &p->info.tracks[i]);
		used_fallback = 1;
		if (p->measure_untagged)
			p->track_pending_measure[i] = 1;
	}
	p->length_ms = p->info.tracks[p->track].duration_ms;
	if (p->length_ms > 0)
		p->cap_frames = (int)((int64_t)p->length_ms * p->rate / 1000);
	if (p->track_tagged[p->track]) {
		if (!p->info.length_src[0] || !strcmp(p->info.length_src, "unknown"))
			snprintf(p->info.length_src, sizeof p->info.length_src, "embedded/tag");
	} else if (did_cache) {
		snprintf(p->info.length_src, sizeof p->info.length_src, "measured");
	} else {
		snprintf(p->info.length_src, sizeof p->info.length_src, "untagged-max");
	}
	(void)used_fallback;
}

static void cache_store_lengths(gc_player *p)
{
	gc_len_rec rec;
	int i, any = 0;
	if (!p || !p->cache_path[0] || !p->cache_key[0])
		return;
	gc_len_rec_from_info(&rec, &p->info);
	/* Cache v3 stores only confident lengths; untagged default / pending -> 0. */
	for (i = 0; i < rec.track_count && i < GC_MAX_TRACKS; ++i) {
		int ms = rec.duration_ms[i];
		if (p->track_pending_measure[i] ||
		    (p->untagged_fallback_ms > 0 && ms == p->untagged_fallback_ms) ||
		    !length_is_confident(ms)) {
			rec.duration_ms[i] = 0;
		} else {
			any = 1;
		}
	}
	if (!any)
		return;
	snprintf(rec.src, sizeof rec.src, "measured");
	gc_len_cache_put(p->cache_path, p->cache_key, p->cache_size, p->cache_mtime, &rec);
}

/* Commit a confident measure to info + length cache.
   live_ok: apply to length_ms/cap_frames and notify XMPlay (SetLength).
   1.0.10/1.0.11: deferred measure always requests live_ok for confident lengths
   (short SFX silence-end <15s AND one-loop >=15s). Safety: do not
   shrink below played_ms-slack unless SFX silence-end is near the playhead. */
static void apply_measured_length(gc_player *p, int track0, int ms, int live_ok)
{
	int played_ms, slack;
	if (!p || track0 < 0 || track0 >= GC_MAX_TRACKS || ms <= 0)
		return;
	if (ms > GC_CAP_MS)
		ms = GC_CAP_MS;
	if (gc_is_dummy_length_ms(ms))
		ms += 1;
	if (p->track_tagged[track0]) {
		p->track_pending_measure[track0] = 0;
		return;
	}
	if (!length_is_confident(ms)) {
		/* Fragile / mid-range phrase — keep 10-min default, stop retrying. */
		p->track_pending_measure[track0] = 0;
		return;
	}
	/* Always store confident length in info + cache (Shift+Left / reopen). */
	p->info.tracks[track0].duration_ms = ms;
	p->track_pending_measure[track0] = 0;
	cache_store_lengths(p);
	if (!live_ok || track0 != p->track)
		return;
	/* Never live-apply absurd crumbs (<250ms) — confident filter already. */
	played_ms = 0;
	if (p->rate > 0)
		played_ms = (int)((int64_t)p->frames_played * 1000 / p->rate);
	slack = 750;
	if (ms + slack < played_ms) {
		/* Measured end is behind the playhead — would EOF immediately.
		   Allow only short SFX silence-end finishing at/near the playhead. */
		if (!(ms < GC_MEAS_SFX_MAX_MS && played_ms - ms <= 2500))
			return; /* cache-only; keep current placeholder TIME/cap */
	}
	p->length_ms = ms;
	p->cap_frames = (int)((int64_t)ms * p->rate / 1000);
	/* SFX near playhead: never set cap behind frames already delivered. */
	if (p->cap_frames < p->frames_played)
		p->cap_frames = p->frames_played;
	snprintf(p->info.length_src, sizeof p->info.length_src, "measured");
	/* Mark dirty so Process calls SetLength on this same poll cycle. */
	p->length_dirty = 1;
	p->length_dirty_ms = ms;
}

static void defer_measure_cancel_now(gc_player *p)
{
	if (!p)
		return;
	if (p->defer_active && p->ops && p->ops->defer_measure_cancel)
		p->ops->defer_measure_cancel(p->eng);
	p->defer_active = 0;
	p->defer_track = -1;
}

static void defer_measure_start_track(gc_player *p, int track0)
{
	if (!p || !p->ops || track0 < 0 || track0 >= GC_MAX_TRACKS)
		return;
	/* Always cancel any previous track's in-flight measurement first — even
	   when track0 is already cached or tagged, otherwise the old track's
	   result would later overwrite track0's length and poison the cache! */
	defer_measure_cancel_now(p);
	if (!p->track_pending_measure[track0] || !p->measure_untagged)
		return;
	if (p->ops->defer_measure_start &&
	    p->ops->defer_measure_start(p->eng, track0, p->defer_cap_ms, p->defer_fade_ms)) {
		p->defer_active = 1;
		p->defer_track = track0;
		return;
	}
	/* Engines without side-measure: one-track sync measure on first select. */
	if (p->ops->measure_ms) {
		gc_config tmp;
		int ms, saved = p->track;
		gc_config_defaults(&tmp);
		tmp.measure_untagged = 1;
		tmp.untagged_max_sec = p->defer_cap_ms / 1000;
		if (tmp.untagged_max_sec < 10)
			tmp.untagged_max_sec = 10;
		tmp.fade_ms = p->defer_fade_ms;
		ms = measure_one_track(p, &tmp, track0);
		if (p->ops->set_track)
			p->ops->set_track(p->eng, saved);
		p->track = saved;
		if (ms > 0)
			apply_measured_length(p, track0, ms, 1);
		else
			p->track_pending_measure[track0] = 0;
	}
}

static void defer_measure_poll(gc_player *p)
{
	int r, trk;
	if (!p || !p->defer_active || !p->ops || !p->ops->defer_measure_poll)
		return;
	if (p->defer_track < 0 || p->defer_track >= GC_MAX_TRACKS ||
	    p->defer_track != p->track || !p->track_pending_measure[p->defer_track]) {
		defer_measure_cancel_now(p);
		return;
	}
	trk = p->defer_track;
	r = p->ops->defer_measure_poll(p->eng);
	if (r == 0)
		return;
	p->defer_active = 0;
	p->defer_track = -1;
	if (r > 0) {
		/* 1.0.10/1.0.11: always attempt live update for confident SFX + loops.
		   apply_measured_length enforces playhead safety / >=15s loop rule. */
		apply_measured_length(p, trk, r, 1);
	} else {
		/* Detector gave up — keep 10-min. Clear pending so we do not spin. */
		p->track_pending_measure[trk] = 0;
	}
}

/* NSFe export: measure every untagged track now (the user asked for it,
   so this ignores measure_untagged). Confident results go to info + cache
   through apply_measured_length; the rest keep the 10-min default. */
int gc_player_measure_untagged_tracks(gc_player *p, int (*should_cancel)(void))
{
	gc_config tmp;
	int i, saved, n = 0;
	if (!p || file_has_embedded_nsfe_times(p))
		return 0;
	if (!chip_needs_default_play(p->format) || !p->ops)
		return 0;
	defer_measure_cancel_now(p);
	gc_config_defaults(&tmp);
	tmp.measure_untagged = 1;
	tmp.untagged_max_sec = p->defer_cap_ms / 1000;
	if (tmp.untagged_max_sec < 10)
		tmp.untagged_max_sec = 10;
	tmp.fade_ms = p->defer_fade_ms;
	saved = p->track;
	for (i = 0; i < p->info.track_count && i < GC_MAX_TRACKS; ++i) {
		int ms;
		if (should_cancel && should_cancel())
			break;
		if (p->track_tagged[i])
			continue;
		if (!p->track_pending_measure[i] &&
		    p->info.tracks[i].duration_ms != p->untagged_fallback_ms)
			continue; /* confident cache hit */
		ms = measure_one_track(p, &tmp, i);
		if (ms > 0 && length_is_confident(ms)) {
			apply_measured_length(p, i, ms, 0);
			n++;
		}
		p->track_pending_measure[i] = 0;
	}
	if (p->ops->set_track)
		p->ops->set_track(p->eng, saved);
	p->track = saved;
	return n;
}

static void reset_silence_state(gc_player *p)
{
	if (!p)
		return;
	p->heard_audio = 0;
	p->silent_frames = 0;
}

/* M3U play TIME: trust tagged lengths from 250ms up (SFX fanfares ~2–6s,
   music ≥15s). Only reject absurd <250ms junk / failed parse crumbs.
   Titles always merge regardless. */
static int m3u_duration_ok(gc_format fmt, int ms)
{
	if (ms < GC_M3U_MIN_MS)
		return 0;
	(void)fmt;
	return 1;
}

static void merge_m3u(gc_info *info, const gc_info *m3u)
{
	int i, n;
	if (!info || !m3u || m3u->track_count < 1)
		return;
	n = m3u->track_count;
	if (n > GC_MAX_TRACKS)
		n = GC_MAX_TRACKS;
	if (n > info->track_count)
		info->track_count = n;
	for (i = 0; i < n; ++i) {
		if (m3u->tracks[i].title[0])
			memcpy(info->tracks[i].title, m3u->tracks[i].title,
			       sizeof info->tracks[i].title);
		if (m3u->tracks[i].duration_ms > 0 &&
		    m3u_duration_ok(info->format, m3u->tracks[i].duration_ms))
			info->tracks[i].duration_ms = m3u->tracks[i].duration_ms;
		if (m3u->tracks[i].loop_ms > 0)
			info->tracks[i].loop_ms = m3u->tracks[i].loop_ms;
		if (m3u->tracks[i].fade_set || m3u->tracks[i].fade_ms > 0) {
			info->tracks[i].fade_ms = m3u->tracks[i].fade_ms;
			info->tracks[i].fade_set = 1;
		}
	}
}

static int track_fade_ms(const gc_player *p, int track0)
{
	if (!p)
		return GC_DEFAULT_FADE_MS;
	if (track0 >= 0 && track0 < GC_MAX_TRACKS) {
		if (p->info.length_src[0] && !strcmp(p->info.length_src, "PSF tag"))
			return p->info.tracks[track0].fade_ms;
		if (p->info.tracks[track0].fade_set)
			return p->info.tracks[track0].fade_ms;
		if (p->info.tracks[track0].fade_ms > 0)
			return p->info.tracks[track0].fade_ms;
	}
	return p->default_fade_ms;
}

static int try_open(gc_player *p, const unsigned char *data, size_t len,
                    gc_format fmt, const gc_config *cfg)
{
	gc_engine list[8];
	int n, i;
	gc_engine forced = gc_config_engine_for(cfg, fmt);
	fallback_list(fmt, forced, list, &n);
	n = dedup_engines(list, n);
	for (i = 0; i < n; ++i) {
		const gc_eng_ops *ops = ops_for(list[i]);
		gc_eng_state *st;
		if (!ops || !ops->can_open(fmt))
			continue;
		st = ops->open(data, len, cfg ? cfg->rate : GC_DEFAULT_RATE, cfg);
		if (!st)
			continue;
		p->ops = ops;
		p->eng = st;
		p->engine = ops->kind;
		p->format = fmt;
		p->rate = cfg ? cfg->rate : GC_DEFAULT_RATE;
		if (p->rate < 8000)
			p->rate = GC_DEFAULT_RATE;
		if (ops->info)
			ops->info(st, &p->info);
		p->info.format = fmt;
		if (p->info.track_count < 1)
			p->info.track_count = 1;
		p->track = p->info.start_track;
		if (p->track < 0 || p->track >= p->info.track_count)
			p->track = 0;
		if (ops->set_track)
			ops->set_track(st, p->track);
		p->length_ms = p->info.tracks[p->track].duration_ms;
		if (gc_is_dummy_length_ms(p->length_ms))
			p->length_ms = 0;
		if (p->length_ms <= 0 && ops->length_ms)
			p->length_ms = ops->length_ms(st, p->track);
		if (gc_is_dummy_length_ms(p->length_ms))
			p->length_ms = 0;
		p->default_fade_ms = cfg ? cfg->fade_ms : GC_DEFAULT_FADE_MS;
		if (p->default_fade_ms < 0)
			p->default_fade_ms = 0;
		p->fade_ms = track_fade_ms(p, p->track);
		p->silence_ms = cfg ? cfg->fatso_silence_ms : 1200;
		p->protect_tagged = cfg ? cfg->fatso_no_silence_if_time : 1;
		reset_silence_state(p);
		if (p->length_ms <= 0)
			p->cap_frames = (int)((int64_t)GC_CAP_MS * p->rate / 1000);
		else
			p->cap_frames = (int)((int64_t)p->length_ms * p->rate / 1000);
		gc_volume_init(&p->vol, cfg, fmt, p->engine, p->rate);
		if (cfg)
			gc_player_apply_mute(p, cfg);
		return 1;
	}
	return 0;
}

/* Optional sibling <file>.nsf.dmc2 companion for Mapper 666 NSFs without an
   embedded NSF2 m666 chunk. Played in lockstep alongside the main NSF. */
static void try_open_dmc2_companion(gc_player *p, const gc_vfs *vfs,
                                    const char *music_name, const gc_config *cfg)
{
	char side_name[GC_MAX_PATH + 8];
	const gc_vfs_file *vf = NULL;
	unsigned char *disk_buf = NULL;
	size_t disk_len = 0;
	const unsigned char *buf = NULL;
	size_t len = 0;
	const gc_eng_ops *ops;
	gc_config sub_cfg;
	gc_eng_state *st;
	if (!p || !music_name || !music_name[0])
		return;
	snprintf(side_name, sizeof side_name, "%s.dmc2", music_name);
	if (vfs)
		vf = gc_vfs_find(vfs, side_name);
	if (vf && vf->data && vf->len >= 128) {
		buf = vf->data;
		len = vf->len;
	} else if (vfs && gc_vfs_load_dir_file(vfs, side_name, &disk_buf, &disk_len)) {
		buf = disk_buf;
		len = disk_len;
	} else {
		FILE *f = fopen(side_name, "rb");
		if (f) {
			if (fseek(f, 0, SEEK_END) == 0) {
				long sz = ftell(f);
				if (sz >= 128 && (size_t)sz <= GC_MAX_MODULE) {
					rewind(f);
					disk_buf = (unsigned char *)malloc((size_t)sz);
					if (disk_buf && fread(disk_buf, 1, (size_t)sz, f) == (size_t)sz) {
						buf = disk_buf;
						len = (size_t)sz;
					} else {
						free(disk_buf);
						disk_buf = NULL;
					}
				}
			}
			fclose(f);
		}
	}
	if (!buf || len < 128 || memcmp(buf, "NESM\x1a", 5) != 0) {
		free(disk_buf);
		return;
	}
	sub_cfg = *cfg;
	sub_cfg.measure_untagged = 0;
	sub_cfg.auto_normalize = 0;
	ops = (p->ops && p->ops->can_open && p->ops->can_open(GC_FMT_NSF))
	          ? p->ops : gc_eng_nsfplay();
	st = (ops && ops->open) ? ops->open(buf, len, p->rate, &sub_cfg) : NULL;
	if (!st && ops != gc_eng_nsfplay()) {
		ops = gc_eng_nsfplay();
		st = (ops && ops->open) ? ops->open(buf, len, p->rate, &sub_cfg) : NULL;
	}
	if (st) {
		if (ops->set_track)
			ops->set_track(st, 0);
		p->dmc2_ops = ops;
		p->dmc2_eng = st;
	}
	free(disk_buf);
}

gc_player *gc_player_open(const unsigned char *data, size_t len,
                          const char *filename, const char *m3u_text, size_t m3u_len,
                          const gc_config *cfg)
{
	gc_player *p;
	gc_format fmt;
	unsigned char *unpacked = NULL;
	size_t unpacked_len = 0;
	const unsigned char *use = data;
	size_t use_len = len;
	gc_blob zip_music, zip_m3u;
	gc_info m3u_info;
	int have_m3u = 0;
	gc_vfs vfs;
	gc_config local;
	const char *music_name = filename;

	if (!data || len < 4)
		return NULL;
	fmt = gc_probe(data, len, filename);
	if (gc_is_sap(data, len, filename))
		return NULL;

	memset(&zip_music, 0, sizeof zip_music);
	memset(&zip_m3u, 0, sizeof zip_m3u);
	memset(&m3u_info, 0, sizeof m3u_info);
	gc_vfs_init(&vfs);
	if (cfg)
		local = *cfg;
	else
		gc_config_defaults(&local);
	gc_vfs_set_dir_from_path(&vfs, filename);
	if (vfs.dir[0])
		memcpy(local.vfs_dir, vfs.dir, sizeof local.vfs_dir);
	local.vfs = &vfs;

	if (fmt == GC_FMT_GZIP || fmt == GC_FMT_VGZ) {
		if (!gc_inflate_gzip(data, len, &unpacked, &unpacked_len)) {
			gc_vfs_free(&vfs);
			return NULL;
		}
		use = unpacked;
		use_len = unpacked_len;
		fmt = gc_probe(use, use_len, filename);
		if (fmt == GC_FMT_UNKNOWN && filename)
			fmt = GC_FMT_VGM;
	} else if (fmt == GC_FMT_ZIP || fmt == GC_FMT_SEVENZ ||
	           fmt == GC_FMT_NSZ || fmt == GC_FMT_NEZ) {
		if (gc_archive_extract_all(data, len, &vfs) &&
		    gc_vfs_pick_music(&vfs, &zip_music, &zip_m3u)) {
			use = zip_music.data;
			use_len = zip_music.len;
			fmt = gc_probe(use, use_len, zip_music.name);
			music_name = zip_music.name;
			if (zip_m3u.data && zip_m3u.len) {
				have_m3u = gc_m3u_parse((const char *)zip_m3u.data, zip_m3u.len,
				                        zip_music.name, &m3u_info);
			}
		} else if (fmt == GC_FMT_ZIP || fmt == GC_FMT_SEVENZ) {
			free(unpacked);
			gc_vfs_free(&vfs);
			return NULL;
		}
	}

	if (m3u_text && m3u_len && !have_m3u) {
		have_m3u = gc_m3u_parse(m3u_text, m3u_len, filename, &m3u_info);
		/* Sidecar next to a renamed NSF: playlist paths may use the original
		   rip name. If nothing matched, apply all entries (single-file M3U). */
		if (!have_m3u)
			have_m3u = gc_m3u_parse(m3u_text, m3u_len, NULL, &m3u_info);
	}

	if (!gc_format_claimed(fmt) || fmt == GC_FMT_ZIP || fmt == GC_FMT_SEVENZ) {
		free(unpacked);
		free(zip_music.data);
		free(zip_m3u.data);
		gc_vfs_free(&vfs);
		return NULL;
	}

	if (music_name && music_name[0]) {
		size_t n = strlen(music_name);
		if (n >= sizeof local.vfs_uri)
			n = sizeof local.vfs_uri - 1;
		memcpy(local.vfs_uri, music_name, n);
		local.vfs_uri[n] = '\0';
	} else if (fmt == GC_FMT_GSF || fmt == GC_FMT_MINIGSF) {
		memcpy(local.vfs_uri, "tune.minigsf", 13);
	} else if (fmt == GC_FMT_USF || fmt == GC_FMT_MINIUSF) {
		memcpy(local.vfs_uri, "tune.miniusf", 13);
	} else if (fmt == GC_FMT_2SF || fmt == GC_FMT_MINI2SF) {
		memcpy(local.vfs_uri, "tune.mini2sf", 13);
	}
	if (!gc_vfs_find(&vfs, local.vfs_uri[0] ? local.vfs_uri : "tune.bin")) {
		unsigned char *copy = (unsigned char *)malloc(use_len);
		if (copy) {
			memcpy(copy, use, use_len);
			if (!gc_vfs_add(&vfs, local.vfs_uri[0] ? local.vfs_uri : "tune.bin",
			                copy, use_len))
				free(copy);
		}
	}

	p = (gc_player *)calloc(1, sizeof *p);
	if (!p) {
		free(unpacked);
		free(zip_music.data);
		free(zip_m3u.data);
		gc_vfs_free(&vfs);
		return NULL;
	}
	p->defer_track = -1;
#ifdef _WIN32
	InitializeCriticalSection(&p->live_cs);
	p->live_cs_ok = 1;
#endif
	if (!try_open(p, use, use_len, fmt, &local)) {
#ifdef _WIN32
		if (p->live_cs_ok)
			DeleteCriticalSection(&p->live_cs);
#endif
		free(p);
		free(unpacked);
		free(zip_music.data);
		free(zip_m3u.data);
		gc_vfs_free(&vfs);
		return NULL;
	}
	p->m666 = fmt == GC_FMT_NSF ? m666_open(use, use_len, p->rate) : NULL;
	if (fmt == GC_FMT_NSF && !p->m666 &&
	    !(p->ops == gc_eng_nsfplay() && gc_nsfplay_has_packed_m666(p->eng)))
		try_open_dmc2_companion(p, &vfs, music_name && music_name[0] ? music_name : filename, &local);
	if (fmt == GC_FMT_NSF && p->info.track_count == 1 &&
	    p->info.tracks[0].duration_ms <= 0) {
		int m6_ms = 0;
		int loops = local.loop_count > 0 ? local.loop_count : GC_DEFAULT_LOOPS;
		int fade = local.fade_ms >= 0 ? local.fade_ms : GC_DEFAULT_FADE_MS;
		if (p->m666)
			m6_ms = m666_length_ms(p->m666, loops, fade);
		else if (p->ops == gc_eng_nsfplay() && gc_nsfplay_has_packed_m666(p->eng))
			m6_ms = gc_nsfplay_packed_m666_length_ms(p->eng, loops, fade);
		if (m6_ms >= GC_M3U_MIN_MS) {
			if (m6_ms > GC_CAP_MS)
				m6_ms = GC_CAP_MS;
			if (gc_is_dummy_length_ms(m6_ms))
				m6_ms += 1;
			p->info.tracks[0].duration_ms = m6_ms;
			if (!p->info.length_src[0] || !strcmp(p->info.length_src, "unknown"))
				snprintf(p->info.length_src, sizeof p->info.length_src, "M666");
		}
	}
	if (have_m3u) {
		if (!local.use_tag_length) {
			int i;
			for (i = 0; i < GC_MAX_TRACKS; ++i)
				m3u_info.tracks[i].duration_ms = 0;
		}
		merge_m3u(&p->info, &m3u_info);
		gc_info_apply_loops(&p->info, local.loop_count);
		p->fade_ms = track_fade_ms(p, p->track);
	}
	if (have_m3u && local.use_tag_length && p->info.tracks[p->track].duration_ms > 0) {
		p->length_ms = p->info.tracks[p->track].duration_ms;
		p->cap_frames = (int)((int64_t)p->length_ms * p->rate / 1000);
		snprintf(p->info.length_src, sizeof p->info.length_src, "M3U");
	}
	{
		gc_len_rec cached;
		int have_cache = 0;
		const char *key = filename && filename[0] ? filename : music_name;
		uint64_t sz = gc_file_size(filename);
		int64_t mt = gc_file_mtime(filename);
		if (sz == 0)
			sz = (uint64_t)len;
		if (local.len_cache_path[0] && key && key[0]) {
			size_t kn = strlen(key);
			if (kn >= sizeof p->cache_key)
				kn = sizeof p->cache_key - 1;
			memcpy(p->cache_key, key, kn);
			p->cache_key[kn] = '\0';
			memcpy(p->cache_path, local.len_cache_path, sizeof p->cache_path);
			p->cache_size = sz;
			p->cache_mtime = mt;
			have_cache = gc_len_cache_get(local.len_cache_path, key, sz, mt, &cached);
		}
		apply_chip_defaults(p, &local, have_cache ? &cached : NULL);
		/* Deferred measure starts on first Process/set_track — avoids a second
		   NSFPlay Load during GetFileInfo open/close (iconv abort on this host). */
	}
	if (p->length_ms > 0 && !p->info.length_src[0])
		snprintf(p->info.length_src, sizeof p->info.length_src, "embedded/tag");
	else if (p->length_ms <= 0 && !p->info.length_src[0])
		snprintf(p->info.length_src, sizeof p->info.length_src, "unknown");
	{
		char chbuf[160];
		gc_player_format_chips(&p->info, chbuf, sizeof chbuf);
		if (p->m666 || (p->ops == gc_eng_nsfplay() && gc_nsfplay_has_packed_m666(p->eng))) {
			if (!strstr(chbuf, "M666")) {
				size_t cl = strlen(chbuf);
				snprintf(chbuf + cl, sizeof chbuf - cl, "%sMapper 666", cl ? " + " : "");
			}
		}
		if (p->dmc2_eng && !strstr(chbuf, "DMC2")) {
			size_t cl = strlen(chbuf);
			snprintf(chbuf + cl, sizeof chbuf - cl, "%sDMC2", cl ? " + " : "");
		}
		snprintf(p->info.chips, sizeof p->info.chips, "%s", chbuf);
	}
	p->hist = (gc_live_frame *)calloc(GC_LIVE_HIST, sizeof *p->hist);
	live_capture_at(p, 0, 0.0f, 0.0f, 0);
	free(unpacked);
	free(zip_music.data);
	free(zip_m3u.data);
	gc_vfs_free(&vfs);
	return p;
}

void gc_player_close(gc_player *p)
{
	if (!p)
		return;
	free(p->hist);
	p->hist = NULL;
	m666_free(p->m666);
	if (p->dmc2_ops && p->dmc2_ops->close && p->dmc2_eng)
		p->dmc2_ops->close(p->dmc2_eng);
	if (p->ops && p->ops->close)
		p->ops->close(p->eng);
#ifdef _WIN32
	if (p->live_cs_ok)
		DeleteCriticalSection(&p->live_cs);
#endif
	free(p);
}

int gc_player_info(gc_player *p, gc_info *out)
{
	if (!p || !out)
		return 0;
	*out = p->info;
	return 1;
}

int gc_player_set_track(gc_player *p, int track0)
{
	if (!p || !p->ops || !p->ops->set_track)
		return -1;
	if (track0 < 0 || track0 >= p->info.track_count)
		return -1;
	if (p->ops->set_track(p->eng, track0) != 0)
		return -1;
	p->track = track0;
	defer_measure_cancel_now(p);
	p->length_dirty = 0;
	p->length_dirty_ms = 0;
	m666_seek(p->m666,0);
	if (p->dmc2_ops && p->dmc2_ops->set_track && p->dmc2_eng)
		p->dmc2_ops->set_track(p->dmc2_eng, 0);
	p->frames_played = 0;
	reset_silence_state(p);
	live_reset_tracker(p);
	p->fade_ms = track_fade_ms(p, track0);
	p->length_ms = p->info.tracks[track0].duration_ms;
	if (gc_is_dummy_length_ms(p->length_ms))
		p->length_ms = 0;
	if (p->length_ms <= 0 && p->ops->length_ms) {
		int ms = p->ops->length_ms(p->eng, track0);
		if (!gc_is_dummy_length_ms(ms))
			p->length_ms = ms;
	}
	if (p->length_ms <= 0 && chip_needs_default_play(p->format)) {
		int fade = p->fade_ms > 0 ? p->fade_ms : 0;
		if (p->info.tracks[track0].loop_ms > 0)
			p->length_ms = p->info.tracks[track0].loop_ms + fade;
		else if (p->untagged_fallback_ms > 0)
			p->length_ms = p->untagged_fallback_ms;
		else
			p->length_ms = GC_DEFAULT_PLAY_MS + fade;
	}
	if (p->length_ms > 0) {
		p->info.tracks[track0].duration_ms = p->length_ms;
		p->cap_frames = (int)((int64_t)p->length_ms * p->rate / 1000);
	} else
		p->cap_frames = (int)((int64_t)GC_CAP_MS * p->rate / 1000);
	defer_measure_start_track(p, track0);
	return 0;
}

int gc_player_current_track(const gc_player *p)
{
	return p ? p->track : 0;
}

int gc_player_track_count(const gc_player *p)
{
	return p ? p->info.track_count : 0;
}

int gc_player_length_ms(gc_player *p)
{
	if (!p)
		return 0;
	return p->length_ms;
}

int gc_player_process(gc_player *p, float *stereo, int frames)
{
	int left, tick_step, got_total = 0;
	if (!p || !p->ops || !p->ops->render || !stereo || frames <= 0)
		return 0;
	if (p->track < GC_MAX_TRACKS && p->track_pending_measure[p->track] &&
	    !p->defer_active)
		defer_measure_start_track(p, p->track);
	defer_measure_poll(p);
	if (p->cap_frames > 0) {
		left = p->cap_frames - p->frames_played;
		if (left <= 0)
			return 0;
		if (frames > left)
			frames = left;
	}
	/* Slice rendering into exact 60 Hz (~16.67 ms) frames so large host audio
	   callbacks (e.g. 4096-frame / 93ms chunks in XMPlay) never skip notes or
	   quantize tracker/VU timestamps unevenly. Audio output is bit-identical. */
	tick_step = p->rate > 0 ? p->rate / 60 : 800;
	if (tick_step < 128)
		tick_step = 128;

	while (got_total < frames) {
		int need = tick_step - p->live_acc_frames;
		int slice, got;
		float *dst = stereo + (size_t)got_total * 2u;
		if (need <= 0)
			need = tick_step;
		slice = frames - got_total;
		if (slice > need)
			slice = need;

		got = p->ops->render(p->eng, dst, slice);
		/* Until cap_frames: never treat engine stop as EOF for untagged chip
		   placeholders (NSFPlay IsStopped / early FADE). Fill silence and
		   keep counting so the 10-min TIME survives. */
		if (got <= 0) {
			int placeholder = (p->untagged_fallback_ms > 0 &&
			                   p->length_ms == p->untagged_fallback_ms) ||
			                  (p->track < GC_MAX_TRACKS &&
			                   p->track_pending_measure[p->track]) ||
			                  (p->format == GC_FMT_NSF || p->format == GC_FMT_NSFE ||
			                   p->format == GC_FMT_NEZ || p->format == GC_FMT_NSZ);
			if (placeholder && p->cap_frames > 0 &&
			    p->frames_played < p->cap_frames) {
				memset(dst, 0, (size_t)slice * 2u * sizeof(float));
				got = slice;
			} else {
				break;
			}
		}
		m666_mix(p->m666, dst, got);
		if (p->dmc2_ops && p->dmc2_ops->render && p->dmc2_eng && got > 0) {
			float tmp[1024];
			int done = 0;
			while (done < got) {
				int chunk = got - done;
				int n, i;
				if (chunk > 512)
					chunk = 512;
				n = p->dmc2_ops->render(p->dmc2_eng, tmp, chunk);
				for (i = 0; i < n * 2; ++i)
					dst[done * 2 + i] += tmp[i];
				done += chunk;
			}
		}
		/* Live silence-cut: OFF for NSF family (always — deferred lengths), and
		   OFF for any untagged chip placeholder / pending measure. Deferred
		   measure owns SFX silence-ends (live SetLength in 1.0.10). Never EOF early. */
		{
			int allow_sil = 0;
			if (p->silence_ms > 0) {
				switch (p->format) {
				case GC_FMT_NSF:
				case GC_FMT_NSFE:
				case GC_FMT_NEZ:
				case GC_FMT_NSZ:
					allow_sil = 0;
					break;
				default:
					allow_sil = 1;
					if (p->untagged_fallback_ms > 0 &&
					    p->length_ms == p->untagged_fallback_ms)
						allow_sil = 0;
					if (p->track < GC_MAX_TRACKS &&
					    p->track_pending_measure[p->track])
						allow_sil = 0;
					if (p->protect_tagged && p->track < GC_MAX_TRACKS &&
					    p->track_tagged[p->track])
						allow_sil = 0;
					break;
				}
			}
			if (allow_sil) {
				int i, keep = got;
				float thr = 1.5e-3f;
				for (i = 0; i < got; ++i) {
					float aL = dst[i * 2];
					float aR = dst[i * 2 + 1];
					if (aL < 0) aL = -aL;
					if (aR < 0) aR = -aR;
					if (aL > thr || aR > thr) {
						p->heard_audio = 1;
						p->silent_frames = 0;
					} else if (p->heard_audio) {
						p->silent_frames++;
						if ((int)((int64_t)p->silent_frames * 1000 / p->rate) >=
						    p->silence_ms) {
							keep = i + 1;
							p->frames_played += keep;
							gc_volume_process(&p->vol, dst, keep);
							p->cap_frames = p->frames_played;
							return got_total + keep;
						}
					}
				}
			}
		}
		/* Short fade in the last fade_ms of a known length.
		   Safety clamp: never allow a bogus/oversized fade to span the whole song. */
		if (p->length_ms > 0 && p->fade_ms > 0) {
			int i;
			int efade = p->fade_ms;
			int played_ms = (int)((int64_t)p->frames_played * 1000 / p->rate);
			int fade_start;
			if (p->length_ms > 1500 && efade > p->length_ms / 2)
				efade = p->length_ms / 2;
			fade_start = p->length_ms - efade;
			for (i = 0; i < got; ++i) {
				int t = played_ms + (int)((int64_t)i * 1000 / p->rate);
				if (t > fade_start) {
					float a = (float)(p->length_ms - t) / (float)efade;
					if (a < 0.0f) a = 0.0f;
					if (a > 1.0f) a = 1.0f;
					dst[i * 2] *= a;
					dst[i * 2 + 1] *= a;
				}
			}
		}
		gc_volume_process(&p->vol, dst, got);
		{
			int i;
			for (i = 0; i < got; ++i) {
				float l = dst[i * 2];
				float r = dst[i * 2 + 1];
				if (l < 0) l = -l;
				if (r < 0) r = -r;
				if (l > p->tick_pk_l) p->tick_pk_l = l;
				if (r > p->tick_pk_r) p->tick_pk_r = r;
			}
		}
		p->frames_played += got;
		p->live_acc_frames += got;
		got_total += got;
		if (p->live_acc_frames >= tick_step) {
			int f_ms = p->rate > 0
			               ? (int)((int64_t)(p->frames_played - p->live_acc_frames) * 1000 / p->rate)
			               : 0;
			if (f_ms < 0)
				f_ms = 0;
			live_capture_at(p, f_ms, p->tick_pk_l, p->tick_pk_r, 1);
			p->live_acc_frames = 0;
			p->tick_pk_l = 0.0f;
			p->tick_pk_r = 0.0f;
		}
		if (got < slice)
			break;
	}
	return got_total;
}

int gc_player_seek_ms(gc_player *p, int ms)
{
	int r;
	if (!p || !p->ops || !p->ops->seek_ms)
		return -1;
	if (ms < 0)
		ms = 0;
	r = p->ops->seek_ms(p->eng, ms);
	if (r < 0)
		return -1;
	m666_seek(p->m666, ms);
	if (p->dmc2_ops && p->dmc2_ops->seek_ms && p->dmc2_eng)
		p->dmc2_ops->seek_ms(p->dmc2_eng, ms);
	p->frames_played = (int)((int64_t)ms * p->rate / 1000);
	reset_silence_state(p);
	live_reset_tracker(p);
	return r;
}

gc_format gc_player_format(const gc_player *p)
{
	return p ? p->format : GC_FMT_UNKNOWN;
}

gc_engine gc_player_engine(const gc_player *p)
{
	return p ? p->engine : GC_ENG_AUTO;
}

const char *gc_player_engine_name(const gc_player *p)
{
	if (p && p->ops)
		return p->ops->name;
	return "";
}

int gc_player_rate(const gc_player *p)
{
	return p ? p->rate : GC_DEFAULT_RATE;
}

int gc_player_voices(gc_player *p)
{
	if (p && p->ops && p->ops->voice_count)
		return p->ops->voice_count(p->eng);
	return 0;
}

const char *gc_player_voice_name(gc_player *p, int i)
{
	if (p && p->ops && p->ops->voice_name)
		return p->ops->voice_name(p->eng, i);
	return "";
}

void gc_player_apply_mute(gc_player *p, const gc_config *cfg)
{
	float level[GC_MAX_CHANNELS];
	int i;
	if (!p || !p->ops || !cfg)
		return;
	for (i = 0; i < GC_MAX_CHANNELS; ++i) {
		p->cur_mute[i] = cfg->mute[i] ? 1 : 0;
		level[i] = cfg->mute[i] ? 0.0f : (float)cfg->chan_vol[i] / 255.0f;
	}
	if (p->ops->set_mixer)
		p->ops->set_mixer(p->eng, cfg);
	else if (p->ops->set_mute)
		p->ops->set_mute(p->eng, cfg->mute, level);
}

int gc_player_get_live_at(gc_player *p, int target_ms, gc_live_state *out_state,
                          gc_tracker_row *out_rows, int max_rows, int *out_nrows)
{
	int n, start, i;
	if (out_nrows)
		*out_nrows = 0;
	if (!p)
		return 0;
	live_lock(p);
	if (out_state) {
		*out_state = p->live;
		if (target_ms >= 0 && p->hist && p->hist_count > 0) {
			int hstart = (p->hist_head - p->hist_count + GC_LIVE_HIST) % GC_LIVE_HIST;
			int pick = hstart;
			for (i = p->hist_count - 1; i >= 0; --i) {
				int idx = (hstart + i) % GC_LIVE_HIST;
				if (p->hist[idx].pos_ms <= target_ms) {
					pick = idx;
					break;
				}
				pick = idx;
			}
			{
				const gc_live_frame *hf = &p->hist[pick];
				int c;
				out_state->pos_ms = hf->pos_ms;
				out_state->master_l = hf->master_l;
				out_state->master_r = hf->master_r;
				out_state->chip_count = hf->chip_count;
				memcpy(out_state->chips, hf->chips, sizeof out_state->chips);
				out_state->ch_count = hf->ch_count;
				memcpy(out_state->ch, hf->ch, sizeof out_state->ch);
				/* Reflect live mute toggles immediately even on buffered frames. */
				for (c = 0; c < out_state->chip_count; ++c)
					out_state->chips[c].active = 0;
				for (i = 0; i < out_state->ch_count; ++i) {
					gc_ch_status *ch = &out_state->ch[i];
					if (ch->mute_slot >= 0 && ch->mute_slot < GC_MAX_CHANNELS)
						ch->muted = p->cur_mute[ch->mute_slot] ? 1 : 0;
					if (ch->muted) {
						ch->key_on = 0;
						ch->vu = 0;
					} else if (ch->chip_idx < (uint8_t)out_state->chip_count &&
					           (ch->key_on || ch->vu > 12)) {
						out_state->chips[ch->chip_idx].active = 1;
					}
				}
			}
		}
	}
	if (out_rows && max_rows > 0 && p->row_count > 0) {
		n = p->row_count;
		if (n > max_rows)
			n = max_rows;
		start = (p->row_head - n + GC_TRACKER_ROWS) % GC_TRACKER_ROWS;
		for (i = 0; i < n; ++i)
			out_rows[i] = p->rows[(start + i) % GC_TRACKER_ROWS];
		if (out_nrows)
			*out_nrows = n;
	}
	live_unlock(p);
	return 1;
}

int gc_player_get_live(gc_player *p, gc_live_state *out_state,
                       gc_tracker_row *out_rows, int max_rows, int *out_nrows)
{
	return gc_player_get_live_at(p, -1, out_state, out_rows, max_rows, out_nrows);
}


int gc_player_length_updated(gc_player *p, int *out_ms)
{
	if (!p || !p->length_dirty)
		return 0;
	p->length_dirty = 0;
	if (out_ms)
		*out_ms = p->length_dirty_ms;
	return 1;
}
