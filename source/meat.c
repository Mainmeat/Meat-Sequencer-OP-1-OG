/* meat: a drum and synth recorder for Opus 2 (original OP-1, firmware 246).
 *
 * Choose it in the sequencer list (shift + the sequencer key) for the drum, the synth or both: each has its own take.
 * On the synth the rows are the notes played (highest at the top, up to 24 different notes), and a key held off its
 * page plays the loop transposed from c, as pattern does. On its page (the sequencer key):
 *
 *   rec     a bar's count-in with a click, then everything you play on the drum is recorded, just as you play it,
 *           round a loop of the bars the red encoder sets (1-4): each time round you hear what you played and can
 *           add more. Stop ends it. Rec while it plays adds hits on top (overdub); rec again stops adding.
 *   play    loops the take.        stop    stops.        shift + stop    clears the take.
 *   orange push  the bars reset: every part's own loop back to the whole loop, and every part back in line.
 *   shift + a push (blue, green, white, orange)  sequences 1 to 4, straight to it.
 *           Each its own take (the synth's and the drum's four each): it comes in on the next sixteenth, carrying on
 *           from the same place (stopped: at once). "seq n" by the name.
 *   green push  latch: a key starting the loop off its page (into the tape, say) leaves it going when let go; stop on
 *           its page, or the green push again, stops it.
 *   A part shortened to a bar or less starts again on each bar's one, a longer one on the loop's one: whatever their
 *   lengths, they all line up again on the one. A part new to a take starts in its groove (the swing and feel of the
 *   part with the most hits).
 *   off its page (the drum's other screens, tape, mixer), with meat on and a take there, the keyboard plays the loop
 *           as the OP-1's own sequencers do: hold a key and it plays from the top, at the OP-1's tempo; let go and it
 *           stops. While it loops from play, a key starts it again from the top. (The held key's pitch is kept for
 *           when the core lets a sequencer transpose the drum; for now it plays as recorded.)
 *   the sequencer key  turns meat off and on, as the OP-1's own sequencers: off, the loop stops and the keys just
 *           play the drum; on again, a take that is there loops again.
 *
 *   blue    the part: all, then each drum row in turn, a blue rectangle round it; green and white change only it.
 *   Every hit is quantised to the nearest sixteenth as it is recorded.
 *   green   swing: 50% straight .. 75%: the off sixteenths later. The same in all four sequences. The word swing
 *           leans right the more the part swings.
 *   white   feel: the part leans ahead (uptight, left) or lays back (lazy, right), every hit of it, up to a 32nd.
 *           Its place on the screen shows only the word: uptight, on beat or lazy.
 *   orange  bars: the loop's length, 1-4. Shorter hides the hits past its end (they come back if you lengthen it).
 *   shift + orange  the eraser: holding shift shows a cursor on the grid (only the chosen part's row when one is
 *                   chosen). On "all", turning moves it a beat a click and deletes every row's hits in each
 *                   sixteenth it rolls onto. With a part chosen, it aims instead: a sixteenth a click, erasing nothing,
 *                   its box staying shown after shift is let go; split then erases that part's one hit there (shift held or not).
 *                   Blue back to "all" hides the box.
 *   orange (red)    on "all", the loop's bars (1-4). With a part chosen, that part's own loop instead (polymeter): a
 *                   sixteenth a quarter click, shown as its number of steps; all the way up, the whole loop. A
 *                   shortened part goes round its own loop against the rest, all lining up again from play.
 *   blue push       mutes the chosen part (kept, shown dimmed, not played) or unmutes it; on "all", mutes every
 *                   part, or brings them all back if any are muted.
 *   shift + green   on the drum, the chosen part's level: full, loud, medium, soft, quiet, silent (its velocity).
 *
 * The grid shows one row for each drum key used, the sixteenths as lines, and every hit where it plays now: off the
 * lines as played, sliding onto them as blue turns up.
 *
 * Threads: keys arrive in the key thread and go through a one-way queue to the block handler (the sequencer thread),
 * which alone owns the take, the clock and the notes. The click is mixed into the master in the audio block. The
 * display thread only reads.
 */
#include "opus_plugin.h"
#include "op1fw.h"
#include "meat_font.h"

#define TPB 96                      /* ticks a beat (the OS's clock) */
#define BAR (4 * TPB)
#define TK(x) ((int)(x) * 65536)    /* ticks to 16.16 */
#define MAXBARS 4
#define MAXSTEPS (MAXBARS * 16)
#define MAXHITS 512
#define QLEN 64                     /* key events waiting for the block handler (power of two) */

enum { STOPPED, COUNTIN, RECORD, PLAY, OVERDUB };

static struct opl_self *me;

/* Settings, kept by the core (the manifest's `setting` lines). */
static volatile int set_steps = 32;   /* the loop's length in sixteenths (red on "all"): 1 .. 64 */
/* Length, each part its own (shift + blue): how long each hit's note is held, from a blip to the whole sample.
 * 0 is as played (the time the key was held); the rest are fixed lengths in ticks, so they follow the tempo. */
#define LEN_MIN (-4)
#define LEN_MAX 4
static const int LEN_TK[9] = {TK(1) / 2, TK(1), TK(3), TK(6), 0, TK(24), TK(48), TK(96), TK(4 * 4 * 96)};
/* The drum's gate, for samples set to one shot (which a note off does not stop): -1 open, > 0 the ticks a shortened
 * hit has left, 0 shut. The newest hit decides: a shortened one shuts the drum's sound when its length is up (unless
 * another shortened one is still due to sound longer); any other hit, or a key played by hand, opens it again. */
static volatile int gate_left = -1;
/* The gate shuts the whole drum (the OS mixes its keys into one sound), so a shortened part must not shut it on another
 * part's hit just played: for a sixteenth after any hit left to ring, a shortened one does not shut it. After
 * that a shortened hit shuts the whole drum when its length is up, a long tail (an 808's) cut with it. */
static int ring_hold;
static int gate_gain = 32767;       /* q15, the audio block's own */
static const char *const LEN_WORD[9] = {"blip", "tiny", "snip", "short", "as played", "medium", "long", "longer",
                                        "full"};
static volatile unsigned params_ver = 1;

/* ---- the take: written by the block handler only ---- */

struct hit {
    int pos;                        /* 16.16 ticks into the loop, as played */
    int gate;                       /* how long the key was held, 16.16 ticks */
    int eff;                        /* where it plays now: quantised, swung, felt, drifting */
    unsigned char key, note, vel, open, fresh;   /* key: its row (the drum key; on the synth, a row per note) */
    unsigned char pk;               /* the keyboard key that played it */
};

/* Two takes, the synth's and the drum's: meat can be chosen for either or both. The block handler swaps which one
 * is in use when the OP-1 changes instrument. Each keeps its parts' swing, feel and length (24 parts: on the drum
 * one per drum key, on the synth one per note played, up to 24 different notes). */
struct bank {
    struct hit b_hits[MAXHITS];
    volatile int b_nhits;
    volatile signed char swing[24], feel[24], len[24];   /* swing 50-75, feel -100..100, length LEN_MIN..LEN_MAX */
    volatile signed char pitch[24]; /* the synth: semitones, -24..24 (shift + green) */
    volatile signed char lvl[24];
    volatile unsigned char mute[24];   /* the blue push: a part muted, kept but not played */
    volatile unsigned char plen[24];   /* polymeter (red, a part chosen): its own loop, in sixteenths; 0 the whole */   /* the drum: each part's level, 0 full .. LVL_MAX silent (shift + green) */
    volatile signed char drrr[24];  /* drrr, a MIDI delay: 0 off, else (division x 4 + repeats - 1) + 1 (shift + white) */
    volatile int b_sel;             /* the part the blue encoder has chosen: -1 all */
    volatile int b_enabled;         /* the sequencer key's on and off */
    int b_open[24];                 /* the hit each held keyboard key is recording, or -1 */
    unsigned char row_note[24];     /* the synth: each part's note */
    unsigned char nrows;
};
/* Four sequences for each instrument (shift + an encoder's push, blue to orange): each its own take. The one playing
 * is store[instrument][cur_seq[instrument]]; another asked for comes in on the next sixteenth, carrying on from the
 * same place in the loop (stopped: at once). */
#define NSEQ 4
static struct bank store[2][NSEQ] __attribute__((aligned(32)));   /* (read straight from flash: aligned) */
static volatile int cur_seq[2];
static volatile int want_seq[2] = {-1, -1};
#define banks(m) (store[m][cur_seq[m]])
static volatile int cur = 1;        /* the take in use: 0 the synth's, 1 the drum's */
static volatile int latch[2];       /* green push: a key starting the loop off its page leaves it going when let go */
static volatile int chosen_m[2] = {1, 1};   /* meat is the instrument's sequencer (until the OS says otherwise) */
#define BK (banks(cur))
#define hits BK.b_hits
#define nhits BK.b_nhits
#define part_swing BK.swing
#define part_feel BK.feel
#define part_len BK.len
#define part_pitch BK.pitch
#define part_drrr BK.drrr
#define part_lvl BK.lvl
#define part_mute BK.mute
#define part_plen BK.plen
#define LVL_MAX 5
static const unsigned char LVL_PCT[LVL_MAX + 1] = {100, 78, 58, 40, 22, 0};
static const char *const LVL_WORD[LVL_MAX + 1] = {"full", "loud", "medium", "soft", "quiet", "silent"};
#define DRRR_MAX 16                 /* 4 divisions (quarters, eighths, 16ths, 32nds) x 1-4 repeats */
#define sel BK.b_sel
#define enabled BK.b_enabled
#define open_hit BK.b_open
static volatile int state = STOPPED;
static volatile int pos;            /* 16.16 ticks: into the loop, or into the count-in */
static volatile int len = TK(2 * BAR);   /* the loop's length, 16.16 ticks: the red encoder's bars */
static volatile unsigned take_ver;  /* changes whenever a hit or its place changes: the page redraws */

/* ---- commands: the key thread counts, the block handler catches up ---- */

static volatile unsigned n_rec, n_play, n_stop, n_clear;
static unsigned seen_rec, seen_play, seen_stop, seen_clear;

struct key_ev {
    unsigned char down, key, note, vel;   /* down: 0 up, 1 down (recording), 2 a key plays the loop, 3 its release */
    unsigned char mode;             /* the instrument: 0 synth, 1 drum */
};
static struct key_ev queue[QLEN];
static volatile unsigned q_head, q_tail;
static volatile int panic;

/* the eraser: the key thread queues the sixteenths it rolls onto, the block handler deletes their hits */
static volatile int cursor;         /* the eraser's sixteenth */
static volatile int aim;            /* the eraser aimed at one part's cell: its box stays shown, white erases it */

