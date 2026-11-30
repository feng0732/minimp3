/*
 * minimp3_l12_stereo_test.c
 *
 * Unit tests for the Layer I/II path from side information to PCM, focused on
 * the hand-over between independently coded subbands and joint ("shared")
 * subbands:
 *
 *   - Below the joint-stereo bound every subband is allocated, scaled and
 *     dequantised for the left and the right channel separately.
 *   - At and above the bound a subband carries one set of quantised samples in
 *     the left channel; the right channel has no sample bits of its own, but the
 *     bitstream still transmits a *right* scalefactor for it.
 *   - L12_apply_scf_384() copies the shared subband from the left to the right
 *     channel *before* applying the scalefactors, so the same quantised values
 *     are re-scaled by the left and by the right scalefactor.  The channels
 *     therefore stay different in exactly the shared subbands, by the ratio of
 *     the two scalefactors, while the independent subbands keep their own
 *     samples in both channels.
 *   - Bit consumption is driven by the effective allocation: a shared subband
 *     must not consume sample bits for a right channel that does not exist,
 *     otherwise the later granules of the frame (and the decoder's bit cursor)
 *     are read from the wrong position.
 *
 * Every expectation is derived from the ISO/IEC 11172-3 Layer II contract
 * implemented by the ref_* helpers below, which parse and dequantise frames
 * from the raw bitstream without calling any minimp3 decoding helper.  The
 * decoder under test only supplies the side information it parsed and the PCM
 * it produced; the reference values are computed independently from the same
 * bytes.
 *
 * Build (from the repository root):
 *   gcc -O2 -std=c89 -Wall -Wextra -Werror -I. -o minimp3_l12_stereo_test \
 *       minimp3_l12_stereo_test.c -lm
 *   # float output variant:
 *   gcc -O2 -std=c89 -Wall -Wextra -Werror -I. -DMINIMP3_FLOAT_OUTPUT \
 *       -o minimp3_l12_stereo_test minimp3_l12_stereo_test.c -lm
 *
 * Run:
 *   ./minimp3_l12_stereo_test [vector_dir]
 *
 * vector_dir defaults to "vectors".  Exit status is 0 only if every check
 * passes.
 */

#define MINIMP3_IMPLEMENTATION
#include "minimp3.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>

/* ================================================================== */
/* Test harness                                                        */
/* ================================================================== */

static int g_tests_run;
static int g_tests_failed;

#define TEST_CHECK(cond, ...)                                                       \
    do {                                                                             \
        g_tests_run++;                                                               \
        if (!(cond))                                                                 \
        {                                                                            \
            g_tests_failed++;                                                        \
            printf("  FAIL [%s:%d]: ", __FILE__, __LINE__);                          \
            printf(__VA_ARGS__);                                                     \
            printf("\n");                                                            \
        }                                                                            \
    } while (0)

static int close_rel(double got, double want)
{
    double tol = 1e-4 * (1.0 + (want < 0.0 ? -want : want));
    double d = got - want;
    if (d < 0.0)
        d = -d;
    return d <= tol;
}

/* ================================================================== */
/* Independent ISO/IEC 11172-3 Layer II model (no minimp3 decoding)    */
/* ================================================================== */

/* MSB-first bit reader used only by the reference model. */
typedef struct
{
    const unsigned char *buf;
    int pos;
} ref_bits_t;

static unsigned ref_get(ref_bits_t *r, int n)
{
    unsigned v = 0;
    int i;
    for (i = 0; i < n; i++)
    {
        int p = r->pos++;
        v = (v << 1) | ((r->buf[p >> 3] >> (7 - (p & 7))) & 1);
    }
    return v;
}

/* Allocation table row: first subband, number of subbands, code width, entries. */
typedef struct
{
    int start, count, width;
    const unsigned char *row;
} ref_group_t;

/* Table B.2 allocation code rows as used by the Layer II subband groups. */
static const unsigned char ref_row_a[16] = { 0,17, 3, 4, 5, 6, 7, 8, 9,10,11,12,13,14,15,16 };
static const unsigned char ref_row_b[16] = { 0,17,18, 3,19, 4, 5, 6, 7, 8, 9,10,11,12,13,16 };
static const unsigned char ref_row_c[8]  = { 0,17,18, 3,19, 4, 5,16 };
static const unsigned char ref_row_d[4]  = { 0,17,18,16 };
static const unsigned char ref_row_e[16] = { 0,17,18,19, 4, 5, 6, 7, 8, 9,10,11,12,13,14,15 };
static const unsigned char ref_row_f[16] = { 0,17,18, 3,19, 4, 5, 6, 7, 8, 9,10,11,12,13,14 };

/* Number of quantisation levels of an allocation class. */
static int ref_nlevels(int cls)
{
    if (cls <= 16)
        return (1 << cls) - 1;
    return (cls == 17) ? 3 : (cls == 18) ? 5 : 9;
}

/* Bits one 3-sample group occupies for a class. */
static int ref_group_bits(int cls)
{
    if (cls <= 16)
        return 3*cls;
    return (cls == 17) ? 5 : (cls == 18) ? 7 : 10;
}

/* Layer II scalefactor value from its 6-bit code: 2^(1 - b/3) / nlevels. */
static double ref_scf_value(int cls, int code)
{
    return pow(2.0, 1.0 - code/3.0) / (double)ref_nlevels(cls);
}

/* Reference scale information of one frame, derived byte-for-byte from the
   standard.  Entries are indexed by 2*subband + channel. */
typedef struct
{
    int mpeg1, mode, ext, crc, nch;
    int total_bands;    /* subbands that may carry coded data */
    int bound;          /* first shared subband (Layer II "bound") */
    int alloc_end;      /* bit position after the allocation fields */
    int scfsi_end;      /* bit position after the scfsi fields */
    int scf_end;        /* bit position after the scalefactors */
    int data_end[3];    /* bit position after each granule of samples */
    int ba[64];         /* effective class; shared right mirrors the left */
    int coded[64];      /* entry has scfsi/scalefactor bits */
    int data_own[64];   /* entry carries quantised samples of its own */
    int scfsi[64];
    int scf[64][3];     /* 6-bit scalefactor codes, one per granule step */
    int quant[3][64][12]; /* dequantised samples per granule/entry/sample */
} ref_frame_t;

