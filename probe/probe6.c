#define MINIMP3_IMPLEMENTATION
#include "../minimp3.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
static uint8_t *readfile(const char *p, size_t *n){FILE*f=fopen(p,"rb");fseek(f,0,2);long z=ftell(f);fseek(f,0,0);uint8_t*b=malloc(z);fread(b,1,z,f);fclose(f);*n=z;return b;}
int main(int argc,char**argv)
{
    size_t n; uint8_t *src=readfile(argv[1],&n);
    size_t L = 600; /* below 787 lock threshold */

    /* A: pure prefix, no garbage */
    int ffb=0,fs=0; int off=mp3d_find_frame(src,(int)L,&ffb,&fs);
    printf("pure prefix  len=%zu: off=%d fs=%d  -> off==len? %s (nothing skippable; WAIT)\n",
           L, off, fs, off==(int)L?"YES":"no");

    /* B: 23 garbage bytes + same-length usable prefix (total 623) */
    uint8_t *g=malloc(23+L); for(int i=0;i<23;i++)g[i]=(uint8_t)(i*7+3); memcpy(g+23,src,L);
    ffb=0;fs=0; off=mp3d_find_frame(g,23+(int)L,&ffb,&fs);
    printf("garbage+prefix len=%d: off=%d fs=%d -> off==23 garbage, rest unprovable (mixed)\n",23+(int)L,off,fs);

    /* C: garbage alone (no mp3 anywhere), same length */
    uint8_t *z=malloc(L); for(size_t i=0;i<L;i++)z[i]=(uint8_t)(i*7+3);
    ffb=0;fs=0; off=mp3d_find_frame(z,(int)L,&ffb,&fs);
    printf("garbage only len=%zu: off=%d fs=%d -> off==len, fs=0 (indistinguishable from A at API)\n",L,off,fs);

    /* D: what decode_frame reports to the caller in A vs C */
    mp3dec_t d; mp3dec_init(&d); mp3dec_frame_info_t info; memset(&info,0,sizeof(info));
    short pcm[MINIMP3_MAX_SAMPLES_PER_FRAME];
    int sA=mp3dec_decode_frame(&d,src,(int)L,pcm,&info);
    printf("decode A: smp=%d frame_bytes=%d (caller told to DROP these %d lockable bytes)\n",sA,info.frame_bytes,info.frame_bytes);
    mp3dec_init(&d); memset(&info,0,sizeof(info));
    int sC=mp3dec_decode_frame(&d,z,(int)L,pcm,&info);
    printf("decode C: smp=%d frame_bytes=%d (genuine garbage; drop is correct)\n",sC,info.frame_bytes);
    free(g);free(z);free(src);
    return 0;
}
