#include "engine.h"

#include "xgm.h"
#include "../M666Packed.h"

extern "C" void m666_append_audio_v3(const M666AudioV3 *chip, gc_live_state *out);

#include <stdlib.h>
#include <string.h>
#include <stdio.h>
#include <math.h>
#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#else
#include <time.h>
#endif

static uint64_t nsf_now_us(void)
{
#ifdef _WIN32
	static LARGE_INTEGER freq;
	LARGE_INTEGER now;
	if (!freq.QuadPart)
		QueryPerformanceFrequency(&freq);
	QueryPerformanceCounter(&now);
	return freq.QuadPart ? (uint64_t)((now.QuadPart * 1000000LL) / freq.QuadPart) : 0;
#else
	struct timespec ts;
	clock_gettime(CLOCK_MONOTONIC, &ts);
	return (uint64_t)ts.tv_sec * 1000000ULL + (uint64_t)(ts.tv_nsec / 1000L);
#endif
}

struct nsf_state {
	M666Packed *packed;
	xgm::NSF *nsf;
	xgm::NSFPlayer *player;
	xgm::NSFPlayerConfig *config;
	int rate;
	int track;
	int length_ms;
	int fade_ms;
	int loops;
	/* Side player for deferred one-loop measure (playback stays uninterrupted). */
	xgm::NSF *mnsf;
	xgm::NSFPlayer *mplayer;
	xgm::NSFPlayerConfig *mconfig;
	unsigned char *data_copy;
	size_t data_len;
	int m_active;
	int m_track;
	int m_elapsed;
	int m_cap;
	int m_fade;
	int m_phase; /* 0=detect Skip, 1=PCM silence scan */
	int m_heard;
	int m_last_peak;
	int m_silent;
	int m_detect_cap;
};

