#define _POSIX_C_SOURCE 199309L
#include "../src/textclean/clean.h"
#include <stdio.h>
#include <stdlib.h>
#include <time.h>
static double now(void){struct timespec t;clock_gettime(CLOCK_MONOTONIC,&t);return t.tv_sec+t.tv_nsec/1e9;}
static double run(const uint8_t*in,size_t n){
    tc_ctx c;tc_ctx_init(&c);double best=1e9;
    for(int r=0;r<7;r++){tc_ctx_reset(&c);double t0=now();tc_ctx_feed(&c,in,n);tc_ctx_finish(&c);
        double t1=now();if(t1-t0<best)best=t1-t0;}
    tc_ctx_free(&c);return n/best/1e6;
}
static void put2(uint8_t**p,uint32_t cp){uint8_t b[4];int k=tc_utf8_encode(cp,b);memcpy(*p,b,k);*p+=k;}
int main(void){
    size_t n=16*1024*1024; uint8_t*buf=malloc(n*2);
    /* ordered: same ccc marks (230) repeated -> never needs reordering */
    uint8_t*q=buf; size_t used;
    {uint8_t*s=q;
     while((size_t)(q-buf)<n){put2(&q,'e');for(int k=0;k<8;k++)put2(&q,0x301);} used=q-buf;
     printf("ordered (ccc 230 x8) : %7.1f MB/s\n",run(buf,used));}
    /* strictly increasing ccc */
    {static const uint32_t inc[]={0x327,0x300,0x313,0x302,0x323};/* 6,230,216,230,220 not sorted */
     q=buf;while((size_t)(q-buf)<n){put2(&q,'e');for(int k=0;k<8;k++)put2(&q,0x300+k%1);}used=q-buf;
     printf("single mark per base: %7.1f MB/s\n",run(buf,used));}
    /* reordering: descending ccc -> every segment needs sort */
    {static const uint32_t desc[]={0x327,0x323,0x313,0x308,0x302,0x301,0x300};
     q=buf;while((size_t)(q-buf)<n){put2(&q,'e');for(int k=0;k<7;k++)put2(&q,desc[k]);}used=q-buf;
     printf("descending (reorder) : %7.1f MB/s\n",run(buf,used));}
    /* mixed random ccc (the original storm shape) */
    {static const uint32_t m[]={0x300,0x301,0x302,0x308,0x313,0x323,0x327};
     unsigned st=3;q=buf;
     while((size_t)(q-buf)<n){put2(&q,'e');int k=2+(st=(st*1103515245+12345)&0x7fffffff)%12;
       for(int j=0;j<k;j++){st=(st*1103515245+12345)&0x7fffffff;put2(&q,m[st%7]);}}
     used=q-buf;printf("random ccc storm     : %7.1f MB/s\n",run(buf,used));}
    free(buf);return 0;
}
