#ifndef GAMECHIP_TRACKER_VIS_H
#define GAMECHIP_TRACKER_VIS_H

#include "gamechip.h"

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

#ifdef __cplusplus
extern "C" {
#endif

enum {
	GC_VIS_MODE_TRACKER = 0,
	GC_VIS_MODE_CHIPS   = 1,
	GC_VIS_MODE_SPLIT   = 2
};

typedef struct gc_vis_hit_ch {
	RECT rc;
	int mute_slot;
} gc_vis_hit_ch;

typedef struct gc_vis_ctx {
	int mode;            /* GC_VIS_MODE_* */
	int ch_scroll;       /* horizontal channel page offset */
	DWORD skin_colors[3];
	int have_skin;
	/* Offscreen double-buffer GDI resources */
	HDC mem_dc;
	HBITMAP mem_bmp;
	HBITMAP old_bmp;
	int bmp_w;
	int bmp_h;
	HFONT font_ui;
	HFONT font_ui_bold;
	HFONT font_mono;
	HFONT font_mono_bold;
	/* Clickable hit regions from last render */
	RECT rc_mode;
	RECT rc_prev;
	RECT rc_next;
	int hit_ch_count;
	gc_vis_hit_ch hit_ch[GC_MAX_LIVE_CH];
} gc_vis_ctx;

void gc_vis_init(gc_vis_ctx *v);
void gc_vis_free(gc_vis_ctx *v);
void gc_vis_set_colors(gc_vis_ctx *v, const DWORD colors[3]);

/* Render Chips & Tracker view into target HDC at (0,0,w,h).
   audible_ms: current audible playback position in ms, or -1 to use live->pos_ms. */
void gc_vis_render(gc_vis_ctx *v, HDC dst, int w, int h,
                   const gc_live_state *live,
                   const gc_tracker_row *rows, int nrows,
                   int audible_ms);

/* Handle left click at (x, y).
   Returns: 0=nothing, 1=UI state changed (mode/scroll), 2=mute slot toggled (*out_slot). */
int gc_vis_click(gc_vis_ctx *v, int x, int y, int *out_slot);

#ifdef __cplusplus
}
#endif
#endif /* _WIN32 */

#endif