extern "C" {

static int nsf_track_count(const xgm::NSF *nsf)
{
	int n;
	if (!nsf)
		return 0;
	if (nsf->nsfe_plst && nsf->nsfe_plst_size > 0)
		n = nsf->nsfe_plst_size;
	else
		n = nsf->songs > 0 ? nsf->songs : nsf->total_songs;
	if (n < 1)
		n = 1;
	if (n > GC_MAX_TRACKS)
		n = GC_MAX_TRACKS;
	return n;
}

/* NSFPlay CheckTerminal ends the stream from GetLength/FADE — not our cap_frames.
   Keep detection off, PLAY_ADVANCE=1 (infinite=true so NSFPlay's internal fader
   never double-fades or ends NSFe tracks early; player.c owns fade & end), and
   clear leftover DetectLoop time_in_ms. */
static void nsf_playback_clear(nsf_state *s)
{
	int play_ms;
	if (!s || !s->config || !s->nsf)
		return;
	play_ms = GC_CAP_MS;
	(*s->config)["AUTO_DETECT"] = 0;
	(*s->config)["AUTO_STOP"] = 0;
	(*s->config)["PLAY_ADVANCE"] = 1;
	(*s->config)["PLAY_TIME"] = play_ms;
	(*s->config)["FADE_TIME"] = s->fade_ms > 0 ? s->fade_ms : GC_DEFAULT_FADE_MS;
	(*s->config)["LOOP_NUM"] = s->loops > 0 ? s->loops : 1;
	s->nsf->playtime_unknown = true;
	s->nsf->time_in_ms = -1;
	s->nsf->loop_in_ms = -1;
	s->nsf->fade_in_ms = s->fade_ms > 0 ? s->fade_ms : GC_DEFAULT_FADE_MS;
	s->nsf->loop_num = -1;
	s->nsf->playlist_mode = false;
	s->nsf->SetDefaults(play_ms, s->nsf->fade_in_ms, s->loops > 0 ? s->loops : 1);
}


/* Map Fatso-style cutoff Hz to NSFPlay's opaque HPF (0–256, 256=off) /
   LPF (0–400) knobs. Formulas match xgm/devices/Audio/filter.h. */
static int nsfplay_hpf_from_hz(int hz)
{
	double target, best_err;
	int c, best;
	if (hz <= 0)
		return 256; /* off */
	/* fc ≈ 1/(2π·R·C), R=270, C=2e-4·(1-(1-(c+1)/256)^0.05) */
	target = (double)hz;
	best = 83;
	best_err = 1e300;
	for (c = 0; c <= 255; ++c) {
		double frac = 1.0 - (double)(c + 1) / 256.0;
		double C = 2.0e-4 * (1.0 - pow(frac, 0.05));
		double fc, err;
		if (C <= 0.0)
			continue;
		fc = 1.0 / (2.0 * 3.14159265358979323846 * 270.0 * C);
		err = fc - target;
		if (err < 0)
			err = -err;
		if (err < best_err) {
			best_err = err;
			best = c;
		}
	}
	return best;
}

static int nsfplay_lpf_from_hz(int hz)
{
	double target, best_err;
	int c, best;
	if (hz <= 0)
		return 0; /* off */
	/* fc ≈ 1/(2π·R·C), R=4700, C=(c/400)^2 · 1e-10 · 400 */
	target = (double)hz;
	best = 58;
	best_err = 1e300;
	for (c = 1; c <= 400; ++c) {
		double C = pow((double)c / 400.0, 2.0) * 1.0e-10 * 400.0;
		double fc, err;
		if (C <= 0.0)
			continue;
		fc = 1.0 / (2.0 * 3.14159265358979323846 * 4700.0 * C);
		err = fc - target;
		if (err < 0)
			err = -err;
		if (err < best_err) {
			best_err = err;
			best = c;
		}
	}
	return best;
}

static void nsf_apply_cfg_filters(xgm::NSFPlayerConfig *config, const gc_config *cfg)
{
	int hpf_on, lpf_on;
	if (!config || !cfg)
		return;
	/* When plugin filters are off, leave NSFPlay stock HPF=164 / LPF=112. */
	hpf_on = cfg->fatso_highpass || cfg->filter_mode == 1;
	lpf_on = cfg->fatso_lowpass || cfg->filter_mode == 2;
	if (hpf_on) {
		int hz = cfg->fatso_hpf_hz > 0 ? cfg->fatso_hpf_hz :
		         (cfg->filter_mode == 1 && cfg->filter_hz > 0 ? cfg->filter_hz : 150);
		(*config)["HPF"] = nsfplay_hpf_from_hz(hz);
	}
	if (lpf_on) {
		int hz = cfg->fatso_lpf_hz > 0 ? cfg->fatso_lpf_hz :
		         (cfg->filter_mode == 2 && cfg->filter_hz > 0 ? cfg->filter_hz : 40000);
		(*config)["LPF"] = nsfplay_lpf_from_hz(hz);
	}
	/* Closest NSFPlay equivalents to Fatso pop reducers / ignore-$4011. */
	(*config)["APU2_OPTION3"] = cfg->fatso_dmc_pop ? 1 : 0; /* OPT_DPCM_ANTI_CLICK */
	if (cfg->fatso_ignore_4011)
		(*config)["APU2_OPTION0"] = 0; /* OPT_ENABLE_4011 off */
	/* N106/FDS pop reducers and ignore-version have no NSFPlay knobs;
	   NSFPlay already accepts any NSF version. Pre-pass is Fatso-only. */
}

static int nsf_can(gc_format fmt)
{
	return fmt == GC_FMT_NSF || fmt == GC_FMT_NSFE || fmt == GC_FMT_NEZ;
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

static int track_length_ms(xgm::NSF *nsf, int track0, int fade_ms, int loops)
{
	int s, ms;
	if (!nsf)
		return 0;
	s = track0;
	if (nsf->nsfe_plst && track0 >= 0 && track0 < nsf->nsfe_plst_size)
		s = nsf->nsfe_plst[track0];
	if (s < 0 || s >= (int)xgm::NSFE_ENTRIES)
		return 0;
	/* Only real NSFe / NSF2 time chunks. Never AUTO_STOP / silence / PLAY_TIME. */
	if (nsf->nsfe_entry[s].time < 0)
		return 0;
	ms = nsf->nsfe_entry[s].time;
	if (ms <= 0 || gc_is_dummy_length_ms(ms))
		return 0;
	if (nsf->nsfe_entry[s].fade >= 0)
		ms += nsf->nsfe_entry[s].fade;
	else if (fade_ms > 0)
		ms += fade_ms;
	(void)loops;
	if (ms > GC_CAP_MS)
		ms = GC_CAP_MS;
	return ms;
}

static void nsf_free_measure(nsf_state *s)
{
	if (!s)
		return;
	delete s->mplayer;
	delete s->mnsf;
	delete s->mconfig;
	s->mplayer = NULL;
	s->mnsf = NULL;
	s->mconfig = NULL;
	s->m_active = 0;
}

#define NSF_MEAS_RATE 8000
#define NSF_MEAS_CHUNK 400 /* exact 50 ms at 8000 Hz */

static int nsf_ensure_measure(nsf_state *s)
{
	if (!s || !s->data_copy || s->data_len < 8)
		return 0;
	if (s->mplayer && s->mnsf && s->mconfig)
		return 1;
	nsf_free_measure(s);
	s->mnsf = new xgm::NSF();
	s->mplayer = new xgm::NSFPlayer();
	s->mconfig = new xgm::NSFPlayerConfig();
	if (!s->mnsf->Load(s->data_copy, (xgm::UINT32)s->data_len)) {
		nsf_free_measure(s);
		return 0;
	}
	/* Side-player is only used for loop/silence detection (never heard).
	   16 kHz mono QUALITY=1 is ~10x faster than 48 kHz stereo QUALITY=10 and
	   runs exact 50 ms chunks (800 samples) with zero time_in_ms drift. */
	(*s->mconfig)["MASTER_VOLUME"] = 256;
	(*s->mconfig)["RATE"] = NSF_MEAS_RATE;
	(*s->mconfig)["NCH"] = 1;
	(*s->mconfig)["QUALITY"] = 1;
	(*s->mconfig)["PLAY_ADVANCE"] = 1;
	(*s->mconfig)["IRQ_ENABLE"] = (*s->config)["IRQ_ENABLE"].GetInt();
	(*s->mconfig)["REGION"] = (*s->config)["REGION"].GetInt();
	(*s->mconfig)["N163_OPTION0"] = (*s->config)["N163_OPTION0"].GetInt();
	(*s->mconfig)["HPF"] = (*s->config)["HPF"].GetInt();
	(*s->mconfig)["LPF"] = (*s->config)["LPF"].GetInt();
	(*s->mconfig)["APU2_OPTION0"] = (*s->config)["APU2_OPTION0"].GetInt();
	(*s->mconfig)["APU2_OPTION3"] = (*s->config)["APU2_OPTION3"].GetInt();
	s->mplayer->SetConfig(s->mconfig);
	if (!s->mplayer->Load(s->mnsf)) {
		nsf_free_measure(s);
		return 0;
	}
	s->mplayer->SetPlayFreq((double)NSF_MEAS_RATE);
	s->mplayer->SetChannels(1);
	return 1;
}

static gc_eng_state *nsf_open(const unsigned char *data, size_t len, int rate,
                              const gc_config *cfg)
{
	nsf_state *s;
	if (!data || len < 8)
		return NULL;
	if (rate < 8000)
		rate = 48000;
	s = (nsf_state *)calloc(1, sizeof *s);
	if (!s)
		return NULL;
	s->data_copy = (unsigned char *)malloc(len);
	if (!s->data_copy) {
		free(s);
		return NULL;
	}
	memcpy(s->data_copy, data, len);
	s->data_len = len;
	s->nsf = new xgm::NSF();
	s->player = new xgm::NSFPlayer();
	s->config = new xgm::NSFPlayerConfig();
	if (!s->nsf->Load((xgm::UINT8 *)data, (xgm::UINT32)len)) {
		delete s->player;
		delete s->nsf;
		delete s->config;
		free(s->data_copy);
		free(s);
		return NULL;
	}
	(*s->config)["MASTER_VOLUME"] = 256;
	(*s->config)["RATE"] = rate;
	(*s->config)["NCH"] = 2;
	(*s->config)["IRQ_ENABLE"] = (cfg && !cfg->nsfplay_irq) ? 0 : 1;
	(*s->config)["REGION"] = cfg ? cfg->nsfplay_region : 0;
	(*s->config)["N163_OPTION0"] = (cfg && !cfg->nsfplay_n163_mux) ? 0 : 1;
	(*s->config)["APU2_OPTION5"] = 0;
	(*s->config)["APU2_OPTION7"] = 0;
	nsf_apply_cfg_filters(s->config, cfg);
	s->fade_ms = cfg ? cfg->fade_ms : GC_DEFAULT_FADE_MS;
	s->loops = cfg ? cfg->loop_count : 1;
	if (s->loops < 1)
		s->loops = 1;
	nsf_playback_clear(s);
	s->player->SetConfig(s->config);
	if (!s->player->Load(s->nsf)) {
		delete s->player;
		delete s->nsf;
		delete s->config;
		free(s->data_copy);
		free(s);
		return NULL;
	}
	s->player->SetPlayFreq((double)rate);
	s->player->SetChannels(2);
	s->track = s->nsf->start ? (s->nsf->start - 1) : 0;
	if (s->track < 0 || s->track >= nsf_track_count(s->nsf))
		s->track = 0;
	nsf_playback_clear(s);
	s->player->SetSong(s->track);
	s->player->Reset();
	if (s->packed) s->packed->reset();
	s->rate = rate;
	s->packed = M666Packed::open(s->data_copy,len,rate);
	s->length_ms = track_length_ms(s->nsf, s->track, s->fade_ms, s->loops);
	return (gc_eng_state *)s;
}

static void nsf_close(gc_eng_state *st)
{
	nsf_state *s = (nsf_state *)st;
	if (!s)
		return;
	delete s->packed;
#if defined(__linux__) && !defined(_WIN32)
	/* NSFPlay + glibc iconv can abort in title/SJIS teardown after a second
	   Load (deferred measure). Leak C++ objects on the Linux host harness;
	   Windows XMPlay frees normally. */
	(void)s->mplayer; (void)s->mnsf; (void)s->mconfig;
	(void)s->player; (void)s->nsf; (void)s->config;
#else
	nsf_free_measure(s);
	delete s->player;
	delete s->nsf;
	delete s->config;
#endif
	free(s->data_copy);
	free(s);
}

static int nsf_info(gc_eng_state *st, gc_info *out)
{
	nsf_state *s = (nsf_state *)st;
	int n, i, any_nsfe_time = 0;
	if (!s || !s->nsf || !out)
		return 0;
	memset(out, 0, sizeof *out);
	n = nsf_track_count(s->nsf);
	out->track_count = n;
	out->start_track = s->nsf->start ? (s->nsf->start - 1) : 0;
	if (out->start_track < 0 || out->start_track >= n)
		out->start_track = 0;
	copy_field(out->game, sizeof out->game, s->nsf->title);
	copy_field(out->artist, sizeof out->artist, s->nsf->artist);
	copy_field(out->copyright, sizeof out->copyright, s->nsf->copyright);
	copy_field(out->comment, sizeof out->comment, s->nsf->ripper);
	copy_field(out->ripper, sizeof out->ripper, s->nsf->ripper);
	copy_field(out->system, sizeof out->system, "NES");
	out->nsf_load = (int)s->nsf->load_address;
	out->nsf_init = (int)s->nsf->init_address;
	out->nsf_play = (int)s->nsf->play_address;
	out->nsf_exp = (int)s->nsf->soundchip;
	out->nsf_ver = (int)s->nsf->version;
	out->nsf2_bits = (int)s->nsf->nsf2_bits;
	{
		int b, any = 0;
		for (b = 0; b < 8; ++b) {
			out->nsf_bank[b] = s->nsf->bankswitch[b];
			if (out->nsf_bank[b])
				any = 1;
		}
		out->nsf_has_bank = any;
	}
	{
		char extra[512];
		char chips[80];
		static const char *cn[] = { "VRC6", "VRC7", "FDS", "MMC5", "N163", "5B" };
		int b, p = 0;
		chips[0] = '\0';
		for (b = 0; b < 6; ++b) {
			if (out->nsf_exp & (1 << b)) {
				if (p)
					p += snprintf(chips + p, sizeof chips - (size_t)p, " ");
				p += snprintf(chips + p, sizeof chips - (size_t)p, "%s", cn[b]);
			}
		}
		if (!chips[0])
			snprintf(chips, sizeof chips, "2A03 only");
		snprintf(extra, sizeof extra,
		         "Load $%04X  Init $%04X  Play $%04X\r\n"
		         "NSF v%d  chips: %s  NSF2 bits $%02X",
		         out->nsf_load, out->nsf_init, out->nsf_play,
		         out->nsf_ver, chips, out->nsf2_bits & 0xFF);
		copy_field(out->extra, sizeof out->extra, extra);
	}
	for (i = 0; i < n; ++i) {
		int s_idx = (s->nsf->nsfe_plst && i < s->nsf->nsfe_plst_size)
		                ? (int)s->nsf->nsfe_plst[i] : i;
		if (s_idx >= 0 && s_idx < (int)xgm::NSFE_ENTRIES) {
			if (s->nsf->nsfe_entry[s_idx].tlbl && s->nsf->nsfe_entry[s_idx].tlbl[0])
				copy_field(out->tracks[i].title, sizeof out->tracks[i].title,
				           s->nsf->nsfe_entry[s_idx].tlbl);
			if (s->nsf->nsfe_entry[s_idx].fade >= 0) {
				out->tracks[i].fade_ms = s->nsf->nsfe_entry[s_idx].fade;
				out->tracks[i].fade_set = 1;
			}
			if (s->nsf->nsfe_entry[s_idx].time >= 0)
				any_nsfe_time = 1;
		}
		out->tracks[i].duration_ms = track_length_ms(s->nsf, i, 0, 1);
	}
	if (any_nsfe_time)
		copy_field(out->length_src, sizeof out->length_src, "NSFe");
	return 1;
}

static int nsf_set_track(gc_eng_state *st, int track0)
{
	nsf_state *s = (nsf_state *)st;
	int n;
	if (!s || !s->player || !s->nsf)
		return -1;
	n = nsf_track_count(s->nsf);
	if (track0 < 0 || track0 >= n)
		return -1;
	s->track = track0;
	nsf_playback_clear(s);
	s->player->SetSong(track0);
	s->player->Reset();
	if (s->packed) s->packed->reset();
	s->length_ms = track_length_ms(s->nsf, track0, s->fade_ms, s->loops);
	return 0;
}

static int nsf_render(gc_eng_state *st, float *stereo, int frames)
{
	nsf_state *s = (nsf_state *)st;
	int16_t stack_tmp[2048];
	int16_t *tmp = stack_tmp;
	int heap_tmp = 0;
	int i;
	if (!s || !s->player || !stereo || frames <= 0)
		return 0;
	/* Never EOF on NSFPlay IsStopped — player.c ends via cap_frames only.
	   Re-arm after early FADE/Detect leftovers; if still stopped, emit silence
	   so a 10-min untagged placeholder survives (Zelda II track 1). */
	if (frames > 1024) {
		tmp = (int16_t *)malloc((size_t)frames * 2u * sizeof(int16_t));
		if (!tmp)
			return 0;
		heap_tmp = 1;
	}
	if (s->player->IsStopped()) {
		nsf_playback_clear(s);
		s->player->SetSong(s->track);
		s->player->Reset();
		if (s->packed) s->packed->reset();
	}
	if (s->player->IsStopped()) {
		memset(stereo, 0, (size_t)frames * 2u * sizeof(float));
		if (heap_tmp) free(tmp);
		return frames;
	}
	if (s->packed) {
		s->packed->render(*s->player, tmp, stereo, frames);
		if (heap_tmp) free(tmp);
		return frames;
	}
	s->player->Render(tmp, (xgm::UINT32)frames);
	for (i = 0; i < frames * 2; ++i)
		stereo[i] = (float)tmp[i] / 32768.0f;
	if (heap_tmp) free(tmp);
	return frames;
}

static int nsf_seek(gc_eng_state *st, int ms)
{
	nsf_state *s = (nsf_state *)st;
	xgm::UINT32 samples;
	if (!s || !s->player)
		return -1;
	nsf_playback_clear(s);
	s->player->Reset();
	if (s->packed) s->packed->reset();
	if (ms <= 0)
		return 0;
	samples = (xgm::UINT32)((int64_t)ms * s->rate / 1000);
	if (s->packed) s->packed->render(*s->player, nullptr, nullptr, samples);
	else s->player->Skip(samples);
	return ms;
}

static int nsf_len(gc_eng_state *st, int track0)
{
	nsf_state *s = (nsf_state *)st;
	if (!s || !s->nsf)
		return 0;
	return track_length_ms(s->nsf, track0, s->fade_ms, s->loops);
}

/* NSFPlay APU-write loop detector (AUTO_DETECT / IsLooped). One-shot:
   LOOP_NUM=1 so GetLength is intro + one loop when a loop is found.
   Use NSFPlay's stock DETECT_TIME/INT (30s/5s).
   Normal loops (>=15s) commit directly. Short loops (4s..15s) that stayed
   bit-identical across the full 30s DETECT_TIME window (e.g. Castlevania 3
   Pressure / Encounter) are tiled up to >=30s so they play naturally instead
   of falling back to 10:00. */
static int nsf_eval_detect(xgm::NSF *nsf, int fade_ms)
{
	int end, loop, ms = 0;
	if (!nsf)
		return 0;
	end = nsf->time_in_ms;
	loop = nsf->loop_in_ms;
	if (loop >= GC_MEAS_MIN_LOOP_MS && end >= GC_MEAS_MIN_LOOP_MS) {
		ms = end + (fade_ms > 0 ? fade_ms : 0);
	} else if (loop >= 4000 && loop < GC_MEAS_MIN_LOOP_MS && end >= 4000) {
		int play = end;
		while (play < 30000)
			play += loop;
		ms = play + (fade_ms > 0 ? fade_ms : 0);
	}
	if (ms > GC_CAP_MS)
		ms = GC_CAP_MS;
	if (ms > 0 && ms < GC_MEAS_MIN_LOOP_MS)
		ms = 0;
	if (gc_is_dummy_length_ms(ms))
		ms += 1;
	return ms;
}

static int nsf_defer_start(gc_eng_state *st, int track0, int cap_ms, int fade_ms)
{
	nsf_state *s = (nsf_state *)st;
	int n;
	if (!s || !nsf_ensure_measure(s))
		return 0;
	n = nsf_track_count(s->mnsf);
	if (track0 < 0 || track0 >= n)
		return 0;
	if (cap_ms < 2000)
		cap_ms = 2000;
	s->m_active = 1;
	s->m_track = track0;
	s->m_elapsed = 0;
	s->m_cap = cap_ms;
	s->m_fade = fade_ms > 0 ? fade_ms : 0;
	s->m_phase = 0;
	s->m_heard = 0;
	s->m_last_peak = 0;
	s->m_silent = 0;
	s->m_detect_cap = cap_ms;
	/* Zelda II title detects ~100s in; keep headroom below full 10-min scan. */
	if (s->m_detect_cap > 180000)
		s->m_detect_cap = 180000;

	(*s->mconfig)["AUTO_DETECT"] = 1;
	(*s->mconfig)["AUTO_STOP"] = 0;
	(*s->mconfig)["PLAY_ADVANCE"] = 1;
	(*s->mconfig)["DETECT_TIME"] = 30000;
	(*s->mconfig)["DETECT_INT"] = 5000;
	(*s->mconfig)["DETECT_ALT"] = 0;
	(*s->mconfig)["PLAY_TIME"] = cap_ms + 60000;
	(*s->mconfig)["FADE_TIME"] = 0;
	(*s->mconfig)["LOOP_NUM"] = 1;
	s->mnsf->playtime_unknown = true;
	s->mnsf->time_in_ms = -1;
	s->mnsf->loop_in_ms = -1;
	s->mnsf->fade_in_ms = s->m_fade;
	s->mnsf->loop_num = -1;
	s->mnsf->playlist_mode = false;
	s->mnsf->SetDefaults(cap_ms + 60000, s->m_fade, 1);
	s->mplayer->SetSong(track0);
	s->mplayer->Reset();
	return 1;
}

/* Single-pass 16 kHz mono QUALITY=1 measurement:
   Runs NSFPlay's register loop detector AND PCM silence-end tracking together
   in one pass (~10x faster than 48 kHz Q10 two-phase Skip+Render).
   - Looping songs commit as soon as DetectLoop() confirms 30s of repeat.
   - Short SFX / jingles (<15s) commit after 1.5s of trailing silence (usually
     within ~3 polls / <15ms CPU, well before playback finishes!).
   - Non-looping full songs (>=15s, e.g. Prelude / Evergreen / Flashback)
     commit cleanly after 3.5s of trailing silence instead of staying at 10:00.
   - Completely silent dummy tracks abort quickly after 20s with -1. */
static int nsf_measure_step(nsf_state *s, uint64_t wall_budget_us, int max_steps)
{
	int16_t tmp[NSF_MEAS_CHUNK];
	uint64_t t_start;
	int steps = 0;
	if (!s || !s->m_active || !s->mplayer || !s->mnsf)
		return -1;
	t_start = wall_budget_us ? nsf_now_us() : 0;

	while (steps < max_steps && s->m_elapsed < s->m_detect_cap) {
		int i, loud = 0;
		if (wall_budget_us && steps > 0 && (nsf_now_us() - t_start) >= wall_budget_us)
			return 0;
		s->mplayer->Render(tmp, (xgm::UINT32)NSF_MEAS_CHUNK);
		s->m_elapsed += 50;
		steps++;

		for (i = 0; i < NSF_MEAS_CHUNK; ++i) {
			int v = tmp[i] < 0 ? -tmp[i] : tmp[i];
			if (v > 400) {
				loud = 1;
				break;
			}
		}
		if (!s->m_heard) {
			if (loud) {
				s->m_heard = 1;
				s->m_last_peak = s->m_elapsed;
				s->m_silent = 0;
			} else if (s->m_elapsed >= 20000) {
				/* 20 seconds of pure silence from the start (dummy/blank track). */
				s->m_active = 0;
				return -1;
			}
		} else if (loud) {
			s->m_last_peak = s->m_elapsed;
			s->m_silent = 0;
		} else {
			int need_sil = (s->m_last_peak < GC_MEAS_SFX_MAX_MS) ? 1500 : 3500;
			s->m_silent += 50;
			if (s->m_silent >= need_sil) {
				int ms = s->m_last_peak + (s->m_fade > 0 ? s->m_fade : 400);
				s->m_active = 0;
				if (ms > GC_CAP_MS)
					ms = GC_CAP_MS;
				if (ms < GC_MEAS_MIN_SANE_MS)
					return -1;
				if (gc_is_dummy_length_ms(ms))
					ms += 1;
				return ms;
			}
		}

		if (s->mplayer->IsDetected()) {
			int ms = nsf_eval_detect(s->mnsf, s->m_fade);
			s->m_active = 0;
			return ms > 0 ? ms : -1;
		}
	}

	if (s->m_elapsed >= s->m_detect_cap) {
		s->m_active = 0;
		return -1;
	}
	return 0;
}

static int nsf_defer_poll(gc_eng_state *st)
{
	nsf_state *s = (nsf_state *)st;
	/* Strictly bounded (~4ms max per audio callback) so heavy multi-chip/FDS
	   NSFs never underrun XMPlay/WASAPI buffers; up to 4s simulated per poll. */
	return nsf_measure_step(s, 4000ULL, 80);
}

static int nsf_measure(gc_eng_state *st, int track0, int cap_ms, int fade_ms)
{
	nsf_state *s = (nsf_state *)st;
	int r;
	if (!s || !nsf_defer_start(st, track0, cap_ms, fade_ms))
		return 0;
	r = nsf_measure_step(s, 0ULL, (s->m_detect_cap / 50) + 16);
	s->m_active = 0;
	return r > 0 ? r : 0;
}

static void nsf_defer_cancel(gc_eng_state *st)
{
	nsf_state *s = (nsf_state *)st;
	if (!s)
		return;
	s->m_active = 0;
}

static const int nsfplay_from_logical[29] = {
	0, 1, 2, 3, 4, 5,
	12, 13, 14,
	6, 7, 8,
	21, 22, 23, 24, 25, 26, 27, 28,
	15, 16, 17, 18, 19, 20,
	9, 10, 11
};

static int nsf_mute(gc_eng_state *st, const unsigned char mute[GC_MAX_CHANNELS],
                    const float level[GC_MAX_CHANNELS])
{
	nsf_state *s = (nsf_state *)st;
	int i, mask = 0;
	if (!s || !s->config || !mute)
		return 0;
	for (i = 0; i < 29 && i < GC_MAX_CHANNELS; ++i) {
		int phys = nsfplay_from_logical[i];
		int vol = level ? (int)(level[i] * 128.0f) : 128;
		if (mute[i]) {
			vol = 0;
			mask |= (1 << phys);
		}
		s->config->GetChannelConfig(phys, "VOL") = vol;
		s->config->GetChannelConfig(phys, "MUTE") = mute[i] ? 1 : 0;
	}
	(*s->config)["MASK"] = mask;
	if (s->player)
		s->player->Notify(-1);
	return 1;
}

static int nsf_mixer(gc_eng_state *st, const gc_config *cfg)
{
	nsf_state *s = (nsf_state *)st;
	int i, mask = 0;
	if (!s || !s->config || !cfg)
		return 0;
	for (i = 0; i < 29 && i < GC_MAX_CHANNELS; ++i) {
		int phys = nsfplay_from_logical[i];
		int vol = cfg->chan_vol[i];
		int pan = 128 + cfg->chan_pan[i];
		if (cfg->mute[i])
			vol = 0;
		if (vol < 0) vol = 0;
		if (vol > 255) vol = 255;
		if (pan < 0) pan = 0;
		if (pan > 255) pan = 255;
		s->config->GetChannelConfig(phys, "VOL") = vol * 128 / 255;
		s->config->GetChannelConfig(phys, "PAN") = pan;
		s->config->GetChannelConfig(phys, "MUTE") = cfg->mute[i] ? 1 : 0;
		if (cfg->mute[i])
			mask |= (1 << phys);
	}
	(*s->config)["MASK"] = mask;
	if (s->player)
		s->player->Notify(-1);
	return 1;
}

static int nsf_voices(gc_eng_state *st)
{
	(void)st;
	return xgm::NES_CHANNEL_MAX;
}

static const char *nsf_vname(gc_eng_state *st, int i)
{
	(void)st;
	static const char *logical[] = {
		"Sq1", "Sq2", "Tri", "Noi", "DMC", "FDS",
		"VRC6 P0", "VRC6 P1", "VRC6 SAW",
		"MMC5 S0", "MMC5 S1", "MMC5 PCM",
		"N163 0", "N163 1", "N163 2", "N163 3",
		"N163 4", "N163 5", "N163 6", "N163 7",
		"VRC7 0", "VRC7 1", "VRC7 2", "VRC7 3", "VRC7 4", "VRC7 5",
		"5B 0", "5B 1", "5B 2"
	};
	if (i < 0 || i >= 29)
		return "";
	return logical[i];
}

static int nsf_live(gc_eng_state *st, gc_live_state *out)
{
	nsf_state *s = (nsf_state *)st;
	int ci, added;
	if (!s || !s->player || !s->nsf || !out)
		return 0;

	auto add_chip = [&](const char *nm, uint8_t col) -> int {
		if (out->chip_count >= GC_MAX_CHIPS)
			return -1;
		int idx = out->chip_count++;
		snprintf(out->chips[idx].name, sizeof out->chips[idx].name, "%s", nm);
		out->chips[idx].color_id = col;
		out->chips[idx].ch_count = 0;
		return idx;
	};

	auto add_trk = [&](int chip_idx, const char *nm, int8_t mute_slot, uint8_t kind,
	                   xgm::ITrackInfo *ti, int is_apu_env, int is_tri) {
		if (chip_idx < 0 || out->ch_count >= GC_MAX_LIVE_CH)
			return;
		gc_ch_status *c = &out->ch[out->ch_count++];
		memset(c, 0, sizeof *c);
		snprintf(c->name, sizeof c->name, "%s", nm);
		c->chip_idx = (uint8_t)chip_idx;
		c->mute_slot = mute_slot;
		c->kind = kind;
		c->inst = -1;
		c->vol_raw = 0xFF;
		out->chips[chip_idx].ch_count++;
		if (!ti)
			return;
		int key = ti->GetKeyStatus() ? 1 : 0;
		double hz = ti->GetFreqHz();
		int vraw = ti->GetVolume();
		int vmax = ti->GetMaxVolume();
		int tone = ti->GetTone();
		int outv = ti->GetOutput();
		if (is_apu_env) {
			/* NES_APU/DMC noise/MMC5 pack env flags in bits 4..5 of volume. */
			int raw4 = vraw & 15;
			if ((vraw & 0x10) && key) {
				/* Hardware envelope enabled: estimate loudness from output or 12. */
				int a = outv < 0 ? -outv : outv;
				raw4 = a > 0 ? (a > 15 ? 15 : a) : 10;
			}
			vraw = raw4;
			vmax = 15;
		}
		if (is_tri) {
			vraw = key ? 15 : 0;
			vmax = 15;
		}
		if (kind == GC_CH_KIND_PCM && vmax == 127) {
			/* 2A03 DMC: tone carries sample addr ($C000..$FFC0), _freq carries rate 0..15. */
			c->inst = (int16_t)((tone >> 6) & 0xFF);
			c->vol_raw = key ? (uint8_t)(ti->GetFreq() & 0x0F) : 0xFF;
			c->vol = key ? 200 : 0;
			c->key_on = (uint8_t)key;
			c->freq_hz = (key && hz > 0.0 && hz < 65535.0) ? (uint16_t)(hz + 0.5) : 0;
			c->vu = key ? 210 : 0;
			return;
		}
		c->key_on = (uint8_t)key;
		if (kind == GC_CH_KIND_TONE && key && hz >= 16.0) {
			c->note = (int16_t)gc_hz_to_note(hz);
			c->freq_hz = (hz < 65535.0) ? (uint16_t)(hz + 0.5) : 0;
		} else if (kind == GC_CH_KIND_NOISE && key) {
			c->inst = (int16_t)(ti->GetFreq() & 0x0F);
			c->freq_hz = (hz > 0.0 && hz < 65535.0) ? (uint16_t)(hz + 0.5) : 0;
		}
		if (kind == GC_CH_KIND_TONE && tone >= 0)
			c->inst = (int16_t)(tone & 0xFF);
		if (vmax > 0 && vraw >= 0) {
			int scaled = (vraw * 255) / vmax;
			if (scaled > 255) scaled = 255;
			c->vol = key ? (uint8_t)scaled : 0;
			c->vol_raw = (uint8_t)(vraw > 127 ? 127 : vraw);
		} else if (key) {
			c->vol = 180;
		}
		if (key) {
			int vu = c->vol;
			if (vu < 48) vu = 48;
			c->vu = (uint8_t)vu;
		}
	};

	/* 2A03 (always present) */
	ci = add_chip("2A03", 0);
	add_trk(ci, "Sq1", 0, GC_CH_KIND_TONE,  s->player->apu ? s->player->apu->GetTrackInfo(0) : NULL, 1, 0);
	add_trk(ci, "Sq2", 1, GC_CH_KIND_TONE,  s->player->apu ? s->player->apu->GetTrackInfo(1) : NULL, 1, 0);
	add_trk(ci, "Tri", 2, GC_CH_KIND_TONE,  s->player->dmc ? s->player->dmc->GetTrackInfo(0) : NULL, 0, 1);
	add_trk(ci, "Noi", 3, GC_CH_KIND_NOISE, s->player->dmc ? s->player->dmc->GetTrackInfo(1) : NULL, 1, 0);
	add_trk(ci, "DMC", 4, GC_CH_KIND_PCM,   s->player->dmc ? s->player->dmc->GetTrackInfo(2) : NULL, 0, 0);

	if (s->nsf->use_fds && s->player->fds) {
		ci = add_chip("FDS", 1);
		add_trk(ci, "FDS", 5, GC_CH_KIND_TONE, s->player->fds->GetTrackInfo(0), 0, 0);
	}
	if (s->nsf->use_vrc6 && s->player->vrc6) {
		ci = add_chip("VRC6", 2);
		add_trk(ci, "V6P1", 6, GC_CH_KIND_TONE, s->player->vrc6->GetTrackInfo(0), 0, 0);
		add_trk(ci, "V6P2", 7, GC_CH_KIND_TONE, s->player->vrc6->GetTrackInfo(1), 0, 0);
		add_trk(ci, "Saw",  8, GC_CH_KIND_TONE, s->player->vrc6->GetTrackInfo(2), 0, 0);
	}
	if (s->nsf->use_mmc5 && s->player->mmc5) {
		ci = add_chip("MMC5", 3);
		add_trk(ci, "M5S1", 9,  GC_CH_KIND_TONE, s->player->mmc5->GetTrackInfo(0), 1, 0);
		add_trk(ci, "M5S2", 10, GC_CH_KIND_TONE, s->player->mmc5->GetTrackInfo(1), 1, 0);
		add_trk(ci, "M5PC", 11, GC_CH_KIND_PCM,  s->player->mmc5->GetTrackInfo(2), 0, 0);
	}
	if (s->nsf->use_n106 && s->player->n106) {
		ci = add_chip("N163", 4);
		added = 0;
		for (int i = 0; i < 8; ++i) {
			xgm::ITrackInfo *ti = s->player->n106->GetTrackInfo(i);
			if (!ti) continue;
			if (i > 0 && ti->GetTone() < 0 && !ti->GetKeyStatus() && ti->GetFreq() == 0)
				continue; /* skip unused N163 slots */
			char nm[8];
			snprintf(nm, sizeof nm, "N%d", i + 1);
			add_trk(ci, nm, (int8_t)(12 + i), GC_CH_KIND_TONE, ti, 0, 0);
			added++;
		}
		if (added == 0)
			add_trk(ci, "N1", 12, GC_CH_KIND_TONE, s->player->n106->GetTrackInfo(0), 0, 0);
	}
	if (s->nsf->use_vrc7 && s->player->vrc7) {
		ci = add_chip("VRC7", 5);
		for (int i = 0; i < 6; ++i) {
			char nm[8];
			snprintf(nm, sizeof nm, "FM%d", i + 1);
			add_trk(ci, nm, (int8_t)(20 + i), GC_CH_KIND_TONE,
			        s->player->vrc7->GetTrackInfo(i), 0, 0);
		}
	}
	if (s->nsf->use_fme7 && s->player->fme7) {
		ci = add_chip("5B", 6);
		for (int i = 0; i < 3; ++i) {
			char nm[8];
			snprintf(nm, sizeof nm, "5B%d", i + 1);
			add_trk(ci, nm, (int8_t)(26 + i), GC_CH_KIND_TONE,
			        s->player->fme7->GetTrackInfo(i), 0, 0);
		}
	}
	if (s->packed)
		m666_append_audio_v3(&s->packed->chip, out);
	return 1;
}

static const gc_eng_ops ops = {
	"NSFPlay",
	GC_ENG_NSFPLAY,
	nsf_can,
	nsf_open,
	nsf_close,
	nsf_info,
	nsf_set_track,
	nsf_render,
	nsf_seek,
	nsf_len,
	nsf_mute,
	nsf_mixer,
	nsf_voices,
	nsf_vname,
	nsf_measure,
	nsf_defer_start,
	nsf_defer_poll,
	nsf_defer_cancel,
	nsf_live
};

int gc_nsfplay_has_packed_m666(gc_eng_state *st)
{
	return st && ((nsf_state *)st)->packed;
}

int gc_nsfplay_packed_m666_length_ms(gc_eng_state *st, int loops, int fade_ms)
{
	nsf_state *s = (nsf_state *)st;
	return (s && s->packed) ? s->packed->length_ms(loops, fade_ms) : 0;
}

const gc_eng_ops *gc_eng_nsfplay(void)
{
	return &ops;
}

} /* extern "C" */