static unsigned char erase_q[64];
static volatile unsigned e_head, e_tail;
static unsigned trig_mask;          /* the keys holding the loop (block handler) */
static int by_keys;                 /* the loop was started by a held key: it stops when they are let go */
static volatile int transpose;      /* the held key's semitones from c (kept for the core's drum transposition) */
static unsigned trig_keys;          /* the keys the key thread gave to the loop (key thread) */
static unsigned took_keys;          /* the keys meat plays by hand itself, so their release comes to it (key thread) */
static unsigned char live_note[24]; /* the note each held key sounds now, + 1; 0 none (block handler) */
/* An instrument key (synth or drum) held back while meat's notes sound: the block handler lets them go, then sends
 * the key on to the OS. */
static volatile int hold_key;       /* the key held back, or 0 */
static volatile int hold_rel;       /* its release came too, and is held back with it */
static volatile int hold_sent;      /* the block handler has sent the press on */
static volatile int pass_press, pass_rel;   /* events of ours on their way round: let through */
static struct opus_sequencer seq;   /* below */

static void push(struct key_ev e)
{
    unsigned h = q_head;
    if (h - q_tail >= QLEN)
        return;
    queue[h & (QLEN - 1)] = e;
    q_head = h + 1;
}

/* ---- the click, mixed into the master in the audio block ---- */

static volatile unsigned click_n;
static volatile int click_accent;
static unsigned click_seen;
static int ck_y1, ck_y2, ck_c, ck_env;

static void click(int accent)
{
    click_accent = accent;
    click_n = click_n + 1;
}

static volatile int inst_now = 1;   /* the instrument the audio plays now (0 synth, 1 drum), from post_fx */

/* The drum's sound after its effect: shut, quickly but without a click, while the gate is shut, so a shortened hit
 * stops even when its sample is set to play once whatever the key does. Opens fast, so the next hit keeps its snap. */
static void post_fx(int instrument, short *buf)
{
    if (instrument == 0 || instrument == 1)
        inst_now = instrument;      /* the instrument playing: kept here, not asked of the core (hundekraft has no
                                     * opus_instrument_now) */
    if (instrument != 1)
        return;
    const int st = state;
    const int shut = cur == 1 && gate_left == 0 && enabled && (st == PLAY || st == OVERDUB || st == RECORD);
    if (!shut && gate_gain >= 32767)
        return;
    for (int i = 0; i < 64; i++) {
        if (shut)
            gate_gain = gate_gain > 745 ? gate_gain - 745 : 0;            /* about a millisecond down */
        else
            gate_gain = gate_gain < 32767 - 4096 ? gate_gain + 4096 : 32767;   /* eight samples up */
        buf[i] = (short)((buf[i] * gate_gain) >> 15);
    }
}

static void post_master(short *l, short *r)
{
    if (click_seen != click_n) {
        click_seen = click_n;
        if (click_accent) {         /* 2 kHz, louder: the bar's first beat */
            ck_c = 31443;           /* 2 cos(w) Q14 */
            ck_y1 = 9221;           /* sin(w), Q15 */
            ck_env = 32767;
        } else {                    /* 1.2 kHz */
            ck_c = 32289;
            ck_y1 = 5584;
            ck_env = 20000;
        }
        ck_y2 = 0;
    }
    if (ck_env < 40)
        return;
    for (int i = 0; i < 64; i++) {
        int y = ((ck_c * ck_y1) >> 14) - ck_y2;
        ck_y2 = ck_y1;
        ck_y1 = y;
        int s = (((y * ck_env) >> 15) * 1640) >> 15;   /* about -26 dB: well under the music */
        ck_env = (ck_env * 32718) >> 15;               /* about 15 ms to fade */
        int a = l[i] + s, b = r[i] + s;
        l[i] = (short)(a > 32767 ? 32767 : a < -32768 ? -32768 : a);
        r[i] = (short)(b > 32767 ? 32767 : b < -32768 ? -32768 : b);
    }
}

/* ---- notes, played from the block handler ---- */

static int off_left[24];            /* 16.16 ticks to the playing hit's note off, per key; 0 none */
static unsigned char off_note[24];

/* The OS's VoiceCtl asserts (a fatal stop) when a note's off comes while the other instrument is playing: a synth
 * note let go once the OP-1 is on the drum. So notes start and end only while their own instrument (the take in use)
 * is the one playing; the instrument keys are held back until meat has let its notes go (on_key, below). */
static int notes_ok(void) { return inst_now == cur; }
static void note_on(int note, int vel)
{
    if (!notes_ok())
        return;
    int ev[4] = {note, vel, 1, 0};  /* +8 = 1: echo it to USB MIDI too */
    fw_vc_note_on(ev, 0);
}
static void note_off(int note)
{
    if (!notes_ok())
        return;
    int ev[4] = {note, 0, 1, 0};
    fw_vc_note_off(ev);
}
/* drrr: a MIDI delay. Each hit of a part with drrr on is echoed in time, a quarter, eighth, 16th or 32nd apart, 1-4
 * times, each echo softer. The echoes are heard, never in the take. Up to 48 waiting at once (block handler). */
static const int DRRR_DIV[4] = {TK(96), TK(48), TK(24), TK(12)};
#define NECHO 48
static struct echo { int t, gap, len, left; unsigned char row, note, vel; } echoes[NECHO];

static void release_all(void)
{
    for (int i = 0; i < NECHO; i++)
        echoes[i].left = 0;
    for (int k = 0; k < 24; k++)
        if (off_left[k]) {
            note_off(off_note[k]);
            off_left[k] = 0;
        }
}

/* ---- polymeter: a part's own loop ---- */

/* A part's loop, 16.16 ticks: its own length when shortened (red, with the part chosen), else the whole loop's. */
static int part_loop(int k)
{
    const int n = part_plen[k], steps = set_steps;
    return n > 0 && n < steps ? n * TK(24) : len;
}

/* Each shortened part runs round its own loop (block handler): where it is, and this block's window in it. A part no
 * longer than a bar starts again on every bar's one, a longer one on the loop's one, so however odd their lengths
 * they all line up again on the one; between, each runs its own way. pcut: this block's window was cut short by that
 * start again (from pfrom to pcutto, then from the top to pto). */
static int ppos[24], pfrom[24], pto[24], pwrap[24], plast[24], pcut[24], pcutto[24];

static int part_at(int k, int at)           /* where a part is when the whole loop is at at */
{
    const int P = part_loop(k);
    if (at < 0 || P <= 0)
        return at;
    int p = at;
    if (P <= TK(BAR))
        p %= TK(BAR);
    return p % P;
}

static void sync_parts(int at)      /* the loop (re)starting, or another sequence: every part in its place */
{
    for (int k = 0; k < 24; k++) {
        ppos[k] = part_at(k, at);
        plast[k] = part_loop(k);
        pcut[k] = 0;
    }
}

/* Red with a part chosen: its own loop longer or shorter, a sixteenth at a time; all the way up is the whole loop. */
static void part_len_move(int k, int d)
{
    if (k < 0 || k > 23 || !d)
        return;
    const int steps = set_steps;
    const int n = part_plen[k] > 0 && part_plen[k] < steps ? part_plen[k] : steps;
    const int nn = n + d < 1 ? 1 : n + d > steps ? steps : n + d;
    part_plen[k] = (unsigned char)(nn >= steps ? 0 : nn);
    params_ver = params_ver + 1;
}

/* old: where the whole loop was, now: where it is (after a wrap, from its top); wrapped: it came round. */
static void advance_parts(int old, int now, int wrapped)
{
    /* the bar's one crossed in this block, and how far past it the loop is now */
    int crossed = wrapped, since = now;
    if (!wrapped && old >= 0 && now / TK(BAR) != old / TK(BAR)) {
        crossed = 1;
        since = now - now / TK(BAR) * TK(BAR);
    } else if (wrapped)
        since = now;
    if (crossed)
        since = since < 0 ? 0 : since;
    for (int k = 0; k < 24; k++) {
        const int P = part_loop(k);
        if (P != plast[k]) {        /* its length changed: back in line with the whole loop */
            plast[k] = P;
            ppos[k] = part_at(k, old);
        }
        pcut[k] = 0;
        if (P == len)
            continue;
        const int o = ppos[k];
        const int restart = crossed && (P <= TK(BAR) || wrapped);
        if (restart) {              /* the one: it starts again from its top, its window cut where it was */
            const int pre = wrapped ? len - old : (now - since) - old;   /* (the part of the block before the one) */
            int to = o + (pre > 0 ? pre : 0);
            if (to >= P)
                to = P - 1;
            pfrom[k] = o;
            pcutto[k] = to;
            pcut[k] = 1;
            pto[k] = since % P;
            pwrap[k] = 0;
            ppos[k] = pto[k];
            for (int i = 0; i < nhits; i++)   /* its loop came round: what was just recorded plays now */
                if (hits[i].key == k)
                    hits[i].fresh = 0;
            continue;
        }
        int nw = o + (now >= old ? now - old : now + len - old), w = 0;
        if (nw >= P) {
            nw %= P;
            w = 1;
            for (int i = 0; i < nhits; i++)   /* its own loop came round: what was just recorded plays now */
                if (hits[i].key == k)
                    hits[i].fresh = 0;
        }
        pfrom[k] = o;
        pto[k] = nw;
        pwrap[k] = w;
        ppos[k] = nw;
    }
}

/* Where the part is now in its own loop, and how long that loop is (for a held note's length). */
static int part_now(int k) { return part_loop(k) == len ? pos : ppos[k]; }

/* ---- where a hit plays: quantise, then swing, then feel ---- */

/* The sixteenth a hit is on, as a step: played just before the loop's one, it is the one (step 0), not a step past the
 * end, so a part shortened later still has it, on its one. */
static int step_of(int p)
{
    const int s16 = TK(24), steps = len / s16;
    if (p < 0)
        p = 0;
    int n = (p + s16 / 2) / s16;
    if (steps > 0 && n >= steps)
        n -= steps;
    return n;
}

static int place(int p, int key)
{
    const int s16 = TK(24);
    int n = step_of(p);
    int x = n * s16;                                     /* always on the nearest sixteenth */
    /* swing: in each eighth, the middle (the off sixteenth) moves to swing% of it; the rest stretches to fit */
    const int e8 = TK(48), base = x / e8 * e8;
    int rr = (x - base) >> 8;                            /* in 1/256 ticks: 0-12288 */
    const int half = 6144, full = 12288, mm = full * part_swing[key] / 100;
    if (rr < half)
        rr = rr * mm / half;
    else
        rr = mm + (rr - half) * (full - mm) / half;
    x = base + (rr << 8);
    /* feel: the whole part leans, ahead (uptight) or behind (lazy), up to a 32nd */
    x += TK(12) / 100 * part_feel[key];
    const int L = part_loop(key);   /* its own loop, if it has one */
    if (L > 0) {
        x %= L;
        if (x < 0)
            x += L;
    }
    return x;
}

