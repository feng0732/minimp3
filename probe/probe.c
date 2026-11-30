/* Byte-level probe for free-format frame locking / sync guarantees.
   Read-only analysis of vectors; all synthetic buffers are built in memory. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <inttypes.h>

#define MINIMP3_IMPLEMENTATION
#include "../minimp3.h"
#include "../minimp3_ex.h"

static uint8_t *readfile(const char *path, size_t *outlen)
{
    FILE *f = fopen(path, "rb");
    if (!f) { perror(path); exit(1); }
    fseek(f, 0, SEEK_END);
    long n = ftell(f);
    fseek(f, 0, SEEK_SET);
    uint8_t *b = malloc((size_t)n);
    if (fread(b, 1, (size_t)n, f) != (size_t)n) { perror("fread"); exit(1); }
    fclose(f);
    *outlen = (size_t)n;
    return b;
}

/* locate every 0xFFFx sync candidate in a buffer */
static void list_syncs(const uint8_t *b, size_t n, int maxn)
{
    int cnt = 0;
    for (size_t i = 0; i + 4 <= n; i++)
    {
        if (hdr_valid(b + i))
        {
            if (cnt < maxn)
                printf("    valid hdr at %5zu: %02x %02x %02x %02x free=%d pad=%d\n",
                       i, b[i], b[i+1], b[i+2], b[i+3],
                       HDR_IS_FREE_FORMAT((b+i)), HDR_TEST_PADDING((b+i)));
            cnt++;
        }
    }
    printf("    total valid headers: %d\n", cnt);
}

/* run mp3d_find_frame and report everything */
static void probe_find(const char *name, const uint8_t *buf, size_t n)
{
    int ffb = 0, frame_size = 0;
    int off = mp3d_find_frame(buf, (int)n, &ffb, &frame_size);
    printf("[find] %-28s n=%5zu -> off=%d frame_size(incl pad)=%d free_format_bytes=%d%s\n",
           name, n, off, frame_size, ffb,
           frame_size ? "" : "  (NO FRAME)");
}

/* full streaming decode with growing/chunked input */
static void probe_stream(const char *name, const uint8_t *buf, size_t n)
{
    printf("[stream] %s n=%zu\n", name, n);
    mp3dec_t dec;
    mp3dec_init(&dec);
    size_t pos = 0;
    int frames = 0, silent = 0;
    long long consumed_total = 0;
    while (pos < n)
    {
        size_t chunk = n - pos;
        mp3dec_frame_info_t info;
        memset(&info, 0, sizeof(info));
        short pcm[MINIMP3_MAX_SAMPLES_PER_FRAME];
        int samples = mp3dec_decode_frame(&dec, buf + pos, (int)chunk, pcm, &info);
        if (info.frame_bytes <= 0)
        {
            printf("    pos=%5zu frame_bytes=%d samples=%d -> STOP (would spin forever in naive loop)\n",
                   pos, info.frame_bytes, samples);
            break;
        }
        if (samples == 0) silent++;
        frames++;
        consumed_total += info.frame_bytes;
        if (frames <= 4 || pos + (size_t)info.frame_bytes >= n)
            printf("    pos=%5zu off=%4d frame_bytes=%4d samples=%4d hz=%d ch=%d br=%d ffb=%d\n",
                   pos, info.frame_offset, info.frame_bytes, samples,
                   info.hz, info.channels, info.bitrate_kbps, dec.free_format_bytes);
        pos += (size_t)info.frame_bytes;
    }
    printf("    frames=%d silent=%d consumed=%lld leftover=%zu\n",
           frames, silent, consumed_total, n - pos);
}

