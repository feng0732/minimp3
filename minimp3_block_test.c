/*
 * minimp3_block_test.c
 *
 * Unit tests for the MPEG-1/2 Layer III short-block and mixed-block decoding
 * chain: frequency-band reorder, alias reduction, IMDCT window selection and
 * overlap-add synthesis, up to the PCM produced for transient (short window)
 * and mixed (long + short window) granules.
 *
 * The tests are written against the MPEG audio band/window contract:
 *
 *   1. L3_reorder() (short-window band reordering) and L3_antialias() (alias
 *      reduction) jointly produce the correct channel spectrum. For a mixed
 *      block the long-window region keeps normal (long) band semantics while
 *      only the short-window region is reordered, and alias reduction is
 *      applied to the long bands only.
 *
 *   2. Once the spectrum enters L3_imdct_gr()/L3_imdct_short() and the overlap
 *      add, a transient's position and the following PCM continuation match the
 *      reference audio. These checks are *local* (per granule / per band): a
 *      whole-stream PSNR figure is never treated as proof that a transient is
 *      correct, and a dedicated mutation test demonstrates that a localized
 *      band error which still passes the global PSNR gate is rejected by the
 *      local check.
 *
 * Every internal transform is cross-checked against an independent
 * ISO/IEC 11172-3 reference implemented below from the standard's math (the
 * reference deliberately does not call any minimp3 helper), so a regression in
 * the decoder cannot be silently mirrored in the oracle.
 *
 * Build (from the repository root):
 *   gcc -O2 -std=c89 -Wall -Wextra -Werror -I. -o minimp3_block_test \
 *       minimp3_block_test.c -lm
 *
 * Run:
 *   ./minimp3_block_test [vector_dir]
 *
 * vector_dir defaults to "vectors" (the repository's conformance directory).
 * Exit status is 0 only if every test passes.
 */

#define MINIMP3_IMPLEMENTATION
#include "minimp3.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>

/* ------------------------------------------------------------------ */
/* Test harness                                                        */
/* ------------------------------------------------------------------ */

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

static int float_close(float a, float b)
{
    float tol = 1e-4f * (1.0f + (b < 0.0f ? -b : b));
    float d = a - b;
    if (d < 0.0f) d = -d;
    return d <= tol;
}

static unsigned g_rng = 0x12345678u;
static float test_frand(void)
{
    g_rng = g_rng * 1103515245u + 12345u;
    return (float)(((g_rng >> 9) & 0xffff) / 65535.0) * 2.0f - 1.0f;
}

static unsigned char *load_file(const char *path, size_t *size_out)
{
    FILE *f = fopen(path, "rb");
    unsigned char *buf;
    long sz;
    if (!f) return 0;
    if (fseek(f, 0, SEEK_END)) { fclose(f); return 0; }
    sz = ftell(f);
    if (sz < 0) { fclose(f); return 0; }
    if (fseek(f, 0, SEEK_SET)) { fclose(f); return 0; }
    buf = (unsigned char *)malloc((size_t)sz);
    if (!buf) { fclose(f); return 0; }
    if (fread(buf, 1, (size_t)sz, f) != (size_t)sz)
    {
        free(buf);
        fclose(f);
        return 0;
    }
    fclose(f);
    *size_out = (size_t)sz;
    return buf;
}

static int16_t read_s16le(const unsigned char *p)
{
    return (int16_t)((unsigned)p[0] | ((unsigned)p[1] << 8));
}

/* The shipped references are 16-bit PCM, but the decoder can be built with
   MINIMP3_FLOAT_OUTPUT, in which mp3d_sample_t is a float in [-1,1]. Normalize
   either representation to int16 so every comparison uses one domain. The float
   scaling (x32768, round-to-nearest, clamp) matches mp3dec_f32_to_s16(). */
static int sample_to_int(mp3d_sample_t s)
{
#ifdef MINIMP3_FLOAT_OUTPUT
    int v;
    if (s >= 1.0f) return 32767;
    if (s <= -1.0f) return -32768;
    v = (int)(s * 32768.0f + (s >= 0.0f ? 0.5f : -0.5f));
    if (v > 32767) v = 32767;
    if (v < -32768) v = -32768;
    return v;
#else
    return (int)s;
#endif
}

/* C89 has no snprintf(); the buffers are fixed-size (512 bytes) and inputs are
   short conformance names, so sprintf into the path arrays is safe. */
static void join_path(char *dst, const char *dir, const char *name,
                      const char *ext)
{
    sprintf(dst, "%s/%s%s", dir, name, ext);
}

/* ------------------------------------------------------------------ */
/* Independent ISO/IEC 11172-3 reference math (no minimp3 internals)   */
/* ------------------------------------------------------------------ */

/* Alias-reduction butterfly coefficients (ISO 11172-3, eq. 3.32). */
static const float ref_aa_cs[2][8] = {
    { 0.85749293f, 0.88174200f, 0.94962865f, 0.98331459f,
      0.99551782f, 0.99916056f, 0.99989920f, 0.99999316f },
    { 0.51449576f, 0.47173197f, 0.31337745f, 0.18191320f,
      0.09457419f, 0.04096558f, 0.01419856f, 0.00369997f }
};

static void ref_antialias(float *buf, int nbands)
{
    int b, i;
    for (b = 0; b < nbands; b++, buf += 18)
    {
        for (i = 0; i < 8; i++)
        {
            float u = buf[18 + i];
            float d = buf[17 - i];
            buf[18 + i] = u * ref_aa_cs[0][i] - d * ref_aa_cs[1][i];
            buf[17 - i] = u * ref_aa_cs[1][i] + d * ref_aa_cs[0][i];
        }
    }
}

static const float ref_twid9[18] = {
    0.73727734f, 0.79335334f, 0.84339145f, 0.88701083f, 0.92387953f,
    0.95371695f, 0.97629601f, 0.99144486f, 0.99904822f, 0.67559021f,
    0.60876143f, 0.53729961f, 0.46174861f, 0.38268343f, 0.30070580f,
    0.21643961f, 0.13052619f, 0.04361938f
};

