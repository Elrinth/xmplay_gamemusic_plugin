#ifdef _WIN32
#include "tracker_vis.h"
#include "probe.h"

#include <stdio.h>
#include <string.h>

static const COLORREF kChipColors[8] = {
	RGB(56, 189, 248),  /* 0: cyan   (2A03 / GB DMG / GBA PSG / AY) */
	RGB(245, 158, 11),  /* 1: amber  (FDS / HuC6280 / GBA DMA) */
	RGB(52, 211, 153),  /* 2: emerald (VRC6 / NDS SPU / SCC) */
	RGB(167, 139, 250), /* 3: violet (MMC5 / SPC700) */
	RGB(251, 113, 133), /* 4: rose   (N163 / SN76489) */
	RGB(96, 165, 250),  /* 5: sky    (VRC7 / YM2413) */
	RGB(163, 230, 53),  /* 6: lime   (5B / FME-07) */
	RGB(232, 121, 249)  /* 7: magenta (Mapper 666 / DMC2) */
};

static COLORREF blend_rgb(COLORREF a, COLORREF b, int num, int den)
{
	int r = (GetRValue(a) * (den - num) + GetRValue(b) * num) / den;
	int g = (GetGValue(a) * (den - num) + GetGValue(b) * num) / den;
	int bl = (GetBValue(a) * (den - num) + GetBValue(b) * num) / den;
	return RGB(r < 0 ? 0 : (r > 255 ? 255 : r),
	           g < 0 ? 0 : (g > 255 ? 255 : g),
	           bl < 0 ? 0 : (bl > 255 ? 255 : bl));
}

static void fill_rect_rgb(HDC dc, int x0, int y0, int x1, int y1, COLORREF col)
{
	if (x1 <= x0 || y1 <= y0)
		return;
	HBRUSH br = CreateSolidBrush(col);
	RECT rc = { x0, y0, x1, y1 };
	FillRect(dc, &rc, br);
	DeleteObject(br);
}

static void frame_rect_rgb(HDC dc, int x0, int y0, int x1, int y1, COLORREF col)
{
	if (x1 <= x0 || y1 <= y0)
		return;
	HBRUSH br = CreateSolidBrush(col);
	RECT rc = { x0, y0, x1, y1 };
	FrameRect(dc, &rc, br);
	DeleteObject(br);
}

static void draw_hline(HDC dc, int x0, int x1, int y, COLORREF col)
{
	fill_rect_rgb(dc, x0, y, x1, y + 1, col);
}

static void draw_vline(HDC dc, int x, int y0, int y1, COLORREF col)
{
	fill_rect_rgb(dc, x, y0, x + 1, y1, col);
}

static void ensure_fonts(gc_vis_ctx *v)
{
	if (!v->font_ui) {
		v->font_ui = CreateFontA(-11, 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE,
		                         DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
		                         CLEARTYPE_QUALITY, DEFAULT_PITCH | FF_SWISS, "Segoe UI");
	}
	if (!v->font_ui_bold) {
		v->font_ui_bold = CreateFontA(-11, 0, 0, 0, FW_SEMIBOLD, FALSE, FALSE, FALSE,
		                              DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
		                              CLEARTYPE_QUALITY, DEFAULT_PITCH | FF_SWISS, "Segoe UI");
	}
	if (!v->font_mono) {
		v->font_mono = CreateFontA(-12, 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE,
		                           DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
		                           CLEARTYPE_QUALITY, FIXED_PITCH | FF_MODERN, "Consolas");
	}
	if (!v->font_mono_bold) {
		v->font_mono_bold = CreateFontA(-12, 0, 0, 0, FW_BOLD, FALSE, FALSE, FALSE,
		                                DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
		                                CLEARTYPE_QUALITY, FIXED_PITCH | FF_MODERN, "Consolas");
	}
}