static unsigned placed_ver;
static volatile unsigned n_resync, seen_resync;   /* the orange push: the parts back in line (block handler) */
static void place_all(void)
{
    for (int i = 0; i < nhits; i++)
        hits[i].eff = step_of(hits[i].pos) * TK(24) < part_loop(hits[i].key) ? place(hits[i].pos, hits[i].key) : -1;   /* past its end: hidden, silent */
    take_ver = take_ver + 1;
}

/* ---- the keys still held when it stops ---- */

static void close_gates(void)
{
    for (int k = 0; k < 24; k++) {
        int i = open_hit[k];
        if (i >= 0 && i < nhits) {
            const int L = part_loop(hits[i].key);
            int g = part_now(hits[i].key) - hits[i].pos;
            if (g < 0 && L > 0)
                g += L;
            hits[i].gate = g > TK(2) ? g : TK(2);
            hits[i].open = 0;
        }
        open_hit[k] = -1;
    }
}

/* A part new to a take that has others: the swing and feel of the part with the most hits, so it sits in the same
 * groove. */
static void groove_like_the_rest(int row)
{
    int count[24];
    for (int k = 0; k < 24; k++)
        count[k] = 0;
    for (int i = 0; i < nhits; i++)
        if (hits[i].key < 24 && hits[i].key != row)
            count[hits[i].key]++;
    int best = -1;
    for (int k = 0; k < 24; k++)
        if (count[k] > 0 && (best < 0 || count[k] > count[best]))
            best = k;
    if (best < 0)
        return;
    if (part_swing[row] == 50) {        /* (swing is the sequences' own, kept for that part: only a plain one takes it,
                                         * in all four) */
        for (int q = 0; q < NSEQ; q++)
            store[cur][q].swing[row] = part_swing[best];
    }
    part_feel[row] = part_feel[best];
}

static void add_hit(struct key_ev e, int at)
{
    if (nhits >= MAXHITS || e.key >= 24)
        return;
    int row = e.key;                /* the drum: its key's row */
    if (cur == 1) {                 /* a drum key new to the take: its part starts plain (on beat, straight) */
        int seen = 0;
        for (int i = 0; i < nhits; i++)
            if (hits[i].key == row)
                seen = 1;
        if (!seen) {                /* (its swing stays: swing is the sequences' own, the same in all four) */
            part_feel[row] = 0;
            part_len[row] = 0;
            part_pitch[row] = 0;
            part_lvl[row] = 0;
            part_mute[row] = 0;
            part_plen[row] = 0;
            part_drrr[row] = 0;
            groove_like_the_rest(row);
        }
    } else {                 /* the synth: the row of its note, a new one for a new note */
        row = -1;
        for (int k = 0; k < BK.nrows; k++)
            if (BK.row_note[k] == e.note)
                row = k;
        if (row < 0) {
            if (BK.nrows >= 24)
                return;             /* 24 different notes already */
            row = BK.nrows;
            BK.row_note[row] = e.note;
            part_feel[row] = 0;
            part_len[row] = 0;
            part_pitch[row] = 0;
            part_lvl[row] = 0;
            part_mute[row] = 0;
            part_plen[row] = 0;
            part_drrr[row] = 0;
            BK.nrows = (unsigned char)(row + 1);
            groove_like_the_rest(row);
        }
    }
    {   /* a shortened part: the hit lands in its own loop */
        const int P = part_loop(row);
        if (P != len) {
            if (state == COUNTIN)
                at = ((pos - TK(BAR)) % P + P) % P;
            else
                at = ppos[row] < 0 ? 0 : ppos[row];
        }
    }
    struct hit *h = &hits[nhits];
    h->pos = at;
    h->gate = TK(6);
    h->key = (unsigned char)row;
    h->pk = e.key;
    h->note = e.note;
    h->vel = e.vel;
    h->open = 1;
    h->fresh = 1;                   /* not played back until the loop comes round */
    h->eff = place(at, h->key);
    open_hit[e.key] = nhits;
    nhits = nhits + 1;
    take_ver = take_ver + 1;
}

/* ---- the block handler: commands, keys, the clock, the notes ---- */

/* The notes off that are due, and the hits in (from, to] of the loop, round its end when wrapped. */
static void play_window(int from, int to, int wrapped, int step, int drum)
{
    if (ring_hold > 0)
        ring_hold = ring_hold > step ? ring_hold - step : 0;
    if (gate_left > 0 && cur == 1) {
        gate_left -= step;
        if (gate_left <= 0)
            gate_left = ring_hold > 0 ? -1 : 0;   /* (another part still ringing: open) */
    }
    for (int k = 0; k < 24; k++)
        if (off_left[k]) {
            off_left[k] -= step;
            if (off_left[k] <= 0) {
                off_left[k] = 0;
                note_off(off_note[k]);
            }
        }
    if (!drum) {                    /* another instrument's screens, or meat not its sequencer: it waits, in time */
        gate_left = -1;
        release_all();
        return;
    }
    int ring = 0;
    for (int i = 0; i < NECHO; i++) {   /* drrr: the echoes due, each softer than the one before */
        struct echo *x = &echoes[i];
        if (x->left <= 0)
            continue;
        x->t -= step;
        if (x->t > 0)
            continue;
        x->t += x->gap;
        x->left--;
        const int k = x->row;
        if (off_left[k])
            note_off(off_note[k]);
        note_on(x->note, x->vel);
        off_note[k] = x->note;
        off_left[k] = x->len;
        x->vel = (unsigned char)(x->vel * 7 / 10 > 6 ? x->vel * 7 / 10 : 6);
        const int li = part_len[k];
        if (cur == 1 && li && li != LEN_MAX && ring_hold == 0 && (gate_left <= 0 || x->len > gate_left))
            gate_left = x->len;
    }
    for (int i = 0; i < nhits; i++) {
        const struct hit *h = &hits[i];
        if (h->fresh || h->eff < 0)
            continue;
        const int e = h->eff;
        int f = from, t = to, w = wrapped;
        int due;
        if (part_loop(h->key) != len) {     /* polymeter: its own loop's window */
            f = pfrom[h->key];
            t = pto[h->key];
            w = pwrap[h->key];
        }
        if (part_loop(h->key) != len && pcut[h->key])   /* started again on the one: the rest of where it was, then
                                                         * its top */
            due = (e > f && e <= pcutto[h->key]) || (e >= 0 && e <= t);
        else
            due = w ? (e > f || e <= t) : (e > f && e <= t);
        if (!due)
            continue;
        if (off_left[h->key])
            note_off(off_note[h->key]);
        int nt = h->note;
        if (cur == 0)
            nt += part_pitch[h->key];       /* the synth: the part's own pitch (shift + green) */
        if (cur == 0 && (trig_mask || (latch[cur] && by_keys)))   /* the synth, played from a key: transposed */
            nt += transpose;
        while (nt > 127)
            nt -= 12;
        while (nt < 0)
            nt += 12;
        if (part_mute[h->key])
            continue;                       /* muted (the blue push): kept, not played */
        int hv = h->vel;
        if (cur == 1) {                     /* the drum: the part's level (shift + green) */
            hv = hv * LVL_PCT[part_lvl[h->key]] / 100;
            if (hv < 1) {
                continue;                   /* silent: not played at all */
            }
        }
        note_on(nt, hv);
        off_note[h->key] = (unsigned char)nt;
        if (part_drrr[h->key] > 0) {        /* drrr: its echoes follow it, in time */
            const int d = part_drrr[h->key] - 1, gap = DRRR_DIV[d / 4];
            int j = 0;
            while (j < NECHO && echoes[j].left > 0)
                j++;
            if (j < NECHO) {
                struct echo *x = &echoes[j];
                const int li0 = part_len[h->key];
                const int ln = li0 ? LEN_TK[li0 - LEN_MIN] : (h->gate > TK(1) ? h->gate : TK(1));
                x->row = h->key;
                x->note = (unsigned char)nt;
                x->vel = (unsigned char)(hv * 7 / 10 > 6 ? hv * 7 / 10 : 6);
                x->gap = gap;
                x->t = gap;
                x->len = ln < gap * 9 / 10 ? ln : gap * 9 / 10;   /* as long as the hit, short of the next echo */
                x->left = d % 4 + 1;
            }
        }
        const int li = part_len[h->key];
        off_left[h->key] = li ? LEN_TK[li - LEN_MIN] : (h->gate > TK(1) ? h->gate : TK(1));
        if (li == 0 || li == LEN_MAX)
            ring = 1;               /* as played or full: let it ring, even beside a shortened hit at once */
        else if (cur == 1 && ring_hold == 0 && (gate_left <= 0 || LEN_TK[li - LEN_MIN] > gate_left))
            gate_left = LEN_TK[li - LEN_MIN];
    }
    if (ring) {
        gate_left = -1;
        ring_hold = TK(24);         /* a sixteenth: its start is not cut by a shortened part's gate (a beat
                                     * held shortening off nearly always: something hits every beat) */
    }
}

static unsigned step_now(void)
{
    struct opus_tempo t = {sizeof t, 0, 0, 0, 0, 0, 0};
    opus_tempo(&t);
    unsigned s = t.step;
    if (!s)
        s = (t.mbpm * 9973u) >> 16;             /* ticks a block at the tempo: mbpm x 96 x 64 / (60000 x 44100) */
    if (!s)
        s = (120000u * 9973u) >> 16;
    return s > (unsigned)TK(8) ? (unsigned)TK(8) : s;
}

static void beats(int from, int to)  /* a click at each beat crossed in (from, to] */
{
    int b = to / TK(TPB);
    if (to >= 0 && b * TK(TPB) > from)
        click(b % 4 == 0);
}

/* Another of the instrument's sequences in (block handler): its notes let go, the new one carrying on from the same
 * place in the loop, each of its parts where it would be; meat's on or off stays as it was. */
static void switch_seq(int m, int n)
{
    if (m < 0 || m > 1 || n < 0 || n >= NSEQ || n == cur_seq[m])
        return;
    const int on = store[m][cur_seq[m]].b_enabled;
    if (m == cur) {
        close_gates();
        release_all();
    }
    const int was = cur_seq[m];
    cur_seq[m] = n;
    struct bank *b = &store[m][n];
    b->b_enabled = on;
    for (int k = 0; k < 24; k++)        /* swing is the same in every sequence: the one playing's goes with it */
        b->swing[k] = store[m][was].swing[k];
    for (int i = 0; i < b->b_nhits; i++) {
        b->b_hits[i].fresh = 0;
        b->b_hits[i].open = 0;
    }
    for (int k = 0; k < 24; k++)
        b->b_open[k] = -1;
    if (b->b_sel < -1 || b->b_sel > 23)
        b->b_sel = -1;
    if (m == cur) {
        gate_left = -1;
        place_all();
        sync_parts(pos);
    }
    take_ver = take_ver + 1;
}