/* truncation experiment: how many bytes are needed for first lock / decode */
static void probe_truncation(const char *name, const uint8_t *buf, size_t n)
{
    printf("[trunc] %s\n", name);
    size_t cuts[] = {4, 16, 100, 200, 300, 400, 500, 600, 800, 1000, 1200, 1500, 2000, 4096, 8192, 16384};
    for (size_t c = 0; c < sizeof(cuts)/sizeof(cuts[0]); c++)
    {
        size_t len = cuts[c] < n ? cuts[c] : n;
        int ffb = 0, fs = 0;
        int off = mp3d_find_frame(buf, (int)len, &ffb, &fs);
        /* decode attempt with fresh decoder */
        mp3dec_t dec; mp3dec_init(&dec);
        mp3dec_frame_info_t info; memset(&info, 0, sizeof(info));
        short pcm[MINIMP3_MAX_SAMPLES_PER_FRAME];
        int smp = mp3dec_decode_frame(&dec, buf, (int)len, pcm, &info);
        printf("    len=%5zu: find off=%d fsize=%d ffb=%4d | decode samples=%4d frame_bytes=%4d ffb=%4d\n",
               len, off, fs, ffb, smp, info.frame_bytes, dec.free_format_bytes);
    }
}

/* garbage prefix experiment */
static void probe_garbage(const char *name, const uint8_t *buf, size_t n, size_t glen)
{
    uint8_t *tmp = malloc(glen + n);
    for (size_t i = 0; i < glen; i++) tmp[i] = (uint8_t)(i * 37 + 11);
    memcpy(tmp + glen, buf, n);
    int ffb = 0, fs = 0;
    int off = mp3d_find_frame(tmp, (int)(glen + n), &ffb, &fs);
    printf("[garb ] %-28s garbage=%5zu -> off=%d (expected %zu) fsize=%d ffb=%d\n",
           name, glen, off, glen, fs, ffb);
    free(tmp);
}

/* build a synthetic free-format stream: 4 frames of given base size with
   controllable padding pattern, identical header h */
static void synth_free(uint8_t *out, size_t base, int nframes,
                       const uint8_t h[4], const int *pads)
{
    size_t pos = 0;
    for (int f = 0; f < nframes; f++)
    {
        memcpy(out + pos, h, 4);
        if (pads[f]) out[pos + 2] |= 0x02; else out[pos + 2] &= ~0x02;
        memset(out + pos + 4, 0xA5, base - 4 + pads[f]);
        pos += base + pads[f];
    }
}

/* decodable-ish free format frame: fill side info region with zeros (legal),
   rest zero; used only for structural sync tests, not audio correctness */
static void probe_synth_lock(void)
{
    printf("[synth] synthetic free-format lock mechanics\n");
    uint8_t h[4] = {0xFF, 0xFB, 0x00, 0x00}; /* MPEG1 L3 44.1k free, no crc, no pad */
    const size_t base = 417; /* arbitrary free-format base length */
    const int pads1[4] = {0, 1, 0, 1};
    const int pads0[4] = {0, 0, 0, 0};
    size_t total = 4 * base + 2;
    uint8_t *buf = calloc(1, total);

    /* case A: alternating padding, on-disk spacing 417/418 */
    synth_free(buf, base, 4, h, pads1);
    int ffb = 0, fs = 0;
    int off = mp3d_find_frame(buf, (int)total, &ffb, &fs);
    printf("    pads 0/1/0/1: off=%d fsize=%d ffb=%d (expect ffb=417, fsize=417 incl first pad=0)\n",
           off, fs, ffb);
    /* where are the headers? */
    for (int f = 0; f < 4; f++)
    {
        size_t p = 0;
        for (int j = 0; j < f; j++) p += base + pads1[j];
        printf("      frame %d hdr at %zu padbit=%d\n", f, p, HDR_TEST_PADDING((buf+p)));
    }

    /* case B: no padding */
    memset(buf, 0, total);
    synth_free(buf, base, 4, h, pads0);
    ffb = 0; fs = 0;
    off = mp3d_find_frame(buf, (int)(4 * base), &ffb, &fs);
    printf("    pads 0/0/0/0: off=%d fsize=%d ffb=%d (expect 417)\n", off, fs, ffb);

    /* case C: tiny base 4 (degenerate: 4-byte "frames"), can it lock? */
    memset(buf, 0, total);
    size_t p = 0;
    for (int f = 0; f < 8; f++) { memcpy(buf+p, h, 4); p += 4; }
    ffb = 0; fs = 0;
    off = mp3d_find_frame(buf, (int)p, &ffb, &fs);
    printf("    degenerate base=4, %d headers: off=%d fsize=%d ffb=%d\n",
           (int)(p/4), off, fs, ffb);

    /* case D: only 2 headers -> cannot lock free format */
    memset(buf, 0, total);
    synth_free(buf, base, 2, h, pads0);
    ffb = 0; fs = 0;
    off = mp3d_find_frame(buf, (int)(2 * base), &ffb, &fs);
    printf("    2 frames only: off=%d fsize=%d ffb=%d (expect NO FRAME)\n", off, fs, ffb);

    /* case E: 3 headers but buffer ends exactly at 3rd header (no bytes after) */
    memset(buf, 0, total);
    synth_free(buf, base, 3, h, pads0);
    ffb = 0; fs = 0;
    off = mp3d_find_frame(buf, (int)(2 * base + 4), &ffb, &fs);
    printf("    3rd hdr exactly at end (len=2*base+4=%d): off=%d fsize=%d ffb=%d\n",
           (int)(2*base+4), off, fs, ffb);

    /* case F: buffer one byte shorter than required for third header */
    ffb = 0; fs = 0;
    off = mp3d_find_frame(buf, (int)(2 * base + 3), &ffb, &fs);
    printf("    one byte shorter (len=2*base+3=%d): off=%d fsize=%d ffb=%d\n",
           (int)(2*base+3), off, fs, ffb);

    free(buf);
}