static HDC ensure_backbuf(gc_vis_ctx *v, HDC dst, int w, int h)
{
	if (w < 1) w = 1;
	if (h < 1) h = 1;
	if (v->mem_dc && v->mem_bmp && v->bmp_w == w && v->bmp_h == h)
		return v->mem_dc;
	if (v->mem_dc) {
		if (v->old_bmp) SelectObject(v->mem_dc, v->old_bmp);
		if (v->mem_bmp) DeleteObject(v->mem_bmp);
		DeleteDC(v->mem_dc);
		v->mem_dc = NULL;
		v->mem_bmp = NULL;
		v->old_bmp = NULL;
	}
	v->mem_dc = CreateCompatibleDC(dst);
	if (!v->mem_dc)
		return NULL;
	v->mem_bmp = CreateCompatibleBitmap(dst, w, h);
	if (!v->mem_bmp) {
		DeleteDC(v->mem_dc);
		v->mem_dc = NULL;
		return NULL;
	}
	v->old_bmp = (HBITMAP)SelectObject(v->mem_dc, v->mem_bmp);
	v->bmp_w = w;
	v->bmp_h = h;
	return v->mem_dc;
}

void gc_vis_init(gc_vis_ctx *v)
{
	if (!v)
		return;
	memset(v, 0, sizeof *v);
	v->mode = GC_VIS_MODE_SPLIT;
}

void gc_vis_free(gc_vis_ctx *v)
{
	if (!v)
		return;
	if (v->mem_dc) {
		if (v->old_bmp) SelectObject(v->mem_dc, v->old_bmp);
		if (v->mem_bmp) DeleteObject(v->mem_bmp);
		DeleteDC(v->mem_dc);
	}
	if (v->font_ui) DeleteObject(v->font_ui);
	if (v->font_ui_bold) DeleteObject(v->font_ui_bold);
	if (v->font_mono) DeleteObject(v->font_mono);
	if (v->font_mono_bold) DeleteObject(v->font_mono_bold);
	memset(v, 0, sizeof *v);
}

void gc_vis_set_colors(gc_vis_ctx *v, const DWORD colors[3])
{
	if (!v || !colors)
		return;
	v->skin_colors[0] = colors[0];
	v->skin_colors[1] = colors[1];
	v->skin_colors[2] = colors[2];
	v->have_skin = 1;
}

static void add_hit_ch(gc_vis_ctx *v, int x0, int y0, int x1, int y1, int slot)
{
	if (!v || slot < 0 || v->hit_ch_count >= GC_MAX_LIVE_CH)
		return;
	v->hit_ch[v->hit_ch_count].rc.left = x0;
	v->hit_ch[v->hit_ch_count].rc.top = y0;
	v->hit_ch[v->hit_ch_count].rc.right = x1;
	v->hit_ch[v->hit_ch_count].rc.bottom = y1;
	v->hit_ch[v->hit_ch_count].mute_slot = slot;
	v->hit_ch_count++;
}

static void draw_text_clipped(HDC dc, const char *s, int x0, int y0, int x1, int y1,
                              COLORREF col, UINT fmt)
{
	if (!s || !s[0] || x1 <= x0 || y1 <= y0)
		return;
	RECT rc = { x0, y0, x1, y1 };
	SetTextColor(dc, col);
	DrawTextA(dc, s, -1, &rc, fmt | DT_SINGLELINE | DT_NOPREFIX | DT_END_ELLIPSIS);
}