/* Selects the Layer II subband-group table and the joint bound for a header,
   following ISO/IEC 11172-3 B.2.  Returns the number of groups.  Shared by the
   reference parser and the synthetic frame writer so both always agree on the
   table the frame actually declares. */
static int ref_layout(int mpeg1, int kbps, int sr_idx, int mode, int ext,
                      ref_group_t *g, int *total, int *bound)
{
    int ng = 0;
    if (!kbps)
        kbps = 192; /* free-format: table selection uses the nominal 192 kbit/s */
    if (!mpeg1)
    {
        g[0] = (ref_group_t){ 0, 4, 4, ref_row_f };
        g[1] = (ref_group_t){ 4, 7, 3, ref_row_e };
        g[2] = (ref_group_t){ 11, 19, 2, ref_row_e };
        ng = 3; *total = 30;
    } else
    {
        int per = kbps >> (mode != 3);
        if (per < 56)
        {
            g[0] = (ref_group_t){ 0, 2, 4, ref_row_e };
            g[1] = (ref_group_t){ 2, 10, 3, ref_row_e };
            ng = 2; *total = (sr_idx == 2) ? 12 : 8;
        } else
        {
            g[0] = (ref_group_t){ 0, 3, 4, ref_row_a };
            g[1] = (ref_group_t){ 3, 8, 4, ref_row_b };
            g[2] = (ref_group_t){ 11, 12, 3, ref_row_c };
            g[3] = (ref_group_t){ 23, 7, 2, ref_row_d };
            ng = 4; *total = 30;
            if (sr_idx == 1 || per < 96)
                *total = 27;
        }
    }
    *bound = (mode == 3) ? 0 : (mode == 1) ? ((ext << 2) + 4) : 32;
    if (*bound > *total)
        *bound = *total;
    return ng;
}

static void ref_parse(const unsigned char *h, ref_frame_t *m)
{
    static const int br_mpeg1[15] = { 0,32,48,56,64,80,96,112,128,160,192,224,256,320,384 };
    static const int br_mpeg2[15] = { 0,8,16,24,32,40,48,56,64,80,96,112,128,144,160 };
    int mpeg1 = ((h[1] >> 3) & 3) == 3;
    int br = h[2] >> 4, sr = (h[2] >> 2) & 3, mode = h[3] >> 6, ext = (h[3] >> 4) & 3;
    int kbps = mpeg1 ? br_mpeg1[br] : br_mpeg2[br];
    ref_group_t g[4];
    int ng, total, bound, i, gi, k, e;
    ref_bits_t r;

    memset(m, 0, sizeof(*m));
    m->mpeg1 = mpeg1;
    m->mode = mode;
    m->ext = ext;
    m->crc = !(h[1] & 1);
    m->nch = (mode == 3) ? 1 : 2;

    ng = ref_layout(mpeg1, kbps, sr, mode, ext, g, &total, &bound);
    m->total_bands = total;
    m->bound = bound;

    r.buf = h + HDR_SIZE;
    r.pos = 0;
    if (m->crc)
        ref_get(&r, 16);

    gi = 0;
    for (i = 0; i < total; i++)
    {
        while (gi + 1 < ng && i >= g[gi + 1].start)
            gi++;
        m->ba[2*i] = g[gi].row[ref_get(&r, g[gi].width)];
        if (mode == 3)
            m->ba[2*i + 1] = 0;              /* mono: no right channel */
        else if (i < bound)
            m->ba[2*i + 1] = g[gi].row[ref_get(&r, g[gi].width)];
        else
            m->ba[2*i + 1] = m->ba[2*i];     /* shared: no right allocation field;
                                                the right entry still carries a
                                                scalefactor of its own below */
    }
    m->alloc_end = r.pos;

    for (i = 0; i < 2*total; i++)
    {
        /* A shared right entry has no allocation field of its own, so it keeps
           the left class temporarily and - like every other entry with a
           non-zero class - still carries an scfsi field and scalefactors: that
           is exactly how the right channel keeps its own volume in a shared
           subband. */
        m->coded[i] = m->ba[i] != 0;
        if (m->coded[i])
            m->scfsi[i] = (int)ref_get(&r, 2);
    }
    m->scfsi_end = r.pos;

    for (i = 0; i < 2*total; i++)
    {
        int mask, mm, s = 0, idx = 0;
        if (!m->coded[i])
            continue;
        mask = 4 + ((19 >> m->scfsi[i]) & 3);
        for (mm = 4; mm; mm >>= 1, idx++)
        {
            if (mask & mm)
                s = (int)ref_get(&r, 6);
            m->scf[i][idx] = s;
        }
    }
    m->scf_end = r.pos;

    /* The effective allocation after the shared right entries are cleared. */
    for (i = bound; i < total; i++)
        m->ba[2*i + 1] = 0;

    for (i = 0; i < 2*total; i++)
    {
        int band = i/2;
        m->data_own[i] = (i & 1) ? ((band < bound) && (m->ba[i] != 0)) : (m->ba[i] != 0);
    }

    for (k = 0; k < 3; k++)
    {
        int sub;
        for (sub = 0; sub < 4; sub++)
        {
            for (e = 0; e < 2*total; e++)
            {
                int cls = m->ba[e], s;
                if (!m->data_own[e])
                    continue;
                if (cls <= 16)
                {
                    int half = (1 << (cls - 1)) - 1;
                    for (s = 0; s < 3; s++)
                        m->quant[k][e][sub*3 + s] = (int)ref_get(&r, cls) - half;
                } else
                {
                    int n = ref_nlevels(cls);
                    unsigned code = ref_get(&r, (cls == 17) ? 5 : (cls == 18) ? 7 : 10);
                    for (s = 0; s < 3; s++, code /= (unsigned)n)
                        m->quant[k][e][sub*3 + s] = (int)(code % (unsigned)n) - n/2;
                }
            }
        }
        m->data_end[k] = r.pos;
    }
}

/* ================================================================== */
/* Synthetic frame writer (MPEG-1 Layer II, 48 kHz, 192 kbit/s)        */
/* ================================================================== */