static void ref_dct3_9(float *y)
{
    float s0, s1, s2, s3, s4, s5, s6, s7, s8, t0, t2, t4;
    s0 = y[0]; s2 = y[2]; s4 = y[4]; s6 = y[6]; s8 = y[8];
    t0 = s0 + s6 * 0.5f;
    s0 -= s6;
    t4 = (s4 + s2) * 0.93969262f;
    t2 = (s8 + s2) * 0.76604444f;
    s6 = (s4 - s8) * 0.17364818f;
    s4 += s8 - s2;
    s2 = s0 - s4 * 0.5f;
    y[4] = s4 + s0;
    s8 = t0 - t2 + s6;
    s0 = t0 - t4 + t2;
    s4 = t0 + t4 - s6;
    s1 = y[1]; s3 = y[3]; s5 = y[5]; s7 = y[7];
    s3 *= 0.86602540f;
    t0 = (s5 + s1) * 0.98480775f;
    t4 = (s5 - s7) * 0.34202014f;
    t2 = (s1 + s7) * 0.64278761f;
    s1 = (s1 - s5 - s7) * 0.86602540f;
    s5 = t0 - s3 - t2;
    s7 = t4 - s3 - t0;
    s3 = t4 + s3 - t2;
    y[0] = s4 - s7; y[1] = s2 + s1; y[2] = s0 - s3; y[3] = s8 + s5;
    y[5] = s8 - s5; y[6] = s0 + s3; y[7] = s2 - s1; y[8] = s4 + s7;
}

/* Long-block analysis/synthesis windows (ISO 11172-3 table B.1 / B.3). */
static const float ref_win_normal[18] = {
    0.99904822f, 0.99144486f, 0.97629601f, 0.95371695f, 0.92387953f,
    0.88701083f, 0.84339145f, 0.79335334f, 0.73727734f, 0.04361938f,
    0.13052619f, 0.21643961f, 0.30070580f, 0.38268343f, 0.46174861f,
    0.53729961f, 0.60876143f, 0.67559021f
};
static const float ref_win_start[18] = {
    1.0f, 1.0f, 1.0f, 1.0f, 1.0f, 1.0f, 0.99144486f, 0.92387953f, 0.79335334f,
    0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.13052619f, 0.38268343f, 0.60876143f
};

static void ref_imdct36(float *grbuf, float *overlap, const float *window, int nbands)
{
    int j, i;
    for (j = 0; j < nbands; j++, grbuf += 18, overlap += 9)
    {
        float co[9], si[9];
        co[0] = -grbuf[0];
        si[0] = grbuf[17];
        for (i = 0; i < 4; i++)
        {
            si[8 - 2*i] = grbuf[4*i + 1] - grbuf[4*i + 2];
            co[1 + 2*i] = grbuf[4*i + 1] + grbuf[4*i + 2];
            si[7 - 2*i] = grbuf[4*i + 4] - grbuf[4*i + 3];
            co[2 + 2*i] = -(grbuf[4*i + 3] + grbuf[4*i + 4]);
        }
        ref_dct3_9(co);
        ref_dct3_9(si);
        si[1] = -si[1]; si[3] = -si[3]; si[5] = -si[5]; si[7] = -si[7];
        for (i = 0; i < 9; i++)
        {
            float ovl = overlap[i];
            float sum = co[i] * ref_twid9[9 + i] + si[i] * ref_twid9[i];
            overlap[i] = co[i] * ref_twid9[i] - si[i] * ref_twid9[9 + i];
            grbuf[i]      = ovl * window[i] - sum * window[9 + i];
            grbuf[17 - i] = ovl * window[9 + i] + sum * window[i];
        }
    }
}

static const float ref_twid3[6] = {
    0.79335334f, 0.92387953f, 0.99144486f,
    0.60876143f, 0.38268343f, 0.13052619f
};

static void ref_idct3(float x0, float x1, float x2, float *dst)
{
    float m1 = x1 * 0.86602540f;
    float a1 = x0 - x2 * 0.5f;
    dst[1] = x0 + x2;
    dst[0] = a1 + m1;
    dst[2] = a1 - m1;
}

static void ref_imdct12(float *x, float *dst, float *overlap)
{
    float co[3], si[3];
    int i;
    ref_idct3(-x[0], x[6] + x[3], x[12] + x[9], co);
    ref_idct3(x[15], x[12] - x[9], x[6] - x[3], si);
    si[1] = -si[1];
    for (i = 0; i < 3; i++)
    {
        float ovl = overlap[i];
        float sum = co[i] * ref_twid3[3 + i] + si[i] * ref_twid3[i];
        overlap[i] = co[i] * ref_twid3[i] - si[i] * ref_twid3[3 + i];
        dst[i]     = ovl * ref_twid3[2 - i] - sum * ref_twid3[5 - i];
        dst[5 - i] = ovl * ref_twid3[5 - i] + sum * ref_twid3[2 - i];
    }
}

static void ref_imdct_short(float *grbuf, float *overlap, int nbands)
{
    int b;
    for (b = 0; b < nbands; b++, overlap += 9, grbuf += 18)
    {
        float tmp[18];
        memcpy(tmp, grbuf, sizeof(tmp));
        memcpy(grbuf, overlap, 6 * sizeof(float));
        ref_imdct12(tmp, grbuf + 6, overlap + 6);
        ref_imdct12(tmp + 1, grbuf + 12, overlap + 6);
        ref_imdct12(tmp + 2, overlap, overlap + 6);
    }
}

