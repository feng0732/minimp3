#define MINIMP3_IMPLEMENTATION
#include "../minimp3.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
static uint8_t *readfile(const char *p, size_t *n){FILE*f=fopen(p,"rb");fseek(f,0,2);long z=ftell(f);fseek(f,0,0);uint8_t*b=malloc(z);fread(b,1,z,f);fclose(f);*n=z;return b;}

/* simulate a naive streaming caller that feeds fixed chunks, drops frame_bytes */
static void sim(const uint8_t *src, size_t n, size_t chunk, const char *tag)
{
    mp3dec_t d; mp3dec_init(&d);
    size_t fed = 0, dropped = 0, decoded_frames = 0; int first_lock = -1;
    uint8_t win[65536]; size_t winlen = 0;
    while (fed < n || winlen)
    {
        /* refill window up to chunk worth of new data */
        while (winlen < chunk && fed < n) win[winlen++] = src[fed++];
        mp3dec_frame_info_t info; memset(&info,0,sizeof(info));
        short pcm[MINIMP3_MAX_SAMPLES_PER_FRAME];
        int smp = mp3dec_decode_frame(&d, win, (int)winlen, pcm, &info);
        if (info.frame_bytes <= 0) { /* truly cannot advance; wait for more */
            if (fed >= n) break;
            /* grow: pull more into window (real caller may not have room) */
            continue;
        }
        if (first_lock < 0 && smp > 0) first_lock = (int)decoded_frames;
        if (smp > 0) decoded_frames++; else dropped += info.frame_bytes;
        size_t c = info.frame_bytes;
        memmove(win, win + c, winlen - c); winlen -= c;
        if (fed >= n && winlen == 0) break;
        if (fed >= n && info.frame_bytes > 0 && smp == 0 && winlen == (size_t)info.frame_bytes) break;
    }
    printf("  chunk=%5zu [%s]: decoded_frames=%zu dropped_silent_bytes=%zu first_audio_frame_idx=%d\n",
           chunk, tag, decoded_frames, dropped, first_lock);
}

/* distinguish: does find_frame return "insufficient" (off==len, no garbage) vs "skipped garbage"? */
static void classify(const uint8_t *src, size_t n)
{
    int k;
    { int ffb=0,fs=0; mp3d_find_frame(src,(int)n,&ffb,&fs); k=ffb; }
    printf("  k=%d, minimum lock length = 2k+5 = %d (no padding)\n", k, 2*k+5);
    size_t lens[] = {200, 512, 700, 786, 787, 1024};
    for (size_t i=0;i<sizeof(lens)/sizeof(lens[0]);i++)
    {
        size_t len = lens[i] < n ? lens[i] : n;
        int ffb=0,fs=0;
        int off = mp3d_find_frame(src,(int)len,&ffb,&fs);
        const char *verdict;
        if (fs) verdict = "FRAME LOCKED (decodable)";
        else if (off == 0) verdict = "candidate at 0 but unproven";
        else if ((size_t)off == len) verdict = "INSUFFICIENT: returned whole buffer, frame_size=0 (data not yet enough)";
        else verdict = "consumed leading garbage then gave up";
        printf("   len=%4zu -> off=%4d fs=%3d ffb=%4d : %s\n", len, off, fs, ffb, verdict);
    }
}

int main(int argc,char**argv)
{
    size_t n; uint8_t *b = readfile(argv[1],&n);
    printf("== find_frame classification (insufficient vs consumed) ==\n");
    classify(b,n);
    printf("== naive fixed-chunk streaming (frame_bytes dropped each call) ==\n");
    sim(b,n,256,"256B"); sim(b,n,512,"512B"); sim(b,n,768,"768B");
    sim(b,n,1024,"1KiB"); sim(b,n,4096,"4KiB"); sim(b,n,16384,"16KiB");
    free(b);
    return 0;
}