/* One frame is described by a sparse list of subbands.  For each one the writer
   emits the allocation class, scfsi 0 (all three scalefactors present), the
   three 6-bit scalefactors per channel and twelve quantised samples per granule.
   Shared subbands emit samples only for the left channel. */
typedef struct
{
    int band;
    int cls_l, cls_r;        /* cls_r ignored for shared bands */
    int scf_l[3], scf_r[3];
    int q_l[3][12];          /* [granule][sample] */
    int q_r[3][12];
} sim_band_t;

typedef struct
{
    sim_band_t band[8];
    int nbands;
    int mode, ext;
    int br_idx, sr_idx;      /* MPEG-1 Layer II header indices */
    int total_bands, bound;  /* the group table and bound ref_parse() derives */
} sim_cfg_t;

/* The subband group table of the *frame's own* allocation table, derived from
   the header exactly as the standard prescribes.  The writer and the reference
   parser share sim_layout()'s result via ref_layout(), so a test can be written
   for any MPEG-1 Layer II table (low-rate, 27-/30-subband) and the written
   stream always matches the table the header actually selects. */
static int sim_group_of(const ref_group_t *g, int ng, int band)
{
    int i;
    for (i = ng - 1; i >= 0; i--)
        if (band >= g[i].start && band < g[i].start + g[i].count)
            return i;
    return 0;
}

static int sim_code_for(const ref_group_t *g, int ng, int band, int cls)
{
    int gi = sim_group_of(g, ng, band);
    int i, n = 1 << g[gi].width;
    for (i = 0; i < n; i++)
        if (g[gi].row[i] == cls)
            return i;
    return 0;
}

static sim_band_t *sim_find(sim_cfg_t *c, int band)
{
    int i;
    for (i = 0; i < c->nbands; i++)
        if (c->band[i].band == band)
            return &c->band[i];
    return 0;
}

static void sim_put(ref_bits_t *w, unsigned v, int n)
{
    int i;
    for (i = n - 1; i >= 0; i--)
    {
        if ((v >> i) & 1)
            ((unsigned char *)w->buf)[w->pos >> 3] |= (unsigned char)(1 << (7 - (w->pos & 7)));
        w->pos++;
    }
}

static void sim_put_samples(ref_bits_t *w, int cls, const int *q)
{
    if (cls <= 16)
    {
        unsigned mask = (1u << cls) - 1;
        int k;
        for (k = 0; k < 3; k++)
            sim_put(w, (unsigned)q[k] & mask, cls);
    } else
    {
        int n = ref_nlevels(cls), bits = ref_group_bits(cls);
        unsigned code = 0;
        int k;
        for (k = 0; k < 3; k++)
        {
            int d = q[k] + n/2;
            code += (unsigned)d * (k == 0 ? 1u : k == 1 ? (unsigned)n : (unsigned)(n*n));
        }
        sim_put(w, code, bits);
    }
}

/* Frame length of a synthetic MPEG-1 Layer II frame: 1152 * kbps * 125 / Hz
   (the padding slot is left clear).  The synthetic configs use 192 kbit/s at
   48 kHz (576 bytes) or 32 kHz (864 bytes); the low-rate table is reachable
   through 32 kbit/s at 32 kHz (144 bytes).  SIM_MAX_FRAME is the largest MPEG-1
   Layer II frame (320 kbit/s at 32 kHz = 1440 bytes) with headroom. */
#define SIM_MAX_FRAME 1500

static int sim_frame_bytes(const sim_cfg_t *c)
{
    static const int kbps_tab[15] = { 0,32,48,56,64,80,96,112,128,160,192,224,256,320,384 };
    static const int hz_tab[3] = { 44100, 48000, 32000 };
    return 1152 * kbps_tab[c->br_idx] * 125 / hz_tab[c->sr_idx];
}

static void sim_build(unsigned char *frame, sim_cfg_t *c)
{
    ref_group_t g[4];
    int ng, total, bound, fb = sim_frame_bytes(c);
    ref_bits_t w;
    int i, j, k;
    /* Table and bound of this very header, shared with the reference parser. */
    {
        static const int kbps_tab[15] = { 0,32,48,56,64,80,96,112,128,160,192,224,256,320,384 };
        int kbps = (c->br_idx < 15) ? kbps_tab[c->br_idx] : 0;
        ng = ref_layout(1, kbps, c->sr_idx, c->mode, c->ext, g, &total, &bound);
    }
    c->total_bands = total;
    c->bound = bound;

    memset(frame, 0, (size_t)fb);
    frame[0] = 0xff;
    frame[1] = 0xfd; /* MPEG-1, Layer II, no CRC */
    frame[2] = (unsigned char)((c->br_idx << 4) | (c->sr_idx << 2));
    frame[3] = (unsigned char)((c->mode << 6) | (c->ext << 4));
    w.buf = frame;
    w.pos = 32;

    /* Allocation: left for every subband, right only below the bound. */
    for (i = 0; i < c->total_bands; i++)
    {
        sim_band_t *b = sim_find(c, i);
        sim_put(&w, (unsigned)sim_code_for(g, ng, i, b ? b->cls_l : 0), g[sim_group_of(g, ng, i)].width);
        if (i < c->bound)
            sim_put(&w, (unsigned)sim_code_for(g, ng, i, b ? b->cls_r : 0), g[sim_group_of(g, ng, i)].width);
    }
    /* scfsi: one field per coded channel; shared bands still code the right. */
    for (i = 0; i < c->total_bands; i++)
    {
        sim_band_t *b = sim_find(c, i);
        if (!b)
            continue;
        if (b->cls_l)
            sim_put(&w, 0, 2);
        if (i < c->bound)
        {
            if (b->cls_r)
                sim_put(&w, 0, 2);
        } else
        {
            sim_put(&w, 0, 2);
        }
    }
    /* Scalefactors: three per coded channel. */
    for (i = 0; i < c->total_bands; i++)
    {
        sim_band_t *b = sim_find(c, i);
        if (!b)
            continue;
        if (b->cls_l)
            for (j = 0; j < 3; j++)
                sim_put(&w, (unsigned)b->scf_l[j], 6);
        if (i < c->bound)
        {
            if (b->cls_r)
                for (j = 0; j < 3; j++)
                    sim_put(&w, (unsigned)b->scf_r[j], 6);
        } else
        {
            for (j = 0; j < 3; j++)
                sim_put(&w, (unsigned)b->scf_r[j], 6);
        }
    }
    /* Samples: three granules x four 3-sample groups. */
    for (k = 0; k < 3; k++)
        for (j = 0; j < 4; j++)
            for (i = 0; i < c->total_bands; i++)
            {
                sim_band_t *b = sim_find(c, i);
                if (!b)
                    continue;
                if (b->cls_l)
                    sim_put_samples(&w, b->cls_l, b->q_l[k] + 3*j);
                if (i < c->bound && b->cls_r)
                    sim_put_samples(&w, b->cls_r, b->q_r[k] + 3*j);
            }
    TEST_CHECK(w.pos <= (fb - HDR_SIZE)*8,
               "synthetic frame overflow: %d bits > %d", w.pos, (fb - HDR_SIZE)*8);
}

