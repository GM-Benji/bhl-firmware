/* Host simulation of the scanner beeper: the real duo.c + beeper.c with a fake radio (world.h). */
#include "world.h"
#include "beeper.h"
/* NEW: 0-10 s on the desk, 10-18 s sky calibration, then turning slowly (one turn per 24 s) */
int main(int argc,char**argv){
  srand(1); duo_role=ROLE_MASTER; duo_init(); duo_view_t v; beeper_t b={0}; bool was=false;
  world_dir=1; uint32_t last_beep=0; int nbeep=0, fast=0;
  for (T=1; T<130000; T++){
    if (T==10000){ world_sky=1; duo_calibrate(); }
    if (T>12000 && world_sky && v.cal_state!=1){ world_sky=0; printf("t=%.2fs calibration finished, operator lowers the antenna\n",T/1000.0); }
    imu_yaw = T<22000 ? 45 : fmodf((T-22000)*360.0f/24000+45, 360);   /* desk: pointing at nothing (45 deg) */
    world_tick(); if(T%5==0) duo_poll(T);
    if(T%10) continue;
    duo_get_view(&v);
    bool live = v.has_tgt && !isnan(v.diff) && v.d_age < 2500 && v.cal_state != 1;
    bool on = beeper_step(&b, T, live, v.diff, v.thr, v.tgt_id);
    if (on && !was){ nbeep++;
      int per=T-last_beep; if(per<300) fast++;
      static uint32_t lastprint; if(T-lastprint>400){ printf("t=%6.2fs beep: target=%-7s diff=%+5.1f thr=%.1f yaw=%3.0f period=%d\n",T/1000.0,v.tgt_name,v.diff,v.thr,imu_yaw,beeper_period(v.diff,v.thr)); lastprint=T; }
      last_beep=T; }
    was=on;
  }
  printf("total beeps %d, beeps <300ms apart %d\n",nbeep,fast);
}
