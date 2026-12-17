/*
 * soundtrack.c - the title's side of custom music (soundtrack.h, BO-108).
 *
 * The title's music player (sub_00155900, once a frame) plays a user
 * soundtrack's song like this:
 *
 *   sub_00155D60    asks its file thread to open song n of the soundtrack;
 *                   the thread (sub_001B3B40) calls XGetSoundtrackSongInfo
 *                   (sub_001D032C) and XOpenSoundtrackSong (sub_001D0554)
 *   sub_00155DB0    makes the XDK's WMA decoder for the handle:
 *                   sub_0030211F({0, handle, 0, 0x10000}, &decoder)
 *   sub_00155900    decoder->DoWork(), GetStatus(), then up to four
 *                   Process(NULL, packet) a frame, 0x2000 bytes each, into
 *                   its ring of 16 buffers, each handed to the DirectSound
 *                   stream it made in sub_00155720: PCM, 44.1 kHz, 16 bit,
 *                   stereo. A packet of 0 bytes is the end of the song
 *   Release()       when the song ends or is skipped
 *
 * So the decoder is an XMediaObject the title only pulls PCM from. For a
 * song of the user's folder the object made here has the same shape (a
 * vtable of ten stdcall methods) and Process is answered by the toolkit's
 * xst_stream; everything after it (the stream, its volume and mix bins,
 * pause, skip, shuffle) is the title's own.
 */
#include "region.h"
#include "soundtrack.h"
#include "soundtrack_start.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "recomp_types.h"
#include "platform/recomp_env.h"
#include "soundtrack/xbox_soundtrack.h"
#ifdef XBOXRECOMP_HAVE_OVERLAY
#include "xbox_settings.h"
#endif

/* The title's heap, as its own decoder uses it: sub_001D2879(size, tag)
 * and sub_001D2919(block, tag), both stdcall. */
extern void BO3_SUB(sub_001D2879, sub_001D2B99, sub_001D2C39)(void);
extern void BO3_SUB(sub_001D2919, sub_001D2C39, sub_001D2CD9)(void);
#define WMA_HEAP_TAG 0x6482A000u

#define S_OK           0x00000000u
#define E_NOTIMPL      0x80004001u
#define E_OUTOFMEMORY  0x8007000Eu
#define XMO_STATUSF_ACCEPT_OUTPUT_DATA 2u

/* The guest object: a vtable pointer, a mark, the host slot, the vtable. */
#define OBJ_SIZE    0x40u
#define OBJ_MARK    0x3154534Fu           /* "OST1" */
#define OBJ_VTABLE  0x10u

#define SLOTS 8
static struct {
    int used;
    xst_stream *stream;
    int popup;                            /* the EA TRAX pop-up is still to show (below) */
    uint16_t title[XST_NAME_UNITS], artist[XST_NAME_UNITS], album[XST_NAME_UNITS];
} s_slot[SLOTS];
static volatile int s_on;

/* ── the EA TRAX pop-up ────────────────────────────────────────────── */

/*
 * For its own tracks the title shows the song's name, artist and album in a
 * pop-up for 5 seconds once the track plays. That is the EA Trax scene
 * (0x45BAD0, PS2 CB3EATrax2dObject; one object, drawn by sub_0002DF00):
 * each frame sub_0002EA40 takes the frame's time off the seconds left
 * (+0x3C) and, at 0, clears the three string pointers (+0x40 name, +0x44
 * artist, +0x48 album, UTF-16); new pointers slide a new pop-up in. The
 * music manager's sub_001530D0 fills them, from the track's record (+0x540:
 * string-table indices at +8 name, +0xC album, +0x10 artist) once the
 * track's stream (+0x53C) plays, and sets 5 s (0x3B1694).
 *
 * A user soundtrack's song gets none of it: the track start (sub_001537C0)
 * sends it to the player (sub_00155D60) with +0x565 = 1, "no pop-up", and
 * it has no record nor stream there. So here the same three pointers and
 * the 5 s are set when one of the folder's songs gives its first sound
 * (m_process), to UTF-16 copies of its name as the title lists it, its
 * artist tag and its album tag (else its soundtrack's name). Like the
 * title's own: not with the music volume at 0 (sub_001537C0 sets +0x565 =
 * volume <= 0). The PAL-ENSV addresses are checked (tools/region/xbemap.py);
 * the PAL ones take the shift of their neighbours (0x45BAD0, 0x4AE1FC: +0x320).
 */
#define EATRAX_SCENE    BO3_VA(0x0045BAD0u, 0x0045BDF0u, 0x0045BE90u)
#define POP_LEFT        (EATRAX_SCENE + 0x3Cu)   /* float, seconds */
#define POP_TITLE       (EATRAX_SCENE + 0x40u)
#define POP_ARTIST      (EATRAX_SCENE + 0x44u)
#define POP_ALBUM       (EATRAX_SCENE + 0x48u)
#define MUSIC_VOLUME    BO3_VA(0x004AE1D5u, 0x004AE4F5u, 0x004AE595u)   /* int8, 0..10 steps of 5 */
#define POP_SECONDS     5.0f
#define POP_SETS        4                 /* a new pop-up's strings never overwrite the one going out */
#define POP_SET_BYTES   (3u * XST_NAME_UNITS * 2u)
static uint32_t s_pop_text;               /* POP_SETS sets of three, in the title's heap; 0: none yet */
static unsigned s_pop_next;

/* ── the title's music manager ─────────────────────────────────────── */

/*
 * The title counts the console's soundtracks once, when its music manager
 * is set up (sub_00152E00 -> sub_00155720, during boot), and keeps the
 * number; everything else it reads from the database each time it needs it
 * (the EA GAMES TRAX screen at every step, the player at every song). So a
 * folder chosen while the game runs is in the title's menu at its next visit
 * once that number is right:
 *
 *   manager + 0x0C0   soundtracks counted (the player's +0xB8)
 *   manager + 0x558   sources: that + 1, EA GAMES TRAX being source 0;
 *                     0 until the manager is set up
 *   manager + 0x538   1 while the source in use is EA GAMES TRAX
 *   manager + 0x568   the source chosen (0: EA GAMES TRAX, n: soundtrack n)
 *
 * The number is only changed while the title is on EA GAMES TRAX: a chosen
 * soundtrack is an index into the list that is about to change.
 */