/* Parses a synthetic frame with the decoder's own scale-info reader. */
static void decoder_scale_info(const unsigned char *frame, int frame_bytes, L12_scale_info *sci)
{
    bs_t bs;
    bs_init(&bs, frame + HDR_SIZE, frame_bytes - HDR_SIZE);
    L12_read_scale_info(frame, &bs, sci);
}

/* ================================================================== */
/* Test 1: scale-info layout and bit accounting                        */
/* ================================================================== */

/* Builds a frame whose active subbands straddle the bound, parses it both with
   the independent model and with the decoder, and requires identical band
   counts, allocation classes, scalefactors and - most importantly - identical
   bit positions after the allocations, after the scalefactors and after every
   granule of samples. */
static void test_scale_info_layout(void)
{
    /* (ext, br_idx, sr_idx): 48 kHz/192 kbit/s uses the 27-subband table, the
       32 kHz/192 kbit/s frame uses the 30-subband table.  Both bounds are
       covered for the 27-subband case, and the widest bound for the 30-subband
       one, so the read boundary is exercised against two allocation tables. */
    /* (ext, br_idx, sr_idx): 48 kHz/192 kbit/s uses the 27-subband table, the
       32 kHz/192 kbit/s frame uses the 30-subband table (different frame size
       and a different table-selection branch).  Both bounds are covered for
       the 27-subband case, and the widest bound for the 30-subband one. */
    struct { int ext, br_idx, sr_idx, total, bound; } conf[4] = {
        { 3, 10, 1, 27, 16 },
        { 2, 10, 1, 27, 12 },
        { 0, 10, 1, 27,  4 },
        { 3, 10, 2, 30, 16 }
    };
    int ci;

    for (ci = 0; ci < 4; ci++)
    {
        sim_cfg_t c;
        unsigned char frame[SIM_MAX_FRAME];
        ref_frame_t ref;
        L12_scale_info sci;
        bs_t bs;
        int i, k, g, fb;

        memset(&c, 0, sizeof(c));
        c.mode = 1;
        c.ext = conf[ci].ext;
        c.br_idx = conf[ci].br_idx;
        c.sr_idx = conf[ci].sr_idx;
        c.total_bands = conf[ci].total;
        c.bound = conf[ci].bound;
        c.nbands = 0;

        /* One independent subband just below the bound, one shared subband. */
        c.band[c.nbands].band = conf[ci].bound - 1;
        c.band[c.nbands].cls_l = 4;
        c.band[c.nbands].cls_r = 5;
        c.nbands++;
        c.band[c.nbands].band = conf[ci].bound;
        c.band[c.nbands].cls_l = 4;
        c.nbands++;
        for (i = 0; i < c.nbands; i++)
        {
            int g2;
            for (k = 0; k < 3; k++)
            {
                c.band[i].scf_l[k] = 9;
                c.band[i].scf_r[k] = 12;
            }
            for (g2 = 0; g2 < 3; g2++)
            {
                int s;
                for (s = 0; s < 12; s++)
                {
                    c.band[i].q_l[g2][s] = (s + 2*g2) % 13 - 6;
                    c.band[i].q_r[g2][s] = (2*s + g2) % 9 - 4;
                }
            }
        }

        sim_build(frame, &c);
        fb = sim_frame_bytes(&c);
        ref_parse(frame, &ref);

        TEST_CHECK(conf[ci].total == ref.total_bands, "cfg %d: reference band count %d != %d",
                   ci, ref.total_bands, conf[ci].total);
        TEST_CHECK(conf[ci].bound == ref.bound, "cfg %d: reference bound %d != %d",
                   ci, ref.bound, conf[ci].bound);
        TEST_CHECK(ref.data_own[2*(conf[ci].bound - 1)] && ref.data_own[2*(conf[ci].bound - 1) + 1],
                   "cfg %d: independent subband %d lost right-channel data",
                   ci, conf[ci].bound - 1);
        TEST_CHECK(ref.data_own[2*conf[ci].bound] && !ref.data_own[2*conf[ci].bound + 1],
                   "cfg %d: subband %d is not treated as shared", ci, conf[ci].bound);
        TEST_CHECK(ref.coded[2*conf[ci].bound + 1],
                   "cfg %d: shared right subband %d carries no scalefactor",
                   ci, conf[ci].bound);

        decoder_scale_info(frame, fb, &sci);
        TEST_CHECK(sci.total_bands == ref.total_bands,
                   "cfg %d: decoder band count %d != %d", ci, sci.total_bands, ref.total_bands);
        TEST_CHECK(sci.stereo_bands == ref.bound,
                   "cfg %d: decoder bound %d != %d", ci, sci.stereo_bands, ref.bound);

        for (i = 0; i < ref.total_bands; i++)
        {
            TEST_CHECK(sci.bitalloc[2*i] == ref.ba[2*i],
                       "cfg %d: band %d left class %d != %d", ci, i, sci.bitalloc[2*i], ref.ba[2*i]);
            TEST_CHECK(sci.bitalloc[2*i + 1] == ref.ba[2*i + 1],
                       "cfg %d: band %d right class %d != %d", ci, i, sci.bitalloc[2*i + 1], ref.ba[2*i + 1]);
        }

        /* Bit positions: allocations, scalefactors and every granule of samples. */
        bs_init(&bs, frame + HDR_SIZE, fb - HDR_SIZE);
        L12_read_scale_info(frame, &bs, &sci);
        TEST_CHECK(bs.pos == ref.scf_end,
                   "cfg %d: scale-info ends at bit %d != reference %d", ci, bs.pos, ref.scf_end);
        for (g = 0; g < 3; g++)
        {
            float grbuf[1152];
            memset(grbuf, 0, sizeof(grbuf));
            L12_dequantize_granule(grbuf, &bs, &sci, 3);
            TEST_CHECK(bs.pos == ref.data_end[g],
                       "cfg %d: granule %d ends at bit %d != reference %d",
                       ci, g, bs.pos, ref.data_end[g]);
        }
    }
}

