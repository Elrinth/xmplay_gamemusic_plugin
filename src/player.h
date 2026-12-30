#ifndef GAMECHIP_PLAYER_H
#define GAMECHIP_PLAYER_H

#include "gamechip.h"
#include "config.h"
#include "engines/engine.h"
#include "volume.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct gc_player gc_player;

gc_player *gc_player_open(const unsigned char *data, size_t len,
                          const char *filename, const char *m3u_text, size_t m3u_len,
                          const gc_config *cfg);
void gc_player_close(gc_player *p);
int gc_player_info(gc_player *p, gc_info *out);
int gc_player_set_track(gc_player *p, int track0);
int gc_player_current_track(const gc_player *p);
int gc_player_track_count(const gc_player *p);
int gc_player_length_ms(gc_player *p);
int gc_player_process(gc_player *p, float *stereo, int frames);
int gc_player_seek_ms(gc_player *p, int ms);
gc_format gc_player_format(const gc_player *p);
gc_engine gc_player_engine(const gc_player *p);
const char *gc_player_engine_name(const gc_player *p);
int gc_player_rate(const gc_player *p);
int gc_player_voices(gc_player *p);
const char *gc_player_voice_name(gc_player *p, int i);
void gc_player_apply_mute(gc_player *p, const gc_config *cfg);
/* 1 if live TIME changed since last consume (Process SetLength; 1.0.10 live measure). */
int gc_player_length_updated(gc_player *p, int *out_ms);
/* Measure remaining untagged chip tracks (NSF export). 0 if NSFe / none. */
int gc_player_measure_untagged_tracks(gc_player *p, int (*should_cancel)(void));
/* Thread-safe snapshot of live chip/channel telemetry + chronological tracker rows. */
int gc_player_get_live(gc_player *p, gc_live_state *out_state,
                       gc_tracker_row *out_rows, int max_rows, int *out_nrows);
/* Time-synced snapshot matched to target_ms (audible playhead time; <0 = latest). */
int gc_player_get_live_at(gc_player *p, int target_ms, gc_live_state *out_state,
                          gc_tracker_row *out_rows, int max_rows, int *out_nrows);
/* Build human-readable sound-chip summary for any loaded file/info. */
void gc_player_format_chips(const gc_info *inf, char *buf, size_t cap);

#ifdef __cplusplus
}
#endif

#endif