#define MUSIC_MANAGER   BO3_VA(0x004115E8u, 0x00411918u, 0x004119B8u)
#define MGR_COUNT       (MUSIC_MANAGER + 0x0C0)
#define MGR_SOURCES     (MUSIC_MANAGER + 0x558)
#define MGR_ON_EA_TRAX  (MUSIC_MANAGER + 0x538)
#define MGR_CHOSEN      (MUSIC_MANAGER + 0x568)

static int manager_set_up(void)
{
    return MEM32(MGR_SOURCES) != 0 && MEM32(MGR_SOURCES) == MEM32(MGR_COUNT) + 1;
}

static int title_on_ea_trax(void)
{
    return MEM8(MGR_ON_EA_TRAX) != 0 && (int32_t)MEM32(MGR_CHOSEN) < 1;
}

/* ── the folder, from the overlay ──────────────────────────────────── */

#ifdef XBOXRECOMP_HAVE_OVERLAY
/* BO-230, custom music at start (below, bo3_soundtrack_start_source). */
static bo3_start_state s_start;        /* soundtrack_start.h */
#endif
/* The mix with EA GAMES TRAX (audio.custom_music_at_start = "mix"; below,
 * "Mix with EA GAMES TRAX"). s_mix_next: the source a song's end chose,
 * put in place at the manager's next frame; -1 none. */
static int s_mix;
static volatile int32_t s_mix_next = -1;
static int s_mix_inside;                  /* the port's own call of the title's music start */
static int32_t mix_choose(void);

/* What the last change came to, for the line under the overlay's row.
 * NOTE_HELD: read, and held back while a soundtrack of the folder in use is
 * the title's music; put in place at the title's next music start
 * (held_folder_in, BO-243). */
enum { NOTE_NONE, NOTE_LIVE, NOTE_HELD, NOTE_FAILED };
static volatile int s_note;
static volatile int s_held;               /* a folder is held back (the cheap check) */

/* Asked on the scan's thread right before the library is replaced
 * (xbox_SoundtrackSetSwapGate): not while a soundtrack of the library in
 * use is the title's music. Checked then, not only when the folder was
 * chosen: the player can pick a soundtrack in EA GAMES TRAX while a big
 * folder is read (BO-127 finding 11). */
static int swap_gate(void)
{
    return !(manager_set_up() && !title_on_ea_trax());
}

/* The scan of a folder chosen in the overlay is through (its thread): the
 * library is in place; the title's count follows. -1: it was held back
 * (swap_gate) for the title's next music start (held_folder_in). */
static void folder_changed(int soundtracks, int songs)
{
    (void)songs;
    if (soundtracks < 0) {
        s_note = NOTE_HELD;
        s_held = 1;
        fprintf(stderr, "[SOUNDTRACK] a custom soundtrack is the title's music: the new folder is "
                        "held back until the title's thread runs on (held_folder_in)\n");
        return;
    }
    if (manager_set_up()) {
        MEM32(MGR_COUNT) = (uint32_t)soundtracks;
        MEM32(MGR_SOURCES) = (uint32_t)soundtracks + 1;
    }
    s_on = soundtracks > 0;
    fprintf(stderr, "[SOUNDTRACK] the title now counts %d soundtrack%s\n", soundtracks,
            soundtracks == 1 ? "" : "s");
}

#ifdef XBOXRECOMP_HAVE_OVERLAY
static void overlay_chosen(const char *dir)
{
    char now[1024];

    xbox_SoundtrackInfo(now, sizeof now, NULL, NULL);
    if (!strcmp(now, dir) && !xbox_SoundtrackPending(NULL, 0, NULL)) {
        s_note = NOTE_NONE;
        return;
    }
    /* Saved already (the overlay). Read at once; in use when the read is
     * through, or, while one of the soundtracks that would go away is the
     * title's music, at the title's next music start (swap_gate, then
     * held_folder_in). Before BO-243 nothing was read then, and the folder
     * waited for a restart: with custom music at start (BO-230) that was
     * every change. Set first: the scan's thread can say NOTE_HELD before
     * this returns. */
    s_note = NOTE_LIVE;
    if (!xbox_SoundtrackSetFolder(dir, folder_changed))
        s_note = NOTE_FAILED;
}

static void overlay_status(char *out, unsigned n)
{
    char dir[1024];
    int folders = 0, files = 0, songs = 0, st = 0;

    if (xbox_SoundtrackScanning(&folders, &files, &songs)) {
        snprintf(out, n, "Reading the folder: %d file%s in %d folder%s so far...", files,
                 files == 1 ? "" : "s", folders, folders == 1 ? "" : "s");
        return;
    }
    xbox_SoundtrackInfo(dir, sizeof dir, &st, &songs);
    if (s_note == NOTE_HELD && xbox_SoundtrackPending(NULL, 0, NULL))
        snprintf(out, n, "Read. A custom soundtrack is playing: the new folder takes its place as soon as"
                 " the game runs again (close this menu). The song playing now plays to its end.");
    else if (s_note == NOTE_FAILED)
        snprintf(out, n, "Saved. It could not be read now, so it is used from the next start.");
    else if (!st && xbox_SettingsText("audio.custom_music_dir", NULL)[0] && xbox_SoundtrackFolderUnreadable())
        snprintf(out, n, "That folder cannot be read now (moved, deleted, or on a card that is out), so the"
                 " game's own music plays. It is tried again at the next start.");
    else if (st && xbox_SoundtrackScanStopped())
        snprintf(out, n, "%d soundtrack%s, %d song%s. The folder is too big to read whole: choose a"
                 " folder of songs, or a folder of folders of songs.", st, st == 1 ? "" : "s", songs,
                 songs == 1 ? "" : "s");
    else if (st) {
        int left = xbox_SoundtrackLeftOut(NULL, NULL, NULL);
        if (left)
            snprintf(out, n, "%d soundtrack%s, %d song%s in EA GAMES TRAX (X there). %d left out, see below.",
                     st, st == 1 ? "" : "s", songs, songs == 1 ? "" : "s", left);
        else
            snprintf(out, n, "%d soundtrack%s, %d song%s. Find them in EA GAMES TRAX (Driver Details > Settings) with X.",
                     st, st == 1 ? "" : "s", songs, songs == 1 ? "" : "s");
    }
    else if (xbox_SettingsText("audio.custom_music_dir", NULL)[0] && xbox_SoundtrackScanStopped())
        snprintf(out, n, "That folder is too big to read whole (20 000 entries). Choose a folder of"
                 " songs, or a folder of folders of songs.");
    else if (xbox_SettingsText("audio.custom_music_dir", NULL)[0])
        snprintf(out, n, "No music (mp3, flac, ogg, wav) in that folder or the folders directly in it.");
    else
        out[0] = 0;
}