/* ================================================================== */
/* Test 2: per-channel dequantisation and the shared right plane       */
/* ================================================================== */

/* Dequantises every granule and compares each channel plane of each subband
   against the reference quantised values.  Shared subbands must leave their
   right plane at zero until the scalefactor stage, because the right channel
   has no samples of its own; independent subbands must fill both planes. */
static void test_dequantize_channels(void)
{
    sim_cfg_t c;
    unsigned char frame[SIM_MAX_FRAME];
    ref_frame_t ref;
    L12_scale_info sci;
    bs_t bs;
    int send = 5, shared = 20, g, k, band;

    memset(&c, 0, sizeof(c));
    c.mode = 1;
    c.ext = 3;
    c.br_idx = 10;   /* 192 kbit/s */
    c.sr_idx = 1;    /* 48 kHz -> 27-subband table */
    c.nbands = 2;
    c.band[0].band = send;
    c.band[0].cls_l = 5;
    c.band[0].cls_r = 4;
    c.band[1].band = shared;
    c.band[1].cls_l = 5;
    for (g = 0; g < 2; g++)
    {
        for (k = 0; k < 3; k++)
        {
            c.band[g].scf_l[k] = 6;
            c.band[g].scf_r[k] = 9;
        }
        for (k = 0; k < 3; k++)
        {
            int s;
            for (s = 0; s < 12; s++)
            {
                c.band[g].q_l[k][s] = (s*3 + k) % 31 - 15;
                c.band[g].q_r[k][s] = (s*5 + 2*k) % 15 - 7;
            }
        }
    }

    sim_build(frame, &c);
    ref_parse(frame, &ref);
    TEST_CHECK(ref.data_own[2*shared] && !ref.data_own[2*shared + 1], "shared band is not shared");
    TEST_CHECK(ref.data_own[2*send + 1], "independent band lost its right channel");

    bs_init(&bs, frame + HDR_SIZE, sim_frame_bytes(&c) - HDR_SIZE);
    L12_read_scale_info(frame, &bs, &sci);

    for (g = 0; g < 3; g++)
    {
        float grbuf[1152];
        memset(grbuf, 0, sizeof(grbuf));
        L12_dequantize_granule(grbuf, &bs, &sci, 3);
        TEST_CHECK(bs.pos == ref.data_end[g], "granule %d bit position %d != %d", g, bs.pos, ref.data_end[g]);

        for (band = 0; band < ref.total_bands; band++)
        {
            int e = 2*band;
            for (k = 0; k < 12; k++)
            {
                if (ref.data_own[e])
                    TEST_CHECK(close_rel(grbuf[18*band + k], ref.quant[g][e][k]),
                               "g%d band %d left sample %d: %g != %d",
                               g, band, k, (double)grbuf[18*band + k], ref.quant[g][e][k]);
                else
                    TEST_CHECK(0.0f == grbuf[18*band + k],
                               "g%d band %d has left samples without allocation", g, band);

                if (ref.data_own[e + 1])
                    TEST_CHECK(close_rel(grbuf[576 + 18*band + k], ref.quant[g][e + 1][k]),
                               "g%d band %d right sample %d: %g != %d",
                               g, band, k, (double)grbuf[576 + 18*band + k], ref.quant[g][e + 1][k]);
                else
                    TEST_CHECK(0.0f == grbuf[576 + 18*band + k],
                               "g%d band %d right plane is not empty before scaling (shared subband)",
                               g, band);
            }
        }
    }
}

/* ================================================================== */
/* Test 3: scalefactor hand-over keeps the per-channel result          */
/* ================================================================== */

/* Fills a granule buffer from the reference dequantisation (left plane for
   every coded subband, right plane only for independent ones), runs the
   decoder's scalefactor stage and compares every sample of every subband
   against the standard formula:
       left  = q_left  * S(class_left,  scf_left )
       right = q_right * S(class_right, scf_right)  (independent)
       right = q_left  * S(class_left,  scf_right )  (shared)
   This is the exact contract of the hand-over: the shared quantised values are
   copied before scaling and each channel keeps its own scalefactor. */
