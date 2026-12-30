#include "engine.h"
#include "psf_io.h"
#include "vio2sf/state.h"
#include "vio2sf/resampler.h"

#include <zlib.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <stdint.h>

struct twosf_tags {
	char title[GC_MAX_TITLE];
	char artist[GC_MAX_TITLE];
	char game[GC_MAX_TITLE];
	char copyright[GC_MAX_TITLE];
	char comment[GC_MAX_TITLE];
	char ripper[GC_MAX_TITLE];
	char lib[GC_MAX_TITLE];
	int have_copyright;
	int length_ms;
	int have_length;
	int fade_ms;
	int have_fade;
	int initial_frames;
	int have_frames;
	int sync_type;
	int have_sync_type;
	int clockdown;
	int have_clockdown;
	int arm9_clockdown_level;
	int have_arm9_cd;
	int arm7_clockdown_level;
	int have_arm7_cd;
};

struct twosf_loader_state {
	uint8_t *rom;
	size_t rom_size;
	uint8_t *save;
	size_t save_size;
};

struct twosf_state {
	NDS_state *core;
	uint8_t *rom;
	size_t rom_size;
	uint8_t *save;
	size_t save_size;
	gc_vfs vfs;
	char uri[GC_MAX_PATH];
	int loaded; /* 0 = pending lazy load, 1 = loaded, -1 = failed */
	int dirty;
	int rate;
	int interp;
	uint32_t mute_mask;
	int length_ms;
	twosf_tags tags;
	char lib_path[GC_MAX_PATH];
	void *resamp_l;
	void *resamp_r;
};

static int g_resampler_inited = 0;

