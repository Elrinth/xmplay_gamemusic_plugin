#pragma once
#include "M666AudioV3.h"

// Advance inactive M2 intervals in one operation. Always run tick() at
// each DMC bit boundary or wave/FM divider edge, including the last bit.
inline void m666Clock(M666AudioV3& chip, uint8_t& pcm, unsigned cycles) {
    while (cycles) {
        unsigned n = cycles;
        auto limit = [&](unsigned wait) { if (wait && wait <= n) n = wait - 1; };
        if (chip.fxActive) limit(chip.fx.wait ? chip.fx.wait : 1);
        limit(chip.music.wait);
        if (chip.enabled) {
            limit(chip.drum.wait);
            limit(56 - chip.divider);
        }
        if (n) {
            if (chip.fxActive) { chip.fx.wait -= n; pcm = chip.fx.level * 4; }
            if (chip.music.wait) chip.music.wait -= n;
            if (chip.enabled) {
                if (chip.drum.wait) chip.drum.wait -= n;
                chip.divider += n;
            }
            cycles -= n;
        }
        if (cycles) { chip.tick(pcm); --cycles; }
    }
}

inline float m666Sample(const M666AudioV3& chip, uint8_t pcm) {
    const float fx = chip.fxActive ? (int(pcm)-128)*0.00155f : 0.0f;
    return chip.music.output()*0.00155f + chip.drum.output()*0.00105f + chip.held*0.00058f + fx;
}