/* Standalone validation for the per-granule/per-band stereo observation API.
   It does not touch the shipped minimp3_test.c. Build:
   gcc -O2 -std=c89 -Wall -Wextra -I. -o /tmp/obs_test obs_test/obs_test.c -lm
*/
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "minimp3.h"

static const char *mode_name(int m)
{
    switch (m)
    {
        case MP3D_STEREO_MONO:        return "mono";
        case MP3D_STEREO_INDEPENDENT: return "independent";
        case MP3D_STEREO_MIDSIDE:     return "midside";
        case MP3D_STEREO_INTENSITY:   return "intensity";
        case MP3D_STEREO_L12_JOINT:   return "l12-joint";
        default:                      return "?";
    }
}

static int read_file(const char *path, unsigned char **out, long *out_size)
{
    FILE *f = fopen(path, "rb");
    long sz;
    unsigned char *buf;
    if (!f)
        return -1;
    fseek(f, 0, SEEK_END);
    sz = ftell(f);
    fseek(f, 0, SEEK_SET);
    buf = (unsigned char*)malloc((size_t)sz ? (size_t)sz : 1);
    if (fread(buf, 1, (size_t)sz, f) != (size_t)sz)
    {
        free(buf);
        fclose(f);
        return -1;
    }
    fclose(f);
    *out = buf;
    *out_size = sz;
    return 0;
}

/* Decode the whole stream with observation disabled (NULL) and confirm the
   frame results match the plain mp3dec_decode_frame() call. */
static int check_pcm_unchanged(const unsigned char *buf, long size, int *frames_out)
{
    mp3dec_t d0, d1;
    mp3d_sample_t pcm0[MINIMP3_MAX_SAMPLES_PER_FRAME];
    mp3d_sample_t pcm1[MINIMP3_MAX_SAMPLES_PER_FRAME];
    mp3dec_frame_info_t i0, i1;
    int pos = 0, frames = 0;
    mp3dec_init(&d0);
    mp3dec_init(&d1);
    while (pos < size)
    {
        int n0, n1;
        n0 = mp3dec_decode_frame(&d0, buf + pos, (int)(size - pos), pcm0, &i0);
        n1 = mp3dec_decode_frame_obs(&d1, buf + pos, (int)(size - pos), pcm1, &i1, 0);
        if (i0.frame_bytes <= 0)
            break;
        if (n0 != n1 || i0.frame_bytes != i1.frame_bytes || i0.channels != i1.channels)
        {
            printf("FAIL frame %d: header-level mismatch\n", frames);
            return 1;
        }
        if (n0 > 0 && memcmp(pcm0, pcm1, (size_t)n0*i0.channels*sizeof(mp3d_sample_t)) != 0)
        {
            printf("FAIL frame %d: PCM differs when observation disabled\n", frames);
            return 1;
        }
        pos += i0.frame_bytes;
        frames++;
    }
    *frames_out = frames;
    return 0;
}