/* What the scan left out, a line each: the unreadable files by name with the
 * reason (three of them; the log has every one), then the limits. */
static int overlay_note(int i, char *out, unsigned n)
{
    int bad = 0, songs = 0, folders = 0, shown;
    char name[96];
    const char *why = "";

    if (xbox_SoundtrackScanning(NULL, NULL, NULL) || !xbox_SoundtrackLeftOut(&bad, &songs, &folders))
        return 0;
    shown = bad > 3 ? 2 : bad;            /* three lines for files at most */
    if (i < shown && xbox_SoundtrackLeftOutFile(i, name, sizeof name, &why)) {
        snprintf(out, n, "  %.60s%s: %s", name, strlen(name) > 60 ? "..." : "", why);
        return 1;
    }
    if (i == shown && bad > shown) {
        snprintf(out, n, "  and %d more file%s that cannot be read (the log lists them)", bad - shown,
                 bad - shown == 1 ? "" : "s");
        return 1;
    }
    if (i == shown + (bad > shown) && (songs || folders)) {
        snprintf(out, n, "  past the limits: %d song%s (500 a folder), %d folder%s (100 soundtracks)",
                 songs, songs == 1 ? "" : "s", folders, folders == 1 ? "" : "s");
        return 1;
    }
    return 0;
}

#if defined(__ANDROID__)
/* Android: the shared storage (the Music and Download folders, a card's
 * /storage/<id>) is read as plain files once the player has given the app
 * READ_MEDIA_AUDIO (Android 13+, the APK's minSdk; the manifest has it). It
 * is asked for here, when the Custom music folder row is opened, never at
 * start-up: SDL's request (SDL_AndroidRequestPermission, SDLActivity's
 * requestPermission) shows the system's dialog and blocks this thread, the
 * overlay's access thread, until the answer. Asked once a run: after a "no"
 * the row says how to allow it in Android's settings, and the next press
 * opens the browser anyway (this app's own Music folder needs nothing). A
 * permission given later in the settings is seen at the next press
 * (Context.checkSelfPermission). */
#include <jni.h>
#include <SDL.h>
#include <SDL_system.h>

#define AUDIO_PERMISSION "android.permission.READ_MEDIA_AUDIO"

/* 1 granted, 0 not, -1 could not be asked (no activity). */
static int android_has_audio_permission(void)
{
    JNIEnv *env = (JNIEnv *)SDL_AndroidGetJNIEnv();
    jobject act = env ? (jobject)SDL_AndroidGetActivity() : NULL;
    jclass cls;
    jmethodID m;
    jstring perm;
    int r = -1;

    if (!act)
        return -1;
    cls = (*env)->GetObjectClass(env, act);
    m = (*env)->GetMethodID(env, cls, "checkSelfPermission", "(Ljava/lang/String;)I");
    perm = (*env)->NewStringUTF(env, AUDIO_PERMISSION);
    if (m && perm && !(*env)->ExceptionCheck(env)) {
        jint v = (*env)->CallIntMethod(env, act, m, perm);
        if (!(*env)->ExceptionCheck(env))
            r = v == 0;                   /* PackageManager.PERMISSION_GRANTED */
    }
    if ((*env)->ExceptionCheck(env))
        (*env)->ExceptionClear(env);
    if (perm)
        (*env)->DeleteLocalRef(env, perm);
    (*env)->DeleteLocalRef(env, cls);
    (*env)->DeleteLocalRef(env, act);
    return r;
}

static int s_audio_asked;                 /* 1 asked this run, 2 and the "no" was shown */

static int overlay_access(char *line, unsigned n)
{
    int has = android_has_audio_permission();

    line[0] = 0;
    if (has != 0)
        return 1;                         /* granted, or nothing to ask with: the browser */
    if (!s_audio_asked) {
        s_audio_asked = 1;
        fprintf(stderr, "[SOUNDTRACK] asking for " AUDIO_PERMISSION "\n");
        if (SDL_AndroidRequestPermission(AUDIO_PERMISSION)) {
            fprintf(stderr, "[SOUNDTRACK] " AUDIO_PERMISSION " granted\n");
            return 1;
        }
        fprintf(stderr, "[SOUNDTRACK] " AUDIO_PERMISSION " denied\n");
    }
    snprintf(line, n, "Android does not let the game read your music files, so only this app's own Music"
             " folder can be used. To allow it: Android Settings > Apps > Takedawn > Permissions >"
             " Music and audio > Allow. Press A for the folder list.");
    if (s_audio_asked == 1) {
        s_audio_asked = 2;
        return 0;                         /* this press: the line is read first */
    }
    return 1;
}

static const xbox_music_folder_ops k_folder_ops = { overlay_status, overlay_chosen, overlay_note, overlay_access };
#else
static const xbox_music_folder_ops k_folder_ops = { overlay_status, overlay_chosen, overlay_note, NULL };
#endif
#endif