static volatile unsigned blocks_run;   /* audio blocks since the start: the save's clock */

static void on_block(void)
{
    blocks_run = blocks_run + 1;
    if (panic) {
        panic = 0;
        release_all();
    }
    /* an instrument key held back: our notes let go while their instrument still plays, then the key goes on */
    if (hold_key && !hold_sent) {
        release_all();
        for (int k = 0; k < 24; k++)
            if (live_note[k]) {
                note_off(live_note[k] - 1);
                live_note[k] = 0;
            }
        const int k = hold_key, rel = hold_rel;
        pass_press = pass_press + 1;
        if (rel)
            pass_rel = pass_rel + 1;
        opus_key_post(k, 1);
        if (rel) {
            opus_key_post(k, 0);
            hold_key = 0;
            hold_rel = 0;
        } else
            hold_sent = 1;
    }
    /* the OP-1 changed instrument: the other take, in time with the same clock */
    const int inst = inst_now;
    if ((inst == 0 || inst == 1) && inst != cur) {
        close_gates();
        release_all();              /* already let go (the key was held back); else too late: forgotten, not sent */
        for (int k = 0; k < 24; k++) {
            off_left[k] = 0;
            live_note[k] = 0;
        }
        if (state == COUNTIN)
            state = STOPPED;
        else if (state == RECORD || state == OVERDUB)
            state = PLAY;
        trig_mask = 0;
        by_keys = 0;
        cur = inst;
        for (int i = 0; i < nhits; i++) {
            hits[i].fresh = 0;
            hits[i].open = 0;
        }
        for (int k = 0; k < 24; k++)
            open_hit[k] = -1;
        gate_left = -1;
        place_all();
    }
    /* the commands */
    if (n_clear != seen_clear) {
        seen_clear = n_clear;
        release_all();
        state = STOPPED;
        nhits = 0;
        BK.nrows = 0;
        sel = -1;
        for (int k = 0; k < 24; k++) {   /* a new take starts plain: quantised, on beat, as played (the swing, the
                                         * sequences' own, stays) */
            part_feel[k] = 0;
            part_len[k] = 0;
            part_pitch[k] = 0;
            part_lvl[k] = 0;
            part_mute[k] = 0;
            part_plen[k] = 0;
            part_drrr[k] = 0;
        }
        pos = 0;
        for (int k = 0; k < 24; k++)
            open_hit[k] = -1;
        take_ver = take_ver + 1;
    }
    if (n_stop != seen_stop) {
        seen_stop = n_stop;
        by_keys = 0;
        trig_mask = 0;
        close_gates();
        release_all();
        state = STOPPED;
        pos = 0;
        place_all();
    }
    if (n_rec != seen_rec) {
        seen_rec = n_rec;
        if (enabled)                /* off: rec does nothing until the sequencer key turns meat on */
        switch (state) {
        case STOPPED: state = COUNTIN; pos = 0; click(1); break;
        case COUNTIN: state = STOPPED; pos = 0; break;
        case PLAY: state = OVERDUB; break;
        default: close_gates(); state = PLAY; break;   /* overdub: stop adding */
        }
    }
    if (n_play != seen_play) {
        seen_play = n_play;
        if (!enabled)
            ;                       /* off: play does nothing until the sequencer key turns meat on */
        else if ((state == STOPPED || state == PLAY) && nhits > 0) {
            release_all();
            for (int i = 0; i < nhits; i++)
                hits[i].fresh = 0;
            state = PLAY;
            by_keys = 0;
            pos = -1;               /* so a hit right on the one plays */
            sync_parts(-1);
        }
    }
    if (e_tail != e_head) {
        unsigned char gone[MAXBARS * 16];
        for (int i = 0; i < MAXBARS * 16; i++)
            gone[i] = 0;
        while (e_tail != e_head) {
            const unsigned c = erase_q[e_tail & 63u];
            e_tail = e_tail + 1;
            if (c < MAXBARS * 16)
                gone[c] = 1;
        }
        const int steps = len / TK(24);
        /* A shortened part plays its few steps over and over across the grid (from each bar's one, or the loop's), so
         * the eraser takes its hit wherever it is heard: each cell rolled onto, as that part's own step. */
        unsigned pgone[24][2];          /* (two words: no 64-bit shifts without a library) */
        for (int k = 0; k < 24; k++) {
            pgone[k][0] = pgone[k][1] = 0;
            const int P = part_loop(k);
            if (P == len || P <= 0)
                continue;
            const int pn = P / TK(24);
            for (int c = 0; c < steps && c < MAXBARS * 16; c++)
                if (gone[c]) {
                    int pc = c;
                    if (P <= TK(BAR))
                        pc %= 16;
                    pc %= pn > 0 ? pn : 1;
                    pgone[k][pc >> 5] |= 1u << (pc & 31);
                }
        }
        unsigned erased_rows = 0;
        int m = 0;
        for (int i = 0; i < nhits; i++) {
            const int e = hits[i].eff, k = hits[i].key;
            /* the step it is on (its sixteenth before swing and feel move it): an uptight part's hits slide a little
             * left of their step's line but still show in their own step's cell, and go with it */
            const int c = e < 0 ? -1 : step_of(hits[i].pos) % (steps ? steps : 1);
            const int hit = c >= 0 && (part_loop(k) == len ? gone[c] : (int)((pgone[k][(c >> 5) & 1] >> (c & 31)) & 1u));
            if (hit && (sel < 0 || k == sel)) {   /* only the chosen part's (all: every one) */
                if (off_left[k]) {
                    note_off(off_note[k]);
                    off_left[k] = 0;
                }
                erased_rows |= 1u << k;
                continue;
            }
            hits[m++] = hits[i];
        }
        for (int j = 0; j < NECHO; j++)     /* drrr: an erased hit's echoes go with it */
            if (echoes[j].left > 0 && echoes[j].row < 24 && ((erased_rows >> echoes[j].row) & 1u))
                echoes[j].left = 0;
        nhits = m;
        if (m == 0) {               /* all erased: every part back to plain (on beat, straight, as played) */
            BK.nrows = 0;
            sel = -1;
            for (int k = 0; k < 24; k++) {   /* (the swing, the sequences' own, stays) */
                part_feel[k] = 0;
                part_len[k] = 0;
                part_pitch[k] = 0;
                part_lvl[k] = 0;
                part_mute[k] = 0;
                part_plen[k] = 0;
                part_drrr[k] = 0;
            }
            params_ver = params_ver + 1;
        }
        for (int k = 0; k < 24; k++)        /* the keys still held: their hits may have moved */
            open_hit[k] = -1;
        for (int i = 0; i < nhits; i++)
            if (hits[i].open)
                open_hit[hits[i].pk] = i;
        take_ver = take_ver + 1;
    }
    if (len != TK(set_steps * 24)) {     /* the red encoder changed the loop's length: it loops at the new end now */
        len = TK(set_steps * 24);
        if (pos >= len)
            pos %= len;
        params_ver = params_ver + 1;
    }
    if (placed_ver != params_ver) {
        placed_ver = params_ver;
        place_all();
    }
    if (seen_resync != n_resync) {  /* every part back in line with the whole loop, where it is now */
        seen_resync = n_resync;
        sync_parts(pos);
    }

    for (int m = 0; m < 2; m++) {   /* a sequence asked for: stopped, or not the one on screen, at once */
        const int w = want_seq[m];
        if (w >= 0 && (m != cur || !(state == PLAY || state == OVERDUB))) {
            want_seq[m] = -1;
            switch_seq(m, w);
        }
    }

    /* the clock */
    const int step = (int)step_now();
    const int old = pos;
    int now = old + step;
    const int drum = inst == cur && chosen_m[cur];   /* its notes go to the instrument on screen */

    switch (state) {
    case COUNTIN:
        beats(old, now);
        if (now >= TK(BAR)) {
            now -= TK(BAR);
            for (int i = 0; i < nhits; i++)
                hits[i].fresh = 0;
            state = OVERDUB;        /* recording round the loop, playing what is there */
            sync_parts(-1);
            advance_parts(-1, now, 0);
            play_window(-1, now, 0, step, drum);   /* the loop's start, from the one */
        }
        break;
    case PLAY:
    case OVERDUB: {
        if (len <= 0) {
            state = STOPPED;
            break;
        }
        if (state == OVERDUB)
            beats(old, now);
        int wrapped = 0;
        if (now >= len) {
            now -= len;
            wrapped = 1;
            if (state == OVERDUB)
                beats(-1, now);
        }
        {                           /* a sequence asked for: in on the sixteenth crossed now */
            const int w = want_seq[cur];
            if (w >= 0 && (wrapped || old < 0 || now / TK(24) != old / TK(24))) {
                want_seq[cur] = -1;
                switch_seq(cur, w);
            }
        }
        if (wrapped) {
            for (int i = 0; i < nhits; i++)
                if (part_loop(hits[i].key) == len)   /* (a shortened part clears its own, as its loop comes round) */
                    hits[i].fresh = 0;
        }
        advance_parts(old, now, wrapped);
        play_window(old, now, wrapped, step, drum);
        break;
    }
    default:
        break;
    }
    pos = now;

    /* the keys played since the last block */
    while (q_tail != q_head) {
        struct key_ev e = queue[q_tail & (QLEN - 1)];
        q_tail = q_tail + 1;
        if (e.key >= 24)
            continue;
        if (e.down == 0 && live_note[e.key]) {   /* a key played by hand let go: its note ends */
            note_off(live_note[e.key] - 1);
            live_note[e.key] = 0;
        }
        if (e.mode != cur)
            continue;
        if (e.down == 1) {          /* a key played by hand: heard at once, recording or not */
            if (live_note[e.key])
                note_off(live_note[e.key] - 1);
            note_on(e.note, e.vel);
            live_note[e.key] = (unsigned char)(e.note + 1);
        }
        if (e.down == 2) {          /* a key plays the loop, from the top (latched and going: the key only moves it) */
            if (!trig_mask && !(latch[cur] && state == PLAY)) {
                by_keys = state != PLAY;
                release_all();
                for (int i = 0; i < nhits; i++)
                    hits[i].fresh = 0;
                state = PLAY;
                pos = -1;
                sync_parts(-1);
            }
            trig_mask |= 1u << e.key;
            transpose = (int)e.key - 7;
            continue;
        }
        if (e.down == 3) {
            trig_mask &= ~(1u << e.key);
            if (!trig_mask && by_keys && state == PLAY && !latch[cur]) {
                release_all();
                state = STOPPED;
                pos = 0;
            }
            continue;
        }
        if (!enabled)
            continue;
        if (e.down) {
            if (state == RECORD || state == OVERDUB)
                add_hit(e, pos);
            else if (state == COUNTIN && pos >= TK(BAR - TPB / 2))   /* just early for the one */
                add_hit(e, pos - TK(BAR) + len);   /* placed just before the loop's end: quantised, the one */
        } else {
            int i = open_hit[e.key];
            if (i >= 0 && i < nhits) {
                const int L = part_loop(hits[i].key);
                int g = part_now(hits[i].key) - hits[i].pos;
                if (g < 0 && L > 0)
                    g += L;
                hits[i].gate = g > TK(2) ? g : TK(2);
                hits[i].open = 0;
                open_hit[e.key] = -1;
            }
        }
    }
}