/* hdr_compare looseness probe */
static void probe_compare(void)
{
    printf("[cmp ] hdr_compare masking rules\n");
    uint8_t h1[4] = {0xFF, 0xFB, 0x00, 0x00};
    uint8_t variants[][4] = {
        {0xFF, 0xFB, 0x02, 0x00}, /* padding bit flipped */
        {0xFF, 0xFA, 0x00, 0x00}, /* only CRC bit flipped (h1[1] bit0) */
        {0xFF, 0xF3, 0x00, 0x00}, /* layer changed -> invalid compare */
        {0xFF, 0xFB, 0x04, 0x00}, /* sample rate index changed */
        {0xFF, 0xFB, 0x10, 0x00}, /* bitrate index 1 (no longer free) */
        {0xFF, 0xFB, 0x00, 0x08}, /* private bit (h[3] bit3) flipped */
        {0xFF, 0xFB, 0x00, 0x01}, /* emphasis low bit flipped */
    };
    const char *names[] = {"padding bit", "CRC bit only", "layer change",
                           "samplerate idx", "bitrate idx 1 (non-free)",
                           "private bit", "emphasis bit0"};
    for (int i = 0; i < 7; i++)
        printf("    %-22s hdr_valid=%d hdr_compare=%d\n",
               names[i], hdr_valid(variants[i]), hdr_compare(h1, variants[i]));
}

/* what does find_frame return when no header at all vs partial header? */
static void probe_noise(void)
{
    printf("[noise] random / edge buffers\n");
    uint8_t b[256];
    memset(b, 0x55, sizeof(b));
    int ffb = 0, fs = 0;
    int off = mp3d_find_frame(b, sizeof(b), &ffb, &fs);
    printf("    0x55 fill: off=%d fsize=%d (off==n means full-buffer consumed)\n", off, fs);

    /* single 0xFF at start, nothing else */
    memset(b, 0, sizeof(b)); b[0] = 0xFF;
    ffb = 0; fs = 0;
    off = mp3d_find_frame(b, sizeof(b), &ffb, &fs);
    printf("    lone 0xFF + zeros: off=%d fsize=%d\n", off, fs);

    /* valid header at offset 0 but truncated mid-frame, non-free */
    uint8_t h[4] = {0xFF, 0xFB, 0x90, 0x00}; /* 128kbps 44.1k L3 -> 417 bytes */
    memset(b, 0, sizeof(b)); memcpy(b, h, 4);
    ffb = 0; fs = 0;
    off = mp3d_find_frame(b, 100, &ffb, &fs);
    printf("    valid non-free hdr, 100-byte buf (frame needs 417): off=%d fsize=%d\n", off, fs);

    /* same but exact one-frame buffer */
    memset(b, 0, sizeof(b)); memcpy(b, h, 4);
    ffb = 0; fs = 0;
    off = mp3d_find_frame(b, 417, &ffb, &fs);
    printf("    valid non-free hdr, exact 417-byte buf at off 0: off=%d fsize=%d\n", off, fs);
}