void bo3_soundtrack_init(void)
{
    /* The setting as UTF-8 (xbox_SettingsText): on Windows the environment
     * alone would give the folder's name in the ANSI code page. */
#ifdef XBOXRECOMP_HAVE_OVERLAY
    const char *dir = xbox_SettingsText("audio.custom_music_dir", NULL);
#else
    const char *dir = recomp_env(RENV_AUDIO_MUSIC_DIR);
#endif

    /* On the scan's own thread, as a folder chosen in the overlay: a start
     * never waits on the folder (a big one, a slow drive). The title counts
     * the soundtracks when its music manager is set up; a scan that ends
     * after that gives it the count then (folder_changed). */
    xbox_SoundtrackSetSwapGate(swap_gate);
    if (dir && *dir && !xbox_SoundtrackSetFolder(dir, folder_changed))
        fprintf(stderr, "[SOUNDTRACK] the folder could not be read now: custom music is off\n");
#ifdef XBOXRECOMP_HAVE_OVERLAY
    /* BO-230: with a folder, the setting on, the start switch waits for the
     * title's first music start (bo3_soundtrack_start_source). The mix is
     * the same choice's third value, read now too (the row says NEXT START). */
    s_start.pending = dir && *dir && xbox_SettingValue(XS_AUDIO_CUSTOM_AT_START) != 0.0;
    s_mix = dir && *dir && xbox_SettingValue(XS_AUDIO_CUSTOM_AT_START) == 2.0;
#endif
#ifdef XBOXRECOMP_HAVE_OVERLAY
    xbox_OverlaySetMusicFolder(&k_folder_ops);
#endif
}

/* ── a folder held back (BO-243) ───────────────────────────────────── */

/*
 * A folder read while a soundtrack of the folder in use was the title's
 * music (swap_gate said no) is put in place on the title's thread, at the
 * first of:
 *
 *   - the decoder's Process (m_process), once a frame while a song of the
 *     folder plays: the song goes on (its file is open), and what the title
 *     holds of the old list is made the new list's: the source chosen and
 *     the source in use, the source's descriptor (as sub_00155CB0 makes it
 *     from the database: the soundtrack's id, song count, length and name,
 *     manager+0x4E4, copied there by sub_001535C0), the player's copy of
 *     the id and count (player = manager+8: +0xAC count, +0xB0 id) and the
 *     track number (manager+0x554, player+0xB4) brought into the new count.
 *     The next song is then the new soundtrack's, and the EA GAMES TRAX
 *     screen opens on the new list (its candidate is the source in use).
 *   - the entry of the title's music start (sub_00155420): it is about to
 *     stop the music and build all of that from the source chosen, so only
 *     that is made the new list's.
 *
 * A soundtrack becomes the new folder's one of the same name, else its
 * first (as the start switch does with a name the folder lacks), EA GAMES
 * TRAX when the new folder has none. Not the player's choice: not
 * remembered (s_start.seen follows).
 */
#define MGR_DESC        0x4E4u           /* the source's descriptor, 0x58 bytes */
#define MGR_IN_USE      0x534u           /* the source in use (descriptor + 0x50) */
#define MGR_TRACK       0x554u           /* the track number */
#define PLAYER          0x008u           /* the player, in the manager */
#define PL_COUNT        0xACu
#define PL_ID           0xB0u
#define PL_TRACK        0xB4u

/* The new library's index for the old library's soundtrack `source` (1..):
 * by name, else the first; -1 when the new one has none. */
static int remap(const char *name, int n)
{
    return bo3_held_target(n, name[0] ? xbox_SoundtrackIndexOfName(name) : -1);
}

static void held_folder_in(int playing)
{
    const uint32_t mgr = MUSIC_MANAGER;
    char chosen_name[96] = "", use_name[96] = "";
    int32_t chosen, in_use, chosen_new, use_new = 0;
    int n = 0, songs = 0, k, playing_custom;

    int pend_st = 0;

    if (!s_held || !manager_set_up())
        return;
    if (!xbox_SoundtrackPending(NULL, 0, &pend_st)) {
        s_held = 0;                       /* replaced by a newer choice meanwhile */
        return;
    }
    chosen = (int32_t)MEM32(MGR_CHOSEN);
    in_use = (int32_t)MEM32(mgr + MGR_IN_USE);
    playing_custom = playing && MEM8(MGR_ON_EA_TRAX) == 0 && in_use >= 1;
    /* A song plays and the new folder has no soundtrack: nothing to make
     * the music in use; the title's next music start does it (EA). */
    if (playing_custom && pend_st < 1)
        return;
    if (chosen >= 1)
        xbox_SoundtrackNameOf(chosen - 1, chosen_name, sizeof chosen_name);
    if (playing_custom)
        xbox_SoundtrackNameOf(in_use - 1, use_name, sizeof use_name);
    s_held = 0;
    if (!xbox_SoundtrackApplyPending(&n, &songs))
        return;
    MEM32(MGR_COUNT) = (uint32_t)n;
    MEM32(MGR_SOURCES) = (uint32_t)n + 1;
    s_on = n > 0;
    chosen_new = chosen;
    if (chosen >= 1) {
        k = remap(chosen_name, n);
        chosen_new = k + 1;
        MEM32(MGR_CHOSEN) = (uint32_t)chosen_new;
    }
    if (playing_custom) {
        const xst_library *lib = xbox_SoundtrackLibrary();
        k = remap(use_name, n);
        if (k >= 0 && lib && k < lib->n_st) {
            const xst_soundtrack *st = &lib->st[k];
            uint32_t count = (uint32_t)st->count, track = MEM32(mgr + MGR_TRACK);
            use_new = k + 1;
            MEM32(mgr + MGR_DESC + 0) = st->id;
            MEM32(mgr + MGR_DESC + 4) = count;
            MEM32(mgr + MGR_DESC + 8) = st->ms;
            memcpy((void *)XBOX_PTR(mgr + MGR_DESC + 0xC), st->name, sizeof st->name);
            MEM32(mgr + MGR_IN_USE) = (uint32_t)use_new;
            MEM32(mgr + PLAYER + PL_ID) = st->id;
            MEM32(mgr + PLAYER + PL_COUNT) = count;
            if (count && track != 0xFFFFFFFFu && track >= count) {
                MEM32(mgr + MGR_TRACK) = track % count;
                MEM32(mgr + PLAYER + PL_TRACK) = track % count;
            }
        }
    }
#ifdef XBOXRECOMP_HAVE_OVERLAY
    s_start.seen = chosen_new;
#endif
    s_note = NOTE_LIVE;
    fprintf(stderr, "[SOUNDTRACK] the title now counts %d soundtrack%s (the folder held back, %s); "
                    "chosen %d \"%s\" -> %d, in use %d \"%s\" -> %d\n", n, n == 1 ? "" : "s",
            playing ? "while a song plays" : "at a music start", (int)chosen, chosen_name, (int)chosen_new,
            (int)in_use, use_name, playing_custom ? (int)use_new : (int)in_use);
}

