/* Shared host-sim world: fake radio + UART for duo.c (master role). */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include "common.h"
uint32_t T; uint32_t now_ms(void){return T;}
volatile float imu_yaw, imu_pitch, imu_roll; volatile bool imu_print;
bool imu_present(void){return true;}
static int set_role_dummy;
static uint8_t cur_ch = 1;
uint8_t xt_channel(void){return cur_ch;} bool xt_hopping(void){return false;}
bool xt_target(uint8_t *m){return false;} uint8_t xt_target_ch(void){return 0;}
void xt_set_channel(uint8_t c){cur_ch=c;} void xt_set_ble_only(bool on){}
const char *xt_ble_name(void){return "OFIARA";} void xt_follow(uint8_t c,const uint8_t*m){}
static uint8_t ign[128][6]; static int nign;
bool xt_ignored(const uint8_t*m){for(int i=0;i<nign;i++)if(!memcmp(ign[i],m,6))return true;return false;}
bool xt_ignore_add(const uint8_t*m){if(xt_ignored(m)||nign>=128)return false;memcpy(ign[nign++],m,6);return true;}
void xt_ignore_save(void){}
void ble_scan_params(int a,int b){} void ble_scan_enable(bool on){}
static char rxq[1<<16]; static int rxn;
int uart_write_bytes(int p,const void*b,size_t n){return n;}
int uart_read_bytes(int p,void*b,size_t n,int to){int k=rxn<(int)n?rxn:(int)n;memcpy(b,rxq,k);memmove(rxq,rxq+k,rxn-k);rxn-=k;return k;}
static void slave_send(const char*pl){uint8_t ck=0;for(const char*p=pl;*p;p++)ck^=*p;rxn+=sprintf(rxq+rxn,"%s*%02X\n",pl,ck);}
static double gauss(void){double u=(rand()+1.0)/(RAND_MAX+2.0),v=(rand()+1.0)/(RAND_MAX+2.0);return sqrt(-2*log(u))*cos(2*M_PI*v);}
typedef struct { const char *nm; uint8_t mac[6]; int ch, ap; float m, s, rate, burst_rate; int burst_every, burst_len; float bearing; } dev_t2;
/* phone far away, laptop that sends short bursts (sync, updates), router */
static dev_t2 W[] = {
  {"phone",  {0x12,0x34,0x56,0,0,1}, 6, 0, -74, -72, 4, 0, 0, 0, 90},
  {"laptop", {0x12,0x34,0x56,0,0,2}, 1, 0, -50, -48, 0.3, 40, 25000, 2000, 200},
  {"pc",     {0x12,0x34,0x56,0,0,3}, 11,0, -60, -57, 1, 30, 17000, 1500, 300},
  {"router", {0x12,0x34,0x56,0,0,4}, 1, 1, -42, -40, 10, 0, 0, 0, 0},
};
#define NW (int)(sizeof(W)/sizeof(W[0]))
static float sky_bias;
int world_dir = 0, world_sky = 0;   /* 1: master RSSI follows the antenna pattern vs imu_yaw; sky: everything off-beam */
static float master_rssi(dev_t2 *d){
  if (!world_dir) return d->m + sky_bias;
  float dm;
  if (world_sky) dm = -4;
  else { float a=(imu_yaw-d->bearing)*M_PI/180; float c=(1+cosf(a))/2; dm = -3 + 12*c*c; }   /* +9 facing, -3 away (measured) */
  return d->s + dm; }
static void world_tick(void)
{
  for (int i=0;i<NW;i++){ dev_t2*d=&W[i];
    float r=d->rate; if(d->burst_every && T%d->burst_every < (uint32_t)d->burst_len) r=d->burst_rate;
    if(d->ch!=cur_ch || (rand()/(double)RAND_MAX) > r/1000.0) continue;
    ev_t e; memset(&e,0,sizeof e); e.kind=EV_WIFI; e.ch=cur_ch; memcpy(e.a2,d->mac,6); e.ssid_len=-1;
    if(d->ap){e.fc0=0x80; e.ssid_len=4; strcpy(e.ssid,"home");} else e.fc0=0x08|(0<<4), e.fc1=0x01;   /* data to-DS */
    e.rssi=(int8_t)lround(master_rssi(d)+2*gauss()); e.ms=T; duo_wifi(&e);
    char b[64]; sprintf(b,"W,%02x%02x%02x%02x%02x%02x,%d",d->mac[0],d->mac[1],d->mac[2],d->mac[3],d->mac[4],d->mac[5],(int)lround(d->s+2*gauss()));
    slave_send(b);
  }
}
