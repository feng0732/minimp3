#define MINIMP3_IMPLEMENTATION
#include "../minimp3.h"
#include <stdio.h>
#include <stdlib.h>
static uint8_t *readfile(const char *p, size_t *n){FILE*f=fopen(p,"rb");fseek(f,0,2);long z=ftell(f);fseek(f,0,0);uint8_t*b=malloc(z);fread(b,1,z,f);fclose(f);*n=z;return b;}
int main(int argc,char**argv){
 size_t n;uint8_t*b=readfile(argv[1],&n);
 int ffb=0,fs=0; mp3d_find_frame(b,(int)n,&ffb,&fs);
 int k=ffb;
 printf("k=%d first inclpad=%d  scan 2k..2k+6:\n",k,fs);
 for(int L=2*k;L<=2*k+6;L++){int a=0,s=0;int o=mp3d_find_frame(b,L,&a,&s);
   printf("  L=%d (2k+%d): off=%d fs=%d ffb=%d%s\n",L,L-2*k,o,s,a,s?" LOCK":"");}
 /* verify on-disk frame spacing from first 5 real headers */
 printf("first header positions: ");int cnt=0;
 for(size_t i=0;i+4<=n&&cnt<5;i++){
   if(b[i]==0xFF&&(b[i+1]&0xF0)==0xF0&&((b[i+2]&0xF0)==0)&&(b[i+1]&0x06)==0x02){
     printf("%zu(pad=%d) ",i,b[i+2]&2);cnt++;}}
 printf("\n");
 free(b);return 0;}