/* ---- the player, in the OS's layout (as sevenths, opus.bridge and esc.fluke build theirs) ---- */

static const struct opus_os_vfn vtable[8];
static struct { const struct opus_os_vfn *vt; unsigned pad[7]; } players[2] = {{vtable, {0}}, {vtable, {0}}};
#ifndef MEAT_HOST
_Static_assert(sizeof (struct opus_os_vfn) == 8, "OS function entry");
_Static_assert(sizeof players[0] == 32, "OS player object");
#endif

static int owner(void *p)
{
    if (p == &players[0])
        return 0;
    if (p == &players[1])
        return 1;
    int m = opus_seq_mode();
    return m < 0 ? inst_now : m;
}

static int noop(void *p) { (void)p; return 0; }
static void halt(void *p) { (void)p; panic = 1; }

static int key_down(void *p, int key, int shift)
{
    const int m = owner(p);
    if (key < 0 || key > 23 || m < 0 || m > 1 || shift)
        return 0;                   /* shift + a key: the OS's */
    /* Off its page, on and with a take (and not recording): the key plays the loop, as the OS's sequencers. */
    struct opus_page pg;
    const int on_page = opus_page_now(&pg) && pg.kind == OPUS_PAGE_SEQ && pg.module == &seq;
    if (!on_page && banks(m).b_enabled && banks(m).b_nhits > 0 && state != COUNTIN && state != OVERDUB) {
        struct key_ev t = {2, (unsigned char)key, 0, 0, (unsigned char)m};
        trig_keys |= 1u << key;
        push(t);
        return 1;                   /* taken: the OS does not play the key's own drum */
    }
    if (m == 1)
        gate_left = -1;             /* played by hand: heard whole */
    int ev[4];
    fw_make_midinote(ev, key, 100);
    struct key_ev e;
    e.down = 1;
    e.key = (unsigned char)key;
    e.note = (unsigned char)(ev[0] >= 0 && ev[0] < 128 ? ev[0] : 53 + key);
    e.vel = (unsigned char)(ev[1] > 0 && ev[1] < 128 ? ev[1] : 100);
    e.mode = (unsigned char)m;
    took_keys |= 1u << key;
    push(e);
    /* Taken: meat sounds the note itself (straight away, from the block handler), so the OS hands it the key's
     * release too, and the take holds each note exactly as long as the key was held. */
    return 1;
}

static int key_up(void *p, int key)
{
    const int m = owner(p);
    if (key < 0 || key > 23 || m < 0 || m > 1)
        return 0;
    if (trig_keys & (1u << key)) {  /* a key that was playing the loop */
        trig_keys &= ~(1u << key);
        struct key_ev t = {3, (unsigned char)key, 0, 0, (unsigned char)m};
        push(t);
        return 1;
    }
    if (!(took_keys & (1u << key)))
        return 0;                   /* not ours: the OS's */
    took_keys &= ~(1u << key);
    struct key_ev e = {0, (unsigned char)key, 0, 0, (unsigned char)m};
    push(e);
    return 1;
}

static void tick(void *p, int at) { (void)p; (void)at; }

static const struct opus_os_vfn vtable[8] = {
    {0, 0, 0}, {0, 0, noop}, {0, 0, key_down}, {0, 0, key_up},
    {0, 0, halt}, {0, 0, tick}, {0, 0, noop}, {0, 0, halt},
};

/* The sequencer key on the drum, without shift (shift + it is the OS's list): meat off and on. Only watched: the
 * OS still has it (its light, its page). */
/* meat's page was showing (drawn) when shift went down: shift's own menu covers it while it is held, so the page asked
 * then is not meat's, though the user is still on it. Set by the drawing, kept while shift is held. */
static volatile int page_seen;
/* Split erases the one cell the eraser is aimed at (the chosen part's hit there), shift held or not. */
static void sel_check(void);
static void erase_aimed(void)
{
    sel_check();
    if (aim && sel >= 0 && e_head - e_tail < 64) {
        const int c = cursor < 0 ? 0 : cursor > set_steps - 1 ? set_steps - 1 : cursor;
        erase_q[e_head & 63u] = (unsigned char)c;
        e_head = e_head + 1;
    }
}

static int on_key(int key, int pressed)
{
    /* split on meat's page (shift held or not: the shift menu over it too): erases the note the box is on */
    if (key == 0x0C) {
        static int split_taken;
        if (!pressed && split_taken) {
            split_taken = 0;
            return 1;
        }
        struct opus_page pg;
        const int on = opus_page_now(&pg) && pg.kind == OPUS_PAGE_SEQ && pg.module == &seq;
        if (pressed && (on || (fw_shift_held() && page_seen))) {
            erase_aimed();
            split_taken = 1;
            return 1;
        }
    }

    /* Shift + a push on meat's page, blue to orange: sequences 1 to 4. Caught here, before the OS (on the synth its own
     * shift + pushes would take them first), and the page's own key handler is left the plain pushes. */
    if (key >= 0x3B && key <= 0x3E) {
        static unsigned taken;              /* pushes taken down: their releases too */
        const unsigned bit = 1u << (key - 0x3B);
        if (!pressed && (taken & bit)) {
            taken &= ~bit;
            return 1;
        }
        struct opus_page pg;
        const int on = opus_page_now(&pg) && pg.kind == OPUS_PAGE_SEQ && pg.module == &seq;
        if (pressed && fw_shift_held() && (on || page_seen)) {
            int m = on && (pg.where == 0 || pg.where == 1) ? pg.where : inst_now;
            if (m == 0 || m == 1)
                want_seq[m] = key - 0x3B;
            taken |= bit;
            take_ver = take_ver + 1;
            return 1;
        }
    }
    if ((key == 0x02 || key == 0x03) && pressed && pass_press > 0) {   /* a press we sent: through */
        pass_press = pass_press - 1;
        return 0;
    }
    if ((key == 0x02 || key == 0x03) && !pressed && pass_rel > 0) {   /* a release we sent: through */
        pass_rel = pass_rel - 1;
        return 0;
    }
    if (key == 0x02 || key == 0x03) {
        if (hold_key == key && !pressed) {      /* the release of a key held back */
            if (hold_sent) {
                hold_key = 0;
                hold_sent = 0;
                return 0;                       /* its press went on already: the release follows it */
            }
            hold_rel = 1;
            return 1;
        }
        if (pressed && !hold_key && key - 0x02 != inst_now) {
            int sounding = 0;
            for (int k = 0; k < 24; k++)
                if (off_left[k] || live_note[k])
                    sounding = 1;
            if (sounding) {                     /* hold it a block: our notes first */
                hold_rel = 0;
                hold_sent = 0;
                hold_key = key;
                return 1;
            }
        }
        return 0;
    }
    const int inst = inst_now;
    if (key != 0x15 || !pressed || fw_shift_held() || inst < 0 || inst > 1 || !chosen_m[inst])
        return 0;
    /* From another screen the key only opens meat's page; on its page it turns meat off and on. */
    struct opus_page pg;
    if (!(opus_page_now(&pg) && pg.kind == OPUS_PAGE_SEQ && pg.module == &seq))
        return 0;
    struct bank *b = &banks(inst);
    b->b_enabled = !b->b_enabled;
    if (!b->b_enabled)
        n_stop = n_stop + 1;        /* off: it stops. On again it waits, stopped, for play */
    return 0;
}

static void *get_player(int mode) { return mode >= 0 && mode < 2 ? &players[mode] : 0; }

static void chosen(int mode, int on)
{
    if (mode < 0 || mode > 1)
        return;
    chosen_m[mode] = on;
    if (on)
        banks(mode).b_enabled = 1;
    if (!on && mode == cur) {
        n_stop = n_stop + 1;
        panic = 1;
    }
}
static void midi_start(int mode)   /* MIDI START: a loop that runs starts again at the top */
{
    (void)mode;
    if (state == PLAY)
        n_play = n_play + 1;
}

/* ---- its page: the keys and encoders ---- */

static int clamp(int v, int lo, int hi) { return v < lo ? lo : v > hi ? hi : v; }

static void set(const char *name, volatile int *v, int value)
{
    *v = value;
    opus_set_setting(me, name, value);
    params_ver = params_ver + 1;
}

/* Red on "all": the loop longer or shorter, a beat a step; below a beat, a sixteenth a step, down to one. */
static void loop_move(int d)
{
    int n = set_steps;
    while (d > 0) {
        n = n < 4 ? n + 1 : (n + 4) / 4 * 4;
        --d;
    }
    while (d < 0) {
        n = n <= 4 ? n - 1 : (n - 1) / 4 * 4;
        ++d;
    }
    set("steps", &set_steps, clamp(n, 1, MAXSTEPS));
}

static void sel_check(void);

static int page_key(struct opus_page *pg, int key, int pressed)
{

    if (key >= 0x3B && key <= 0x3E && fw_shift_held()) {   /* shift + a push, blue to orange: sequences 1 to 4 */
        if (pressed) {
            const int m = pg && (pg->where == 0 || pg->where == 1) ? pg->where : inst_now;
            if (m == 0 || m == 1)
                want_seq[m] = key - 0x3B;
            take_ver = take_ver + 1;
        }
        return 1;
    }
    switch (key) {
    case 0x3C:                      /* green push: latch, on or off */
        if (pressed) {
            const int m = pg && (pg->where == 0 || pg->where == 1) ? pg->where : inst_now;
            if (m == 0 || m == 1) {
                latch[m] = !latch[m];
                if (!latch[m] && m == cur && !trig_mask && by_keys && state == PLAY)
                    n_stop = n_stop + 1;    /* off again, no key held: the loop a key started stops */
            }
            take_ver = take_ver + 1;
        }
        return 1;
    case 0x3D:                      /* white push: nothing (shift + it: sequence 3) */
        return 1;
    case 0x21:                      /* rec */
        if (pressed)
            n_rec = n_rec + 1;
        return 1;
    case 0x22:                      /* play: starts it when stopped, stops it while it runs */
        if (pressed) {
            if (state == STOPPED)
                n_play = n_play + 1;
            else
                n_stop = n_stop + 1;
        }
        return 1;
    case 0x23:                      /* stop; shift + stop clears */
        if (pressed) {
            if (fw_shift_held())
                n_clear = n_clear + 1;
            else
                n_stop = n_stop + 1;
        }
        return 1;
    case 0x3B:                      /* blue push: mute the chosen part, or unmute it; on "all", all of them */
        if (pressed) {
            if (sel >= 0)
                part_mute[sel] = !part_mute[sel];
            else {
                int any = 0;
                for (int k = 0; k < 24; k++)
                    any |= part_mute[k];
                for (int k = 0; k < 24; k++)
                    part_mute[k] = (unsigned char)!any;   /* some muted: all back; none: all muted */
            }
            take_ver = take_ver + 1;
        }
        return 1;
    case 0x3E:                      /* orange push: the bars reset: every part back to the whole loop, and in line
                                     * with it */
        if (pressed) {
            for (int k = 0; k < 24; k++)        /* every part, whichever is chosen */
                part_plen[k] = 0;
            n_resync = n_resync + 1;
            params_ver = params_ver + 1;
        }
        return 1;
    default:
        return 0;
    }
}