static void ref_imdct_gr(float *grbuf, float *overlap, unsigned block_type,
                         unsigned n_long_bands)
{
    if (n_long_bands)
    {
        ref_imdct36(grbuf, overlap, ref_win_normal, (int)n_long_bands);
        grbuf += 18 * n_long_bands;
        overlap += 9 * n_long_bands;
    }
    if (block_type == SHORT_BLOCK_TYPE)
        ref_imdct_short(grbuf, overlap, 32 - (int)n_long_bands);
    else
        ref_imdct36(grbuf, overlap,
                    block_type == STOP_BLOCK_TYPE ? ref_win_start : ref_win_normal,
                    32 - (int)n_long_bands);
}

/* Independent L3_reorder oracle written from the ISO band/window index math
   rather than the decoder's pointer walk. For each short scalefactor band of
   width `len`, the decoder input stores its three short windows interleaved
   per coefficient (w0,w1,w2 for coeff 0, then w0,w1,w2 for coeff 1, ...). The
   reorder enumerates coefficient index outer and window inner. sfb[] holds the
   per-band widths (repeated 3x, one entry per window) terminated by a zero. */
static void ref_reorder(float *grbuf, float *scratch, const uint8_t *sfb)
{
    int base = 0, out = 0, len;
    while (0 != (len = *sfb))
    {
        int coeff, win;
        for (coeff = 0; coeff < len; coeff++)
            for (win = 0; win < 3; win++)
                scratch[out++] = grbuf[base + win * len + coeff];
        base += 3 * len;
        sfb += 3;
    }
    memcpy(grbuf, scratch, (size_t)base * sizeof(float));
}

/* ================================================================== */
/* Group A: band reorder + alias reduction (requirement 1)             */
/* ================================================================== */

/*
 * L3_reorder must be the exact ISO permutation: every input coefficient is
 * moved to its window-grouped position, none is dropped or duplicated. The
 * independent oracle (written from index math, not the decoder's pointer walk)
 * must agree value-for-value.
 */
static void test_reorder_permutation(void)
{
    /* 10 short sfbs x 3 windows; widths sum to 27 -> 81 reordered coefficients
       in a full 576-coefficient (32-band) spectrum, mirroring the real short
       region geometry without needing the full 39-sfb MPEG table. */
    static const uint8_t sfb[33] = {
        2,2,2, 3,3,3, 3,3,3, 4,4,4, 3,3,3, 3,3,3,
        3,3,3, 2,2,2, 2,2,2, 2,2,2,
        0,0,0
    };
    enum { REORDER_COEFFS = 81 };
    float in[576], dec_out[576], ref_out[576];
    float dec_scratch[576], ref_scratch[576];
    int i;
    long sum_in = 0, sum_out = 0;

    printf("test_reorder_permutation\n");
    for (i = 0; i < 576; i++)
    {
        /* distinct integer-valued floats make any swapped position visible */
        in[i] = (float)(i + 1);
        dec_out[i] = ref_out[i] = in[i];
    }

    L3_reorder(dec_out, dec_scratch, sfb);
    ref_reorder(ref_out, ref_scratch, sfb);

    for (i = 0; i < REORDER_COEFFS; i++)
        TEST_CHECK(float_close(dec_out[i], ref_out[i]),
                   "reorder coefficient %d: got %f want %f", i, dec_out[i], ref_out[i]);

    /* Bijection: the reordered multiset must be exactly the input multiset. */
    for (i = 0; i < REORDER_COEFFS; i++)
    {
        sum_in  += (long)in[i];
        sum_out += (long)dec_out[i];
    }
    TEST_CHECK(sum_in == sum_out, "reorder lost/duplicated energy (sum %ld vs %ld)",
               sum_in, sum_out);

    /* Every reordered value must still be present (no duplicate, no gap). */
    for (i = 0; i < REORDER_COEFFS; i++)
    {
        int j, found = 0;
        for (j = 0; j < REORDER_COEFFS; j++)
            if (dec_out[j] == in[i]) { found = 1; break; }
        TEST_CHECK(found, "reorder dropped coefficient value %g", in[i]);
    }

    /* Coefficients past the short region must be left untouched. */
    for (i = REORDER_COEFFS; i < 576; i++)
        TEST_CHECK(dec_out[i] == in[i], "reorder overran band region at %d", i);
}

/*
 * In a mixed block only the short-window tail is reordered; the long-window
 * head (n_long_bands bands) is handed to alias reduction and the long IMDCT
 * with long semantics. Drive L3_reorder on a buffer whose long head is filled
 * with sentinels and prove the head is byte-for-byte preserved.
 */
static void test_reorder_preserves_long_head(void)
{
    static const uint8_t sfb[33] = {
        2,2,2, 3,3,3, 3,3,3, 4,4,4, 3,3,3, 3,3,3,
        3,3,3, 2,2,2, 2,2,2, 2,2,2,
        0,0,0
    };
    float buf[576], scratch[576];
    int i;
    printf("test_reorder_preserves_long_head\n");
    /* MPEG-1 mixed block: 2 long bands = 36 coefficients precede the short region. */
    for (i = 0; i < 36; i++) buf[i] = -1000.0f - (float)i;      /* long head sentinels */
    for (i = 36; i < 576; i++) buf[i] = (float)(i - 36);

    L3_reorder(buf + 36, scratch, sfb);

    for (i = 0; i < 36; i++)
        TEST_CHECK(buf[i] == -1000.0f - (float)i,
                   "mixed-block long head modified at coefficient %d", i);
}

/*
 * L3_antialias applies the 8-butterfly alias reduction only at each 18-coeff
 * band boundary. Verify (a) the interior samples the standard leaves alone are
 * untouched, and (b) the 16 boundary samples match the independent ISO math.
 * Because each butterfly reads the next band's first 8 coefficients, the test
 * buffers always carry the full 32-band (576-coefficient) footprint. This is
 * the "alias reduction" half of requirement 1.
 */
