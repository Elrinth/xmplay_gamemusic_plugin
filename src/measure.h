#ifndef GAMECHIP_MEASURE_H
#define GAMECHIP_MEASURE_H

#include "engines/engine.h"

#ifdef __cplusplus
extern "C" {
#endif

/* PCM / engine-end scan for one untagged chip track.
   Length = intro + one loop + fade, last audible peak + tail, or
   cap+fade when the song is still going at the scan cap (loop longer
   than we can confirm). Ignores leading hush. Returns 0 only if the
   track is silent / not playable. */
int gc_measure_pcm_ms(const gc_eng_ops *ops, gc_eng_state *eng,
                      int track0, int rate, int cap_ms, int fade_ms);

#ifdef __cplusplus
}
#endif

#endif
