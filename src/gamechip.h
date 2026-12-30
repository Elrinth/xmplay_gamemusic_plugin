#ifndef GAMECHIP_H
#define GAMECHIP_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define PLUGIN_NAME    "Game Music"
#define PLUGIN_VERSION "1.0.16"
#define PLUGIN_XMPVER  1001600 /* 1*1000000+0*10000+16*100; FILEVERSION 1.0.16.0 */

#define GC_MAX_PATH        1024
#define GC_MAX_TITLE       256
#define GC_MAX_TRACKS      256
#define GC_MAX_CHANNELS    32
#define GC_MAX_MODULE      ((size_t)64u * 1024u * 1024u)
#define GC_DEFAULT_RATE    48000
#define GC_DEFAULT_FADE_MS 3000
#define GC_DEFAULT_LOOPS   1
#define GC_DEFAULT_PLAY_MS 600000 /* untagged default TIME = 10 minutes */
#define GC_CAP_MS          (10 * 60 * 1000) /* hard safety cap, never a dummy TIME */
/* Confident measured lengths only (discard fragile phrase-repeat "loops"). */
#define GC_MEAS_MIN_LOOP_MS   15000 /* one-loop / intro+loop end must be >= ~15s */
#define GC_MEAS_SFX_MAX_MS    15000 /* silence-end one-shots / SFX only below this */
#define GC_MEAS_SFX_MIN_MS     250 /* measured SFX silence-end floor */
#define GC_M3U_MIN_MS          250 /* reject only absurd M3U / parse junk */
#define GC_MEAS_MIN_SANE_MS   GC_MEAS_SFX_MIN_MS /* alias: measured + advertise floor */
#define GC_MEAS_SILENCE_MS      800 /* trailing hush before silence-end commit */
/* 1.0.8: NEZ M3U H:MM:SS (0:02:09 = 129s, not ~2s). */
/* 1.0.9: trust M3U [250ms,15s] SFX + live silence-end SetLength for unlisted SFX. */
/* 1.0.10: live SetLength for confident deferred measure.
 * 1.0.11: loop commit floor 55s -> 15s (Zelda II track3 ~38s).
 * 1.0.12: default NSF filters HPF150/LPF40k/pre40 on; NSFPlay honors them. */
/* Library placeholders — never expose these as TIME. */
#define GC_DUMMY_GME_MS    150000 /* GME unknown play_length: 2:30 */
#define GC_DUMMY_3MIN_MS   180000
#define GC_DUMMY_NEZ_MS    300000 /* NEZ DefaultPlayTime: 5:00 */
#define gc_is_dummy_length_ms(ms) \
	((ms) == 150000 || (ms) == 180000 || (ms) == 300000)
/* NSF extra-chip bits (header $7B / NSFPlay soundchip). */
#define GC_NSF_VRC6  0x01
#define GC_NSF_VRC7  0x02
#define GC_NSF_FDS   0x04
#define GC_NSF_MMC5  0x08
#define GC_NSF_N163  0x10
#define GC_NSF_5B    0x20

typedef enum {
	GC_FMT_UNKNOWN = 0,
	GC_FMT_AY,
	GC_FMT_GBS,
	GC_FMT_GBR,
	GC_FMT_GYM,
	GC_FMT_HES,
	GC_FMT_KSS,
	GC_FMT_NSF,
	GC_FMT_NSFE,
	GC_FMT_NEZ,
	GC_FMT_NSZ,
	GC_FMT_NSD,
	GC_FMT_RSN,
	GC_FMT_SGC,
	GC_FMT_SPC,
	GC_FMT_VGM,
	GC_FMT_VGZ,
	GC_FMT_CPC,
	GC_FMT_GSF,
	GC_FMT_MINIGSF,
	GC_FMT_USF,
	GC_FMT_MINIUSF,
	GC_FMT_2SF,
	GC_FMT_MINI2SF,
	GC_FMT_ZIP,
	GC_FMT_SEVENZ,
	GC_FMT_GZIP
} gc_format;

typedef enum {
	GC_ENG_AUTO = 0,
	GC_ENG_NEZ,
	GC_ENG_GME,
	GC_ENG_NSFPLAY,
	GC_ENG_FATSO,
	GC_ENG_GSF,
	GC_ENG_USF,
	GC_ENG_HA,
	GC_ENG_2SF
} gc_engine;

typedef struct gc_track_info {
	char title[GC_MAX_TITLE];
	int duration_ms;        /* 0 = unknown. Untagged: measured one-loop, else fallback. */
	int loop_ms;            /* M3U loop start or length; 0 = none */
	int fade_ms;            /* explicit track fade in ms (when fade_set != 0 or > 0) */
	unsigned char fade_set; /* 1 if fade_ms was explicitly specified (even 0 = natural end) */
} gc_track_info;