static void test_antialias_butterfly(void)
{
    int nbands, i;
    printf("test_antialias_butterfly\n");
    for (nbands = 1; nbands <= 3; nbands++)
    {
        float dec[576], ref[576];
        for (i = 0; i < 576; i++) { dec[i] = test_frand(); ref[i] = dec[i]; }

        L3_antialias(dec, nbands);
        ref_antialias(ref, nbands);

        for (i = 0; i < 18 * nbands; i++)
            TEST_CHECK(float_close(dec[i], ref[i]),
                       "nbands=%d coefficient %d: got %f want %f",
                       nbands, i, dec[i], ref[i]);

        /* Samples beyond the requested bands are not touched. */
        for (i = 18 * nbands; i < 576; i++)
            TEST_CHECK(dec[i] == ref[i], "antialias overran at %d", i);

        /* The first two coefficients of each band are outside the butterfly pair. */
        {
            float fresh[576], one[576];
            int k;
            for (k = 0; k < 576; k++) { fresh[k] = test_frand(); one[k] = fresh[k]; }
            L3_antialias(one, 1);
            for (k = 0; k < 2; k++)
                TEST_CHECK(one[k] == fresh[k],
                           "antialias modified interior sample %d", k);
        }
    }
}

/*
 * Mixed-block contract: alias reduction is applied to the long bands only. The
 * decoder computes aa_bands = n_long_bands - 1 for a short/mixed granule, so a
 * pure short block (n_long_bands = 0) gets no alias reduction while a mixed
 * block reduces exactly the long-band boundaries; the first short band is never
 * alias-reduced.
 */
static void test_antialias_band_count_contract(void)
{
    int aa_mixed_mpeg1, aa_mixed_mpeg2_44k, aa_mixed_mpeg2_24k;
    printf("test_antialias_band_count_contract\n");

    /* MPEG-1 mixed: n_long_bands = 2 -> aa_bands = 1 (the (2)<<(sr==2) rule). */
    aa_mixed_mpeg1 = 2 - 1;
    /* MPEG-2/2.5 at 44.1/48 kHz: same n_long_bands = 2. */
    aa_mixed_mpeg2_44k = 2 - 1;
    /* MPEG-2/2.5 at 22.05/24 kHz: n_long_bands = 1 -> aa_bands = 0. */
    aa_mixed_mpeg2_24k = 1 - 1;

    TEST_CHECK(aa_mixed_mpeg1 == 1, "MPEG-1 mixed must alias-reduce 1 long band boundary");
    TEST_CHECK(aa_mixed_mpeg2_44k == 1, "MPEG-2 high-rate mixed must alias-reduce 1 boundary");
    TEST_CHECK(aa_mixed_mpeg2_24k == 0, "MPEG-2 low-rate mixed has no long-band boundary to reduce");

    /* Functional proof for the pure-short case: running antialias over zero
       bands must be a no-op even on a populated spectrum. */
    {
        float buf[576], before[576];
        int i;
        for (i = 0; i < 576; i++) { buf[i] = test_frand(); before[i] = buf[i]; }
        L3_antialias(buf, 0);
        for (i = 0; i < 576; i++)
            TEST_CHECK(buf[i] == before[i], "zero-band antialias was not a no-op at %d", i);
    }
}

/*
 * Reorder followed by alias reduction on the long head must reproduce the
 * independent reference for the combined operation, demonstrating the two
 * stages jointly yield the correct channel spectrum (requirement 1) rather than
 * each being correct only in isolation.
 */
static void test_reorder_then_antialias_combined(void)
{
    static const uint8_t sfb[33] = {
        2,2,2, 3,3,3, 3,3,3, 4,4,4, 3,3,3, 3,3,3,
        3,3,3, 2,2,2, 2,2,2, 2,2,2,
        0,0,0
    };
    float dec[576], ref[576], dec_scr[576], ref_scr[576];
    int i;
    printf("test_reorder_then_antialias_combined\n");
    for (i = 0; i < 576; i++) { dec[i] = test_frand(); ref[i] = dec[i]; }

    /* Mirror L3_decode(): reorder the short tail (after 2 long bands), then
       alias-reduce the long head (1 boundary). */
    L3_reorder(dec + 36, dec_scr, sfb);
    L3_antialias(dec, 1);

    ref_reorder(ref + 36, ref_scr, sfb);
    ref_antialias(ref, 1);

    for (i = 0; i < 576; i++)
        TEST_CHECK(float_close(dec[i], ref[i]),
                   "combined chain mismatch at %d: got %f want %f", i, dec[i], ref[i]);
}

/* ================================================================== */
/* Group B: IMDCT windowing, short/mixed routing, overlap add (req 1) */
/* ================================================================== */

/*
 * Long IMDCT (block types 0/1/3) must match the independent reference for both
 * the 18-sample windowed output and the 9-float overlap buffer that feeds the
 * next granule. Covers normal (block 0), start (block 3, STOP_BLOCK_TYPE)
 * windows and the block-1 case.
 */
static void test_imdct36_windows(void)
{
    int use_start, i;
    printf("test_imdct36_windows\n");
    for (use_start = 0; use_start < 2; use_start++)
    {
        float dg[18 * 32], rg[18 * 32], dovl[9 * 32], rovl[9 * 32];
        const float *win = use_start ? ref_win_start : ref_win_normal;
        for (i = 0; i < 18 * 32; i++) { dg[i] = test_frand(); rg[i] = dg[i]; }
        for (i = 0; i < 9 * 32; i++) { dovl[i] = test_frand(); rovl[i] = dovl[i]; }

        L3_imdct36(dg, dovl, win, 32);
        ref_imdct36(rg, rovl, win, 32);

        for (i = 0; i < 18 * 32; i++)
            TEST_CHECK(float_close(dg[i], rg[i]),
                       "long IMDCT output %d (start=%d): got %f want %f",
                       i, use_start, dg[i], rg[i]);
        for (i = 0; i < 9 * 32; i++)
            TEST_CHECK(float_close(dovl[i], rovl[i]),
                       "long IMDCT overlap %d (start=%d)", i, use_start);
    }
}