/* The parts used, top row first: the drum's in key order, the synth's highest note first (as a piano roll). */
static int parts_in_order(int *out)
{
    unsigned used = 0;
    const int nh = nhits;
    for (int i = 0; i < nh; i++)
        used |= 1u << hits[i].key;
    int n = 0;
    if (cur == 0) {
        for (int nt = 127; nt >= 0; nt--)
            for (int k = 0; k < 24; k++)
                if (((used >> k) & 1) && BK.row_note[k] == nt)
                    out[n++] = k;
    } else
        for (int k = 0; k < 24; k++)
            if ((used >> k) & 1)
                out[n++] = k;
    return n;
}

/* The eraser moves this many sixteenths, every one it rolls onto losing its hits (the chosen part's, or all). */
static void erase_move(int cells)
{
    const int steps = set_steps;
    int c = clamp(cursor, 0, steps - 1);
    const int to = clamp(c + cells, 0, steps - 1), dir = to > c ? 1 : -1;
    if (e_head - e_tail < 64) {             /* the sixteenth it starts on too: what it sits on goes first */
        erase_q[e_head & 63u] = (unsigned char)c;
        e_head = e_head + 1;
    }
    while (c != to) {
        c += dir;
        if (e_head - e_tail < 64) {
            erase_q[e_head & 63u] = (unsigned char)c;
            e_head = e_head + 1;
        }
    }
    cursor = c;
}

/* The part chosen, if it still has hits; one whose hits are all gone (erased, or another sequence) is "all" again, as
 * the screen already shows it, so red and the rest never turn a part that is not there. */
static void sel_check(void)
{
    const int k = sel;
    if (k < 0)
        return;
    const int nh = nhits;
    for (int i = 0; i < nh; i++)
        if (hits[i].key == k)
            return;
    sel = -1;
    aim = 0;                        /* erase mode ends with the part */
}

/* Shift + red on meat's page, read finely: a sixteenth every quarter click (a beat a click), so it moves fast but
 * can still pick out one sixteenth. The OS is left no movement of its own. */
static int knob_acc;
static int on_knob(int index, short *delta)
{
    if (index != 3)
        return 0;
    if (fw_shift_held())
        return 0;                   /* shift: the eraser, through page_turn (the OS's shifted turns don't reach
                                     * here in usable steps) */
    struct opus_page pg;
    if (!opus_page_now(&pg) || pg.kind != OPUS_PAGE_SEQ || pg.module != &seq)
        return 0;
    sel_check();
    knob_acc += *delta;
    const int units = knob_acc / 1024;
    knob_acc -= units * 1024;
    if (units) {
        if (sel >= 0)
            part_len_move(sel, units);   /* a part's own loop: a sixteenth a quarter click */
        else
            loop_move(units);       /* the loop: a beat a quarter click, a sixteenth below a beat */
    }
    *delta = 0;
    return 0;
}

static int page_turn(struct opus_page *pg, int encoder, int detents)
{
    (void)pg;
    if (encoder < 0 || encoder > 7)
        return 0;
    const int shifted = encoder > 3 || fw_shift_held();
    encoder &= 3;
    sel_check();
    if (shifted && encoder == 1 && cur == 1) {   /* shift + green on the drum: the part's level */
        for (int k = 0; k < 24; k++)
            if (sel < 0 || k == sel)
                part_lvl[k] = (signed char)clamp(part_lvl[k] - detents, 0, LVL_MAX);   /* right: louder */
        take_ver = take_ver + 1;
        return 1;
    }
    if (!detents)
        return 1;
    if (shifted && (encoder == 1 || encoder == 2)) {   /* shift + green: the synth part's pitch; + white: drrr */
        for (int k = 0; k < 24; k++)
            if (sel < 0 || k == sel) {
                if (encoder == 1)
                    part_pitch[k] = (signed char)clamp(part_pitch[k] + detents, -24, 24);
                else
                    part_drrr[k] = (signed char)clamp(part_drrr[k] + detents, 0, DRRR_MAX);
            }
        take_ver = take_ver + 1;
        return 1;
    }
    if (shifted && encoder == 0) {  /* shift + blue: the length of the part's notes */
        for (int k = 0; k < 24; k++)
            if (sel < 0 || k == sel)
                part_len[k] = (signed char)clamp(part_len[k] + detents, LEN_MIN, LEN_MAX);
        take_ver = take_ver + 1;
        return 1;
    }
    if (shifted) {                  /* the eraser */
        sel_check();
        if (sel >= 0) {             /* a part chosen: aim, a sixteenth a click, erasing nothing; the white push erases */
            cursor = clamp(clamp(cursor, 0, set_steps - 1) + detents, 0, set_steps - 1);
            aim = 1;
        } else
            erase_move(detents * 4);   /* all: sweeps, a beat a click, every sixteenth it rolls onto */
        return 1;
    }
    switch (encoder) {
    case 0: {                       /* blue: the part: all, then each drum key used, top to bottom */
        int list[25], n = 1;
        list[0] = -1;
        n += parts_in_order(list + 1);
        int at = 0;
        for (int i = 0; i < n; i++)
            if (list[i] == sel)
                at = i;
        sel = list[clamp(at + detents, 0, n - 1)];
        if (sel < 0)
            aim = 0;                /* back to "all": erase mode off */
        break;
    }
    case 1:                         /* green: the swing of the part (all: every part, by the same) */
    case 2:                         /* white: its feel */
        for (int k = 0; k < 24; k++) {
            if (sel >= 0 && k != sel)
                continue;
            if (encoder == 1) {         /* (swing is the same in all four sequences: each gets it) */
                const signed char v = (signed char)clamp(part_swing[k] + detents, 50, 75);
                for (int q = 0; q < NSEQ; q++)
                    store[cur][q].swing[k] = v;
            }
            else
                part_feel[k] = (signed char)clamp(part_feel[k] + 5 * detents, -100, 100);
        }
        params_ver = params_ver + 1;
        break;
    default:
        if (sel >= 0)       /* a part chosen: its own loop (polymeter), a beat a click */
            part_len_move(sel, detents * 4);
        else
            loop_move(detents);
        break;
    }
    return 1;
}

static struct opus_sequencer seq = {
    .size = sizeof seq,
    .name = "meat",
    .player = get_player,
    .midi_start = midi_start,
    .chosen = chosen,
    .page_key = page_key,
    .page_turn = page_turn,
};

/* ---- its page: the drawing ---- */

/* A number in the OP-1's own glyphs, centred on xc, its top at y, cap high (all units). g: glyph indices
 * (0-9 digits, 10 %, 11 +, 12 -). Each glyph sits in a fixed cell. */
static void glyphs(int xc, int y, int cap, const unsigned char *g, int n, int colour)
{
    int cells[8], width = 0;
    for (int i = 0; i < n; i++) {
        cells[i] = g[i] == 10 ? cap * 210 / 256 : g[i] > 10 ? cap * 170 / 256 : cap * 190 / 256;
        width += cells[i];
    }
    int x = xc * 256 - width * 128;
    const int c = cap * 256;
    opus_page_path();
    for (int i = 0; i < n; i++) {
        const int k = g[i];
        const int ox = x + (cells[i] * 256 - GLYPH_W[k] * cap) / 2;
        for (int j = GLYPH_START[k]; j < GLYPH_START[k + 1]; j++) {
            const short *op = GLYPH_OPS[j];
#define GX(v) (ox + (((v) * c) >> 8))
#define GY(v) (y * 256 + (((v) * c) >> 8))
            if (op[0] == 0)
                opus_page_move(GX(op[1]), GY(op[2]));
            else if (op[0] == 1)
                opus_page_line_to(GX(op[1]), GY(op[2]));
            else if (op[0] == 2)
                opus_page_curve_to(GX(op[1]), GY(op[2]), GX(op[3]), GY(op[4]), GX(op[5]), GY(op[6]));
            else
                opus_page_close();
#undef GX
#undef GY
        }
        x += cells[i] * 256;
    }
    opus_page_stroke(cap >= 20 ? 600 : 360, colour, 255, OPUS_CAP_ROUND, OPUS_JOIN_ROUND);
}

/* "swing" in the OP-1's own letters, leaning right as the part swings more: upright at 50% (straight), its top a whole
 * letter height over at 75% (45 degrees). Sized from the OS's own text at size 11, so it matches the other encoders' words; xc its
 * centre, y its top. */
static void swing_word(int xc, int y, int swing, int colour)
{
    const int ink = 128 + 230 + 0 + 128 + 128 + 4 * 68;    /* S W I N G and the gaps between, in caps x 256 */
    const int tw = opus_text_width(11, "swing");
    const int cap = tw > 0 ? tw * 256 / ink : 7 * 256;      /* units x 256 */
    const int lean = cap * clamp(swing - 50, 0, 25) / 25;    /* how far the top goes right: a whole cap at 75% */
    int x = xc * 256 - ink * cap / 512 - lean / 2;           /* centred, the lean shared either side */
    opus_page_path();
    for (int i = 0; i < 5; i++) {
        for (int j = SWING_START[i]; j < SWING_START[i + 1]; j++) {
            const short *op = SWING_OPS[j];
#define SX(vx, vy) (x + (((vx) * cap) >> 8) + lean * (256 - (vy)) / 256)
#define SY(vy) (y * 256 + (((vy) * cap) >> 8))
            if (op[0] == 0)
                opus_page_move(SX(op[1], op[2]), SY(op[2]));
            else if (op[0] == 1)
                opus_page_line_to(SX(op[1], op[2]), SY(op[2]));
            else if (op[0] == 2)
                opus_page_curve_to(SX(op[1], op[2]), SY(op[2]), SX(op[3], op[4]), SY(op[4]), SX(op[5], op[6]), SY(op[6]));
            else
                opus_page_close();
#undef SX
#undef SY
        }
        x += (SWING_W[i] + 68) * cap / 256;
    }
    opus_page_stroke(384, colour, 255, OPUS_CAP_SQUARE, OPUS_JOIN_ROUND);
}