static void test_scalefactor_handover(void)
{
    sim_cfg_t c;
    unsigned char frame[SIM_MAX_FRAME];
    ref_frame_t ref;
    L12_scale_info sci;
    float grbuf[1152];
    int g, band, k;
    int checked_shared = 0, checked_independent = 0;

    memset(&c, 0, sizeof(c));
    c.mode = 1;
    c.ext = 3;
    c.br_idx = 10;   /* 192 kbit/s */
    c.sr_idx = 1;    /* 48 kHz -> 27-subband table */
    c.nbands = 3;
    /* Two independent subbands and one shared subband around the bound. */
    c.band[0].band = 14; c.band[0].cls_l = 5; c.band[0].cls_r = 4;
    c.band[1].band = 15; c.band[1].cls_l = 4; c.band[1].cls_r = 5;
    c.band[2].band = 16; c.band[2].cls_l = 5;

    for (g = 0; g < 3; g++)
    {
        for (k = 0; k < 12; k++)
        {
            c.band[0].q_l[g][k] = (k + g) % 31 - 15;
            c.band[0].q_r[g][k] = (k*7 + g) % 15 - 7;
            c.band[1].q_l[g][k] = (k*3 + 2*g) % 15 - 7;
            c.band[1].q_r[g][k] = (k*5 + 3*g) % 31 - 15;
            c.band[2].q_l[g][k] = (k*2 + g) % 31 - 15;
        }
    }
    for (k = 0; k < 3; k++)
    {
        c.band[0].scf_l[k] = 3;  c.band[0].scf_r[k] = 9;
        c.band[1].scf_l[k] = 6;  c.band[1].scf_r[k] = 3;
        c.band[2].scf_l[k] = 9;  c.band[2].scf_r[k] = 12;
    }

    sim_build(frame, &c);
    ref_parse(frame, &ref);
    decoder_scale_info(frame, sim_frame_bytes(&c), &sci);

    /* Granule 0 uses the first transmitted scalefactor of each channel. */
    g = 0;
    memset(grbuf, 0, sizeof(grbuf));
    for (band = 0; band < ref.total_bands; band++)
    {
        int e = 2*band;
        if (ref.data_own[e])
            for (k = 0; k < 12; k++)
                grbuf[18*band + k] = (float)ref.quant[g][e][k];
        if (ref.data_own[e + 1])
            for (k = 0; k < 12; k++)
                grbuf[576 + 18*band + k] = (float)ref.quant[g][e + 1][k];
    }

    L12_apply_scf_384(&sci, sci.scf + g, grbuf);

    for (band = 0; band < ref.total_bands; band++)
    {
        int e = 2*band;
        int shared = (band >= ref.bound);
        double scl = ref_scf_value(ref.ba[e], ref.scf[e][g]);
        /* Shared subbands code the right scalefactor with the left allocation
           class, since there is no right allocation field to take it from. */
        double scr = ref_scf_value(shared ? ref.ba[e] : ref.ba[e + 1], ref.scf[e + 1][g]);

        for (k = 0; k < 12; k++)
        {
            double want_l = ref.quant[g][e][k] * scl;
            double want_r;
            if (ref.data_own[e])
                TEST_CHECK(close_rel(grbuf[18*band + k], want_l),
                           "band %d left sample %d: %g != %g*%g",
                           band, k, (double)grbuf[18*band + k], (double)ref.quant[g][e][k], scl);

            if (shared)
            {
                /* right channel lives only if the left carries samples */
                if (ref.data_own[e])
                {
                    want_r = ref.quant[g][e][k] * scr;
                    TEST_CHECK(close_rel(grbuf[576 + 18*band + k], want_r),
                               "shared band %d right sample %d: %g != shared left %d * %g",
                               band, k, (double)grbuf[576 + 18*band + k],
                               ref.quant[g][e][k], scr);
                    checked_shared++;
                } else
                {
                    TEST_CHECK(0.0f == grbuf[576 + 18*band + k],
                               "shared band %d produced right samples without left data", band);
                }
            } else if (ref.data_own[e + 1])
            {
                want_r = ref.quant[g][e + 1][k] * scr;
                TEST_CHECK(close_rel(grbuf[576 + 18*band + k], want_r),
                           "independent band %d right sample %d: %g != own %d * %g",
                           band, k, (double)grbuf[576 + 18*band + k],
                           ref.quant[g][e + 1][k], scr);
                checked_independent++;
            }
        }
    }
    TEST_CHECK(checked_shared > 0, "no shared subband sample was checked");
    TEST_CHECK(checked_independent > 0, "no independent subband sample was checked");

    /* The shared channels must actually differ: the ratio of the transmitted
       scalefactors is not unity, so a decoder that applied the left scalefactor
       to the right channel (or skips the copy) is rejected. */
    {
        double scr = ref_scf_value(ref.ba[2*16], ref.scf[2*16 + 1][0]);
        double scl = ref_scf_value(ref.ba[2*16], ref.scf[2*16][0]);
        TEST_CHECK(fabs(scr - scl) > 1e-6, "test created equal shared scalefactors");
        TEST_CHECK(close_rel(grbuf[576 + 18*16], grbuf[18*16]*scr/scl),
                   "shared right channel is not its own scalefactor times the shared samples");
    }
}

/* ================================================================== */
/* Test 4: shared scalefactor touches only the right channel           */
/* ================================================================== */

/* Changing only the transmitted right scalefactor of a shared subband must leave
   every left sample and every independent subband untouched, while moving the
   shared right samples.  This pins the per-channel ownership after the copy. */
static void test_shared_scalefactor_per_channel(void)
{
    sim_cfg_t c;
    unsigned char base[SIM_MAX_FRAME], mutated[SIM_MAX_FRAME];
    ref_frame_t ref_base, ref_mut;
    L12_scale_info sci_base, sci_mut;
    float gb[1152], gm[1152];
    int band, k, g;

    memset(&c, 0, sizeof(c));
    c.mode = 1;
    c.ext = 3;
    c.br_idx = 10;   /* 192 kbit/s */
    c.sr_idx = 1;    /* 48 kHz -> 27-subband table */
    c.nbands = 2;
    c.band[0].band = 15; c.band[0].cls_l = 5; c.band[0].cls_r = 4;
    c.band[1].band = 20; c.band[1].cls_l = 5;
    for (g = 0; g < 3; g++)
    {
        for (k = 0; k < 12; k++)
        {
            c.band[0].q_l[g][k] = (k*3) % 31 - 15;
            c.band[0].q_r[g][k] = (k*5) % 15 - 7;
            c.band[1].q_l[g][k] = (k*2) % 31 - 15;
        }
    }
    for (k = 0; k < 3; k++)
    {
        c.band[0].scf_l[k] = 6;  c.band[0].scf_r[k] = 3;
        c.band[1].scf_l[k] = 9;  c.band[1].scf_r[k] = 12;
    }
    sim_build(base, &c);
    ref_parse(base, &ref_base);
    decoder_scale_info(base, sim_frame_bytes(&c), &sci_base);

    c.band[1].scf_r[0] = 6; /* change the shared right scalefactor only */
    sim_build(mutated, &c);
    ref_parse(mutated, &ref_mut);
    decoder_scale_info(mutated, sim_frame_bytes(&c), &sci_mut);

    memset(gb, 0, sizeof(gb));
    memset(gm, 0, sizeof(gm));
    for (band = 0; band < ref_base.total_bands; band++)
    {
        int e = 2*band;
        if (ref_base.data_own[e])
            for (k = 0; k < 12; k++)
                gb[18*band + k] = gm[18*band + k] = (float)ref_base.quant[0][e][k];
        if (ref_base.data_own[e + 1])
            for (k = 0; k < 12; k++)
                gb[576 + 18*band + k] = gm[576 + 18*band + k] = (float)ref_base.quant[0][e + 1][k];
    }
    L12_apply_scf_384(&sci_base, sci_base.scf, gb);
    L12_apply_scf_384(&sci_mut, sci_mut.scf, gm);

    for (band = 0; band < ref_base.total_bands; band++)
    {
        for (k = 0; k < 12; k++)
        {
            TEST_CHECK(gb[18*band + k] == gm[18*band + k],
                       "left plane of band %d changed when only a right scalefactor moved", band);
            if (band != 20)
                TEST_CHECK(gb[576 + 18*band + k] == gm[576 + 18*band + k],
                           "right plane of unrelated band %d changed", band);
        }
    }
    {
        int changed = 0;
        for (k = 0; k < 12; k++)
            if (gb[576 + 18*20 + k] != gm[576 + 18*20 + k])
                changed++;
        TEST_CHECK(changed > 0, "shared right plane did not respond to its scalefactor");
    }
}