/* ── the decoder object's methods ──────────────────────────────────── */

/* A stdcall return: the HRESULT, the return address and the arguments. */
static void ret(uint32_t hr, uint32_t arg_bytes)
{
    g_eax = hr;
    g_esp += 4 + arg_bytes;
}

static int slot_of(uint32_t obj)
{
    uint32_t i;
    if (!obj || MEM32(obj + 4) != OBJ_MARK)
        return -1;
    i = MEM32(obj + 8);
    return i < SLOTS && s_slot[i].used ? (int)i : -1;
}

static void m_addref(void)        { ret(1, 4); }
static void m_get_info(void)      { ret(E_NOTIMPL, 8); }
static void m_discontinuity(void) { ret(S_OK, 4); }
static void m_flush(void)         { ret(S_OK, 4); }
static void m_seek(void)          { ret(E_NOTIMPL, 16); }
static void m_get_length(void)    { ret(E_NOTIMPL, 8); }
static void m_do_work(void)       { ret(S_OK, 4); }

static void m_release(void)
{
    uint32_t obj = MEM32(g_esp + 4);
    int i = slot_of(obj);

    if (i >= 0) {
        xst_stream_close(s_slot[i].stream);
        s_slot[i].stream = NULL;
        s_slot[i].used = 0;
        MEM32(obj + 4) = 0;
        PUSH32(g_esp, WMA_HEAP_TAG);
        PUSH32(g_esp, obj);
        PUSH32(g_esp, 0);
        BO3_SUB(sub_001D2919, sub_001D2C39, sub_001D2CD9)();
    }
    ret(0, 4);
}

static void m_get_status(void)
{
    uint32_t out = MEM32(g_esp + 8);
    if (out)
        MEM32(out) = XMO_STATUSF_ACCEPT_OUTPUT_DATA;
    ret(S_OK, 8);
}

static uint32_t pop_put(uint32_t at, const uint16_t *text)
{
    unsigned k;
    for (k = 0; k < XST_NAME_UNITS - 1 && text[k]; k++)
        MEM16(at + 2u * k) = text[k];
    MEM16(at + 2u * k) = 0;
    return at;
}

static void pop_log(char *out, size_t n, const uint16_t *text)
{
    size_t k;
    for (k = 0; k + 1 < n && k < XST_NAME_UNITS && text[k]; k++)
        out[k] = text[k] < 0x80 ? (char)text[k] : '?';
    out[k] = 0;
}

/* The pop-up for the song of slot i, which has just given its first sound
 * (the title's thread: the scene's tick runs there too). */
static void popup_show(int i)
{
    uint32_t set;
    float left = POP_SECONDS;
    uint32_t bits;
    char t[XST_NAME_UNITS], a[XST_NAME_UNITS];

    s_slot[i].popup = 0;
    if (!s_pop_text || (int8_t)MEM8(MUSIC_VOLUME) <= 0)
        return;
    set = s_pop_text + (s_pop_next++ % POP_SETS) * POP_SET_BYTES;
    MEM32(POP_TITLE) = pop_put(set, s_slot[i].title);
    MEM32(POP_ARTIST) = pop_put(set + XST_NAME_UNITS * 2u, s_slot[i].artist);
    MEM32(POP_ALBUM) = pop_put(set + XST_NAME_UNITS * 4u, s_slot[i].album);
    memcpy(&bits, &left, sizeof bits);
    MEM32(POP_LEFT) = bits;
    pop_log(t, sizeof t, s_slot[i].title);
    pop_log(a, sizeof a, s_slot[i].artist);
    fprintf(stderr, "[SOUNDTRACK] EA TRAX pop-up: \"%s\" by \"%s\"\n", t, a);
}

/* Process(this, input, output): XMEDIAPACKET { buffer, max size, -> completed
 * size, -> status, ... }. Whole packets until the song ends (its last one
 * padded with silence: the title submits every packet at full size), then 0
 * bytes, which the title takes as the end. */
static void m_process(void)
{
    int i = slot_of(MEM32(g_esp + 4));
    uint32_t pkt = MEM32(g_esp + 12);

    if (s_held)
        held_folder_in(1);

    if (pkt) {
        uint32_t buf = MEM32(pkt), max = MEM32(pkt + 4) & ~3u;
        uint32_t done = MEM32(pkt + 8), status = MEM32(pkt + 12), bytes = 0;

        if (i >= 0 && s_slot[i].stream && buf && max) {
            int16_t *pcm = (int16_t *)XBOX_PTR(buf);
            size_t got = xst_stream_read(s_slot[i].stream, pcm, max / 4);
            if (got) {
                memset((char *)pcm + got * 4, 0, max - got * 4);
                bytes = max;
                if (s_mix_next >= 0)
                    s_slot[i].popup = 0;  /* the mix stops it at the next frame: not worth a pop-up */
                else if (s_slot[i].popup)
                    popup_show(i);
            }
        }
        if (done)
            MEM32(done) = bytes;
        if (status)
            MEM32(status) = S_OK;
    }
    ret(S_OK, 12);
}