static int digits(unsigned char *g, int v)  /* v >= 0, up to 3 digits */
{
    int n = 0;
    if (v >= 100)
        g[n++] = (unsigned char)(v / 100 % 10);
    if (v >= 10)
        g[n++] = (unsigned char)(v / 10 % 10);
    g[n++] = (unsigned char)(v % 10);
    return n;
}

static void number(int xc, int y, int cap, int v, int pct, int colour)
{
    unsigned char g[8];
    int n = 0;
    if (v < 0) {
        g[n++] = 12;
        v = -v;
    }
    n += digits(g + n, v);
    if (pct)
        g[n++] = 10;
    glyphs(xc, y, cap, g, n, colour);
}

static void draw(unsigned short *buf)
{
    (void)buf;
    struct opus_page pg;
    if (!opus_page_now(&pg) || pg.kind != OPUS_PAGE_SEQ || pg.module != &seq) {
        if (!fw_shift_held())
            page_seen = 0;                  /* (shift held: its menu covers the page; still meat's) */
        return;
    }
    page_seen = 1;
    opus_page_fill(0, 0, 319, 159, OPUS_COLOR_BACK);

    const int st = state, L0 = len, p = pos, n = nhits;

    /* the top line: its name, and what it is doing */
    opus_page_text(me, 0, 8, 4, 12, OPUS_COLOR_TEXT, "meat");
    {   /* the sequence playing (one asked for: "to n"), and latch: words after the name */
        static char sw[20];
        static const char *const N[4] = {"1", "2", "3", "4"};
        const int cs = cur_seq[cur], ws = want_seq[cur];
        int w = 0;
        const char *a = "seq ";
        while (*a)
            sw[w++] = *a++;
        sw[w++] = N[cs & 3][0];
        if (ws >= 0 && ws != cs) {
            a = " to ";
            while (*a)
                sw[w++] = *a++;
            sw[w++] = N[ws & 3][0];
        }
        if (latch[cur]) {
            a = " latch";
            while (*a)
                sw[w++] = *a++;
        }
        sw[w] = 0;
        opus_page_text(me, 6, 60, 6, 9, OPUS_COLOR_E(cs & 3), sw);
    }
    static const char *const words[6] = {"stopped", "count in", "recording", "playing", "recording", "off"};
    const int w = enabled ? st : 5;
    /* only the word showing is drawn: a hidden one drawn in black would cut into it */
    opus_page_text_right(me, w == 5 ? 13 : 1 + w, 312, 6, 9,
                         w == STOPPED || w == 5 ? OPUS_COLOR_DIM : w == PLAY ? OPUS_COLOR_E(1) : OPUS_COLOR_ALERT,
                         words[w]);

    const int L = L0 > 0 ? L0 : TK(BAR);
    const int gx0 = 8, gx1 = 311, gw = gx1 - gx0, gy0 = 22, gy1 = 104;
#define XAT(t) (gx0 + (int)(((t) >> 8) / 16 * gw / ((L >> 8) / 16)))

    /* the rows: one for each part used, top first (the drum in key order, the synth highest note first) */
    int order[24], row_of[24];
    const int rows = parts_in_order(order);
    for (int k = 0; k < 24; k++)
        row_of[k] = -1;
    for (int i = 0; i < rows; i++)
        row_of[order[i]] = i;
    const int nr = rows ? rows : 4;
    int rh = (gy1 - gy0) / nr;
    rh = rh > 26 ? 26 : rh;
    const int gyb = gy0 + rh * nr;
    const int first_key = rows ? order[0] : 0;   /* the top row's part: what the labels show for "all" */
    const int sk = sel >= 0 && sel < 24 && row_of[sel] >= 0 ? sel : -1;   /* the part chosen (gone: all) */

    /* the lines: sixteenths, beats, bars */
    const int steps = L / TK(24);
    for (int s = 0; s <= steps; s++) {
        const int x = XAT(TK(24) * s);
        if (s % 16 == 0)
            opus_page_fill(x, gy0 - 2, x, gyb + 2, OPUS_COLOR_DIM);
        else if (s % 4 == 0)
            opus_page_fill(x, gy0, x, gyb, OPUS_COLOR_DIM);
        else
            opus_page_fill(x, gy0, x, gyb, OPUS_COLOR_OFF);   /* every sixteenth's edge: a cell for each */
    }
    for (int r = 0; r <= nr; r++)   /* the rows' edges, faint */
        opus_page_fill(gx0, gy0 + r * rh, gx1, gy0 + r * rh, OPUS_COLOR_OFF);

    /* the hits, where they play now (as played while the first take records) */
    for (int i = 0; i < n; i++) {
        const struct hit *h = &hits[i];
        int t = h->eff;
        if (t < 0)
            continue;               /* past the loop's end */
        if (t >= L)
            t = L - 1;
        const int x = XAT(t), r = row_of[h->key];
        if (r < 0)
            continue;
        /* a block filling its sixteenth's cell from where it plays: on the grid it sits exactly between the cell's
         * two lines; swung, felt or drifting it slides across, the shift plain to see */
        int x0 = x + 1, x1 = XAT(t + TK(24) < L ? t + TK(24) : L - 1) - 1;
        if (x1 < x0 + 1)
            x1 = x0 + 1;
        if (x1 > gx1)
            x1 = gx1;
        const int y0 = gy0 + r * rh + 2, y1 = gy0 + (r + 1) * rh - 2;
        opus_page_fill(x0, y0, x1, y1 > y0 ? y1 : y0, part_mute[h->key] ? OPUS_COLOR_DIM : OPUS_COLOR_TEXT);
    }
    for (int k = 0; k < 24; k++) {   /* polymeter: each shortened part's own loop, boxed in blue, its own playhead */
        const int P = part_loop(k), r = row_of[k];
        if (r < 0 || P >= L)
            continue;
        const int x = XAT(P), ry0 = gy0 + r * rh, ry1 = gy0 + (r + 1) * rh;
        opus_page_frame(gx0, ry0, x, ry1, OPUS_COLOR_E(0));          /* its loop, a box */
        opus_page_fill(x - 1, ry0, x + 1, ry1, OPUS_COLOR_E(0));     /* its end, a thick line */
        const int pp = ppos[k];
        if ((st == PLAY || st == OVERDUB || st == RECORD) && pp >= 0 && pp < P) {   /* round its own loop */
            const int px = XAT(pp);
            opus_page_fill(px, ry0, px, ry1, OPUS_COLOR_E(0));
        }
    }

    /* the part the blue encoder has chosen: a blue rectangle round it (all: round the whole grid), two lines thick */
    {
        int y0 = gy0 - 4, y1 = gyb + 4;
        if (sk >= 0) {
            y0 = gy0 + row_of[sk] * rh - 1;
            y1 = gy0 + (row_of[sk] + 1) * rh + 1;
        }
        opus_page_frame(gx0 - 4 < 0 ? 0 : gx0 - 4, y0, gx1 + 4 > 319 ? 319 : gx1 + 4, y1, OPUS_COLOR_E(0));
        opus_page_frame(gx0 - 3 < 0 ? 0 : gx0 - 3, y0 + 1, gx1 + 3 > 319 ? 319 : gx1 + 3, y1 - 1, OPUS_COLOR_E(0));
    }

    /* the eraser's cursor, while shift is held */
    const int sh = fw_shift_held();
    if (sh || (aim && sk >= 0)) {
        const int c = clamp(cursor, 0, steps > 0 ? steps - 1 : 0);
        const int x0 = XAT(TK(24) * c), x1 = XAT(TK(24) * (c + 1));
        int ey0 = gy0 - 3, ey1 = gyb + 3;           /* the whole grid, or only the chosen part's row */
        if (sk >= 0) {
            ey0 = gy0 + row_of[sk] * rh;
            ey1 = gy0 + (row_of[sk] + 1) * rh;
        }
        opus_page_frame(x0 < gx0 ? gx0 : x0, ey0, x1 > gx1 ? gx1 : x1, ey1, OPUS_COLOR_E(3));
    }
    /* the playhead */
    if ((st == PLAY || st == OVERDUB || st == RECORD) && p >= 0 && p < L) {
        const int x = XAT(p);
        opus_page_fill(x, gy0 - 3, x, gyb + 3, OPUS_COLOR_E(3));
    }
    /* the count-in: 4 3 2 1, large */
    if (st == COUNTIN) {
        const int left = 4 - clamp(p / TK(TPB), 0, 3);
        opus_page_fill(140, gy0 + 6, 180, gy0 + 54, OPUS_COLOR_BACK);
        number(160, gy0 + 10, 40, left, 0, OPUS_COLOR_ALERT);
    }
#undef XAT

    /* the encoders */
    if (sh) {   /* shift: blue is the part's length, shown as just its word; each word its own slot */
        const int li = part_len[sk >= 0 ? sk : first_key] - LEN_MIN;
        opus_page_text_centre(me, 15 + li, 46, 117, 11, OPUS_COLOR_E(0), LEN_WORD[li]);
    } else
        opus_page_text_centre(me, 7, 46, 117, 11, OPUS_COLOR_E(0), "part");
    const int pk = sk >= 0 ? sk : first_key;
    if (!sh)
        swing_word(124, 117, part_swing[pk], OPUS_COLOR_E(1));   /* leans right the more it swings */
    else if (cur == 0) {    /* shift on the synth: the part's note as it plays now, a letter; up or down if moved */
        static const char *const NAMES[12] = {"c", "c#", "d", "d#", "e", "f", "f#", "g", "g#", "a", "a#", "b"};
        static char word[12];
        const int d = part_pitch[pk];
        const int nt = (rows ? BK.row_note[pk] : 60) + d;
        const char *nm = NAMES[((nt % 12) + 12) % 12], *suf = d > 0 ? " up" : d < 0 ? " down" : "";
        int w = 0;
        while (*nm)
            word[w++] = *nm++;
        while (*suf)
            word[w++] = *suf++;
        word[w] = 0;
        opus_page_text_centre(me, 24, 124, 117, 11, OPUS_COLOR_E(1), word);
    } else {                /* shift on the drum: the part's level, a word; each word its own slot */
        const int lv = part_lvl[pk];
        opus_page_text_centre(me, 26 + lv, 124, 117, 11, OPUS_COLOR_E(1), LVL_WORD[lv]);
    }
    if (!sh && sk >= 0) {   /* a part chosen: red is its own loop, in steps (sixteenths), a number */
        static char lw[4];
        const int steps = set_steps;
        int n = part_plen[sk] > 0 && part_plen[sk] < steps ? part_plen[sk] : steps;
        int w = 0;
        if (n >= 10)
            lw[w++] = (char)('0' + n / 10);
        lw[w++] = (char)('0' + n % 10);
        lw[w] = 0;
        opus_page_text_centre(me, 10, 276, 117, 11, OPUS_COLOR_E(3), lw);
    } else
    {
        if (sh)
            opus_page_text_centre(me, 14, 276, 117, 11, OPUS_COLOR_E(3), "erase");
        else {          /* "all": the loop's length, in steps (sixteenths), a number */
            static char aw[4];
            const int n = set_steps;
            int w = 0;
            if (n >= 10)
                aw[w++] = (char)('0' + n / 10);
            aw[w++] = (char)('0' + n % 10);
            aw[w] = 0;
            opus_page_text_centre(me, 10, 276, 117, 11, OPUS_COLOR_E(3), aw);
        }
    }
    if (sh) {   /* shift: white is drrr: the echoes' spacing, then an r for each echo; all the way left, off */
        static char dw[16];
        static const char *const DIVW[4] = {"4th", "8th", "16th", "32nd"};
        const int g = part_drrr[pk];
        int w = 0;
        const char *o = g == 0 ? "drrr off" : DIVW[(g - 1) / 4];
        while (*o)
            dw[w++] = *o++;
        if (g > 0) {
            dw[w++] = ' ';
            dw[w++] = 'd';
            for (int i = 0; i < (g - 1) % 4 + 1; i++)
                dw[w++] = 'r';
        }
        dw[w] = 0;
        opus_page_text_centre(me, 25, 200, 117, 11, OPUS_COLOR_E(2), dw);
    } else {   /* feel: no label, just what it is set to, in the white encoder's place: uptight, on beat or lazy. Each word
         * keeps a slot of its own, and only the one showing is drawn. */
        const int f = part_feel[sk >= 0 ? sk : first_key];
        if (f == 0)
            opus_page_text_centre(me, 9, 200, 117, 11, OPUS_COLOR_E(2), "on beat");
        else if (f < 0)
            opus_page_text_centre(me, 11, 200, 117, 11, OPUS_COLOR_E(2), "uptight");
        else
            opus_page_text_centre(me, 12, 200, 117, 11, OPUS_COLOR_E(2), "lazy");
    }
}