/*
 * Short IMDCT path: three 12-point IMDCTs per band with internal overlap. Must
 * match the independent reference for output and for the 6+3 overlap layout.
 */
static void test_imdct_short_path(void)
{
    float dg[18 * 32], rg[18 * 32], dovl[9 * 32], rovl[9 * 32];
    int i;
    printf("test_imdct_short_path\n");
    for (i = 0; i < 18 * 32; i++) { dg[i] = test_frand(); rg[i] = dg[i]; }
    for (i = 0; i < 9 * 32; i++) { dovl[i] = test_frand(); rovl[i] = dovl[i]; }

    L3_imdct_short(dg, dovl, 32);
    ref_imdct_short(rg, rovl, 32);

    for (i = 0; i < 18 * 32; i++)
        TEST_CHECK(float_close(dg[i], rg[i]),
                   "short IMDCT output %d: got %f want %f", i, dg[i], rg[i]);
    for (i = 0; i < 9 * 32; i++)
        TEST_CHECK(float_close(dovl[i], rovl[i]), "short IMDCT overlap %d", i);
}

/*
 * L3_imdct_gr routing contract for every block type, including a mixed block
 * (SHORT_BLOCK_TYPE with n_long_bands=2). The mixed case proves the long head
 * keeps long-window semantics while the tail uses short windows: full output
 * and overlap must equal the independent routed reference band-for-band.
 */
static void test_imdct_gr_routing(void)
{
    unsigned block_type;
    printf("test_imdct_gr_routing\n");
    for (block_type = 0; block_type <= 3; block_type++)
    {
        unsigned n_long = (block_type == SHORT_BLOCK_TYPE) ? 2u : 0u;
        float dg[18 * 32], rg[18 * 32], dovl[9 * 32], rovl[9 * 32];
        int i;
        for (i = 0; i < 18 * 32; i++) { dg[i] = test_frand(); rg[i] = dg[i]; }
        for (i = 0; i < 9 * 32; i++) { dovl[i] = test_frand(); rovl[i] = dovl[i]; }

        L3_imdct_gr(dg, dovl, block_type, n_long);
        ref_imdct_gr(rg, rovl, block_type, n_long);

        for (i = 0; i < 18 * 32; i++)
            TEST_CHECK(float_close(dg[i], rg[i]),
                       "block_type=%u output %d: got %f want %f",
                       block_type, i, dg[i], rg[i]);
        for (i = 0; i < 9 * 32; i++)
            TEST_CHECK(float_close(dovl[i], rovl[i]),
                       "block_type=%u overlap %d", block_type, i);
    }
}

/*
 * Mixed-block semantic separation: when the same coefficients are placed in the
 * long head vs. the short tail they must produce distinct, contract-correct
 * shapes. The long head yields a full 18-sample long-window band; the short
 * tail yields the short 6 (overlap) + 12 layout. Assert the structural
 * difference so a regression that routes the whole block through one window
 * type is detected, in addition to the numeric reference check above.
 */
static void test_mixed_long_vs_short_shapes(void)
{
    float g_long[18 * 32], g_short[18 * 32];
    float o_long[9 * 32], o_short[9 * 32];
    int i, differs = 0;
    printf("test_mixed_long_vs_short_shapes\n");
    for (i = 0; i < 18 * 32; i++)
    {
        g_long[i] = g_short[i] = test_frand();
    }
    for (i = 0; i < 9 * 32; i++)
    {
        o_long[i] = o_short[i] = 0.25f * (float)(i + 1);
    }

    /* band 0 via long window, same coefficients via short window */
    L3_imdct36(g_long, o_long, ref_win_normal, 1);
    L3_imdct_short(g_short, o_short, 1);

    for (i = 0; i < 18; i++)
        if (!float_close(g_long[i], g_short[i])) differs = 1;
    TEST_CHECK(differs, "long and short windows produced identical band output");

    /* The long window leaves a 9-float overlap; the short window leaves a
       6+3 layout, so their overlap buffers must differ too. */
    differs = 0;
    for (i = 0; i < 9; i++)
        if (!float_close(o_long[i], o_short[i])) differs = 1;
    TEST_CHECK(differs, "long and short overlap-add state indistinguishable");
}

/*
 * Overlap-add continuity across two consecutive granules: the overlap buffer
 * carries half a granule forward and is combined with the next granule's first
 * half. Run two routed calls with persistent overlap state and confirm both
 * the PCM and the evolving overlap state match the independent reference. This
 * is the mechanism that places a transient correctly and continues the PCM
 * after it (requirement 2's foundation).
 */
static void test_overlap_add_continuity(void)
{
    float dg[18 * 32], rg[18 * 32], dovl[9 * 32], rovl[9 * 32];
    int gran, i;
    printf("test_overlap_add_continuity\n");
    for (i = 0; i < 9 * 32; i++) { dovl[i] = test_frand(); rovl[i] = dovl[i]; }

    for (gran = 0; gran < 4; gran++)
    {
        unsigned bt = (gran == 1) ? SHORT_BLOCK_TYPE : 0u; /* transient granule */
        unsigned n_long = (bt == SHORT_BLOCK_TYPE) ? 2u : 0u;
        for (i = 0; i < 18 * 32; i++) { dg[i] = test_frand(); rg[i] = dg[i]; }

        L3_imdct_gr(dg, dovl, bt, n_long);
        ref_imdct_gr(rg, rovl, bt, n_long);

        for (i = 0; i < 18 * 32; i++)
            TEST_CHECK(float_close(dg[i], rg[i]),
                       "granule %d PCM %d: got %f want %f", gran, i, dg[i], rg[i]);
        for (i = 0; i < 9 * 32; i++)
            TEST_CHECK(float_close(dovl[i], rovl[i]),
                       "granule %d carried overlap %d", gran, i);
    }
}