/* corrupted payload: located but not decodable */
static void probe_bad_payload(const uint8_t *buf, size_t n)
{
    printf("[badpl] corrupt L3 side info in second frame of real free stream\n");;
    uint8_t *tmp = malloc(n);
    memcpy(tmp, buf, n);
    int ffb = 0, fs = 0;
    int off0 = mp3d_find_frame(tmp, (int)n, &ffb, &fs);
    size_t f1 = (size_t)off0 + (size_t)fs;
    printf("    first frame off=%d size=%d, second starts at %zu hdr=%02x%02x%02x%02x\n",
           off0, fs, f1, tmp[f1], tmp[f1+1], tmp[f1+2], tmp[f1+3]);
    /* clobber side info: big_values field, force >288.
       side info for stereo MPEG1 starts at byte 4 (no CRC): main_data_begin 9b,
       scfsi 7+2=9b -> byte 6..7 holds part_23 then big_values; write 0xFF */
    memset(tmp + f1 + 4, 0xFF, 12);
    mp3dec_t dec; mp3dec_init(&dec);
    mp3dec_frame_info_t info; memset(&info, 0, sizeof(info));
    short pcm[MINIMP3_MAX_SAMPLES_PER_FRAME];
    int smp1 = mp3dec_decode_frame(&dec, tmp, (int)n, pcm, &info);
    size_t consumed = info.frame_bytes;
    int smp2 = 0;
    if (consumed > 0 && consumed < (int)n)
    {
        mp3dec_frame_info_t info2; memset(&info2, 0, sizeof(info2));
        smp2 = mp3dec_decode_frame(&dec, tmp + consumed, (int)(n - consumed), pcm, &info2);
        printf("    corrupted frame: samples=%d frame_bytes=%d | next call samples=%d next frame_bytes=%d\n",
               smp1, info.frame_bytes, smp2, info2.frame_bytes);
    } else
        printf("    corrupted frame: samples=%d frame_bytes=%d (cannot advance)\n", smp1, info.frame_bytes);
    free(tmp);
}

/* emulate the ex streaming wrapper's buffering threshold on truncated input */
static void probe_partial_feed(const uint8_t *buf, size_t n)
{
    printf("[feed ] incremental feeding of real free stream\n");
    size_t lens[] = {512, 1024, 4096, 8192, MINIMP3_BUF_SIZE};
    for (size_t c = 0; c < sizeof(lens)/sizeof(lens[0]); c++)
    {
        size_t len = lens[c] < n ? lens[c] : n;
        mp3dec_t dec; mp3dec_init(&dec);
        mp3dec_frame_info_t info; memset(&info, 0, sizeof(info));
        short pcm[MINIMP3_MAX_SAMPLES_PER_FRAME];
        int smp = mp3dec_decode_frame(&dec, buf, (int)len, pcm, &info);
        printf("    feed %5zu bytes: samples=%d frame_bytes=%d offset=%d ffb=%d\n",
               len, smp, info.frame_bytes, info.frame_offset, dec.free_format_bytes);
    }
}

int main(int argc, char **argv)
{
    if (argc < 2) { fprintf(stderr, "usage: %s <vector.bit> [vector2.bit]\n", argv[0]); return 1; }

    for (int a = 1; a < argc; a++)
    {
        size_t n;
        uint8_t *buf = readfile(argv[a], &n);
        printf("===== %s (%zu bytes) =====\n", argv[a], n);
        list_syncs(buf, n, 12);
        probe_find("full file", buf, n);
        probe_stream("full file", buf, n);
        probe_truncation(argv[a], buf, n);
        probe_garbage("23-byte prefix", buf, n, 23);
        probe_garbage("500-byte prefix", buf, n, 500);
        probe_bad_payload(buf, n);
        probe_partial_feed(buf, n);
        free(buf);
        printf("\n");
    }
    probe_synth_lock();
    printf("\n");
    probe_compare();
    printf("\n");
    probe_noise();
    return 0;
}