/* A change on the mods list's settings page. */
static void on_setting(const char *name, int value)
{
    switch (name[0]) {
    case 's': if (name[1] == 't') set_steps = clamp(value, 1, MAXSTEPS); break;
    default: return;
    }
    params_ver = params_ver + 1;
}

/* ---- the take kept on the flash: saved a few seconds after it changes, loaded at the next start ---- */

#define SAVE_MAGIC 0x5441454Du         /* "MEAT" */
#define SAVE_VERSION 2u                 /* 2: four sequences for each instrument (1: one, read into the first) */
struct save_head {
    unsigned magic, version, bank_size, nbanks;
};
struct save_more {                      /* (version 2, after the head) */
    int seq[2], pad[2];
};
static char save_path[96], save_tmp[96];
static int loaded;                      /* the first main pass has looked for a saved take */
static unsigned seen_take, seen_params, quiet_since;
static int dirty;

static void make_paths(void)
{
    const char *f = me->folder ? me->folder : "/yaffs2/mod/mainmeat.meat_sequencer";
    int n = 0;
    while (f[n] && n < 70) {
        save_path[n] = f[n];
        save_tmp[n] = f[n];
        n++;
    }
    const char *a = "/take.bin", *b = "/take.tmp";
    for (int i = 0; a[i]; i++) {
        save_path[n + i] = a[i];
        save_tmp[n + i] = b[i];
    }
    save_path[n + 9] = 0;
    save_tmp[n + 9] = 0;
}

static void bank_safe(struct bank *k)  /* made safe: counts in range, nothing held or fresh */
{
    if (k->b_nhits < 0 || k->b_nhits > MAXHITS)
        k->b_nhits = 0;
    if (k->nrows > 24)
        k->nrows = 24;
    if (k->b_sel < -1 || k->b_sel > 23)
        k->b_sel = -1;
    for (int i = 0; i < k->b_nhits; i++) {
        struct hit *t = &k->b_hits[i];
        if (t->key > 23)
            t->key = 23;
        if (t->pk > 23)
            t->pk = 23;
        t->open = 0;
        t->fresh = 0;
    }
    for (int i = 0; i < 24; i++)
        k->b_open[i] = -1;
    k->b_enabled = 1;
}

static void bank_empty(struct bank *k)
{
    k->b_nhits = 0;
    k->nrows = 0;
    k->b_sel = -1;
    k->b_enabled = 1;
    for (int i = 0; i < 24; i++) {
        k->b_open[i] = -1;
        k->swing[i] = 50;
        k->feel[i] = 0;
        k->len[i] = 0;
        k->pitch[i] = 0;
        k->lvl[i] = 0;
        k->mute[i] = 0;
        k->plen[i] = 0;
        k->drrr[i] = 0;
    }
}

static int load_from(const char *path)
{
    static struct save_head h __attribute__((aligned(32)));
    static struct save_more mo __attribute__((aligned(32)));
    const int fd = fw_yaffs_open(path, 0, 0);
    if (fd < 0)
        return 0;
    int ok = fw_yaffs_read(fd, &h, sizeof h) == (int)sizeof h && h.magic == SAVE_MAGIC &&
             h.bank_size == sizeof(struct bank) &&
             ((h.version == 1u && h.nbanks == 2) || (h.version == 2u && h.nbanks == 2 * NSEQ));
    if (ok && h.version == 2u)
        ok = fw_yaffs_read(fd, &mo, sizeof mo) == (int)sizeof mo;
    if (ok && h.version == 2u)
        ok = fw_yaffs_read(fd, store, sizeof store) == (int)sizeof store;
    else if (ok)                        /* version 1: the two takes, each its instrument's first sequence */
        for (int b = 0; b < 2 && ok; b++)
            ok = fw_yaffs_read(fd, &store[b][0], sizeof store[b][0]) == (int)sizeof store[b][0];
    fw_yaffs_close(fd);
    if (!ok) {                          /* half read or not ours: start empty */
        for (int b = 0; b < 2; b++)
            for (int q = 0; q < NSEQ; q++)
                bank_empty(&store[b][q]);
        return 0;
    }
    for (int b = 0; b < 2; b++) {
        for (int q = 0; q < NSEQ; q++)
            if (h.version == 2u || q == 0)
                bank_safe(&store[b][q]);
            else
                bank_empty(&store[b][q]);
        cur_seq[b] = h.version == 2u ? clamp(mo.seq[b], 0, NSEQ - 1) : 0;
        for (int q = 0; q < NSEQ; q++)      /* swing, the same in all four: the one playing's */
            for (int k = 0; k < 24; k++)
                store[b][q].swing[k] = store[b][cur_seq[b]].swing[k];
    }
    return 1;
}

static void save_now(void)
{
    if (opus_flash_headroom() < (int)(sizeof store) + 8192)
        return;                         /* no room to spare: the tape and sounds come first */
    fw_yaffs_mkdir("/yaffs2/mod", 0);  /* its parent first: not there on every firmware (hundekraft) */
    fw_yaffs_mkdir(me->folder ? me->folder : "/yaffs2/mod/mainmeat.meat_sequencer", 0);
    const int fd = fw_yaffs_open(save_tmp, 2 | 0x40 | 0x200, 0x180);
    if (fd < 0)
        return;
    struct save_head h = {SAVE_MAGIC, SAVE_VERSION, sizeof(struct bank), 2 * NSEQ};
    struct save_more mo = {{cur_seq[0], cur_seq[1]}, {0, 0}};
    int ok = fw_yaffs_write(fd, &h, sizeof h) == (int)sizeof h;
    if (ok)
        ok = fw_yaffs_write(fd, &mo, sizeof mo) == (int)sizeof mo;
    if (ok)
        ok = fw_yaffs_write(fd, store, sizeof store) == (int)sizeof store;
    fw_yaffs_close(fd);
    if (!ok)
        return;
    fw_yaffs_unlink(save_path);         /* (a cut here: the next start finds take.tmp instead) */
    opus_rename(save_tmp, save_path);
}

/* Each main pass: at the first, the last take back; after, a save once a change has been quiet for 3 seconds
 * (not while recording: it waits for the take to settle). */
static void main_pass(void)
{
    if (!loaded) {
        loaded = 1;
        make_paths();
        if (load_from(save_path) || load_from(save_tmp)) {
            params_ver = params_ver + 1;
            take_ver = take_ver + 1;
        } else if (load_from("/yaffs2/mod/lofi.meat/take.bin") || load_from("/yaffs2/mod/lofi.meat/take.tmp")) {
            /* its first start under its new id (mainmeat.meat_sequencer): the takes kept under the old one (lofi.meat)
             * come across, and are saved in its own folder from now on */
            params_ver = params_ver + 1;
            take_ver = take_ver + 1;
            seen_take = take_ver - 1;       /* (a change: saved soon, in the new folder) */
            seen_params = params_ver;
            return;
        }
        seen_take = take_ver;
        seen_params = params_ver;
        return;
    }
    if (take_ver != seen_take || params_ver != seen_params) {
        seen_take = take_ver;
        seen_params = params_ver;
        dirty = 1;
        quiet_since = blocks_run;
    }
    const int st = state;
    if (dirty && st != RECORD && st != OVERDUB && st != COUNTIN && blocks_run - quiet_since > 2067u) {
        dirty = 0;
        save_now();
    }
}

int opl_init(struct opl_self *self)
{
    me = self;
    set_steps = clamp(opus_setting(self, "steps"), 1, MAXSTEPS);
    len = TK(set_steps * 24);
    for (int b = 0; b < 2; b++)
        for (int q = 0; q < NSEQ; q++)
            bank_empty(&store[b][q]);
    opus_on_setting(self, on_setting);
    opus_on_key(self, on_key);
    opus_on_block(self, on_block);
    opus_on_post_master(self, post_master);
    opus_on_main_pass(self, main_pass);
    opus_on_post_fx(self, post_fx);
    opus_on_knob(self, on_knob);
    opus_on_frame(self, draw);
    return opus_seq_register(self, &seq) < 0 ? -2 : 0;
}

/* No C library: the compiler may call these for a struct copy. */
void *memcpy(void *d, const void *s, __SIZE_TYPE__ n)
{
    unsigned char *a = d;
    const unsigned char *b = s;
    for (__SIZE_TYPE__ i = 0; i < n; i++)
        a[i] = b[i];
    return d;
}
void *memset(void *d, int c, __SIZE_TYPE__ n)
{
    unsigned char *a = d;
    for (__SIZE_TYPE__ i = 0; i < n; i++)
        a[i] = (unsigned char)c;
    return d;
}