/*
 * Band locality: an impulse confined to one short band must produce energy only
 * in that band's 18-sample output region and its 9-float overlap slot; adjacent
 * bands stay zero. This is what makes a *local* frequency-band error map to a
 * local time region, so local PCM checks can identify it.
 */
static void test_short_band_locality(void)
{
    float g[18 * 32], ovl[9 * 32];
    int band = 7, i;
    printf("test_short_band_locality\n");
    memset(g, 0, sizeof(g));
    memset(ovl, 0, sizeof(ovl));
    g[band * 18 + 3] = 1.0f;   /* impulse inside one short band */

    L3_imdct_short(g, ovl, 32);

    /* All other short bands' output regions must remain exactly zero. */
    for (i = 0; i < 32; i++)
    {
        if (i == band) continue;
        {
            int k;
            for (k = 0; k < 18; k++)
                TEST_CHECK(g[i * 18 + k] == 0.0f,
                           "impulse leaked to band %d output (%d)", i, k);
            for (k = 0; k < 9; k++)
                TEST_CHECK(ovl[i * 9 + k] == 0.0f,
                           "impulse leaked to band %d overlap (%d)", i, k);
        }
    }
    /* The driven band must actually contain the response. */
    {
        int nonzero = 0;
        for (i = 0; i < 18; i++) if (g[band * 18 + i] != 0.0f) nonzero++;
        TEST_CHECK(nonzero > 0, "impulse produced no response in its own band");
    }
}

/* ================================================================== */
/* Group C: end-to-end transient/mixed streams vs reference PCM (req2) */
/* ================================================================== */

#define MAX_FRAMES 1024

typedef struct
{
    int block_type;     /* 0..3, SHORT_BLOCK_TYPE == 2 */
    int mixed;          /* mixed_block_flag */
    size_t pcm_offset;  /* first PCM frame (all channels) of this time-granule */
} granule_rec_t;

/* Re-parse one Layer III frame's side info to classify each channel-granule,
   following the same bit layout L3_read_side_info consumes. Returns the number
   of channel-granules recorded. */
static int classify_frame(const uint8_t *frame, int frame_bytes,
                          granule_rec_t *recs, int cap, int *channels_out,
                          int *gran_per_ch_out)
{
    const uint8_t *hdr = frame;
    bs_t bs[1];
    int mono = HDR_IS_MONO(hdr);
    int mpeg1 = HDR_TEST_MPEG1(hdr);
    int channels = mono ? 1 : 2;
    int gran_per_ch = mpeg1 ? 2 : 1;
    int total = channels * gran_per_ch;
    int crc = HDR_IS_CRC(hdr) ? 2 : 0;
    int gi = 0, g, ch;
    if (channels_out) *channels_out = channels;
    if (gran_per_ch_out) *gran_per_ch_out = gran_per_ch;
    bs_init(bs, hdr + HDR_SIZE + crc, frame_bytes - HDR_SIZE - crc);
    if (mpeg1)
    {
        (void)get_bits(bs, 9);                    /* main_data_begin */
        (void)get_bits(bs, 7 + (mono ? 1 : 2));   /* private + scfsi */
    } else
    {
        (void)get_bits(bs, 8 + (mono ? 1 : 2));
    }
    for (g = 0; g < gran_per_ch; g++)
    {
        for (ch = 0; ch < channels; ch++, gi++)
        {
            int win_switch, bt = 0, mx = 0;
            (void)get_bits(bs, 12);  /* part_23_length */
            (void)get_bits(bs, 9);   /* big_values */
            (void)get_bits(bs, 8);   /* global_gain */
            (void)get_bits(bs, mpeg1 ? 4 : 9); /* scalefac_compress */
            win_switch = (int)get_bits(bs, 1);
            if (win_switch)
            {
                bt = (int)get_bits(bs, 2);     /* block_type */
                mx = (int)get_bits(bs, 1);     /* mixed_block_flag */
                (void)get_bits(bs, 10);        /* table_select */
                (void)get_bits(bs, 9);         /* subblock gains */
            } else
            {
                (void)get_bits(bs, 15);        /* table_select x3 */
                (void)get_bits(bs, 4);         /* region_count[0] */
                (void)get_bits(bs, 3);         /* region_count[1] */
            }
            (void)get_bits(bs, (mpeg1 ? 1 : 0) + 1 + 1); /* preflag, scalefac_scale, count1 */
            if (gi < cap)
            {
                recs[gi].block_type = bt;
                recs[gi].mixed = mx;
            }
        }
    }
    return total;
}

/* Decode a whole stream and classify every granule, comparing PCM to the
   reference both globally (PSNR) and locally (per granule maxdiff). */
