#define MINIMP3_IMPLEMENTATION
#include "../minimp3.h"
#include <stdio.h>
#include <string.h>
int main(void)
{
    uint8_t b[391]; memset(b, 0, sizeof(b));
    b[0]=0xFF; b[1]=0xFB; b[2]=0x00; b[3]=0x00;
    mp3dec_t d; mp3dec_init(&d);
    mp3dec_frame_info_t info; memset(&info,0,sizeof(info));
    short pcm[MINIMP3_MAX_SAMPLES_PER_FRAME];
    int smp = mp3dec_decode_frame(&d, b, (int)sizeof(b), pcm, &info);
    printf("single free frame exact-fill: smp=%d frame_bytes=%d ffb=%d\n",
           smp, info.frame_bytes, d.free_format_bytes);

    uint8_t b2[392]; memset(b2, 0, sizeof(b2));
    memcpy(b2, b, 4);
    mp3dec_init(&d); memset(&info,0,sizeof(info));
    smp = mp3dec_decode_frame(&d, b2, (int)sizeof(b2), pcm, &info);
    printf("single free frame +1 byte:    smp=%d frame_bytes=%d ffb=%d\n",
           smp, info.frame_bytes, d.free_format_bytes);

    uint8_t b3[417]; memset(b3, 0, sizeof(b3));
    b3[0]=0xFF; b3[1]=0xFB; b3[2]=0x90; b3[3]=0x00;
    mp3dec_init(&d); memset(&info,0,sizeof(info));
    smp = mp3dec_decode_frame(&d, b3, (int)sizeof(b3), pcm, &info);
    printf("single non-free exact-fill:   smp=%d frame_bytes=%d\n", smp, info.frame_bytes);
    return 0;
}