static void render_chips_view(gc_vis_ctx *v, HDC dc, int w, int y_top, int y_bot,
                              const gc_live_state *live)
{
	int nch = live->ch_count;
	int avail_h = y_bot - y_top;
	int cols, rows_per_col, col_w, row_h, i;
	if (avail_h < 16 || nch <= 0)
		return;

	row_h = 18;
	rows_per_col = avail_h / row_h;
	if (rows_per_col < 1) rows_per_col = 1;
	cols = (nch + rows_per_col - 1) / rows_per_col;
	if (cols > 3) cols = 3;
	if (w < 360 && cols > 2) cols = 2;
	if (w < 230) cols = 1;
	rows_per_col = (nch + cols - 1) / cols;
	if (rows_per_col > 0 && rows_per_col * row_h > avail_h) {
		row_h = avail_h / rows_per_col;
		if (row_h < 13) row_h = 13;
	}
	col_w = w / cols;

	for (i = 0; i < nch; ++i) {
		const gc_ch_status *ch = &live->ch[i];
		int col = i / rows_per_col;
		int row = i % rows_per_col;
		int x0, y0, x1, y1, bar_x0, bar_x1, bar_w, fill_w;
		COLORREF chip_col = kChipColors[
			(ch->chip_idx < (uint8_t)live->chip_count)
				? (live->chips[ch->chip_idx].color_id & 7) : 0];
		char note_s[8], info_s[24];
		if (col >= cols)
			break;
		x0 = col * col_w + 4;
		x1 = (col + 1) * col_w - 4;
		y0 = y_top + row * row_h + 1;
		y1 = y0 + row_h - 2;
		if (y1 > y_bot)
			break;

		fill_rect_rgb(dc, x0, y0, x1, y1,
		              (row & 1) ? RGB(20, 26, 38) : RGB(17, 22, 33));
		add_hit_ch(v, x0, y0, x1, y1, ch->mute_slot);

		/* Left chip color indicator stripe */
		fill_rect_rgb(dc, x0, y0, x0 + 3, y1,
		              ch->muted ? RGB(90, 45, 50)
		                        : (ch->key_on ? chip_col : blend_rgb(RGB(17, 22, 33), chip_col, 3, 10)));

		/* Channel name */
		SelectObject(dc, v->font_mono_bold);
		draw_text_clipped(dc, ch->name, x0 + 6, y0, x0 + 44, y1,
		                  ch->muted ? RGB(130, 80, 85) : chip_col, DT_LEFT | DT_VCENTER);

		/* Note */
		if (ch->muted) {
			snprintf(note_s, sizeof note_s, "MUT");
		} else if (ch->key_on && ch->note > 0) {
			gc_note_name(ch->note, note_s);
		} else if (ch->key_on && ch->kind == GC_CH_KIND_NOISE) {
			snprintf(note_s, sizeof note_s, "NOI");
		} else if (ch->key_on && ch->kind == GC_CH_KIND_PCM) {
			snprintf(note_s, sizeof note_s, "PCM");
		} else {
			snprintf(note_s, sizeof note_s, "---");
		}
		SelectObject(dc, v->font_mono_bold);
		draw_text_clipped(dc, note_s, x0 + 45, y0, x0 + 73, y1,
		                  ch->muted ? RGB(150, 70, 75)
		                            : (ch->key_on ? RGB(241, 245, 249) : RGB(71, 85, 105)),
		                  DT_LEFT | DT_VCENTER);

		/* Optional Hz / Tone if column is wide enough */
		bar_x0 = x0 + 76;
		if (col_w >= 230) {
			if (ch->key_on && ch->freq_hz > 0)
				snprintf(info_s, sizeof info_s, "%4uHz", (unsigned)ch->freq_hz);
			else if (ch->key_on && ch->inst >= 0)
				snprintf(info_s, sizeof info_s, " #%02X  ", (unsigned)(ch->inst & 0xFF));
			else
				snprintf(info_s, sizeof info_s, "      ");
			SelectObject(dc, v->font_mono);
			draw_text_clipped(dc, info_s, x0 + 75, y0, x0 + 125, y1,
			                  RGB(148, 163, 184), DT_LEFT | DT_VCENTER);
			bar_x0 = x0 + 128;
		}
		bar_x1 = x1 - 4;
		bar_w = bar_x1 - bar_x0;
		if (bar_w >= 14) {
			int by0 = y0 + 3, by1 = y1 - 3;
			if (by1 <= by0) { by0 = y0 + 1; by1 = y1 - 1; }
			fill_rect_rgb(dc, bar_x0, by0, bar_x1, by1, RGB(12, 16, 24));
			fill_w = (bar_w * (int)ch->vu) / 255;
			if (fill_w > 0 && !ch->muted) {
				COLORREF hi = blend_rgb(chip_col, RGB(255, 255, 255), 3, 10);
				fill_rect_rgb(dc, bar_x0, by0, bar_x0 + fill_w, by1,
				              ch->vu > 210 ? hi : chip_col);
			}
			frame_rect_rgb(dc, bar_x0, by0, bar_x1, by1, RGB(36, 48, 68));
		}
	}
}