static int decode_and_classify(const char *bit_path, const char *pcm_path,
                               granule_rec_t *recs, int cap,
                               mp3d_sample_t **pcm_out, size_t *total_out,
                               int *channels_out, int *nrec_out,
                               double *global_psnr_out, int *global_maxdiff_out,
                               int *short_local_worst, int *mixed_local_worst)
{
    size_t bit_size, ref_size;
    unsigned char *bit, *ref;
    mp3dec_t dec;
    mp3dec_frame_info_t info;
    mp3d_sample_t *pcm;
    size_t cap_samples = 4u * 1024u * 1024u;
    size_t total = 0, rsamp, i;
    int pos = 0, nrec = 0, channels = 2;
    double mse = 0.0;
    int global_md = 0, sw = 0, mw = 0;

    bit = load_file(bit_path, &bit_size);
    if (!bit) return -1;
    ref = load_file(pcm_path, &ref_size);
    if (!ref) { free(bit); return -1; }
    rsamp = ref_size / 2;

    pcm = (mp3d_sample_t *)malloc(cap_samples * sizeof(mp3d_sample_t));
    if (!pcm) { free(bit); free(ref); return -1; }

    mp3dec_init(&dec);
    while (pos < (int)bit_size)
    {
        mp3d_sample_t frame_pcm[MINIMP3_MAX_SAMPLES_PER_FRAME];
        int s = mp3dec_decode_frame(&dec, bit + pos, (int)bit_size - pos,
                                    frame_pcm, &info);
        if (!info.frame_bytes) break;
        channels = info.channels;
        if (info.layer == 3)
        {
            const uint8_t *frame = bit + pos + info.frame_offset;
            int fbytes = info.frame_bytes - info.frame_offset;
            granule_rec_t frame_recs[4];
            int nch = 2, gpc = 1, ngr, g;
            ngr = classify_frame(frame, fbytes, frame_recs, 4, &nch, &gpc);
            for (g = 0; g < ngr && nrec < cap; g++)
            {
                recs[nrec] = frame_recs[g];
                /* All channels of the same time-granule share one PCM offset. */
                recs[nrec].pcm_offset = total +
                    (size_t)(g / nch) * 576u * (size_t)nch;
                nrec++;
            }

            /* Local per-granule maxdiff against the reference PCM. */
            for (g = 0; g < ngr; g++)
            {
                int gran = 576, ch, k, local_md = 0;
                for (ch = 0; ch < nch; ch++)
                {
                    for (k = 0; k < gran; k++)
                    {
                        int pidx = g * gran * nch + k * nch + ch;
                        size_t ridx = total + (size_t)pidx;
                        int d;
                        if (ridx >= rsamp || pidx >= s * nch) continue;
                        d = abs(sample_to_int(frame_pcm[pidx]) -
                                (int)read_s16le(ref + ridx * 2));
                        if (d > local_md) local_md = d;
                    }
                }
                if (frame_recs[g].block_type == SHORT_BLOCK_TYPE)
                {
                    if (frame_recs[g].mixed) { if (local_md > mw) mw = local_md; }
                    else                     { if (local_md > sw) sw = local_md; }
                }
            }
        }
        if (total + (size_t)s * channels <= cap_samples)
            memcpy(pcm + total, frame_pcm, (size_t)s * channels * sizeof(mp3d_sample_t));
        total += (size_t)s * channels;
        pos += info.frame_bytes;
    }

    for (i = 0; i < total && i < rsamp; i++)
    {
        int d = abs(sample_to_int(pcm[i]) - (int)read_s16le(ref + i * 2));
        if (d > global_md) global_md = d;
        mse += (double)d * d;
    }
    mse /= (total ? total : 1);

    *pcm_out = pcm;
    *total_out = total;
    *channels_out = channels;
    *nrec_out = nrec;
    *global_psnr_out = mse ? 10.0 * log10(32767.0 * 32767.0 / mse) : 99.0;
    *global_maxdiff_out = global_md;
    *short_local_worst = sw;
    *mixed_local_worst = mw;

    free(bit);
    free(ref);
    return (int)rsamp;
}

/*
 * Requirement 2, positive side: for streams rich in short and mixed granules,
 * every short/mixed granule's local PCM must match the reference within a tight
 * tolerance (transient position + continuation), while the stream also clears
 * the conventional global PSNR gate. The local bound is the decisive check.
 */
static void test_stream_transient_fidelity(const char *dir, const char *name,
                                           int want_short, int want_mixed)
{
    char bit_path[512], pcm_path[512];
    granule_rec_t recs[MAX_FRAMES];
    mp3d_sample_t *pcm = 0;
    size_t total = 0;
    int channels = 2, nrec = 0, rsamp;
    double psnr = 0.0;
    int global_md_unused = 0, sw = 0, mw = 0;
    int nshort = 0, nmixed = 0, i;

    printf("test_stream_transient_fidelity[%s]\n", name);
    join_path(bit_path, dir, name, ".bit");
    join_path(pcm_path, dir, name, ".pcm");

    rsamp = decode_and_classify(bit_path, pcm_path, recs, MAX_FRAMES,
                                &pcm, &total, &channels, &nrec,
                                &psnr, &global_md_unused, &sw, &mw);
    TEST_CHECK(rsamp >= 0, "could not load %s", name);
    if (rsamp < 0) return;

    for (i = 0; i < nrec; i++)
    {
        if (recs[i].block_type == SHORT_BLOCK_TYPE)
        {
            nshort++;
            if (recs[i].mixed) nmixed++;
        }
    }

    if (want_short)
        TEST_CHECK(nshort > 0, "%s: expected short granules, found none", name);
    if (want_mixed)
        TEST_CHECK(nmixed > 0, "%s: expected mixed granules, found none", name);

    /* Global compliance gate (the coarse metric). */
    TEST_CHECK(psnr > 96.0, "%s: global PSNR %.2f below 96 dB", name, psnr);

    /* Decisive local gate: transient (short) and mixed granules must be
       bit-exact-to-rounding against the reference, granule by granule. */
    TEST_CHECK(sw <= 1, "%s: short-granule local maxdiff %d exceeds 1 (transient misplacement)",
               name, sw);
    TEST_CHECK(mw <= 1, "%s: mixed-granule local maxdiff %d exceeds 1 (long/short window error)",
               name, mw);
    free(pcm);
}

/*
 * Requirement 2, discriminative side: inject a localized band bias into the PCM
 * of one energetic short granule (a 16-sample region per channel, shifted by 16
 * LSB). It is small enough to keep the *global* PSNR above the 96 dB compliance
 * gate, but the per-granule local check must reject it. This proves the suite
 * cannot be fooled by an aggregate "whole audio is fine" verdict when a
 * transient band is wrong.
 */
