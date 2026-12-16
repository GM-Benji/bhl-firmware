#include <stdio.h>
#include <stdlib.h>
#include <setjmp.h>
#include <string.h>
#include "common.h"
static uint32_t T; static jmp_buf done; static uint32_t END;
uint32_t now_ms(void){return T;}
/* script: list of [start,end) press intervals (ms); bouncing for 4 ms at each edge */
static int npr; static uint32_t pr[32][2];
int gpio_get_level(int p){ for(int i=0;i<npr;i++){ uint32_t a=pr[i][0],b=pr[i][1];
    if((T>=a&&T<a+4)||(T>=b&&T<b+4)) return rand()&1;  /* contact bounce */
    if(T>=a&&T<b) return 0; } return 1; }
void vTaskDelay(uint32_t ms){ T+=ms; if(T>=END) longjmp(done,1); }
static char log_[512];
#define EV(...) do{ char b[80]; snprintf(b,80,__VA_ARGS__); strcat(log_,b); strcat(log_," "); }while(0)
static bool q;
void duo_button(void){EV("MODE");} void duo_calibrate(void){EV("CAL");} void duo_learn(void){EV("LEARN");}
bool fx_quiet(void){return q;} void fx_set_quiet(bool x){q=x;EV(x?"QUIET":"LOUD");} void fx_chirp(int n){}
void button_init(void); static void (*task)(void*);
#include "button.c"
static void run(const char*name, const char*expect, int n, const uint32_t (*p)[2], uint32_t end){
  static bool init; npr=0; END=T+11000; if(!setjmp(done)) button_task(NULL);   /* idle: any open menu times out */
  log_[0]=0; npr=n; memcpy(pr,p,n*sizeof*p); END=T+end;
  for(int i=0;i<n;i++){pr[i][0]+=T; pr[i][1]+=T;}
  if(!init){ init=true; }
  if(!setjmp(done)) button_task(NULL);
  
  printf("%-46s -> %-22s %s\n", name, log_, strcmp(log_,expect)?"FAIL (want ":"ok"); if(strcmp(log_,expect)) printf("   want: %s\n",expect);
}
int main(void){
  T=1000;
  { uint32_t p[][2]={{100,250}}; run("short click","MODE ",1,p,1500); }
  { uint32_t p[][2]={{100,2600}}; run("hold 2.5 s (menu), no click","",1,p,3000); }
  { uint32_t p[][2]={{100,2600},{3000,3150}}; run("hold, 1 click","QUIET ",2,p,5000); }
  { uint32_t p[][2]={{100,2600},{3000,3150},{3400,3550}}; run("hold, 2 clicks 250 ms apart","CAL ",3,p,6000); }
  { uint32_t p[][2]={{100,2600},{3000,3150},{4400,4550}}; run("hold, click, 1.25 s pause, click","LOUD MODE ",3,p,7000); }
  { uint32_t p[][2]={{100,2600},{3000,3100},{3300,3400},{3600,3700}}; run("hold, 3 clicks","LEARN ",4,p,6000); }
  { uint32_t p[][2]={{100,2600},{3000,5600},{6000,6150}}; run("hold, hold again (close), click","MODE ",3,p,7500); }
  { uint32_t p[][2]={{100,2600},{13000,13150}}; run("hold, 11 s nothing (timeout), click","MODE ",2,p,14500); }
  { uint32_t p[][2]={{100,1800}}; run("1.7 s press (too long for click, < hold)","",1,p,2500); }
}