static uint32_t le32(const uint8_t *p)
{
	return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
	       ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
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

static int load_twosf_map(twosf_loader_state *st, int issave,
                          const uint8_t *udata, size_t usize)
{
	uint32_t xofs, xsize;
	size_t need;
	if (!st || !udata || usize < 8)
		return -1;
	xofs = le32(udata + 0);
	xsize = le32(udata + 4);
	if (xsize > usize - 8)
		return -1;
	need = (size_t)xofs + (size_t)xsize;
	if (need < (size_t)xofs || need > (size_t)256u * 1024u * 1024u)
		return -1;
	if (!issave) {
		size_t rsize = st->rom_size ? st->rom_size : 0x200u;
		while (rsize < need) {
			if (rsize > (size_t)128u * 1024u * 1024u)
				return -1;
			rsize <<= 1;
		}
		if (!st->rom) {
			uint8_t *buf = (uint8_t *)calloc(1, rsize + 10);
			if (!buf)
				return -1;
			st->rom = buf;
			st->rom_size = rsize;
		} else if (rsize > st->rom_size) {
			uint8_t *buf = (uint8_t *)realloc(st->rom, rsize + 10);
			if (!buf)
				return -1;
			memset(buf + st->rom_size, 0, (rsize + 10) - st->rom_size);
			st->rom = buf;
			st->rom_size = rsize;
		}
		if (xsize)
			memcpy(st->rom + xofs, udata + 8, xsize);
	} else {
		if (!st->save) {
			size_t alloc_sz = need > 0 ? need : 1;
			uint8_t *buf = (uint8_t *)calloc(1, alloc_sz);
			if (!buf)
				return -1;
			st->save = buf;
			st->save_size = need;
		} else if (need > st->save_size) {
			uint8_t *buf = (uint8_t *)realloc(st->save, need);
			if (!buf)
				return -1;
			memset(buf + st->save_size, 0, need - st->save_size);
			st->save = buf;
			st->save_size = need;
		}
		if (xsize)
			memcpy(st->save + xofs, udata + 8, xsize);
	}
	return 0;
}

static int load_twosf_mapz(twosf_loader_state *st, int issave,
                           const uint8_t *zdata, size_t zsize)
{
	size_t try_size;
	uLongf out_len;
	uint8_t *udata;
	int zerr, ret;
	if (!st || !zdata || zsize == 0)
		return -1;
	try_size = zsize < 64u ? 256u : zsize * 4u;
	if (try_size > (size_t)64u * 1024u * 1024u)
		try_size = (size_t)64u * 1024u * 1024u;
	udata = (uint8_t *)malloc(try_size);
	if (!udata)
		return -1;
	for (;;) {
		out_len = (uLongf)try_size;
		zerr = uncompress(udata, &out_len, zdata, (uLong)zsize);
		if (zerr == Z_OK)
			break;
		if (zerr != Z_BUF_ERROR && zerr != Z_MEM_ERROR) {
			free(udata);
			return -1;
		}
		if (try_size < (size_t)1024u * 1024u)
			try_size = (size_t)1024u * 1024u;
		else
			try_size <<= 1;
		if (try_size > (size_t)128u * 1024u * 1024u) {
			free(udata);
			return -1;
		}
		{
			uint8_t *nb = (uint8_t *)realloc(udata, try_size);
			if (!nb) {
				free(udata);
				return -1;
			}
			udata = nb;
		}
	}
	ret = load_twosf_map(st, issave, udata, (size_t)out_len);
	free(udata);
	return ret;
}

static int twosf_loader(void *context, const uint8_t *exe, size_t exe_size,
                        const uint8_t *reserved, size_t reserved_size)
{
	twosf_loader_state *st = (twosf_loader_state *)context;
	if (!st)
		return -1;
	if (exe && exe_size >= 8) {
		if (load_twosf_map(st, 0, exe, exe_size) != 0)
			return -1;
	}
	if (reserved && reserved_size > 0) {
		size_t pos = 0;
		if (reserved_size < 12)
			return -1;
		while (pos + 12 <= reserved_size) {
			uint32_t tag = le32(reserved + pos);
			uint32_t save_size = le32(reserved + pos + 4);
			if (save_size > reserved_size - pos - 12)
				return -1;
			if (tag == 0x45564153u) { /* "SAVE" */
				if (load_twosf_mapz(st, 1, reserved + pos + 12, save_size) != 0)
					return -1;
			}
			pos += 12u + (size_t)save_size;
		}
	}
	return 0;
}

static int twosf_info_cb(void *context, const char *name, const char *value)
{
	twosf_tags *t = (twosf_tags *)context;
	char *end = NULL;
	if (!t || !name || !value)
		return 0;
	/* Outermost child (.mini2sf) tags arrive first and must win over .2sflib. */
	if (!strcasecmp(name, "title")) {
		if (!t->title[0])
			copy_field(t->title, sizeof t->title, value);
	} else if (!strcasecmp(name, "artist")) {
		if (!t->artist[0])
			copy_field(t->artist, sizeof t->artist, value);
	} else if (!strcasecmp(name, "game") || !strcasecmp(name, "album")) {
		if (!t->game[0])
			copy_field(t->game, sizeof t->game, value);
	} else if (!strcasecmp(name, "copyright")) {
		if (!t->have_copyright) {
			copy_field(t->copyright, sizeof t->copyright, value);
			t->have_copyright = 1;
		}
	} else if (!strcasecmp(name, "year")) {
		if (!t->copyright[0])
			copy_field(t->copyright, sizeof t->copyright, value);
	} else if (!strcasecmp(name, "comment")) {
		if (!t->comment[0])
			copy_field(t->comment, sizeof t->comment, value);
	} else if (!strcasecmp(name, "2sfby")) {
		if (!t->ripper[0])
			copy_field(t->ripper, sizeof t->ripper, value);
	} else if (!strcasecmp(name, "_lib")) {
		if (!t->lib[0])
			copy_field(t->lib, sizeof t->lib, value);
	} else if (!strcasecmp(name, "length")) {
		if (!t->have_length) {
			t->length_ms = gc_psf_parse_time_ms(value);
			t->have_length = 1;
		}
	} else if (!strcasecmp(name, "fade")) {
		if (!t->have_fade) {
			t->fade_ms = gc_psf_parse_time_ms(value);
			t->have_fade = 1;
		}
	} else if (!strcasecmp(name, "_frames")) {
		if (!t->have_frames) {
			t->initial_frames = (int)strtol(value, &end, 10);
			t->have_frames = 1;
		}
	} else if (!strcasecmp(name, "_clockdown")) {
		if (!t->have_clockdown) {
			t->clockdown = (int)strtoul(value, &end, 10);
			t->have_clockdown = 1;
		}
	} else if (!strcasecmp(name, "_vio2sf_sync_type")) {
		if (!t->have_sync_type) {
			t->sync_type = (int)strtoul(value, &end, 10);
			t->have_sync_type = 1;
		}
	} else if (!strcasecmp(name, "_vio2sf_arm9_clockdown_level")) {
		if (!t->have_arm9_cd) {
			t->arm9_clockdown_level = (int)strtoul(value, &end, 10);
			t->have_arm9_cd = 1;
		}
	} else if (!strcasecmp(name, "_vio2sf_arm7_clockdown_level")) {
		if (!t->have_arm7_cd) {
			t->arm7_clockdown_level = (int)strtoul(value, &end, 10);
			t->have_arm7_cd = 1;
		}
	}
	return 0;
}

static int clamp_interp(int v)
{
	if (v < RESAMPLER_QUALITY_MIN)
		return RESAMPLER_QUALITY_MIN;
	if (v > RESAMPLER_QUALITY_MAX)
		return RESAMPLER_QUALITY_MAX;
	return v;
}

static int twosf_boot_core(twosf_state *s)
{
	int arm7_cd, arm9_cd;
	if (!s)
		return 0;
	if (s->core) {
		state_deinit(s->core);
		free(s->core);
		s->core = NULL;
	}
	s->core = (NDS_state *)calloc(1, sizeof(NDS_state));
	if (!s->core)
		return 0;
	if (state_init(s->core) != 0) {
		state_deinit(s->core);
		free(s->core);
		s->core = NULL;
		return 0;
	}
	s->core->dwInterpolation = (unsigned long)clamp_interp(s->interp);
	s->core->dwChannelMute = (unsigned long)(s->mute_mask & 0xFFFFu);
	arm7_cd = s->tags.arm7_clockdown_level ? s->tags.arm7_clockdown_level : s->tags.clockdown;
	arm9_cd = s->tags.arm9_clockdown_level ? s->tags.arm9_clockdown_level : s->tags.clockdown;
	s->core->initial_frames = s->tags.initial_frames;
	s->core->sync_type = s->tags.sync_type;
	s->core->arm7_clockdown_level = arm7_cd;
	s->core->arm9_clockdown_level = arm9_cd;
	if (s->rom && s->rom_size >= 4)
		state_setrom(s->core, s->rom, (u32)s->rom_size, 0);
	state_loadstate(s->core, s->save, (u32)s->save_size);
	if (s->resamp_l)
		resampler_clear(s->resamp_l);
	if (s->resamp_r)
		resampler_clear(s->resamp_r);
	s->dirty = 0;
	return 1;
}

static int twosf_ensure_loaded(twosf_state *s)
{
	twosf_loader_state load;
	psf_file_callbacks cb;
	int ver;
	if (!s)
		return 0;
	if (s->loaded == 1)
		return s->core != NULL;
	if (s->loaded < 0)
		return 0;

	memset(&load, 0, sizeof load);
	gc_psf_callbacks(&cb, &s->vfs);
	ver = psf_load(s->uri, &cb, 0x24, twosf_loader, &load, twosf_info_cb, &s->tags, 1, NULL, NULL);
	if (ver <= 0 || (!load.rom && !load.save)) {
		free(load.rom);
		free(load.save);
		s->loaded = -1;
		return 0;
	}
	s->rom = load.rom;
	s->rom_size = load.rom_size;
	s->save = load.save;
	s->save_size = load.save_size;
	gc_vfs_free(&s->vfs);

	if (s->rate != 44100) {
		if (!g_resampler_inited) {
			resampler_init();
			g_resampler_inited = 1;
		}
		s->resamp_l = resampler_create();
		s->resamp_r = resampler_create();
		if (!s->resamp_l || !s->resamp_r) {
			if (s->resamp_l) resampler_delete(s->resamp_l);
			if (s->resamp_r) resampler_delete(s->resamp_r);
			s->resamp_l = NULL;
			s->resamp_r = NULL;
			s->loaded = -1;
			return 0;
		}
		resampler_set_quality(s->resamp_l, RESAMPLER_QUALITY_SINC);
		resampler_set_quality(s->resamp_r, RESAMPLER_QUALITY_SINC);
		resampler_set_rate(s->resamp_l, 44100.0 / (double)s->rate);
		resampler_set_rate(s->resamp_r, 44100.0 / (double)s->rate);
	}

	if (!twosf_boot_core(s)) {
		s->loaded = -1;
		return 0;
	}
	s->loaded = 1;
	return 1;
}

extern "C" {

static int gc_2sf_can(gc_format fmt)
{
	return fmt == GC_FMT_2SF || fmt == GC_FMT_MINI2SF;
}

static gc_eng_state *gc_2sf_open(const unsigned char *data, size_t len, int rate,
                                 const gc_config *cfg)
{
	twosf_state *s;
	psf_file_callbacks cb;
	const char *uri = "tune.mini2sf";
	int ver;

	if (!data || len < 16 || data[0] != 'P' || data[1] != 'S' ||
	    data[2] != 'F' || data[3] != 0x24)
		return NULL;
	if (rate < 8000)
		rate = 44100;

	s = (twosf_state *)calloc(1, sizeof *s);
	if (!s)
		return NULL;
	s->tags.initial_frames = -1;
	s->rate = rate;
	s->interp = cfg ? clamp_interp(cfg->twosf_interpolation) : RESAMPLER_QUALITY_LINEAR;

	gc_vfs_init(&s->vfs);
	if (cfg && cfg->vfs_uri[0])
		uri = cfg->vfs_uri;
	copy_field(s->uri, sizeof s->uri, uri);
	if (cfg && cfg->vfs_dir[0])
		copy_field(s->vfs.dir, sizeof s->vfs.dir, cfg->vfs_dir);

	if (cfg && cfg->vfs && cfg->vfs->count > 0) {
		int i;
		for (i = 0; i < cfg->vfs->count; ++i) {
			const gc_vfs_file *f = &cfg->vfs->files[i];
			unsigned char *copy;
			if (!f->data || f->len == 0)
				continue;
			copy = (unsigned char *)malloc(f->len);
			if (!copy) {
				gc_vfs_free(&s->vfs);
				free(s);
				return NULL;
			}
			memcpy(copy, f->data, f->len);
			if (!gc_vfs_add(&s->vfs, f->name, copy, f->len))
				free(copy);
		}
	}
	if (!gc_vfs_find(&s->vfs, s->uri)) {
		unsigned char *copy = (unsigned char *)malloc(len);
		if (!copy) {
			gc_vfs_free(&s->vfs);
			free(s);
			return NULL;
		}
		memcpy(copy, data, len);
		if (!gc_vfs_add(&s->vfs, s->uri, copy, len)) {
			free(copy);
			gc_vfs_free(&s->vfs);
			free(s);
			return NULL;
		}
	}

	/* Fast tag-only pass so playlist GetFileInfo stays instant (no 36 MB ROM
	   or 23 MB SAVE inflate until playback starts). */
	gc_psf_callbacks(&cb, &s->vfs);
	ver = psf_load(s->uri, &cb, 0x24, NULL, NULL, twosf_info_cb, &s->tags, 0, NULL, NULL);
	if (ver <= 0) {
		gc_vfs_free(&s->vfs);
		free(s);
		return NULL;
	}
	if (s->tags.lib[0]) {
		/* Validate sibling .2sflib exists & inherit any library tags (e.g. _frames). */
		int lib_ver = psf_load(s->tags.lib, &cb, 0x24, NULL, NULL,
		                       twosf_info_cb, &s->tags, 0, NULL, NULL);
		if (lib_ver <= 0) {
			gc_vfs_free(&s->vfs);
			free(s);
			return NULL;
		}
	}

	s->length_ms = s->tags.length_ms;
	if (s->length_ms > 0) {
		if (s->tags.fade_ms > 0)
			s->length_ms += s->tags.fade_ms;
		if (s->length_ms > GC_CAP_MS)
			s->length_ms = GC_CAP_MS;
		if (gc_is_dummy_length_ms(s->length_ms))
			s->length_ms += 1;
	}
	gc_psf_lib_path(s->lib_path, sizeof s->lib_path,
	                cfg ? cfg->vfs_dir : "", s->tags.lib);
	return (gc_eng_state *)s;
}

static void gc_2sf_close(gc_eng_state *st)
{
	twosf_state *s = (twosf_state *)st;
	if (!s)
		return;
	if (s->core) {
		state_deinit(s->core);
		free(s->core);
	}
	if (s->resamp_l)
		resampler_delete(s->resamp_l);
	if (s->resamp_r)
		resampler_delete(s->resamp_r);
	free(s->rom);
	free(s->save);
	gc_vfs_free(&s->vfs);
	free(s);
}

static int gc_2sf_info(gc_eng_state *st, gc_info *out)
{
	twosf_state *s = (twosf_state *)st;
	if (!s || !out)
		return 0;
	memset(out, 0, sizeof *out);
	out->track_count = 1;
	out->start_track = 0;
	copy_field(out->game, sizeof out->game, s->tags.game);
	copy_field(out->artist, sizeof out->artist, s->tags.artist);
	copy_field(out->copyright, sizeof out->copyright, s->tags.copyright);
	copy_field(out->comment, sizeof out->comment, s->tags.comment);
	copy_field(out->ripper, sizeof out->ripper, s->tags.ripper);
	copy_field(out->system, sizeof out->system, "Nintendo DS");
	copy_field(out->lib_name, sizeof out->lib_name, s->tags.lib);
	copy_field(out->lib_path, sizeof out->lib_path, s->lib_path);
	copy_field(out->extra, sizeof out->extra,
	           "VIO2SF (kode54 / DeSmuME). Supports modern ROM-overlay and "
	           "legacy SAVE-state 2SF sets. Not in_vio2sf.dll.");
	if (s->tags.length_ms > 0)
		copy_field(out->length_src, sizeof out->length_src, "PSF tag");
	copy_field(out->tracks[0].title, sizeof out->tracks[0].title,
	           s->tags.title[0] ? s->tags.title : s->tags.game);
	out->tracks[0].duration_ms = s->length_ms;
	out->tracks[0].fade_ms = s->tags.fade_ms > 0 ? s->tags.fade_ms : 0;
	return 1;
}

static int gc_2sf_set_track(gc_eng_state *st, int track0)
{
	twosf_state *s = (twosf_state *)st;
	if (!s || track0 != 0)
		return -1;
	if (s->loaded == 1 && s->dirty) {
		if (!twosf_boot_core(s))
			return -1;
	}
	return 0;
}

static int gc_2sf_render(gc_eng_state *st, float *stereo, int frames)
{
	twosf_state *s = (twosf_state *)st;
	if (!s || !stereo || frames <= 0)
		return 0;
	if (!twosf_ensure_loaded(s))
		return 0;

	s->dirty = 1;
	if (s->rate == 44100 || !s->resamp_l || !s->resamp_r) {
		int16_t stack_buf[2048];
		int done = 0;
		while (done < frames) {
			int n = frames - done;
			int i;
			if (n > 1024)
				n = 1024;
			state_render(s->core, stack_buf, (unsigned int)n);
			for (i = 0; i < n * 2; ++i)
				stereo[done * 2 + i] = (float)stack_buf[i] / 32768.0f;
			done += n;
		}
		return frames;
	}

	{
		int16_t raw[128 * 2];
		int produced = 0;
		while (produced < frames) {
			int cl = resampler_get_sample_count(s->resamp_l);
			int cr = resampler_get_sample_count(s->resamp_r);
			int avail = cl < cr ? cl : cr;
			if (avail <= 0) {
				int fl = resampler_get_free_count(s->resamp_l);
				int fr = resampler_get_free_count(s->resamp_r);
				int want = fl < fr ? fl : fr;
				int i;
				if (want <= 0)
					break;
				if (want > 128)
					want = 128;
				state_render(s->core, raw, (unsigned int)want);
				for (i = 0; i < want; ++i) {
					resampler_write_sample(s->resamp_l, raw[i * 2]);
					resampler_write_sample(s->resamp_r, raw[i * 2 + 1]);
				}
				continue;
			}
			if (avail > frames - produced)
				avail = frames - produced;
			while (avail-- > 0) {
				stereo[produced * 2]     = resampler_get_sample_float(s->resamp_l) / 32768.0f;
				stereo[produced * 2 + 1] = resampler_get_sample_float(s->resamp_r) / 32768.0f;
				resampler_remove_sample(s->resamp_l, 0);
				resampler_remove_sample(s->resamp_r, 0);
				produced++;
			}
		}
		return produced;
	}
}

static int gc_2sf_seek(gc_eng_state *st, int ms)
{
	twosf_state *s = (twosf_state *)st;
	int64_t left;
	int16_t dump[1024 * 2];
	if (!s)
		return -1;
	if (!twosf_ensure_loaded(s))
		return -1;
	if (!twosf_boot_core(s))
		return -1;
	if (ms <= 0)
		return 0;
	s->dirty = 1;
	left = (int64_t)ms * 44100 / 1000;
	while (left > 0) {
		unsigned int n = left > 1024 ? 1024u : (unsigned int)left;
		state_render(s->core, dump, n);
		left -= (int64_t)n;
	}
	return ms;
}

static int gc_2sf_len(gc_eng_state *st, int track0)
{
	twosf_state *s = (twosf_state *)st;
	(void)track0;
	return s ? s->length_ms : 0;
}

static int gc_2sf_mute(gc_eng_state *st, const unsigned char mute[GC_MAX_CHANNELS],
                       const float level[GC_MAX_CHANNELS])
{
	twosf_state *s = (twosf_state *)st;
	uint32_t mask = 0;
	int i;
	(void)level;
	if (!s || !mute)
		return 0;
	for (i = 0; i < 16 && i < GC_MAX_CHANNELS; ++i) {
		if (mute[i])
			mask |= (1u << i);
	}
	s->mute_mask = mask;
	if (s->core)
		s->core->dwChannelMute = (unsigned long)mask;
	return 1;
}

static int gc_2sf_mixer(gc_eng_state *st, const gc_config *cfg)
{
	twosf_state *s = (twosf_state *)st;
	if (!s || !cfg)
		return 0;
	s->interp = clamp_interp(cfg->twosf_interpolation);
	if (s->core)
		s->core->dwInterpolation = (unsigned long)s->interp;
	return gc_2sf_mute(st, cfg->mute, cfg->chan_level);
}

static int gc_2sf_voices(gc_eng_state *st)
{
	(void)st;
	return 16;
}

static const char *gc_2sf_vname(gc_eng_state *st, int i)
{
	static const char *n[16] = {
		"SPU 1",  "SPU 2",  "SPU 3",  "SPU 4",
		"SPU 5",  "SPU 6",  "SPU 7",  "SPU 8",
		"SPU 9",  "SPU 10", "SPU 11", "SPU 12",
		"SPU 13", "SPU 14", "SPU 15", "SPU 16"
	};
	(void)st;
	if (i < 0 || i >= 16)
		return "";
	return n[i];
}

static int gc_2sf_live(gc_eng_state *st, gc_live_state *out)
{
	twosf_state *s = (twosf_state *)st;
	int i, ci;
	if (!s || !out)
		return 0;
	ci = out->chip_count++;
	snprintf(out->chips[ci].name, sizeof out->chips[ci].name, "NDS SPU");
	out->chips[ci].color_id = 2;
	out->chips[ci].ch_count = 16;
	for (i = 0; i < 16 && out->ch_count < GC_MAX_LIVE_CH; ++i) {
		gc_ch_status *c = &out->ch[out->ch_count++];
		int status = 0, vol = 0, dshift = 0, pan = 64, fmt = 0, timer = 0, duty = 0;
		memset(c, 0, sizeof *c);
		snprintf(c->name, sizeof c->name, "S%02d", i + 1);
		c->chip_idx = (uint8_t)ci;
		c->mute_slot = (int8_t)i;
		c->inst = -1;
		c->vol_raw = 0xFF;
		if (s->core && vio2sf_get_spu_ch(s->core, i, &status, &vol, &dshift,
		                                 &pan, &fmt, &timer, &duty)) {
			int playing = (status == 1);
			int shift = dshift == 3 ? 4 : dshift;
			int eff_vol = (vol & 127) >> shift;
			double period = (double)(0x10000 - (timer & 0xFFFF));
			double srate = period > 0.0 ? (16756991.0 / period) : 0.0;
			c->key_on = (uint8_t)(playing && eff_vol > 0);
			if (fmt == 3 && i >= 8 && i <= 13) {
				double hz = srate / 8.0;
				c->kind = GC_CH_KIND_TONE;
				c->inst = (int16_t)(duty & 7);
				if (c->key_on) {
					c->note = (int16_t)gc_hz_to_note(hz);
					c->freq_hz = (hz < 65535.0) ? (uint16_t)(hz + 0.5) : 0;
				}
			} else if (fmt == 3 && i >= 14) {
				c->kind = GC_CH_KIND_NOISE;
				c->inst = (int16_t)((timer >> 8) & 0xFF);
				if (c->key_on && srate < 65535.0)
					c->freq_hz = (uint16_t)(srate + 0.5);
			} else {
				/* PCM8 (0), PCM16 (1), ADPCM (2): show relative pitch note from sample rate (C4=8363Hz) */
				c->kind = GC_CH_KIND_PCM;
				c->inst = (int16_t)fmt;
				if (c->key_on && srate > 200.0) {
					double rel_hz = 261.625565 * (srate / 8363.0);
					c->note = (int16_t)gc_hz_to_note(rel_hz);
					c->freq_hz = (srate < 65535.0) ? (uint16_t)(srate + 0.5) : 0;
				}
			}
			c->vol_raw = (uint8_t)(eff_vol > 127 ? 127 : eff_vol);
			c->vol = c->key_on ? (uint8_t)((eff_vol * 255) / 127) : 0;
			c->vu = c->key_on ? (uint8_t)(c->vol < 24 ? 24 : c->vol) : 0;
		}
	}
	return 1;
}

static const gc_eng_ops ops = {
	"VIO2SF",
	GC_ENG_2SF,
	gc_2sf_can,
	gc_2sf_open,
	gc_2sf_close,
	gc_2sf_info,
	gc_2sf_set_track,
	gc_2sf_render,
	gc_2sf_seek,
	gc_2sf_len,
	gc_2sf_mute,
	gc_2sf_mixer,
	gc_2sf_voices,
	gc_2sf_vname,
	NULL,
	NULL,
	NULL,
	NULL,
	gc_2sf_live
};

const gc_eng_ops *gc_eng_2sf(void)
{
	return &ops;
}

} /* extern "C" */