static void render_tracker_view(gc_vis_ctx *v, HDC dc, int w, int y_top, int y_bot,
                                const gc_live_state *live,
                                const gc_tracker_row *rows, int nrows,
                                int audible_ms)
{
	int nch = live->ch_count;
	int gutter_w = 26;
	int avail_w = w - gutter_w - 2;
	int header_h = 22;
	int grid_top = y_top + header_h;
	int grid_h = y_bot - grid_top;
	int row_h = 14;
	int vis_rows, play_screen_row, play_idx;
	int col_w, detail, max_cols, start_ch, show_ch, i, r;

	if (grid_h < row_h || nch <= 0 || avail_w < 36)
		return;

	/* Choose column width & detail level based on channel count & available width.
	   detail: 2 = "C-4 02 0F" (68px), 1 = "C-4 0F" (50px), 0 = "C-4" (34px) */
	if (nch * 68 <= avail_w) {
		detail = 2; col_w = avail_w / nch; if (col_w > 88) col_w = 88;
	} else if (nch * 50 <= avail_w) {
		detail = 1; col_w = avail_w / nch;
	} else if (nch * 34 <= avail_w) {
		detail = 0; col_w = avail_w / nch;
	} else {
		detail = 1; col_w = 50;
		if (avail_w < 200) { detail = 0; col_w = 36; }
	}
	max_cols = avail_w / col_w;
	if (max_cols < 1) max_cols = 1;
	if (v->ch_scroll < 0) v->ch_scroll = 0;
	if (nch <= max_cols) {
		v->ch_scroll = 0;
		start_ch = 0;
		show_ch = nch;
	} else {
		if (v->ch_scroll > nch - max_cols)
			v->ch_scroll = nch - max_cols;
		start_ch = v->ch_scroll;
		show_ch = max_cols;
	}

	/* Channel header strip */
	fill_rect_rgb(dc, 0, y_top, w, grid_top, RGB(18, 24, 36));
	draw_hline(dc, 0, w, grid_top - 1, RGB(42, 56, 80));
	SelectObject(dc, v->font_mono_bold);
	draw_text_clipped(dc, "RW", 2, y_top + 1, gutter_w - 2, grid_top - 2,
	                  RGB(100, 116, 139), DT_CENTER | DT_VCENTER);

	for (i = 0; i < show_ch; ++i) {
		int ch_i = start_ch + i;
		const gc_ch_status *ch = &live->ch[ch_i];
		int x0 = gutter_w + i * col_w;
		int x1 = x0 + col_w;
		COLORREF chip_col = kChipColors[
			(ch->chip_idx < (uint8_t)live->chip_count)
				? (live->chips[ch->chip_idx].color_id & 7) : 0];
		int bar_w = col_w - 8;
		int fill_w = (bar_w > 0 && !ch->muted) ? ((bar_w * (int)ch->vu) / 255) : 0;

		draw_vline(dc, x0, y_top, y_bot, RGB(26, 35, 50));
		add_hit_ch(v, x0, y_top, x1, grid_top, ch->mute_slot);

		if (ch->muted) {
			fill_rect_rgb(dc, x0 + 1, y_top + 1, x1, grid_top - 1, RGB(42, 22, 26));
		} else if (ch->key_on) {
			fill_rect_rgb(dc, x0 + 1, y_top + 1, x1, grid_top - 1,
			              blend_rgb(RGB(18, 24, 36), chip_col, 2, 16));
		}

		SelectObject(dc, v->font_mono_bold);
		draw_text_clipped(dc, ch->name, x0 + 2, y_top + 1, x1 - 2, y_top + 14,
		                  ch->muted ? RGB(160, 80, 85) : chip_col, DT_CENTER | DT_VCENTER);

		/* Live mini VU meter bar under channel header */
		if (bar_w >= 6) {
			fill_rect_rgb(dc, x0 + 4, y_top + 15, x0 + 4 + bar_w, y_top + 19, RGB(12, 16, 24));
			if (fill_w > 0)
				fill_rect_rgb(dc, x0 + 4, y_top + 15, x0 + 4 + fill_w, y_top + 19, chip_col);
		}
	}

	/* Find playhead row closest to audible_ms (latency-synced with speakers!). */
	vis_rows = grid_h / row_h;
	if (vis_rows < 1) vis_rows = 1;
	play_idx = nrows - 1;
	if (nrows > 0 && audible_ms >= 0) {
		int k;
		for (k = nrows - 1; k >= 0; --k) {
			if (rows[k].pos_ms <= audible_ms) {
				play_idx = k;
				break;
			}
			play_idx = k;
		}
	}
	/* Keep playhead bar rock-steady at ~68% down when audible time is active
	   so rows scroll smoothly through a fixed playhead without jumping. */
	if (audible_ms >= 0 || (nrows > 0 && play_idx < nrows - 1))
		play_screen_row = (vis_rows * 2) / 3;
	else
		play_screen_row = vis_rows - 1;
	if (play_screen_row >= vis_rows) play_screen_row = vis_rows - 1;
	if (play_screen_row < 0) play_screen_row = 0;

	/* Draw scrolling tracker rows */
	for (r = 0; r < vis_rows; ++r) {
		int ry0 = grid_top + r * row_h;
		int ry1 = ry0 + row_h;
		int idx = (nrows > 0) ? (play_idx - (play_screen_row - r)) : -1;
		int is_play = (r == play_screen_row);
		COLORREF row_bg;
		if (is_play) {
			row_bg = RGB(28, 44, 68);
		} else if (idx >= 0 && idx < nrows && (rows[idx].row_idx & 3u) == 0) {
			row_bg = RGB(21, 27, 40);
		} else {
			row_bg = RGB(15, 20, 30);
		}
		fill_rect_rgb(dc, 0, ry0, w, ry1, row_bg);
		if (is_play) {
			draw_hline(dc, 0, w, ry0, RGB(56, 189, 248));
			draw_hline(dc, 0, w, ry1 - 1, RGB(37, 99, 145));
		}
		if (idx < 0 || idx >= nrows)
			continue;

		const gc_tracker_row *tr = &rows[idx];
		char rnum[8];
		snprintf(rnum, sizeof rnum, "%02X", (unsigned)(tr->row_idx & 0xFFu));
		SelectObject(dc, is_play ? v->font_mono_bold : v->font_mono);
		draw_text_clipped(dc, rnum, 2, ry0, gutter_w - 2, ry1,
		                  is_play ? RGB(56, 189, 248)
		                          : ((tr->row_idx & 3u) == 0 ? RGB(148, 163, 184) : RGB(71, 85, 105)),
		                  DT_CENTER | DT_VCENTER);

		for (i = 0; i < show_ch; ++i) {
			int ch_i = start_ch + i;
			int x0 = gutter_w + i * col_w;
			int x1 = x0 + col_w;
			draw_vline(dc, x0, ry0, ry1, is_play ? RGB(45, 70, 105) : RGB(24, 32, 46));
			if (ch_i >= tr->ch_count)
				continue;
			const gc_tracker_cell *cell = &tr->cells[ch_i];
			char nbuf[8], ibuf[4], vbuf[4];
			COLORREF ncol, icol, vcol;
			int muted = (cell->flags & GC_CELL_MUTED) != 0;
			int trig = (cell->flags & GC_CELL_TRIGGER) != 0;

			if (cell->note > 0) {
				gc_note_name(cell->note, nbuf);
				ncol = muted ? RGB(90, 65, 70)
				             : (is_play || trig ? RGB(248, 250, 252) : RGB(186, 230, 253));
			} else if (cell->note == -1) {
				snprintf(nbuf, sizeof nbuf, "===");
				ncol = muted ? RGB(90, 60, 65) : RGB(248, 113, 113);
			} else if (cell->note == -2) {
				if (cell->flags & GC_CELL_NOISE) {
					snprintf(nbuf, sizeof nbuf, "N%02X",
					         (unsigned)(cell->inst >= 0 ? (cell->inst & 0xFF) : 0));
					ncol = muted ? RGB(90, 75, 55) : RGB(251, 191, 36);
				} else {
					snprintf(nbuf, sizeof nbuf, "PCM");
					ncol = muted ? RGB(90, 65, 95) : RGB(192, 132, 252);
				}
			} else {
				snprintf(nbuf, sizeof nbuf, "...");
				ncol = is_play ? RGB(71, 95, 125) : RGB(42, 54, 74);
			}

			if (cell->inst >= 0) {
				snprintf(ibuf, sizeof ibuf, "%02X", (unsigned)(cell->inst & 0xFF));
				icol = muted ? RGB(90, 75, 50) : RGB(251, 191, 36);
			} else {
				snprintf(ibuf, sizeof ibuf, "..");
				icol = is_play ? RGB(60, 80, 108) : RGB(36, 46, 64);
			}

			if (cell->vol != 0xFF) {
				snprintf(vbuf, sizeof vbuf, "%02X", (unsigned)cell->vol);
				vcol = muted ? RGB(55, 85, 70) : RGB(52, 211, 153);
			} else {
				snprintf(vbuf, sizeof vbuf, "..");
				vcol = is_play ? RGB(60, 80, 108) : RGB(36, 46, 64);
			}

			SelectObject(dc, (is_play || trig) ? v->font_mono_bold : v->font_mono);
			if (detail == 2) {
				int cx = x0 + (col_w - 62) / 2;
				if (cx < x0 + 2) cx = x0 + 2;
				draw_text_clipped(dc, nbuf, cx,      ry0, cx + 24, ry1, ncol, DT_LEFT | DT_VCENTER);
				SelectObject(dc, v->font_mono);
				draw_text_clipped(dc, ibuf, cx + 26, ry0, cx + 43, ry1, icol, DT_LEFT | DT_VCENTER);
				draw_text_clipped(dc, vbuf, cx + 45, ry0, x1 - 1,  ry1, vcol, DT_LEFT | DT_VCENTER);
			} else if (detail == 1) {
				int cx = x0 + (col_w - 44) / 2;
				if (cx < x0 + 2) cx = x0 + 2;
				draw_text_clipped(dc, nbuf, cx,      ry0, cx + 24, ry1, ncol, DT_LEFT | DT_VCENTER);
				SelectObject(dc, v->font_mono);
				draw_text_clipped(dc, vbuf, cx + 26, ry0, x1 - 1,  ry1, vcol, DT_LEFT | DT_VCENTER);
			} else {
				draw_text_clipped(dc, nbuf, x0 + 1, ry0, x1 - 1, ry1, ncol, DT_CENTER | DT_VCENTER);
			}
		}
	}
}

