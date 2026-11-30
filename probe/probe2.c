/* Focused edge-case probes: boundaries, fast path, resync, false syncs. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>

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

int main(int argc, char **argv)
{
    if (argc < 2) { fprintf(stderr, "usage: %s vector.bit\n", argv[0]); return 1; }
    size_t n;
    uint8_t *buf = readfile(argv[1], &n);

    /* 1. exact lock boundary for the real stream's frame size k:
          free-format lock needs headers at 0, k(+pad), k+nextfb and a 4th byte */
    int ffb0 = 0, fs0 = 0;
    int off0 = mp3d_find_frame(buf, (int)n, &ffb0, &fs0);
    int k = ffb0;
    printf("== stream frame base k=%d, first frame incl pad=%d ==\n", k, fs0);
    printf("-- boundary scan around 2*k --\n");
    for (int len = 2*k - 2; len <= 2*k + 8; len++)
    {
        if (len > (int)n) break;
        int ffb = 0, fs = 0;
        int off = mp3d_find_frame(buf, len, &ffb, &fs);
        printf("   len=%d: off=%d fsize=%d ffb=%d%s\n", len, off, fs, ffb, fs ? "  LOCKED" : "");
    }

    /* 2. false sync points inside real audio payload: try find_frame from each */
    printf("-- payload look-alike headers as scan starts --\n");
    int shown = 0;
    for (size_t i = 1; i + 4 <= n && shown < 6; i++)
    {
        if (hdr_valid(buf + i))
        {
            int ffb = 0, fs = 0;
            int off = mp3d_find_frame(buf + i, (int)(n - i), &ffb, &fs);
            printf("   start %4zu hdr=%02x%02x%02x%02x -> rel off=%d fsize=%d%s\n",
                   i, buf[i], buf[i+1], buf[i+2], buf[i+3], off, fs,
                   fs ? "  (accepted as new sync)" : "  (rejected: walked headers diverge)");
            shown++;
        }
    }

    /* 3. fast path in mp3dec_decode_frame after a real first-frame decode */
    printf("-- fast path (header reuse) --\n");
    {
        mp3dec_t dec; mp3dec_init(&dec);
        mp3dec_frame_info_t info; memset(&info, 0, sizeof(info));
        short pcm[MINIMP3_MAX_SAMPLES_PER_FRAME];
        int smp = mp3dec_decode_frame(&dec, buf, (int)n, pcm, &info);
        printf("   first decode: smp=%d consumed=%d dec.header=%02x%02x%02x%02x ffb=%d\n",
               smp, info.frame_bytes, dec.header[0], dec.header[1], dec.header[2], dec.header[3],
               dec.free_format_bytes);

        /* 3a. next buffer starts with matching header but predicted offset is garbage:
               craft buffer = real frame header + zeros, size != frame_size */
        uint8_t fake[2048];
        memset(fake, 0, sizeof(fake));
        memcpy(fake, dec.header, 4);
        mp3dec_frame_info_t info2; memset(&info2, 0, sizeof(info2));
        int s2 = mp3dec_decode_frame(&dec, fake, (int)sizeof(fake), pcm, &info2);
        printf("   look-alike hdr + 2048 zero bytes: smp=%d frame_bytes=%d (fast path rejected -> full rescan)\n",
               s2, info2.frame_bytes);

        /* 3b. proper second call with real continuation re-locks fast */
        mp3dec_init(&dec);
        mp3dec_decode_frame(&dec, buf, (int)n, pcm, &info);
        mp3dec_frame_info_t info3; memset(&info3, 0, sizeof(info3));
        int s3 = mp3dec_decode_frame(&dec, buf + info.frame_bytes,
                                     (int)(n - info.frame_bytes), pcm, &info3);
        printf("   real continuation: smp=%d frame_bytes=%d\n", s3, info3.frame_bytes);
    }

    /* 4. lost-sync: corrupt the header byte of frame #3 mid-stream, observe recovery */
    printf("-- lost sync recovery --\n");
    {
        uint8_t *tmp = malloc(n);
        memcpy(tmp, buf, n);
        size_t f0 = 0, f1 = 0, f2 = 0;
        int ffb = 0, fs = 0;
        mp3d_find_frame(tmp, (int)n, &ffb, &fs);
        f1 = (size_t)fs;
        f2 = f1 + (size_t)fs; /* approx; padding may vary but this vector's spacing shown earlier */
        size_t f3 = f2 + (size_t)fs;
        if (f3 + 4 <= n)
        {
            uint8_t save[4];
            memcpy(save, tmp + f3, 4);
            tmp[f3] = 0x00; /* kill sync word */
            mp3dec_t dec; mp3dec_init(&dec);
            size_t pos = 0; int fr = 0;
            while (pos < n && fr < 8)
            {
                mp3dec_frame_info_t info; memset(&info, 0, sizeof(info));
                short pcm[MINIMP3_MAX_SAMPLES_PER_FRAME];
                int smp = mp3dec_decode_frame(&dec, tmp + pos, (int)(n - pos), pcm, &info);
                if (info.frame_bytes <= 0) { printf("   STOP at %zu\n", pos); break; }
                printf("   pos=%5zu off=%4d consumed=%4d smp=%d%s\n",
                       pos, info.frame_offset, info.frame_bytes, smp,
                       (pos <= f3 && pos + (size_t)info.frame_bytes > f3) ? "  <- spans corrupted header" : "");
                pos += (size_t)info.frame_bytes;
                fr++;
            }
            memcpy(tmp + f3, save, 4);
        }
        free(tmp);
    }

    /* 5. synthetic free-format exact boundary 2k+5 with no padding */
    printf("-- synthetic no-padding boundary --\n");
    {
        uint8_t h[4] = {0xFF, 0xFB, 0x00, 0x00};
        size_t base = 300;
        uint8_t *b = calloc(1, 4 * base);
        size_t p = 0;
        for (int f = 0; f < 4; f++) { memcpy(b + p, h, 4); p += base; }
        for (int len = 2*(int)base + 2; len <= 2*(int)base + 7; len++)
        {
            int ffb = 0, fs = 0;
            int off = mp3d_find_frame(b, len, &ffb, &fs);
            printf("   len=%d (2k+%d): off=%d fsize=%d ffb=%d%s\n",
                   len, len - 2*(int)base, off, fs, ffb, fs ? "  LOCKED" : "");
        }
        free(b);
    }

    /* 6. synthetic with padding on frame 1: spacing k, k+1 -> boundary 2k+6 */
    printf("-- synthetic frame1 padded boundary --\n");
    {
        uint8_t h[4] = {0xFF, 0xFB, 0x00, 0x00};
        size_t base = 300;
        uint8_t *b = calloc(1, 4 * base + 4);
        size_t p0 = 0;
        memcpy(b + p0, h, 4);
        size_t p1 = p0 + base;
        memcpy(b + p1, h, 4); b[p1 + 2] |= 0x02;
        size_t p2 = p1 + base + 1;
        memcpy(b + p2, h, 4);
        size_t p3 = p2 + base;
        memcpy(b + p3, h, 4);
        size_t total = p3 + base;
        for (int len = (int)p2 + 3; len <= (int)p2 + 6; len++)
        {
            int ffb = 0, fs = 0;
            int off = mp3d_find_frame(b, len, &ffb, &fs);
            printf("   len=%d (p2=%zu, need p2+4=%zu): off=%d fsize=%d ffb=%d%s\n",
                   len, p2, p2 + 4, off, fs, ffb, fs ? "  LOCKED" : "");
        }
        /* silence unused */
        (void)total;
        free(b);
    }

    /* 7. non-free truncated stream: located header vs decodable frame */
    printf("-- non-free 128kbps 44.1k (frame=417): locate vs decode --\n");
    {
        uint8_t h[4] = {0xFF, 0xFB, 0x90, 0x00};
        uint8_t b[1024];
        memset(b, 0, sizeof(b));
        memcpy(b, h, 4);
        /* place matching headers at 417, 834 so match_frame succeeds even short */
        memcpy(b + 417, h, 4);
        memcpy(b + 834, h, 4);
        int cuts[] = {100, 416, 417, 421, 500, 838, 900};
        for (int c = 0; c < 7; c++)
        {
            int ffb = 0, fs = 0;
            int off = mp3d_find_frame(b, cuts[c], &ffb, &fs);
            mp3dec_t dec; mp3dec_init(&dec);
            mp3dec_frame_info_t info; memset(&info, 0, sizeof(info));
            short pcm[MINIMP3_MAX_SAMPLES_PER_FRAME];
            int smp = mp3dec_decode_frame(&dec, b, cuts[c], pcm, &info);
            printf("   len=%4d: find off=%d fsize=%3d | decode smp=%d consumed=%d\n",
                   cuts[c], off, fs, smp, info.frame_bytes);
        }
    }

    /* 8. what a single scan guarantees at the moment of first lock:
          count how many headers match_frame actually validated at lock length */
    printf("-- match depth at minimum lock length --\n");
    {
        int ffb = 0, fs = 0;
        int len = 2*k + 5;
        if (len > (int)n) len = (int)n;
        int off = mp3d_find_frame(buf, len, &ffb, &fs);
        printf("   len=%d off=%d fsize=%d: accepted on strength of headers at 0,%d,%d (+1 byte)\n",
               len, off, fs, off + fs + (int)(size_t)ffb + hdr_padding(buf + fs));
    }

    free(buf);
    return 0;
}
