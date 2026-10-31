#include "measure.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

#define GC_MEAS_CONFIRM_MS   4000
#define GC_MEAS_TAIL_MS       400
#define GC_MEAS_MAX_SIG      16384
#define GC_MEAS_MATCH_NUM      17
#define GC_MEAS_MATCH_DEN      20 /* 85% of confirm windows must be close */

/* 8 time-slices of mean-abs, 4 bits each. Coarse 5-bit peak/energy/ZC
   treated a 20ms Game Boy bar as a whole-song loop (Xtreme song 8). */
static uint32_t window_sig(const float *st, int n)
{
	int b, i, n8;
	uint32_t h = 0;
	if (n < 8)
		return 0;
	n8 = n / 8;
	if (n8 < 1)
		n8 = 1;
	for (b = 0; b < 8; ++b) {
		float e = 0.0f;
		int a = b * n8;
		int z = (b == 7) ? n : (b + 1) * n8;
		unsigned q;
		if (z > n)
			z = n;
		if (z <= a)
			continue;
		for (i = a; i < z; ++i) {
			float m = 0.5f * (st[i * 2] + st[i * 2 + 1]);
			if (m < 0.0f)
				m = -m;
			e += m;
		}
		e /= (float)(z - a);
		q = (unsigned)(e * 15.0f + 0.5f);
		if (q > 15)
			q = 15;
		h |= q << (b * 4);
	}
	return h;
}

static int is_hush(uint32_t sig)
{
	return sig == 0;
}

static int sig_close(uint32_t a, uint32_t b)
{
	int i, bad = 0;
	for (i = 0; i < 8; ++i) {
		int da = (int)((a >> (4 * i)) & 15u);
		int db = (int)((b >> (4 * i)) & 15u);
		int d = da - db;
		if (d < 0)
			d = -d;
		if (d > 2)
			bad++;
	}
	return bad <= 1;
}

static int run_match(const uint32_t *sig, int ia, int ib, int nneed)
{
	int j, hit = 0;
	if (!sig || nneed < 2 || ia < nneed - 1 || ib < nneed - 1)
		return 0;
	for (j = 0; j < nneed; ++j) {
		if (sig_close(sig[ia - j], sig[ib - j]))
			hit++;
	}
	return hit * GC_MEAS_MATCH_DEN >= nneed * GC_MEAS_MATCH_NUM;
}

/* Shape of the loudness contour, not “each 20ms bar is similarly loud”. */
static float env_corr(const uint32_t *sig, int ia, int ib, int nneed)
{
	double m0 = 0.0, m1 = 0.0, num = 0.0, d0 = 0.0, d1 = 0.0;
	int j;
	if (!sig || nneed < 8 || ia < nneed - 1 || ib < nneed - 1)
		return 0.0f;
	for (j = 0; j < nneed; ++j) {
		int b, s0 = 0, s1 = 0;
		for (b = 0; b < 8; ++b) {
			s0 += (int)((sig[ia - j] >> (4 * b)) & 15u);
			s1 += (int)((sig[ib - j] >> (4 * b)) & 15u);
		}
		m0 += (double)s0;
		m1 += (double)s1;
	}
	m0 /= (double)nneed;
	m1 /= (double)nneed;
	for (j = 0; j < nneed; ++j) {
		int b, s0 = 0, s1 = 0;
		double a, c;
		for (b = 0; b < 8; ++b) {
			s0 += (int)((sig[ia - j] >> (4 * b)) & 15u);
			s1 += (int)((sig[ib - j] >> (4 * b)) & 15u);
		}
		a = (double)s0 - m0;
		c = (double)s1 - m1;
		num += a * c;
		d0 += a * a;
		d1 += c * c;
	}
	if (d0 < 8.0 || d1 < 8.0)
		return 0.0f;
	return (float)(num / sqrt(d0 * d1));
}

/* Confident lengths only: one-loop (>=15s) or short SFX silence-end (<15s). */
static int confident_ms(int ms, int from_loop)
{
	if (ms < GC_MEAS_MIN_SANE_MS)
		return 0;
	if (from_loop)
		return ms >= GC_MEAS_MIN_LOOP_MS ? ms : 0;
	/* Silence / song-end path — SFX / one-shots only. */
	if (ms >= GC_MEAS_SFX_MAX_MS)
		return 0;
	return ms;
}