typedef struct gc_info {
	gc_format format;
	int track_count;
	int start_track; /* 0-based */
	char game[GC_MAX_TITLE];
	char artist[GC_MAX_TITLE];
	char copyright[GC_MAX_TITLE];
	char comment[GC_MAX_TITLE];
	char system[64];
	char extra[1024];      /* NSF addresses/chips, GBS detail, etc. */
	char lib_name[GC_MAX_TITLE]; /* PSF _lib / gsflib / usflib */
	char lib_path[GC_MAX_PATH];  /* resolved sibling .gsflib / .usflib */
	char ripper[GC_MAX_TITLE];
	char chips[160];       /* active sound chips summary, e.g. "2A03 + FDS" */
	char length_src[32];   /* M3U, NSFe, PSF tag, measured, untagged-max */
	int nsf_load, nsf_init, nsf_play;
	int nsf_exp;           /* NSF extra-chip bits */
	int nsf_ver;
	int nsf2_bits;
	unsigned char nsf_bank[8];
	int nsf_has_bank;
	gc_track_info tracks[GC_MAX_TRACKS];
} gc_info;

#define GC_MAX_CHIPS     12
#define GC_MAX_LIVE_CH   36
#define GC_TRACKER_ROWS  256 /* ~8.5s at 30 rows/s */
#define GC_LIVE_HIST     256 /* ~4.3s at 60 fps */

#define GC_CH_KIND_TONE  0
#define GC_CH_KIND_NOISE 1
#define GC_CH_KIND_PCM   2

#define GC_CELL_TRIGGER  0x01
#define GC_CELL_KEYON    0x02
#define GC_CELL_MUTED    0x04
#define GC_CELL_NOISE    0x08
#define GC_CELL_PCM      0x10

typedef struct gc_chip_status {
	char name[16];     /* e.g. "2A03", "FDS", "VRC6", "SPC700", "NDS SPU" */
	uint8_t active;    /* 1 if any channel on this chip is sounding now */
	uint8_t level;     /* 0..255 smoothed chip output/activity level */
	uint8_t ch_count;  /* number of channels owned by this chip */
	uint8_t color_id;  /* palette group index */
} gc_chip_status;

typedef struct gc_ch_status {
	char name[12];     /* short label: "Sq1", "Tri", "FDS", "DSP1", "SPU1" */
	uint8_t chip_idx;  /* index into chips[] */
	int8_t mute_slot;  /* cfg.mute[] index, or -1 if not individually mutable */
	uint8_t muted;     /* 1 if currently muted */
	uint8_t key_on;    /* 1 if sounding */
	uint8_t kind;      /* GC_CH_KIND_TONE / NOISE / PCM */
	int16_t note;      /* 1..127 (60=C-4, 69=A-4=440Hz), 0=none/unpitched */
	uint16_t freq_hz;  /* rounded Hz (0 if off/unpitched) */
	uint8_t vol;       /* 0..255 normalized volume */
	uint8_t vol_raw;   /* 0..127 hex display volume, or 0xFF=hide */
	int16_t inst;      /* 0..255 duty/patch/SRCN/tone, or -1=none */
	uint8_t vu;        /* 0..255 smoothed live level meter */
} gc_ch_status;

typedef struct gc_tracker_cell {
	int16_t note;      /* 1..127=note, 0=empty, -1=key-off (===), -2=hit (#xx) */
	int16_t inst;      /* 0..255=hex inst/duty/patch, -1=empty */
	uint8_t vol;       /* 0..127=hex vol, 0xFF=empty */
	uint8_t flags;     /* GC_CELL_* bitmask */
} gc_tracker_cell;

typedef struct gc_tracker_row {
	uint32_t row_idx;
	int pos_ms;
	int ch_count;
	gc_tracker_cell cells[GC_MAX_LIVE_CH];
} gc_tracker_row;

typedef struct gc_live_state {
	int valid;
	gc_format format;
	gc_engine engine;
	int track;
	int track_count;
	int pos_ms;
	int length_ms;
	char game[GC_MAX_TITLE];
	char track_title[GC_MAX_TITLE];
	char chips_str[160];
	int chip_count;
	gc_chip_status chips[GC_MAX_CHIPS];
	int ch_count;
	gc_ch_status ch[GC_MAX_LIVE_CH];
	float master_l;
	float master_r;
	uint32_t seq;
} gc_live_state;

int gc_hz_to_note(double hz);
void gc_note_name(int note, char out[4]);

#ifdef __cplusplus
}
#endif

#endif
