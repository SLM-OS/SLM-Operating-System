#include <stdio.h>
#include <string.h>
#include <stdint.h>
#include <stdbool.h>
#include "mrq.h"
#include "ivc.h"
int mrq_init(uintptr_t,uintptr_t);
int mrq_send(uint32_t,const void*,uint32_t,void*,uint32_t,int32_t*);
static _Alignas(8) uint8_t tx[4096], rx[4096];
#define R(b,o) (*(volatile uint32_t*)((b)+(o)))
static uint32_t now, delay = 5, due; static bool busy;
/* Model: consumes a request, answers after `delay` us, one frame each way. */
void timer_busy_wait_us(uint32_t us){ now += us;
  if (R(tx,4)==IVC_STATE_SYNC) { R(tx,0x40)=0; R(rx,0)=0; R(rx,4)=IVC_STATE_ACK; }
  if (!busy && R(tx,0)!=R(tx,0x40)) { busy = true; due = now + delay; }
  if (busy && now>=due && R(rx,0)==R(rx,0x40)) {
    uint32_t m=R(tx,0x80), zone; memcpy(&zone, tx+0x88+4, 4);
    R(rx,0x80)=0; R(rx,0x88)= m==27 ? 40000+1000*zone : 0xABCD0000|m;
    R(tx,0x40)++; R(rx,0)++; busy=false; } }
int hsp_ring_bpmp(void){return 0;} bool hsp_bpmp_has_notified_ccplex(void){return false;} void hsp_ack_bpmp_notification(void){}
static void temp(uint32_t z){ uint32_t q[5]={1,z}; int32_t t=0,e=0; int rc=mrq_send(MRQ_THERMAL,q,sizeof q,&t,4,&e);
  printf("zone %u: rc=%d err=%d temp=%d (model's answer for this zone: %d)%s\n",z,rc,e,t,40000+1000*z, rc==0&&t!=(int)(40000+1000*z)?"  WRONG":""); }
int main(void){ printf("init rc=%d\n", mrq_init((uintptr_t)tx,(uintptr_t)rx));
  for(int z=0;z<3;z++) temp(z);
  puts("-- one reply takes 150 ms (budget 100 ms) --"); delay=150000; temp(3); delay=5;
  puts("-- firmware answers normally again; 60 ms pass --"); timer_busy_wait_us(60000);
  for(int z=4;z<8;z++){ temp(z); timer_busy_wait_us(1000);} 
  uint32_t c=0xDEADBEEF,r=0; int32_t e=0; int rc=mrq_send(MRQ_PING,&c,4,&r,4,&e); printf("PING rc=%d reply=0x%x (model's answer: 0xabcd0000)\n",rc,r); }