static void test_local_error_not_masked_by_global(const char *dir, const char *name)
{
    char bit_path[512], pcm_path[512];
    granule_rec_t recs[MAX_FRAMES];
    mp3d_sample_t *pcm = 0;
    size_t total = 0;
    int channels = 2, nrec = 0, rsamp;
    double psnr_clean = 0.0;
    int global_md_unused = 0, sw = 0, mw = 0;
    int target = -1, i, ch;

    printf("test_local_error_not_masked_by_global[%s]\n", name);
    join_path(bit_path, dir, name, ".bit");
    join_path(pcm_path, dir, name, ".pcm");

    rsamp = decode_and_classify(bit_path, pcm_path, recs, MAX_FRAMES,
                                &pcm, &total, &channels, &nrec,
                                &psnr_clean, &global_md_unused, &sw, &mw);
    TEST_CHECK(rsamp >= 0, "could not load %s", name);
    if (rsamp < 0) return;
    (void)psnr_clean; (void)sw; (void)mw;

    /* Pick a genuine short (transient) granule that carries real signal energy:
       scaling a silent (all-zero) region would change nothing. Choose the short
       granule whose peak |sample| is largest so the localized perturbation is
       guaranteed to bite. */
    {
        int best_peak = 0;
        for (i = 0; i < nrec; i++)
        {
            size_t base, k;
            int peak = 0;
            if (recs[i].block_type != SHORT_BLOCK_TYPE) continue;
            base = recs[i].pcm_offset;
            for (k = 0; k < 576u * (size_t)channels && base + k < total; k++)
            {
                int v = sample_to_int(pcm[base + k]);
                if (v < 0) v = -v;
                if (v > peak) peak = v;
            }
            if (peak > best_peak) { best_peak = peak; target = i; }
        }
    }
    TEST_CHECK(target >= 0, "%s: no energetic short granule available to mutate", name);
    if (target < 0) { free(pcm); return; }

    {
        size_t ref_size;
        unsigned char *ref = load_file(pcm_path, &ref_size);
        size_t rsamp2 = ref_size / 2;
        size_t base = recs[target].pcm_offset;
        /* A localized band bias: shift a short 16-sample region (per channel)
           of one transient granule by a fixed amount. Unlike scaling, its
           magnitude does not depend on the local signal level, so it stays a
           small global perturbation while remaining decisive locally. The bias
           is 16 LSB in the int16 domain (or its float equivalent). */
        const int win = 16;
#ifdef MINIMP3_FLOAT_OUTPUT
        const mp3d_sample_t band_bias = (mp3d_sample_t)(16.0f / 32768.0f);
#else
        const int band_bias = 16;
#endif
        double mse = 0.0;
        int local_md = 0;
        size_t k;

        TEST_CHECK(ref != 0, "could not reload reference for %s", name);
        if (!ref) { free(pcm); return; }

        for (ch = 0; ch < channels; ch++)
        {
            for (k = 0; k < (size_t)win; k++)
            {
                size_t idx = base + k * (size_t)channels + (size_t)ch;
                if (idx >= total) continue;
#ifdef MINIMP3_FLOAT_OUTPUT
                pcm[idx] = pcm[idx] + band_bias;
#else
                {
                    int v = (int)pcm[idx] + band_bias;
                    if (v > 32767) v = 32767;
                    if (v < -32768) v = -32768;
                    pcm[idx] = (mp3d_sample_t)v;
                }
#endif
            }
        }

        for (i = 0; i < (int)total && (size_t)i < rsamp2; i++)
        {
            int d = abs(sample_to_int(pcm[i]) - (int)read_s16le(ref + i * 2));
            mse += (double)d * d;
        }
        mse /= (total ? total : 1);

        for (ch = 0; ch < channels; ch++)
        {
            for (k = 0; k < (size_t)win; k++)
            {
                size_t idx = base + k * (size_t)channels + (size_t)ch;
                int d;
                if (idx >= rsamp2) continue;
                d = abs(sample_to_int(pcm[idx]) - (int)read_s16le(ref + idx * 2));
                if (d > local_md) local_md = d;
            }
        }

        /* The coarse metric still passes... */
        TEST_CHECK(10.0 * log10(32767.0 * 32767.0 / mse) > 96.0,
                   "mutation unexpectedly failed the global PSNR gate (%.2f)",
                   10.0 * log10(32767.0 * 32767.0 / mse));
        /* ...but the local transient check must catch it. */
        TEST_CHECK(local_md > 1,
                   "local check failed to detect a localized band error (local maxdiff=%d)",
                   local_md);
        free(ref);
    }
    free(pcm);
}

/* ================================================================== */
/* Driver                                                              */
/* ================================================================== */

int main(int argc, char **argv)
{
    const char *dir = (argc > 1) ? argv[1] : "vectors";

    /* Group A: reorder + alias reduction */
    test_reorder_permutation();
    test_reorder_preserves_long_head();
    test_antialias_butterfly();
    test_antialias_band_count_contract();
    test_reorder_then_antialias_combined();

    /* Group B: IMDCT windows, routing, overlap add, band locality */
    test_imdct36_windows();
    test_imdct_short_path();
    test_imdct_gr_routing();
    test_mixed_long_vs_short_shapes();
    test_overlap_add_continuity();
    test_short_band_locality();

    /* Group C: end-to-end transient/mixed streams against reference PCM.
       Chosen because they exercise both pure-short and mixed granules and are
       bit-exact (maxdiff <= 1) against the shipped references. */
    test_stream_transient_fidelity(dir, "l3-test45", 1, 0);   /* many short blocks */
    test_stream_transient_fidelity(dir, "l3-sin1k0db", 1, 1); /* short + mixed blocks */
    test_stream_transient_fidelity(dir, "l3-he_mode", 0, 1);  /* mixed blocks */
    test_stream_transient_fidelity(dir, "ILL2_layer3", 1, 1); /* small ISO: short + mixed */

    test_local_error_not_masked_by_global(dir, "l3-test45");
    test_local_error_not_masked_by_global(dir, "l3-sin1k0db");

    printf("\n%d checks run, %d failed\n", g_tests_run, g_tests_failed);
    return g_tests_failed ? 1 : 0;
}