void gc_vis_render(gc_vis_ctx *v, HDC dst, int w, int h,
                   const gc_live_state *live,
                   const gc_tracker_row *rows, int nrows,
                   int audible_ms)
{
	HDC dc;
	int y, chip_x, i;
	const char *mode_lbl;
	if (!v || !dst || w < 8 || h < 8)
		return;
	ensure_fonts(v);
	dc = ensure_backbuf(v, dst, w, h);
	if (!dc)
		dc = dst;

	v->hit_ch_count = 0;
	SetRectEmpty(&v->rc_mode);
	SetRectEmpty(&v->rc_prev);
	SetRectEmpty(&v->rc_next);
	SetBkMode(dc, TRANSPARENT);

	/* Deep retro tracker background */
	fill_rect_rgb(dc, 0, 0, w, h, RGB(15, 20, 30));

	if (!live || !live->valid) {
		SelectObject(dc, v->font_ui_bold);
		draw_text_clipped(dc, "Game Music — Chips & Tracker", 8, h / 2 - 16, w - 8, h / 2,
		                  RGB(148, 163, 184), DT_CENTER | DT_VCENTER);
		SelectObject(dc, v->font_ui);
		draw_text_clipped(dc, "Play any NSF, GBS, SPC, VGM, KSS, HES, GSF, USF, or 2SF file.",
		                  8, h / 2 + 2, w - 8, h / 2 + 18, RGB(100, 116, 139), DT_CENTER | DT_VCENTER);
		if (dc != dst)
			BitBlt(dst, 0, 0, w, h, dc, 0, 0, SRCCOPY);
		return;
	}

	/* 1. Top title + view mode button bar (y = 0..20) */
	fill_rect_rgb(dc, 0, 0, w, 20, RGB(21, 27, 40));
	draw_hline(dc, 0, w, 19, RGB(38, 50, 72));

	mode_lbl = (v->mode == GC_VIS_MODE_TRACKER) ? "Tracker"
	         : (v->mode == GC_VIS_MODE_CHIPS)   ? "Chips" : "Split";
	{
		int bx1 = w - 4;
		int bx0 = bx1 - 52;
		SetRect(&v->rc_mode, bx0, 2, bx1, 17);
		fill_rect_rgb(dc, bx0, 2, bx1, 17, RGB(30, 44, 66));
		frame_rect_rgb(dc, bx0, 2, bx1, 17, RGB(56, 189, 248));
		SelectObject(dc, v->font_ui_bold);
		draw_text_clipped(dc, mode_lbl, bx0, 2, bx1, 17, RGB(224, 242, 254), DT_CENTER | DT_VCENTER);

		int text_r = bx0 - 6;
		/* Horizontal scroll buttons only when tracker actually overflows width */
		if (v->mode != GC_VIS_MODE_CHIPS && live->ch_count > 1 && w > 210) {
			int avail_w = w - 28;
			int min_cw = (avail_w < 200) ? 36 : 34;
			int fit_cols = avail_w / min_cw;
			if (live->ch_count > fit_cols) {
				int nx1 = bx0 - 4, nx0 = nx1 - 16;
				int px1 = nx0 - 2, px0 = px1 - 16;
				SetRect(&v->rc_prev, px0, 2, px1, 17);
				SetRect(&v->rc_next, nx0, 2, nx1, 17);
				fill_rect_rgb(dc, px0, 2, px1, 17, RGB(26, 35, 52));
				frame_rect_rgb(dc, px0, 2, px1, 17, RGB(52, 68, 96));
				draw_text_clipped(dc, "<", px0, 2, px1, 17, RGB(148, 163, 184), DT_CENTER | DT_VCENTER);
				fill_rect_rgb(dc, nx0, 2, nx1, 17, RGB(26, 35, 52));
				frame_rect_rgb(dc, nx0, 2, nx1, 17, RGB(52, 68, 96));
				draw_text_clipped(dc, ">", nx0, 2, nx1, 17, RGB(148, 163, 184), DT_CENTER | DT_VCENTER);
				text_r = px0 - 6;
			}
		}
		{
			char hdr[256];
			const char *title = live->track_title[0] ? live->track_title
			                  : (live->game[0] ? live->game : gc_format_name(live->format));
			int ms = (audible_ms >= 0) ? audible_ms : live->pos_ms;
			if (live->track_count > 1) {
				snprintf(hdr, sizeof hdr, "%s  [%d/%d]  %d:%02d.%d",
				         title, live->track + 1, live->track_count,
				         ms / 60000, (ms / 1000) % 60, (ms / 100) % 10);
			} else {
				snprintf(hdr, sizeof hdr, "%s  %d:%02d.%d",
				         title, ms / 60000, (ms / 100) % 60, (ms / 100) % 10);
			}
			SelectObject(dc, v->font_ui_bold);
			draw_text_clipped(dc, hdr, 6, 1, text_r, 18, RGB(226, 232, 240), DT_LEFT | DT_VCENTER);
		}
	}

	/* 2. Live Sound Chips Badge Bar (y = 20..44) */
	y = 20;
	fill_rect_rgb(dc, 0, y, w, y + 24, RGB(16, 21, 32));
	draw_hline(dc, 0, w, y + 23, RGB(34, 46, 66));

	SelectObject(dc, v->font_ui_bold);
	draw_text_clipped(dc, "CHIPS", 5, y + 2, 42, y + 22, RGB(100, 116, 139), DT_LEFT | DT_VCENTER);

	/* Master L/R compact bars on right */
	int meter_l_x0 = w - 46;
	if (w >= 260) {
		int ml = (int)(live->master_l * 38.0f);
		int mr = (int)(live->master_r * 38.0f);
		if (ml > 38) ml = 38;
		if (mr > 38) mr = 38;
		fill_rect_rgb(dc, meter_l_x0, y + 6,  w - 8, y + 10, RGB(12, 16, 24));
		fill_rect_rgb(dc, meter_l_x0, y + 13, w - 8, y + 17, RGB(12, 16, 24));
		if (ml > 0) fill_rect_rgb(dc, meter_l_x0, y + 6,  meter_l_x0 + ml, y + 10, RGB(52, 211, 153));
		if (mr > 0) fill_rect_rgb(dc, meter_l_x0, y + 13, meter_l_x0 + mr, y + 17, RGB(56, 189, 248));
	} else {
		meter_l_x0 = w - 4;
	}

	chip_x = 44;
	SelectObject(dc, v->font_ui_bold);
	for (i = 0; i < live->chip_count; ++i) {
		const gc_chip_status *cp = &live->chips[i];
		COLORREF ccol = kChipColors[cp->color_id & 7];
		SIZE sz = { 36, 14 };
		int pw, fill_w;
		GetTextExtentPoint32A(dc, cp->name, (int)strlen(cp->name), &sz);
		pw = sz.cx + 16;
		if (pw < 36) pw = 36;
		if (chip_x + pw > meter_l_x0 - 4)
			break;
		/* Chip pill background + live level fill */
		fill_rect_rgb(dc, chip_x, y + 4, chip_x + pw, y + 20,
		              blend_rgb(RGB(16, 21, 32), ccol, cp->active ? 2 : 1, 14));
		fill_w = ((pw - 2) * (int)cp->level) / 255;
		if (fill_w > 0) {
			fill_rect_rgb(dc, chip_x + 1, y + 17, chip_x + 1 + fill_w, y + 19, ccol);
		}
		frame_rect_rgb(dc, chip_x, y + 4, chip_x + pw, y + 20,
		               cp->active ? ccol : blend_rgb(RGB(30, 40, 56), ccol, 3, 10));
		/* Glowing LED dot */
		fill_rect_rgb(dc, chip_x + 4, y + 9, chip_x + 8, y + 13,
		              cp->active ? ccol : RGB(45, 58, 78));
		draw_text_clipped(dc, cp->name, chip_x + 10, y + 4, chip_x + pw - 3, y + 18,
		                  cp->active ? RGB(248, 250, 252) : RGB(120, 136, 160),
		                  DT_LEFT | DT_VCENTER);
		chip_x += pw + 4;
	}

	/* 3. Main Area (y = 44..h) */
	y = 44;
	if (v->mode == GC_VIS_MODE_CHIPS) {
		render_chips_view(v, dc, w, y, h, live);
	} else if (v->mode == GC_VIS_MODE_SPLIT && h >= 180) {
		int foot_h = 20;
		render_tracker_view(v, dc, w, y, h - foot_h, live, rows, nrows, audible_ms);
		/* Bottom live active-notes readout bar */
		fill_rect_rgb(dc, 0, h - foot_h, w, h, RGB(18, 24, 36));
		draw_hline(dc, 0, w, h - foot_h, RGB(38, 50, 72));
		{
			char line[320];
			int pos = 0;
			line[0] = '\0';
			for (i = 0; i < live->ch_count && pos < (int)sizeof line - 24; ++i) {
				const gc_ch_status *ch = &live->ch[i];
				if (!ch->key_on || ch->muted)
					continue;
				if (ch->note > 0) {
					char nn[4];
					gc_note_name(ch->note, nn);
					pos += snprintf(line + pos, sizeof line - (size_t)pos,
					                "%s%s:%s", pos ? "  " : "", ch->name, nn);
				} else if (ch->kind == GC_CH_KIND_NOISE) {
					pos += snprintf(line + pos, sizeof line - (size_t)pos,
					                "%s%s:NOI", pos ? "  " : "", ch->name);
				} else {
					pos += snprintf(line + pos, sizeof line - (size_t)pos,
					                "%s%s:PCM", pos ? "  " : "", ch->name);
				}
			}
			if (!line[0])
				snprintf(line, sizeof line, "Click column header to mute/unmute  |  Click [%s] to switch view", mode_lbl);
			SelectObject(dc, v->font_mono);
			draw_text_clipped(dc, line, 6, h - foot_h + 1, w - 6, h - 1,
			                  RGB(148, 163, 184), DT_LEFT | DT_VCENTER);
		}
	} else {
		render_tracker_view(v, dc, w, y, h, live, rows, nrows, audible_ms);
	}

	if (dc != dst)
		BitBlt(dst, 0, 0, w, h, dc, 0, 0, SRCCOPY);
}

int gc_vis_click(gc_vis_ctx *v, int x, int y, int *out_slot)
{
	POINT pt = { x, y };
	int i;
	if (!v)
		return 0;
	if (out_slot)
		*out_slot = -1;
	if (PtInRect(&v->rc_mode, pt)) {
		v->mode = (v->mode + 1) % 3;
		return 1;
	}
	if (PtInRect(&v->rc_prev, pt)) {
		if (v->ch_scroll > 0) v->ch_scroll--;
		return 1;
	}
	if (PtInRect(&v->rc_next, pt)) {
		v->ch_scroll++;
		return 1;
	}
	for (i = 0; i < v->hit_ch_count; ++i) {
		if (PtInRect(&v->hit_ch[i].rc, pt)) {
			if (out_slot)
				*out_slot = v->hit_ch[i].mute_slot;
			return 2;
		}
	}
	return 0;
}
#endif /* _WIN32 */
