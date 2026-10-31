#include "nsfe_write.h"

#include <stdlib.h>
#include <string.h>

static void put_le16(unsigned char *p, unsigned v)
{
	p[0] = (unsigned char)v;
	p[1] = (unsigned char)(v >> 8);
}

static void put_le32(unsigned char *p, unsigned v)
{
	p[0] = (unsigned char)v;
	p[1] = (unsigned char)(v >> 8);
	p[2] = (unsigned char)(v >> 16);
	p[3] = (unsigned char)(v >> 24);
}

static unsigned le32(const unsigned char *p)
{
	return (unsigned)p[0] | ((unsigned)p[1] << 8) |
	       ((unsigned)p[2] << 16) | ((unsigned)p[3] << 24);
}

static unsigned le16(const unsigned char *p)
{
	return (unsigned)p[0] | ((unsigned)p[1] << 8);
}

struct nsfe_src {
	int load, init, play;
	int pal_ntsc, chips, songs, start0;
	int nsf2_bits;
	unsigned char bank[8];
	int has_bank;
	int rate_ntsc, rate_pal, rate_dendy;
	int has_rate;
	unsigned char *data;
	size_t data_n;
	char title[GC_MAX_TITLE];
	char artist[GC_MAX_TITLE];
	char copyright[GC_MAX_TITLE];
	char ripper[GC_MAX_TITLE];
	char tlbl[GC_MAX_TRACKS][GC_MAX_TITLE];
};