/* Full decode with observation enabled, PCM compared against plain decoder. */
static int check_obs_pcm_and_content(const char *path, const unsigned char *buf, long size)
{
    mp3dec_t dp, dobs;
    mp3d_sample_t pp[MINIMP3_MAX_SAMPLES_PER_FRAME];
    mp3d_sample_t po[MINIMP3_MAX_SAMPLES_PER_FRAME];
    mp3dec_frame_info_t ip, io;
    mp3dec_stereo_info_t st;
    int pos = 0, frame = 0, shown = 0, errors = 0;
    mp3dec_init(&dp);
    mp3dec_init(&dobs);
    while (pos < size)
    {
        int np, no, g, b, width_sum;
        np = mp3dec_decode_frame(&dp, buf + pos, (int)(size - pos), pp, &ip);
        no = mp3dec_decode_frame_obs(&dobs, buf + pos, (int)(size - pos), po, &io, &st);
        if (ip.frame_bytes <= 0)
            break;
        if (np > 0 && memcmp(pp, po, (size_t)np*ip.channels*sizeof(mp3d_sample_t)) != 0)
        {
            printf("FAIL %s frame %d: observation changes PCM\n", path, frame);
            errors++;
        }
        if (no > 0)
        {
            if (!st.frame_valid)
            {
                printf("FAIL %s frame %d: audio decoded but frame_valid=0\n", path, frame);
                errors++;
            }
            if (st.channels != io.channels || st.layer != io.layer)
            {
                printf("FAIL %s frame %d: header mirror mismatch\n", path, frame);
                errors++;
            }
            if (st.ngranules < 1 || st.ngranules > MP3D_STEREO_MAX_GRANULES)
            {
                printf("FAIL %s frame %d: bad ngranules %d\n", path, frame, st.ngranules);
                errors++;
            }
            for (g = 0; g < st.ngranules; g++)
            {
                const mp3dec_stereo_granule_t *gr = &st.granule[g];
                if (gr->nbands < 1 || gr->nbands > MP3D_STEREO_MAX_BANDS)
                {
                    printf("FAIL %s f%d g%d: bad nbands %d\n", path, frame, g, gr->nbands);
                    errors++;
                    continue;
                }
                width_sum = 0;
                for (b = 0; b < gr->nbands; b++)
                {
                    const mp3dec_stereo_band_t *bd = &gr->band[b];
                    width_sum += bd->width;
                    if (bd->mode < MP3D_STEREO_MONO || bd->mode > MP3D_STEREO_L12_JOINT)
                    {
                        printf("FAIL %s f%d g%d b%d: bad mode\n", path, frame, g, b);
                        errors++;
                    }
                    /* coefficient consistency per mode */
                    switch (bd->mode)
                    {
                        case MP3D_STEREO_MONO:
                            if (bd->l_from_l != 1.f || bd->l_from_r != 0.f ||
                                bd->r_from_l != 0.f || bd->r_from_r != 0.f)
                            { printf("FAIL mono coeffs\n"); errors++; }
                            break;
                        case MP3D_STEREO_INDEPENDENT:
                            if (bd->l_from_l != 1.f || bd->l_from_r != 0.f ||
                                bd->r_from_l != 0.f || bd->r_from_r != 1.f)
                            { printf("FAIL independent coeffs\n"); errors++; }
                            break;
                        case MP3D_STEREO_MIDSIDE:
                            if (bd->l_from_l != 1.f || bd->l_from_r != 1.f ||
                                bd->r_from_l != 1.f || bd->r_from_r != -1.f)
                            { printf("FAIL midside coeffs\n"); errors++; }
                            break;
                        case MP3D_STEREO_INTENSITY:
                            if (bd->l_from_r != 0.f || bd->r_from_r != 0.f ||
                                bd->ist_pos < 0)
                            { printf("FAIL intensity coeffs/ist_pos\n"); errors++; }
                            break;
                        case MP3D_STEREO_L12_JOINT:
                            if (bd->l_from_l != 1.f || bd->r_from_l != 1.f ||
                                bd->l_from_r != 0.f || bd->r_from_r != 0.f)
                            { printf("FAIL l12 joint coeffs\n"); errors++; }
                            break;
                    }
                }
                /* band widths must tile the 576 frequency lines of the granule */
                if (st.layer == 3 && width_sum != 576)
                {
                    printf("FAIL %s f%d g%d: widths sum %d != 576\n", path, frame, g, width_sum);
                    errors++;
                }
                /* mono frames must report mono bands; stereo frames must not */
                for (b = 0; b < gr->nbands; b++)
                {
                    int ismono = gr->band[b].mode == MP3D_STEREO_MONO;
                    if (io.channels == 1 && !ismono)
                    { printf("FAIL %s f%d: mono frame has non-mono band\n", path, frame); errors++; break; }
                    if (io.channels == 2 && ismono)
                    { printf("FAIL %s f%d: stereo frame has mono band\n", path, frame); errors++; break; }
                }
            }
            if (shown < 2 && (st.i_stereo || st.ms_stereo || st.layer != 3))
            {
                printf("  [%s] ch=%d L%d mode=%d ext=%d ms=%d i=%d ngr=%d\n",
                       path, st.channels, st.layer, st.stereo_mode, st.mode_ext,
                       st.ms_stereo, st.i_stereo, st.ngranules);
                for (g = 0; g < st.ngranules && shown < 2; g++)
                {
                    const mp3dec_stereo_granule_t *gr = &st.granule[g];
                    int last = -1, run = 0, b2;
                    printf("    granule%d bt=%d mixed=%d nlong=%d nshort=%d off=%d n=%d: ",
                           g, gr->block_type, gr->mixed_block_flag, gr->n_long_sfb,
                           gr->n_short_sfb, gr->sample_offset, gr->nbands);
                    for (b2 = 0; b2 <= gr->nbands; b2++)
                    {
                        int m = (b2 < gr->nbands) ? gr->band[b2].mode : -99;
                        if (m != last)
                        {
                            if (last >= 0)
                                printf("%s[%d] ", mode_name(last), run);
                            last = m;
                            run = 1;
                        } else run++;
                    }
                    printf("\n");
                }
                shown++;
            }
        } else
        {
            /* no audio: observation must be the accurate zeroed/invalid state */
            if (st.frame_valid || st.ngranules != 0)
            {
                printf("FAIL %s frame %d: no audio but frame_valid/ngranules set\n", path, frame);
                errors++;
            }
        }
        pos += ip.frame_bytes;
        frame++;
    }
    return errors;
}

int main(int argc, char **argv)
{
    int k, total_errors = 0;
    if (argc < 2)
    {
        printf("usage: %s file.bit ...\n", argv[0]);
        return 2;
    }
    for (k = 1; k < argc; k++)
    {
        unsigned char *buf;
        long size;
        int frames = 0;
        if (read_file(argv[k], &buf, &size) != 0)
        {
            printf("skip %s (cannot read)\n", argv[k]);
            continue;
        }
        if (check_pcm_unchanged(buf, size, &frames))
        {
            printf("FAIL %s: disabled-observation PCM mismatch\n", argv[k]);
            total_errors++;
        }
        total_errors += check_obs_pcm_and_content(argv[k], buf, size);
        free(buf);
    }
    if (total_errors)
        printf("OBS TEST: %d ERROR(S)\n", total_errors);
    else
        printf("OBS TEST: all checks passed\n");
    return total_errors ? 1 : 0;
}
