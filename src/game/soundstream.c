/*
 * soundstream.c - a streamer slot's WBND header overwritten before its parse
 * (the Crash Nav crash).
 *
 * What the title does: sub_001CE500 pumps a stream slot (the pool at
 * 0x40B318, 0x26C bytes a slot: state +0x24, bank name +0x11C, file object
 * +0x244, 2048-byte header buffer +0x250). State 1 opens the slot's bank
 * file and issues a 2048-byte read of the WBND header into the slot's
 * buffer; state 2, on a later pump, parses that buffer:
 *
 *   esi = MEM32(slot + 0x250);       (the buffer)
 *   ecx = MEM32(esi + 8);            (the header's chunk-table offset: 0x28)
 *   eax = esi + ecx;
 *   ecx = MEM32(eax + 0x20);         (a chunk size, later divided by)
 *
 * In the Crash Nav crash the parser read MEM32(0x802F4200 + 8) = 0xF8C343AB
 * instead of 0x28, formed 0x802F4200 + 0xF8C343AB = 0x78F285AB and faulted
 * reading [0x78F285AB + 0x20] (guest 0x78F285CB, host 0x1BC6385CB, exception
 * 0xC0000005; guest stack sub_001CE500+0xDD <- sub_001544C0+0x138 <-
 * sub_00153E50+0xB3 <- sub_0013EF40+0xCF). The buffer held PCM/decoded
 * audio: the music stream (EATrax1.xwb) writes its output at the end of its
 * own slot's buffer, which is the start of the next slot's buffer
 * (0x802F4200), so a write that lands between the header read and the next
 * frame's parse replaces the header. Observed in runs/coop/wtlaps-scene:
 * the header read at flip 3168 got "WBND" (57 42 4E 44); with the slot idle
 * its buffer words changed about every 170 flips; the crash happened when
 * one such write landed in that one-frame window.
 *
 * The guard: before the parse (state 2 only) the slot's buffer is compared
 * with the first 2048 bytes of the file named at [slot + 0x11C] ("D:\<name>",
 * the bank the slot opened); when they differ (the music streamer clobbered
 * the header) the disk header is copied back before the title's parser runs.
 * After the parse the slot's state leaves 2 and its buffer is the title's
 * wave data again, never touched here. A slot without a file, a name that
 * does not resolve, or a file that does not start with WBND is left alone
 * and the title's code runs unchanged.
 *
 * BO3_SNDSTREAM_LAB=1 (test only): on the first WBND header the pump sees,
 * write the crash's value (0xF8C343AB) over the header offset first, to
 * exercise the restore (without the restore the parser faults on the next
 * field it reads from that pointer). Off in play.
 */
#include <stdio.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "recomp_types.h"
#include "kernel.h"        /* xbox_translate_path */
#include "soundstream.h"

#define SS_STATE      0x24u
#define SS_NAME       0x11Cu
#define SS_FILE       0x244u
#define SS_BUF        0x250u
#define SS_HDR_SIZE   0x800u
#define SS_NAME_MAX   220
#define SS_WBND       0x444E4257u   /* "WBND" (the Xbox wave bank magic) */

/* the first SS_HDR_SIZE bytes of the bank named (a guest "D:\" relative
 * name): 1 when they are a WBND header */
static int ss_read_header(const char *name, uint8_t *out)
{
    char xpath[SS_NAME_MAX + 8];
    xbox_host_char host[MAX_PATH];
    FILE *f;
    size_t got;

    if (!name[0])
        return 0;
    if (name[1] == ':' && (name[2] == '\\' || name[2] == '/'))
        snprintf(xpath, sizeof xpath, "%s", name);
    else
        snprintf(xpath, sizeof xpath, "D:\\%s", name);
    if (!xbox_translate_path(xpath, host, (DWORD)(sizeof host / sizeof host[0])))
        return 0;
#ifdef _WIN32
    f = _wfopen(host, L"rb");
#else
    f = fopen(host, "rb");
#endif
    if (!f)
        return 0;
    got = fread(out, 1, SS_HDR_SIZE, f);
    fclose(f);
    if (got < 0x40)
        return 0;
    if (out[0] != 'W' || out[1] != 'B' || out[2] != 'N' || out[3] != 'D')
        return 0;
    return 1;
}

void bo3_soundstream_pump(bo3_soundstream_fn title_fn)
{
    uint32_t slot = g_edi;

    if (slot >= 0x10000u && slot < 0x04000000u &&
        MEM32(slot + SS_STATE) == 2u && MEM32(slot + SS_FILE) != 0) {
        uint32_t buf = MEM32(slot + SS_BUF);
        if (buf >= 0x10000u && buf < 0xFFFFFF00u - SS_HDR_SIZE) {
            char name[SS_NAME_MAX];
            uint8_t hdr[SS_HDR_SIZE];
            const char *lab = getenv("BO3_SNDSTREAM_LAB");
            int i;

            /* lab only: simulate the music streamer's write over the header
             * (the value the Crash Nav crash read at buffer + 8) and let the
             * restore below fix it */
            if (lab && *lab && strcmp(lab, "0")) {
                static int lab_done;
                if (!lab_done && MEM32(buf) == SS_WBND) {
                    lab_done = 1;
                    MEM32(buf + 8u) = 0xF8C343ABu;
                    fprintf(stderr, "[SND] lab: clobbered the header offset at %08X (BO3_SNDSTREAM_LAB)\n", buf);
                }
            }
            for (i = 0; i < SS_NAME_MAX - 1; i++) {
                uint16_t c = MEM8(slot + SS_NAME + (uint32_t)i);
                if (!c)
                    break;
                name[i] = (c >= 0x20 && c < 0x7F) ? (char)c : '?';
            }
            name[i] = 0;
            if (name[0] && ss_read_header(name, hdr)) {
                uint8_t *gbuf = (uint8_t *)XBOX_PTR(buf);
                if (memcmp(gbuf, hdr, SS_HDR_SIZE) != 0) {
                    static int said;
                    memcpy(gbuf, hdr, SS_HDR_SIZE);
                    if (said < 8) {
                        said++;
                        fprintf(stderr, "[SND] stream slot %08X ('%s'): the WBND header was overwritten before"
                                        " the parse; header restored from the file\n", slot, name);
                        fflush(stderr);
                    }
                }
            }
        }
    }
    title_fn();
}
