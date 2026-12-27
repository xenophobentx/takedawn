/*
 * soundstream.h - the frontend streamer's WBND header buffer (soundstream.c).
 */
#ifndef BO3_SOUNDSTREAM_H
#define BO3_SOUNDSTREAM_H

typedef void (*bo3_soundstream_fn)(void);

/* sub_001CE500 (wrapped in recomp/recomp_manual.c), the streamer slot pump:
 * guards the 2048-byte WBND bank header it is about to parse. */
void bo3_soundstream_pump(bo3_soundstream_fn title_fn);

#endif