/* XMediaObject (AddRef, Release, GetInfo, GetStatus, Process, Discontinuity,
 * Flush), then XFileMediaObject (Seek, GetLength, DoWork). */
static const bo3_guest_fn k_methods[10] = {
    m_addref, m_release, m_get_info, m_get_status, m_process,
    m_discontinuity, m_flush, m_seek, m_get_length, m_do_work,
};

bo3_guest_fn bo3_soundtrack_lookup(uint32_t xbox_va)
{
    if (xbox_va < BO3_SOUNDTRACK_VA_BASE || xbox_va >= BO3_SOUNDTRACK_VA_END || (xbox_va & 3))
        return (bo3_guest_fn)0;
    return k_methods[(xbox_va - BO3_SOUNDTRACK_VA_BASE) / 4];
}

/* ── the title's own track start ───────────────────────────────────── */

/*
 * sub_001537C0(eax = track index, edi = manager) starts a track of the
 * source in use. For EA GAMES TRAX it takes the track's record from a table
 * of 44 (0x3EC450, 24 bytes each: manager+0x540 = table + index * 24) and
 * never checks the index. The title has ways to arrive there with an index
 * that belongs to the list it is leaving: sub_00155420 picks the next index
 * (sub_00153660: the one after the last, or a random one of the list's
 * count) BEFORE it switches the source, and the EA GAMES TRAX screen
 * previews "the same row" after X or a cancel. From a console soundtrack of
 * more than 44 songs back to EA GAMES TRAX that index can be 44 or more:
 * the record is then whatever lies after the table, and the pop-up
 * (sub_001530D0, 0x153161) takes two of its words for string indices and
 * faults; the track-failed path (0x15305E) clears a bit in a byte of the
 * profile at 0x4AE1A0 + index. (BO-120: a folder of 142 songs, index 59.)
 *
 * So: an index EA GAMES TRAX does not have is brought into its range
 * before the title's code runs. Always: a soundtrack database copied from a
 * console with more than 44 songs in one soundtrack exposes it with no
 * music folder at all, and so does a folder changed under a chosen
 * soundtrack (BO-127 findings 11, 17). An index in range (every one the
 * title gives in a run without those) goes through untouched: the check
 * only reads two words of the manager.
 */
#define MGR_EA_FLAG   0x538u             /* this source is EA GAMES TRAX */
#define MGR_SONGS     0x4E8u             /* its number of tracks */

static int mix_song_end(int on_ea);
static uint32_t mix_rand(void);

/* sub_001537C0's call at the end (or skip) of an EA GAMES TRAX track: the
 * manager's update (sub_00152F30) found the track's stream done, released
 * it (sub_00153310: state 6, stopped) and asks for the next one. */
#define RET_EA_TRACK_END    BO3_VA(0x0015308Eu, 0x0015332Eu, 0x001533CEu)

void bo3_soundtrack_start_track(bo3_guest_fn title_fn)
{
    uint32_t mgr = g_edi, index = g_eax, count;

    /* The mix: the next song comes from the soundtrack. The title's own
     * next track is not started; the music stays stopped until the switch
     * at the manager's next frame (bo3_soundtrack_music_frame). */
    if (s_mix && MEM32(g_esp) == RET_EA_TRACK_END && MEM8(mgr + MGR_EA_FLAG) != 0 && mix_song_end(1))
        return;
    if (index != 0xFFFFFFFFu && MEM8(mgr + MGR_EA_FLAG) != 0) {
        count = MEM32(mgr + MGR_SONGS);
        if (count && index >= count) {
            static int said;
            g_eax = index % count;
            if (said < 8) {
                said++;
                fprintf(stderr, "[SOUNDTRACK] EA GAMES TRAX was asked for track %u of %u (an index "
                                "of the custom list): track %u instead\n",
                        (unsigned)index, (unsigned)count, (unsigned)g_eax);
            }
        }
    }
    /* The mix's own switch: the first song of the source switched to is a
     * random one of it (the title would take the one after the index of
     * the list it left, so songs of either would come in order). A custom
     * list shorter than the index the title gives is covered too. */
    if (s_mix_inside && index != 0xFFFFFFFFu) {
        count = MEM32(mgr + MGR_SONGS);
        if (count)
            g_eax = mix_rand() % count;
    }
    title_fn();
}

/* ── custom music at start (BO-230) ────────────────────────────────── */

/*
 * What the title does, from its code (docs/custom-music.md):
 *
 *   - boot (sub_00153B00): manager+0x568 = 0, EA GAMES TRAX. Nothing in the
 *     profile holds the source: the EA GAMES TRAX screen keeps the profile's
 *     per-track flags (0x4AE1A0..) and the random-order byte (0x4AE1DA), and
 *     the source it confirms goes to the manager (0x411B50, +0x568) only.
 *     So the title starts on EA GAMES TRAX every run.
 *   - the screen: X steps its own candidate (screen+0x93C) through the
 *     sources, wrapping to 0; A (sub_00084260, 0x842A9) copies it to
 *     manager+0x568; the screen's exit then runs sub_00155420.
 *   - sub_00155420(manager): stops the music, reads manager+0x568, makes the
 *     source's descriptor (0: EA GAMES TRAX's at 0x3EC870, n: soundtrack n-1
 *     through sub_00155CB0), picks the next track and starts it.
 *
 * So the title is switched the way its screen does it: manager+0x568 = n,
 * then the title's own sub_00155420 starts it. The wrap sits at the entry of
 * sub_00155420, which is only ever called to start (or restart) a track: no
 * song is cut short for it, and the first call after boot is the first music
 * the player hears. The choice is seen there too: a value of +0x568 that is
 * not the one last seen is the player's confirm.
 */
#define MGR_SOURCE_CHOSEN   0x568u
#define SOUNDTRACK_KEY      "audio.custom_music_soundtrack"

#ifdef XBOXRECOMP_HAVE_OVERLAY
/* The soundtrack to start on: its index, or -1 for EA GAMES TRAX (the
 * player's last choice, or nothing to switch). Nothing chosen yet: the
 * first. A name the folder no longer has: the first. */
