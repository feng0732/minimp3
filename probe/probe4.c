#define MINIMP3_IMPLEMENTATION
#include "../minimp3.h"
#include "../minimp3_ex.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static uint8_t *readfile(const char *p, size_t *n){FILE*f=fopen(p,"rb");fseek(f,0,2);long z=ftell(f);fseek(f,0,0);uint8_t*b=malloc(z);fread(b,1,z,f);fclose(f);*n=z;return b;}

static int g_cb;
/* replicate the test's frames_iterate_cb: pass frame_size (isolated frame) */
static int cb_isolated(void *ud, const uint8_t *frame, int frame_size, int ffb,
                       size_t buf_size, uint64_t offset, mp3dec_frame_info_t *info)
{
    mp3dec_t *d = ud; (void)buf_size;
    short pcm[MINIMP3_MAX_SAMPLES_PER_FRAME];
    int smp = mp3dec_decode_frame(d, frame, frame_size, pcm, info);
    if (g_cb < 4)
        printf("  isolated cb#%d off=%llu frame_size=%d ffb=%d buf_size=%zu -> smp=%d consumed=%d\n",
               g_cb, (unsigned long long)offset, frame_size, ffb, buf_size, smp, info->frame_bytes);
    g_cb++;
    return 0;
}

/* better callback: pass full remaining buf_size so locking can see next headers */
static int cb_full(void *ud, const uint8_t *frame, int frame_size, int ffb,
                   size_t buf_size, uint64_t offset, mp3dec_frame_info_t *info)
{
    mp3dec_t *d = ud; (void)frame_size;
    short pcm[MINIMP3_MAX_SAMPLES_PER_FRAME];
    int smp = mp3dec_decode_frame(d, frame, (int)buf_size, pcm, info);
    if (g_cb < 4)
        printf("  full     cb#%d off=%llu frame_size=%d ffb=%d buf_size=%zu -> smp=%d consumed=%d\n",
               g_cb, (unsigned long long)offset, frame_size, ffb, buf_size, smp, info->frame_bytes);
    g_cb++;
    return 0;
}

int main(int argc, char**argv)
{
    size_t n; uint8_t *buf = readfile(argv[1], &n);
    printf("== iterate with ISOLATED frame buffers (test driver style) ==\n");
    { mp3dec_t d; mp3dec_init(&d); g_cb=0;
      mp3dec_iterate_buf(buf, n, cb_isolated, &d);
      printf("  callbacks=%d\n", g_cb); }
    printf("== iterate with FULL remaining buffers ==\n");
    { mp3dec_t d; mp3dec_init(&d); g_cb=0;
      mp3dec_iterate_buf(buf, n, cb_full, &d);
      printf("  callbacks=%d\n", g_cb); }

    printf("== ex_open_buf indexing on free format ==\n");
    { mp3dec_ex_t ex; memset(&ex,0,sizeof(ex));
      int r = mp3dec_ex_open_buf(&ex, buf, n, MP3D_SEEK_TO_SAMPLE);
      printf("  open rc=%d indexed frames=%zu ex.samples=%llu vbrtag=%d ffb=%d\n",
             r, ex.index.num_frames, (unsigned long long)ex.samples, ex.vbr_tag_found, ex.free_format_bytes);
      size_t total=0,cnt=0; mp3d_sample_t *f; mp3dec_frame_info_t fi;
      while (1){ size_t got = mp3dec_ex_read_frame(&ex,&f,&fi,MINIMP3_MAX_SAMPLES_PER_FRAME);
        if(!got){ printf("  read_frame stop: last_error=%d after %zu samples/%zu frames\n",ex.last_error,total,cnt); break;}
        total+=got; cnt++;
        if(cnt<=2) printf("  frame#%zu got=%zu hz=%d\n",cnt,got,fi.hz);
        if(cnt>1000){printf("  runaway guard\n");break;} }
      mp3dec_ex_close(&ex);
    }
    free(buf);
    return 0;
}