int gc_measure_pcm_ms(const gc_eng_ops *ops, gc_eng_state *eng,
                      int track0, int rate, int cap_ms, int fade_ms)
{
	float *buf;
	uint32_t *sig;
	int *when;
	int win, nsig = 0, heard = 0, last_peak = 0, silent_ms = 0;
	int played = 0, got, i, nneed;
	int result = 0, best_period = 0, best_end = 0, from_loop = 0;

	if (!ops || !ops->render || !eng || rate < 8000 || cap_ms < 500)
		return 0;
	if (ops->set_track && ops->set_track(eng, track0) != 0)
		return 0;

	win = rate / 50;
	if (win < 64)
		win = 64;
	if (win > 2048)
		win = 2048;
	nneed = (GC_MEAS_CONFIRM_MS * 50) / 1000;
	if (nneed < 8)
		nneed = 8;
	buf = (float *)malloc((size_t)win * 2u * sizeof(float));
	sig = (uint32_t *)malloc((size_t)GC_MEAS_MAX_SIG * sizeof(uint32_t));
	when = (int *)malloc((size_t)GC_MEAS_MAX_SIG * sizeof(int));
	if (!buf || !sig || !when) {
		free(buf);
		free(sig);
		free(when);
		return 0;
	}

	while (played < cap_ms) {
		uint32_t s;
		got = ops->render(eng, buf, win);
		if (got <= 0) {
			if (heard) {
				result = last_peak + (fade_ms > 0 ? fade_ms : GC_MEAS_TAIL_MS);
				if (result < last_peak + GC_MEAS_TAIL_MS)
					result = last_peak + GC_MEAS_TAIL_MS;
			}
			break;
		}
		played += (int)((int64_t)got * 1000 / rate);
		s = window_sig(buf, got);
		if (!heard) {
			if (is_hush(s))
				continue;
			heard = 1;
			last_peak = played;
			silent_ms = 0;
		} else if (is_hush(s)) {
			silent_ms += (int)((int64_t)got * 1000 / rate);
			if (silent_ms >= GC_MEAS_SILENCE_MS) {
				result = last_peak + (fade_ms > 0 ? fade_ms : GC_MEAS_TAIL_MS);
				break;
			}
		} else {
			last_peak = played;
			silent_ms = 0;
		}
		if (nsig >= GC_MEAS_MAX_SIG)
			continue;
		sig[nsig] = s;
		when[nsig] = played;
		/* Every ~100ms is enough; every 20ms window is too slow. */
		if (nsig >= nneed && (nsig % 5) == 0) {
			int max_period = (cap_ms - GC_MEAS_CONFIRM_MS) / 2;
			for (i = nsig - 1; i >= nneed - 1; --i) {
				int period = when[nsig] - when[i];
				int j, back;
				if (period < GC_MEAS_MIN_LOOP_MS)
					continue;
				if (period > max_period)
					break;
				if (period <= best_period + 1000)
					continue;
				if (!sig_close(s, sig[i]))
					continue;
				{
					int need = nneed;
					float thr = 0.80f;
					/* Stage themes need a long, strict match
					   on two cycles. A 4s “similarly loud”
					   pair is not a loop (Xtreme song 8). */
					if (period >= 30000) {
						need = (12000 * 50) / 1000;
						thr = 0.90f;
					}
					if (i < need - 1 || nsig < need)
						continue;
					if (!run_match(sig, nsig, i, need))
						continue;
					if (env_corr(sig, nsig, i, need) < thr)
						continue;
					back = 0;
					for (j = i - 1; j >= need - 1; --j) {
						int p2 = when[i] - when[j];
						if (p2 < period - 80)
							continue;
						if (p2 > period + 80)
							break;
						if (run_match(sig, i, j, need) &&
						    env_corr(sig, i, j, need) >= thr) {
							back = 1;
							break;
						}
					}
					if (!back)
						continue;
				}
				/* Keep the longest confirmed period. */
				if (period > best_period + 1000) {
					best_period = period;
					best_end = when[nsig];
				}
			}
		}
		nsig++;
	}
	if (best_end > 0) {
		int body = best_end - best_period;
		int loop_ms;
		if (body < best_period)
			body = best_period;
		loop_ms = body + (fade_ms > 0 ? fade_ms : 0);
		/* A real hush after audio is a one-shot ending. Do not replace
		   it with a shorter false phrase-loop (Batman Game Over). */
		if (result <= 0 || loop_ms > result) {
			result = loop_ms;
			from_loop = 1;
		}
	}
	/* Still playing at the cap: unproven, so 0 and the caller keeps the
	   10-min placeholder (no invented 45s phrase, Xtreme 8). */

	free(buf);
	free(sig);
	free(when);
	if (ops->set_track)
		ops->set_track(eng, track0);
	if (result > cap_ms + (fade_ms > 0 ? fade_ms : 0))
		result = cap_ms + (fade_ms > 0 ? fade_ms : 0);
	result = confident_ms(result, from_loop);
	if (gc_is_dummy_length_ms(result))
		result += 1;
	return result;
}