static int start_target(void)
{
    int locked = 0, n = 0;
    const char *name;

    xbox_SoundtrackInfo(NULL, 0, &n, NULL);
    name = xbox_SettingsText(SOUNDTRACK_KEY, &locked);
    return bo3_start_target(n, xbox_SettingsTextIsSet(SOUNDTRACK_KEY) || (locked && name[0]), name,
                            name[0] ? xbox_SoundtrackIndexOfName(name) : -1);
}

static void remember_source(int32_t source)
{
    char name[96] = "";

    if (source >= 1 && !xbox_SoundtrackNameOf(source - 1, name, sizeof name))
        return;                           /* a source the library does not have: not ours to note */
    if (strcmp(xbox_SettingsText(SOUNDTRACK_KEY, NULL), name) || !xbox_SettingsTextIsSet(SOUNDTRACK_KEY)) {
        xbox_SettingsSetText(SOUNDTRACK_KEY, name);
        xbox_SettingsFlush();
        fprintf(stderr, "[SOUNDTRACK] chosen in the game: %s%s%s (remembered)\n",
                name[0] ? "\"" : "EA GAMES TRAX", name, name[0] ? "\"" : "");
    }
}
#endif

void bo3_soundtrack_start_source(bo3_guest_fn title_fn)
{
    held_folder_in(0);
    /* A music start of the title's own (a race's, a menu's) replaces a mix
     * switch still waiting for the next frame: it draws its own. */
    if (!s_mix_inside)
        s_mix_next = -1;
#ifdef XBOXRECOMP_HAVE_OVERLAY
    /* Only with a library in use and the manager counting it: the count is
     * the title's once its music manager is set up, and the scan can end
     * after the title has booted (folder_changed). */
    if (s_on && manager_set_up()) {
        uint32_t mgr = MEM32(g_esp + 4);
        int32_t cur = (int32_t)MEM32(mgr + MGR_SOURCE_CHOSEN), source = cur;
        bo3_start_action act = bo3_start_step(&s_start, cur, start_target, &source);

        switch (act) {
        case BO3_START_SWITCH: {
            char name[96] = "";
            xbox_SoundtrackNameOf(source - 1, name, sizeof name);
            MEM32(mgr + MGR_SOURCE_CHOSEN) = (uint32_t)source;
            fprintf(stderr, "[SOUNDTRACK] custom music at start: soundtrack %d \"%s\"\n", source, name);
            break;
        }
        case BO3_START_EA:
            fprintf(stderr, "[SOUNDTRACK] custom music at start: EA GAMES TRAX was the last choice\n");
            break;
        case BO3_START_REMEMBER:
            /* The player's confirm in the EA GAMES TRAX screen (before our
             * start switch, or after it). */
            remember_source(source);
            break;
        default:
            break;
        }
        /* The mix: every music start the title makes (the game's start, a
         * race's, the menus' after it) draws its source, but for the
         * player's own pick in the EA GAMES TRAX screen, which plays as
         * picked, and the mix's own switch (bo3_soundtrack_music_frame). */
        if (s_mix && !s_mix_inside && act != BO3_START_REMEMBER) {
            int32_t src = mix_choose();
            if (src != (int32_t)MEM32(mgr + MGR_SOURCE_CHOSEN))
                fprintf(stderr, "[SOUNDTRACK] mix: this music start plays %s\n",
                        src ? "the soundtrack" : "EA GAMES TRAX");
            MEM32(mgr + MGR_SOURCE_CHOSEN) = (uint32_t)src;
            s_start.seen = src;
        }
    }
#endif
    title_fn();
}

/* ── Mix with EA GAMES TRAX ────────────────────────────────────────── */

/*
 * audio.custom_music_at_start = "mix": songs of the custom soundtrack the
 * player last picked (the first until a pick, as for the start switch) and
 * of EA GAMES TRAX, at random, every song as likely as any other: the
 * soundtrack's N songs against EA GAMES TRAX's 44 (0x3EC450).
 *
 * The title plays one source at a time and goes on in it at a song's end:
 *
 *   EA GAMES TRAX    the manager's update (sub_00152F30) finds the track's
 *                    stream done, releases it (sub_00153310: state 6) and
 *                    starts the next track (sub_00153660, sub_001537C0 from
 *                    0x153089; the skip ends there too)
 *   a soundtrack     the player's update (sub_00155900) gets the decoder's
 *                    last packet, closes the song (sub_00155C00) and asks
 *                    for the next (sub_00153660, sub_00155D60 from 0x155B03)
 *
 * At each of those a draw says which source the next song is from. To stay
 * in the source, the title goes on as always. To change, the source is put
 * in place the way the EA GAMES TRAX screen does it, at the start of the
 * manager's next frame (bo3_soundtrack_music_frame, outside the player's
 * update): manager+0x568 = the source, then the title's own sub_00155420,
 * which stops what plays, makes the source's descriptor and starts a track
 * of it (made a random one, bo3_soundtrack_start_track). From EA GAMES TRAX
 * the next track is not started at all (the music stays stopped for that
 * frame); from a soundtrack the next song is asked for as always and
 * stopped by the switch, without its pop-up.
 *
 * Every other music start of the title draws too (above), so the race's
 * first song is as likely to be either.
 */
#define EA_TRACKS   44

static uint32_t mix_rand(void)
{
    static uint32_t x;
    if (!x)
        x = (uint32_t)time(NULL) * 2654435761u ^ (uint32_t)clock() ^ 0x9E3779B9u;
    if (!x)
        x = 1;
    x ^= x << 13;
    x ^= x >> 17;
    x ^= x << 5;
    return x;
}

/* The soundtrack mixed in, as a source (1..), 0 when there is none. */
static int32_t mix_custom_source(void)
{
#ifdef XBOXRECOMP_HAVE_OVERLAY
    int n = 0;
    const char *name;

    xbox_SoundtrackInfo(NULL, 0, &n, NULL);
    name = xbox_SettingsText(SOUNDTRACK_KEY, NULL);
    return bo3_held_target(n, name[0] ? xbox_SoundtrackIndexOfName(name) : -1) + 1;
#else
    return 0;
#endif
}

