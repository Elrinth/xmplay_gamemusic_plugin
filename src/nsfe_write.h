#ifndef GC_NSFE_WRITE_H
#define GC_NSFE_WRITE_H

#include "gamechip.h"

#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Build a standalone NSFe (INFO/DATA/time/fade/auth/…) from NSF, NSF2, or NSFe.
   duration_ms is play+fade; fade is written separately (track fade, else fade_ms).
   Returns 1 and mallocs *out on success. */
int gc_nsfe_build(const unsigned char *in, size_t in_n, const gc_info *inf,
                  int fade_ms, unsigned char **out, size_t *out_n);

#ifdef __cplusplus
}
#endif

#endif