static void copy_z(char *dst, size_t cap, const char *src)
{
	size_t n;
	if (!dst || cap < 1)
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

static size_t nsf_body_end(const unsigned char *d, size_t n)
{
	unsigned suf;
	if (n < 0x80)
		return 0;
	if (d[5] >= 2) {
		suf = (unsigned)d[0x7D] | ((unsigned)d[0x7E] << 8) |
		      ((unsigned)d[0x7F] << 16);
		if (suf > 0 && 0x80 + suf <= n)
			return 0x80 + suf;
	}
	return n;
}

static int parse_nsf(const unsigned char *d, size_t n, struct nsfe_src *s)
{
	size_t end, body;
	int i;
	if (!d || n < 0x80 || memcmp(d, "NESM", 4) != 0)
		return 0;
	memset(s, 0, sizeof *s);
	s->load = (int)le16(d + 8);
	s->init = (int)le16(d + 10);
	s->play = (int)le16(d + 12);
	s->songs = d[6] > 0 ? (int)d[6] : 1;
	s->start0 = d[7] > 0 ? (int)d[7] - 1 : 0;
	s->pal_ntsc = d[0x7A];
	s->chips = d[0x7B];
	s->nsf2_bits = d[5] >= 2 ? d[0x7C] : 0;
	memcpy(s->bank, d + 0x70, 8);
	for (i = 0; i < 8; ++i) {
		if (s->bank[i])
			s->has_bank = 1;
	}
	s->rate_ntsc = (int)le16(d + 0x6E);
	s->rate_pal = (int)le16(d + 0x78);
	s->rate_dendy = s->rate_pal;
	s->has_rate = (s->rate_ntsc > 0 || s->rate_pal > 0);
	{
		char tmp[33];
		memcpy(tmp, d + 0x0E, 32);
		tmp[32] = '\0';
		copy_z(s->title, sizeof s->title, tmp);
		memcpy(tmp, d + 0x2E, 32);
		tmp[32] = '\0';
		copy_z(s->artist, sizeof s->artist, tmp);
		memcpy(tmp, d + 0x4E, 32);
		tmp[32] = '\0';
		copy_z(s->copyright, sizeof s->copyright, tmp);
	}
	end = nsf_body_end(d, n);
	body = end > 0x80 ? end - 0x80 : 0;
	if (body < 1)
		return 0;
	s->data = (unsigned char *)malloc(body);
	if (!s->data)
		return 0;
	memcpy(s->data, d + 0x80, body);
	s->data_n = body;
	return 1;
}

static int parse_nsfe(const unsigned char *d, size_t n, struct nsfe_src *s)
{
	size_t off;
	if (!d || n < 12 || memcmp(d, "NSFE", 4) != 0)
		return 0;
	memset(s, 0, sizeof *s);
	s->songs = 1;
	off = 4;
	while (off + 8 <= n) {
		unsigned sz = le32(d + off);
		const unsigned char *chunk = d + off + 8;
		char id[5];
		if (off + 8 + sz > n)
			break;
		memcpy(id, d + off + 4, 4);
		id[4] = '\0';
		if (strcmp(id, "NEND") == 0)
			break;
		if (strcmp(id, "INFO") == 0 && sz >= 10) {
			s->load = (int)le16(chunk + 0);
			s->init = (int)le16(chunk + 2);
			s->play = (int)le16(chunk + 4);
			s->pal_ntsc = chunk[6];
			s->chips = chunk[7];
			s->songs = chunk[8] > 0 ? chunk[8] : 1;
			s->start0 = chunk[9];
		} else if (strcmp(id, "DATA") == 0 && sz > 0) {
			free(s->data);
			s->data = (unsigned char *)malloc(sz);
			if (!s->data)
				return 0;
			memcpy(s->data, chunk, sz);
			s->data_n = sz;
		} else if (strcmp(id, "BANK") == 0) {
			unsigned i;
			memset(s->bank, 0, 8);
			for (i = 0; i < 8 && i < sz; ++i)
				s->bank[i] = chunk[i];
			s->has_bank = 1;
		} else if (strcmp(id, "RATE") == 0) {
			if (sz >= 2)
				s->rate_ntsc = (int)le16(chunk);
			if (sz >= 4)
				s->rate_pal = (int)le16(chunk + 2);
			if (sz >= 6)
				s->rate_dendy = (int)le16(chunk + 4);
			else
				s->rate_dendy = s->rate_pal;
			s->has_rate = 1;
		} else if (strcmp(id, "NSF2") == 0 && sz >= 1) {
			s->nsf2_bits = chunk[0];
		} else if (strcmp(id, "auth") == 0) {
			size_t p = 0;
			int field = 0;
			while (p < sz && field < 4) {
				const char *str = (const char *)chunk + p;
				size_t sl = 0;
				while (p + sl < sz && chunk[p + sl] != 0)
					sl++;
				if (field == 0)
					copy_z(s->title, sizeof s->title, str);
				else if (field == 1)
					copy_z(s->artist, sizeof s->artist, str);
				else if (field == 2)
					copy_z(s->copyright, sizeof s->copyright, str);
				else
					copy_z(s->ripper, sizeof s->ripper, str);
				p += sl + (p + sl < sz ? 1 : 0);
				field++;
			}
		} else if (strcmp(id, "tlbl") == 0) {
			size_t p = 0;
			int t = 0;
			while (p < sz && t < GC_MAX_TRACKS) {
				const char *str = (const char *)chunk + p;
				size_t sl = 0;
				while (p + sl < sz && chunk[p + sl] != 0)
					sl++;
				copy_z(s->tlbl[t], sizeof s->tlbl[t], str);
				p += sl + (p + sl < sz ? 1 : 0);
				t++;
			}
		}
		off += 8 + sz;
	}
	return s->data && s->data_n > 0;
}

struct wr {
	unsigned char *p;
	size_t n, cap;
};

static int wr_need(struct wr *w, size_t add)
{
	unsigned char *np;
	size_t cap;
	if (w->n + add <= w->cap)
		return 1;
	cap = w->cap ? w->cap : 4096;
	while (w->n + add > cap)
		cap *= 2;
	np = (unsigned char *)realloc(w->p, cap);
	if (!np)
		return 0;
	w->p = np;
	w->cap = cap;
	return 1;
}

static int wr_raw(struct wr *w, const void *b, size_t n)
{
	if (!wr_need(w, n))
		return 0;
	if (n)
		memcpy(w->p + w->n, b, n);
	w->n += n;
	return 1;
}

static int wr_chunk(struct wr *w, const char *id, const void *b, size_t n)
{
	unsigned char hdr[8];
	put_le32(hdr, (unsigned)n);
	memcpy(hdr + 4, id, 4);
	return wr_raw(w, hdr, 8) && wr_raw(w, b, n);
}

static int wr_zstr(struct wr *w, const char *s)
{
	size_t n = s ? strlen(s) : 0;
	return wr_raw(w, s ? s : "", n) && wr_raw(w, "", 1);
}

static void split_play_fade(const gc_track_info *tr, int def_fade,
                            int *play, int *fade)
{
	int dur = tr && tr->duration_ms > 0 ? tr->duration_ms : 0;
	int f = 0;
	if (tr && tr->fade_ms > 0)
		f = tr->fade_ms;
	else if (def_fade > 0)
		f = def_fade;
	if (dur > f && f > 0)
		*play = dur - f;
	else
		*play = dur;
	*fade = f;
	if (*play < 1 && dur > 0)
		*play = dur;
}

int gc_nsfe_build(const unsigned char *in, size_t in_n, const gc_info *inf,
                  int fade_ms, unsigned char **out, size_t *out_n)
{
	struct nsfe_src src;
	struct wr w;
	unsigned char info[10], *times = NULL, *fades = NULL;
	int ntr, i, ok = 0;
	size_t auth_n, tlbl_n;
	char *auth = NULL, *tlbl = NULL;

	if (!in || !out || !out_n)
		return 0;
	*out = NULL;
	*out_n = 0;
	memset(&src, 0, sizeof src);
	memset(&w, 0, sizeof w);
	if (in_n >= 4 && memcmp(in, "NSFE", 4) == 0) {
		if (!parse_nsfe(in, in_n, &src))
			goto done;
	} else if (!parse_nsf(in, in_n, &src))
		goto done;

	ntr = inf && inf->track_count > 0 ? inf->track_count : src.songs;
	if (ntr < 1)
		ntr = src.songs > 0 ? src.songs : 1;
	if (ntr > GC_MAX_TRACKS)
		ntr = GC_MAX_TRACKS;
	if (inf) {
		if (inf->game[0])
			copy_z(src.title, sizeof src.title, inf->game);
		if (inf->artist[0])
			copy_z(src.artist, sizeof src.artist, inf->artist);
		if (inf->copyright[0])
			copy_z(src.copyright, sizeof src.copyright, inf->copyright);
		if (inf->ripper[0])
			copy_z(src.ripper, sizeof src.ripper, inf->ripper);
		for (i = 0; i < ntr; ++i) {
			if (inf->tracks[i].title[0])
				copy_z(src.tlbl[i], sizeof src.tlbl[i],
				       inf->tracks[i].title);
		}
		if (inf->nsf_has_bank) {
			memcpy(src.bank, inf->nsf_bank, 8);
			src.has_bank = 1;
		}
		if (inf->nsf2_bits)
			src.nsf2_bits = inf->nsf2_bits;
	}
	if (src.songs < ntr)
		src.songs = ntr;

	times = (unsigned char *)malloc((size_t)ntr * 4u);
	fades = (unsigned char *)malloc((size_t)ntr * 4u);
	if (!times || !fades)
		goto done;
	for (i = 0; i < ntr; ++i) {
		int play = 0, fade = 0;
		if (inf)
			split_play_fade(&inf->tracks[i], fade_ms, &play, &fade);
		put_le32(times + (size_t)i * 4u, (unsigned)play);
		put_le32(fades + (size_t)i * 4u, (unsigned)fade);
	}

	put_le16(info + 0, (unsigned)src.load);
	put_le16(info + 2, (unsigned)src.init);
	put_le16(info + 4, (unsigned)src.play);
	info[6] = (unsigned char)src.pal_ntsc;
	info[7] = (unsigned char)src.chips;
	info[8] = (unsigned char)src.songs;
	info[9] = (unsigned char)(src.start0 < 0 ? 0 : src.start0);

	if (!wr_raw(&w, "NSFE", 4) ||
	    !wr_chunk(&w, "INFO", info, 10) ||
	    !wr_chunk(&w, "DATA", src.data, src.data_n))
		goto done;
	if (src.has_bank && !wr_chunk(&w, "BANK", src.bank, 8))
		goto done;
	if (src.has_rate) {
		unsigned char rate[6];
		put_le16(rate + 0, (unsigned)src.rate_ntsc);
		put_le16(rate + 2, (unsigned)src.rate_pal);
		put_le16(rate + 4, (unsigned)src.rate_dendy);
		if (!wr_chunk(&w, "RATE", rate, 6))
			goto done;
	}
	if (src.nsf2_bits) {
		unsigned char b = (unsigned char)src.nsf2_bits;
		if (!wr_chunk(&w, "NSF2", &b, 1))
			goto done;
	}
	auth_n = strlen(src.title) + strlen(src.artist) + strlen(src.copyright) +
	         strlen(src.ripper) + 4;
	auth = (char *)malloc(auth_n);
	if (!auth)
		goto done;
	{
		char *ap = auth;
		size_t k;
		k = strlen(src.title) + 1;
		memcpy(ap, src.title, k);
		ap += k;
		k = strlen(src.artist) + 1;
		memcpy(ap, src.artist, k);
		ap += k;
		k = strlen(src.copyright) + 1;
		memcpy(ap, src.copyright, k);
		ap += k;
		k = strlen(src.ripper) + 1;
		memcpy(ap, src.ripper, k);
	}
	if (!wr_chunk(&w, "auth", auth, auth_n))
		goto done;
	if (!wr_chunk(&w, "time", times, (size_t)ntr * 4u) ||
	    !wr_chunk(&w, "fade", fades, (size_t)ntr * 4u))
		goto done;
	tlbl_n = 0;
	for (i = 0; i < ntr; ++i)
		tlbl_n += strlen(src.tlbl[i]) + 1;
	if (tlbl_n > (size_t)ntr) {
		tlbl = (char *)malloc(tlbl_n);
		if (!tlbl)
			goto done;
		{
			char *tp = tlbl;
			for (i = 0; i < ntr; ++i) {
				size_t k = strlen(src.tlbl[i]) + 1;
				memcpy(tp, src.tlbl[i], k);
				tp += k;
			}
		}
		if (!wr_chunk(&w, "tlbl", tlbl, tlbl_n))
			goto done;
	}
	if (!wr_chunk(&w, "NEND", NULL, 0))
		goto done;
	*out = w.p;
	*out_n = w.n;
	w.p = NULL;
	ok = 1;

done:
	free(src.data);
	free(times);
	free(fades);
	free(auth);
	free(tlbl);
	free(w.p);
	return ok;
}
