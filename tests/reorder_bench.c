#define _POSIX_C_SOURCE 199309L
#include "../src/textclean/clean.h"
#include <stdio.h>
#include <stdlib.h>
#include <time.h>
static double now(void){struct timespec t;clock_gettime(CLOCK_MONOTONIC,&t);return t.tv_sec+t.tv_nsec/1e9;}
static void put2(uint8_t**p,uint32_t cp){uint8_t b[4];int k=tc_utf8_encode(cp,b);memcpy(*p,b,k);*p+=k;}
static double run(const uint8_t*in,size_t n){
    tc_ctx c;tc_ctx_init(&c);double best=1e9;
    for(int r=0;r<7;r++){tc_ctx_reset(&c);double t0=now();tc_ctx_feed(&c,in,n);tc_ctx_finish(&c);
        double t1=now();if(t1-t0<best)best=t1-t0;}
    tc_ctx_free(&c);return n/best/1e6;
}
int main(void){
    /* marks spanning distinct ccc classes, shuffled so canonical reordering
     * is genuinely required on every base's group */
    static const uint32_t marks[]={0x327/*ccc6*/,0x300/*230*/,0x313/*216*/,
        0x302/*230*/,0x323/*220*/,0x345/*240*/,0x301/*230*/,0x308/*230*/};
    size_t cap=32*1024*1024; uint8_t*buf=malloc(cap*2);
    /* one giant combining storm on a single base: million-scale stacking */
    {uint8_t*q=buf;put2(&q,'e');
     unsigned st=5;
     while((size_t)(q-buf)<cap){st=(st*1103515245+12345)&0x7fffffff;put2(&q,marks[st%8]);}
     printf("single-base million storm : %7.1f MB/s\n",run(buf,q-buf));}
    /* many small reordered groups (web-like density) */
    {uint8_t*q=buf;unsigned st=9;
     while((size_t)(q-buf)<cap){put2(&q,'e');
       int k=2+(st=(st*1103515245+12345)&0x7fffffff)%10;
       for(int j=0;j<k;j++){st=(st*1103515245+12345)&0x7fffffff;put2(&q,marks[st%8]);}}
     printf("many small reordered grps : %7.1f MB/s\n",run(buf,q-buf));}
    /* already-ordered marks (best case, no reorder work) */
    {uint8_t*q=buf;
     while((size_t)(q-buf)<cap){put2(&q,'e');for(int k=0;k<8;k++)put2(&q,0x300);}
     printf("already-ordered groups    : %7.1f MB/s\n",run(buf,q-buf));}
    free(buf);return 0;
}