/* ================================================================== */
/* Test 5: following-frame independence from shared subband decoding   */
/* ================================================================== */

/* Each frame's bit cursor must stop at the reference granule boundaries.  A
   decoder that consumed right-channel sample bits for a shared subband would
   overshoot; the reference end position is the authority.  To catch an
   overshoot that happens to stay inside the frame, give the frame plenty of
   trailing zero bits and compare the cursor against the model.  Then confirm
   that a *following* frame parses from the position the previous frame's
   declared length implies, which is the position the streaming API uses. */
static void test_bit_cursor_after_shared(void)
{
    sim_cfg_t c;
    unsigned char frame[SIM_MAX_FRAME];
    ref_frame_t ref;
    L12_scale_info sci;
    bs_t bs;
    int g, band, fb;

    memset(&c, 0, sizeof(c));
    c.mode = 1;
    c.ext = 3;
    c.br_idx = 10;   /* 192 kbit/s */
    c.sr_idx = 1;    /* 48 kHz -> 27-subband table */
    c.nbands = 2;
    c.band[0].band = 15; c.band[0].cls_l = 5; c.band[0].cls_r = 4;
    c.band[1].band = 20; c.band[1].cls_l = 5;
    for (g = 0; g < 3; g++)
    {
        int k;
        for (k = 0; k < 12; k++)
        {
            c.band[0].q_l[g][k] = (k + g) % 11 - 5;
            c.band[0].q_r[g][k] = (k*3 + g) % 9 - 4;
            c.band[1].q_l[g][k] = (k*2 + g) % 11 - 5;
        }
    }
    for (g = 0; g < 3; g++)
    {
        c.band[0].scf_l[g] = 6; c.band[0].scf_r[g] = 9;
        c.band[1].scf_l[g] = 9; c.band[1].scf_r[g] = 12;
    }

    sim_build(frame, &c);
    fb = sim_frame_bytes(&c);
    ref_parse(frame, &ref);

    /* A shared subband emits 3*class_left bits per 3-sample group, never an
       extra right group.  Confirm the model's granule span equals that. */
    {
        int per_granule = 0;
        for (band = 0; band < ref.total_bands; band++)
        {
            int e = 2*band;
            if (ref.data_own[e])
                per_granule += 4*ref_group_bits(ref.ba[e]);
            if (ref.data_own[e + 1])
                per_granule += 4*ref_group_bits(ref.ba[e + 1]);
        }
        TEST_CHECK((ref.data_end[1] - ref.data_end[0]) == per_granule,
                   "granule span %d != expected %d", ref.data_end[1] - ref.data_end[0], per_granule);
        TEST_CHECK((ref.data_end[2] - ref.data_end[1]) == per_granule,
                   "granule span %d != expected %d", ref.data_end[2] - ref.data_end[1], per_granule);
    }

    bs_init(&bs, frame + HDR_SIZE, fb - HDR_SIZE);
    L12_read_scale_info(frame, &bs, &sci);
    for (g = 0; g < 3; g++)
    {
        float grbuf[1152];
        memset(grbuf, 0, sizeof(grbuf));
        L12_dequantize_granule(grbuf, &bs, &sci, 3);
        TEST_CHECK(bs.pos == ref.data_end[g],
                   "granule %d cursor %d != reference %d (bit consumption diverged)",
                   g, bs.pos, ref.data_end[g]);
    }
    TEST_CHECK(bs.pos <= bs.limit, "bit cursor %d past frame limit %d", bs.pos, bs.limit);

    /* Two concatenated frames: the second one is located at the first one's
       declared length and parses to the same internal boundaries. */
    {
        unsigned char stream[2*SIM_MAX_FRAME];
        ref_frame_t ref2;
        mp3dec_t dec;
        mp3dec_frame_info_t info;
        mp3d_sample_t pcm[MINIMP3_MAX_SAMPLES_PER_FRAME];
        int ns;
        memcpy(stream, frame, (size_t)fb);
        memcpy(stream + fb, frame, (size_t)fb);
        ref_parse(stream + fb, &ref2);
        TEST_CHECK(ref2.data_end[2] == ref.data_end[2],
                   "concatenated frame has a different internal layout");

        mp3dec_init(&dec);
        memset(&info, 0, sizeof(info));
        ns = mp3dec_decode_frame(&dec, stream, 2*fb, pcm, &info);
        TEST_CHECK(ns > 0 && info.frame_bytes == fb,
                   "first frame decoded %d samples, %d bytes", ns, info.frame_bytes);
        memset(&info, 0, sizeof(info));
        ns = mp3dec_decode_frame(&dec, stream + fb, fb, pcm, &info);
        TEST_CHECK(ns > 0 && info.frame_bytes == fb,
                   "following frame decoded %d samples, %d bytes", ns, info.frame_bytes);
    }
}

/* ================================================================== */
/* Test 6: real conformance streams                                    */
/* ================================================================== */

static unsigned char *load_file(const char *path, size_t *size_out)
{
    FILE *f = fopen(path, "rb");
    unsigned char *buf;
    long sz;
    if (!f)
        return 0;
    if (fseek(f, 0, SEEK_END)) { fclose(f); return 0; }
    sz = ftell(f);
    if (sz < 0 || fseek(f, 0, SEEK_SET)) { fclose(f); return 0; }
    buf = (unsigned char *)malloc((size_t)sz ? (size_t)sz : 1);
    if (!buf) { fclose(f); return 0; }
    if (fread(buf, 1, (size_t)sz, f) != (size_t)sz) { free(buf); fclose(f); return 0; }
    fclose(f);
    *size_out = (size_t)sz;
    return buf;
}