/* The source of the next song: 0 EA GAMES TRAX, n the soundtrack. */
static int32_t mix_choose(void)
{
    const xst_library *lib = xbox_SoundtrackLibrary();
    int32_t c = mix_custom_source();
    int songs = c >= 1 && lib && c <= lib->n_st ? lib->st[c - 1].count : 0;

    return bo3_mix_pick_custom(mix_rand(), songs, EA_TRACKS) ? c : 0;
}

/* A song ended, of EA GAMES TRAX (on_ea) or of the soundtrack: 1 when the
 * next one is the other's (s_mix_next set for the next frame). */
static int mix_song_end(int on_ea)
{
    int32_t src;

    if (!s_on || !manager_set_up() || s_mix_next >= 0)
        return s_mix_next >= 0;
    src = mix_choose();
    if ((src != 0) != !!on_ea)
        return 0;
    s_mix_next = src;
    fprintf(stderr, "[SOUNDTRACK] mix: the next song is from %s\n", src ? "the soundtrack" : "EA GAMES TRAX");
    return 1;
}

/* sub_00155D60's call at the end of a soundtrack's song (the player's
 * update, sub_00155900). */
#define RET_CUSTOM_SONG_END BO3_VA(0x00155B08u, 0x00155DA8u, 0x00155E48u)

void bo3_soundtrack_next_song(bo3_guest_fn title_fn)
{
    if (s_mix && MEM32(g_esp) == RET_CUSTOM_SONG_END && MEM8(MGR_ON_EA_TRAX) == 0)
        mix_song_end(0);
    title_fn();
}

/* The title's music start, as its screens call it: stdcall (manager). */
extern void BO3_SUB(sub_00155420, sub_001556C0, sub_00155760)(void);

void bo3_soundtrack_music_frame(bo3_guest_fn title_fn)
{
    int32_t src = s_mix_next;

    if (src >= 0) {
        s_mix_next = -1;
        if (s_mix && s_on && manager_set_up()) {
            uint32_t mgr = MUSIC_MANAGER;
            uint32_t a = g_eax, c = g_ecx, d = g_edx, sp = g_esp;

            MEM32(mgr + MGR_SOURCE_CHOSEN) = (uint32_t)src;
#ifdef XBOXRECOMP_HAVE_OVERLAY
            s_start.seen = src;           /* the mix's, not the player's pick */
#endif
            s_mix_inside = 1;
            PUSH32(g_esp, mgr);
            PUSH32(g_esp, 0);             /* the return address */
            BO3_SUB(sub_00155420, sub_001556C0, sub_00155760)();
            s_mix_inside = 0;
            g_eax = a; g_ecx = c; g_edx = d; g_esp = sp;
        }
    }
    title_fn();
}

/* ── the two wrapped functions ─────────────────────────────────────── */

void bo3_soundtrack_open_song(bo3_guest_fn title_fn)
{
    uint32_t song;

    if (!s_on) {
        title_fn();
        return;
    }
    song = MEM32(g_esp + 4);
    title_fn();
    xbox_SoundtrackNoteOpen(g_eax, song);
}

void bo3_soundtrack_create_decoder(bo3_guest_fn title_fn)
{
    uint32_t desc, out, obj;
    xst_stream *stream;
    int ours = 0, i, k;

    if (!s_on) {
        title_fn();
        return;
    }
    desc = MEM32(g_esp + 4);
    out = MEM32(g_esp + 8);
    stream = desc ? xbox_SoundtrackOpenHandle(MEM32(desc + 4), &ours) : NULL;
    if (!ours) {
        title_fn();
        return;
    }
    /* The EA TRAX pop-up's text, once a run: in the title's heap, as the
     * title's own strings are (the scene keeps the pointers). */
    if (!s_pop_text) {
        PUSH32(g_esp, WMA_HEAP_TAG);
        PUSH32(g_esp, POP_SETS * POP_SET_BYTES);
        PUSH32(g_esp, 0);
        BO3_SUB(sub_001D2879, sub_001D2B99, sub_001D2C39)();
        s_pop_text = g_eax;
    }
    /* A file that would not open still gets its object: one that is at its
     * end at once, so the title moves on to the next song. */
    for (i = 0; i < SLOTS && s_slot[i].used; i++)
        ;
    obj = 0;
    if (i < SLOTS) {
        PUSH32(g_esp, WMA_HEAP_TAG);
        PUSH32(g_esp, OBJ_SIZE);
        PUSH32(g_esp, 0);
        BO3_SUB(sub_001D2879, sub_001D2B99, sub_001D2C39)();
        obj = g_eax;
    }
    if (!obj) {
        xst_stream_close(stream);
        if (out)
            MEM32(out) = 0;
        ret(E_OUTOFMEMORY, 8);
        return;
    }
    s_slot[i].used = 1;
    s_slot[i].stream = stream;
    {
        uint16_t st_name[XST_NAME_UNITS] = { 0 };
        s_slot[i].popup = stream && xbox_SoundtrackHandleTags(MEM32(desc + 4), s_slot[i].title, s_slot[i].artist,
                                                              s_slot[i].album, st_name);
        if (!s_slot[i].album[0])          /* no album tag: the soundtrack's name, the folder's */
            memcpy(s_slot[i].album, st_name, sizeof st_name);
    }
    MEM32(obj) = obj + OBJ_VTABLE;
    MEM32(obj + 4) = OBJ_MARK;
    MEM32(obj + 8) = (uint32_t)i;
    for (k = 0; k < 10; k++)
        MEM32(obj + OBJ_VTABLE + (uint32_t)k * 4) = BO3_SOUNDTRACK_VA_BASE + (uint32_t)k * 4;
    if (out)
        MEM32(out) = obj;
    ret(S_OK, 8);
}