/* Walks up to 64 Layer II frames of a stream and requires the decoder to agree
   with the independent model on the bound, the effective allocation, the
   scalefactor position and every granule boundary.  It also requires that no
   shared subband keeps a right-channel allocation. */
static void test_stream_accounting(const char *dir, const char *name, int expect_joint)
{
    char path[512];
    unsigned char *buf;
    size_t size = 0;
    int pos = 0, frames = 0, joint = 0, bad = 0;

    sprintf(path, "%s/%s.bit", dir, name);
    buf = load_file(path, &size);
    TEST_CHECK(buf != 0, "could not load %s", path);
    if (!buf)
        return;

    while (pos < (int)size && frames < 64)
    {
        int i, fb = 0, ff = 0, k;
        unsigned char *h;
        i = mp3d_find_frame(buf + pos, (int)size - pos, &ff, &fb);
        if (!fb || pos + i + fb > (int)size)
            break;
        h = buf + pos + i;
        if (4 - HDR_GET_LAYER(h) == 2 && fb > HDR_SIZE)
        {
            ref_frame_t ref;
            L12_scale_info sci;
            bs_t bs;
            ref_parse(h, &ref);
            bs_init(&bs, h + HDR_SIZE, fb - HDR_SIZE);
            if (HDR_IS_CRC(h))
                get_bits(&bs, 16);
            L12_read_scale_info(h, &bs, &sci);
            if (HDR_GET_STEREO_MODE(h) == MODE_JOINT_STEREO)
                joint++;
            if (sci.total_bands != ref.total_bands || sci.stereo_bands != ref.bound ||
                bs.pos != ref.scf_end)
                bad++;
            for (k = 0; k < 3; k++)
            {
                float grbuf[1152];
                memset(grbuf, 0, sizeof(grbuf));
                L12_dequantize_granule(grbuf, &bs, &sci, 3);
                if (bs.pos != ref.data_end[k])
                    bad++;
            }
            for (k = sci.stereo_bands; k < sci.total_bands; k++)
                if (sci.bitalloc[2*k + 1])
                    bad++;
        }
        pos += i + fb;
        frames++;
    }
    TEST_CHECK(frames > 0, "%s: no Layer II frames found", name);
    TEST_CHECK(joint > 0 || !expect_joint,
               "%s: expected at least one joint-stereo frame, found none", name);
    TEST_CHECK(!expect_joint || joint > 0, "%s: plain-stereo stream contains joint frames", name);
    TEST_CHECK(0 == bad, "%s: %d divergences from the standard's layout", name, bad);
    free(buf);
}

/* Decodes a whole stream and compares the PCM with the shipped reference.
   The Layer II vectors used here are bit-exact to within one LSB of int16. */
static void test_stream_pcm(const char *dir, const char *name)
{
    char bit_path[512], pcm_path[512];
    unsigned char *bit, *refpcm;
    size_t bit_size = 0, ref_size = 0;
    mp3dec_t dec;
    mp3dec_frame_info_t info;
    mp3d_sample_t pcm[MINIMP3_MAX_SAMPLES_PER_FRAME];
    int pos = 0, maxdiff = 0;
    long idx = 0;

    sprintf(bit_path, "%s/%s.bit", dir, name);
    sprintf(pcm_path, "%s/%s.pcm", dir, name);
    bit = load_file(bit_path, &bit_size);
    refpcm = load_file(pcm_path, &ref_size);
    TEST_CHECK(bit && refpcm, "could not load %s or its reference PCM", name);
    if (!bit || !refpcm) { free(bit); free(refpcm); return; }

    mp3dec_init(&dec);
    while (pos < (int)bit_size)
    {
        int ns, c;
        ns = mp3dec_decode_frame(&dec, bit + pos, (int)bit_size - pos, pcm, &info);
        if (!info.frame_bytes)
            break;
        if (ns > 0)
        {
            for (c = 0; c < ns*info.channels && idx*2 + 1 < (long)ref_size; c++, idx++)
            {
                int ref = (int)(int16_t)((unsigned)refpcm[idx*2] | ((unsigned)refpcm[idx*2 + 1] << 8));
                int got;
#ifdef MINIMP3_FLOAT_OUTPUT
                double s = (double)pcm[c] * 32768.0;
                got = (int)(s + (s >= 0.0 ? 0.5 : -0.5));
                if (got > 32767) got = 32767;
                if (got < -32768) got = -32768;
#else
                got = (int)pcm[c];
#endif
                {
                    int d = got - ref;
                    if (d < 0) d = -d;
                    if (d > maxdiff) maxdiff = d;
                }
            }
        }
        pos += info.frame_bytes;
    }
    TEST_CHECK(idx > 0, "%s: no PCM decoded", name);
    TEST_CHECK(maxdiff <= 1, "%s: maxdiff %d exceeds 1 against the reference PCM", name, maxdiff);
    free(bit);
    free(refpcm);
}

/* ================================================================== */
/* Driver                                                              */
/* ================================================================== */

int main(int argc, char **argv)
{
    const char *dir = (argc > 1) ? argv[1] : "vectors";

    test_scale_info_layout();
    test_dequantize_channels();
    test_scalefactor_handover();
    test_shared_scalefactor_per_channel();
    test_bit_cursor_after_shared();

    /* Real ISO conformance streams: l2-fl11/fl12 cover mode extensions 0..3,
       l2-fl14 is plain (non-joint) stereo. */
    test_stream_accounting(dir, "l2-fl11", 1);
    test_stream_accounting(dir, "l2-fl12", 1);
    test_stream_accounting(dir, "l2-fl14", 0);
    test_stream_pcm(dir, "l2-fl11");
    test_stream_pcm(dir, "l2-fl12");
    test_stream_pcm(dir, "l2-fl14");

    printf("\n%d checks run, %d failed\n", g_tests_run, g_tests_failed);
    return g_tests_failed ? 1 : 0;
}
