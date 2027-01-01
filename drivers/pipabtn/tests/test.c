#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifdef V1
#include "btncore_v1.h"
#define REP(s,x,ok,t,r) BtnOnReport(s,x,ok,t,r)
#define POLL(s,ok,t,o) BtnOnPoll(s,ok,t,o)
#else
#include "../btncore.h"
#define REP(s,x,ok,t,r) BtnOnReport(s,x,ok,t,now,r)
#define POLL(s,ok,t,o) BtnOnPoll(s,ok,t,now,o)
#endif
// timeline in ms: real press/release, each edge delivered after a delay, late, or lost; poll every 150 ms while out != 0
int main(void){ long taps=0,wrong=0,stuck=0,late=0,lost=0,longbad=0; srand(7); unsigned now=0xFFFFF000u; /* crosses the 32 bit wrap */
 for(int run=0;run<3000;run++){ BTN_CORE s; memset(&s,0,sizeof s); unsigned char x=0,last=0;
  for(int t=0;t<100;t++){ unsigned char b=(rand()&1)?1:4; int hold=(rand()%10==0)?2000+rand()%3000:20+rand()%400, m=rand()%10; int dp=rand()%8,dr=rand()%8;
   if(m==6) dr=rand()%290;            /* release edge late, around and after the poll */
   if(m==7) dr=-1; if(m==8){dp=-1;} if(m==9){ dp=hold+rand()%5; dr=-1; }  /* release lost, press lost, merged into one late edge */
   if(m==6)late++; if(m>=7)lost++; taps++; int presses=0,poll=-1; unsigned start=now; int lastdown=-1;
   for(int ms=0;ms<hold+2500;ms++){ now=start+ms; unsigned char real=ms<hold?b:0,r[2],o; int n=0;
    #define DEL(v) do{unsigned char v_=(v); if((v_&b)&&!(last&b)){presses++;} if(!(v_&b)&&(last&b)) lastdown=ms; last=v_;}while(0)
    if(ms==dp||(dr>=0&&ms==hold+dr)){ x^=b; n=REP(&s,x,1,real,r); for(int i=0;i<n;i++)DEL(r[i]); }
    if(poll==ms){ poll=-1; if(POLL(&s,1,real,&o)) DEL(o); }
    if(poll<0&&(s.out&BTN_MASK)) poll=ms+150; }
   if(presses!=1) wrong++; if(last) stuck++; if(m<7&&hold>=2000&&lastdown<hold) longbad++; now+=1; } }
 printf("taps %ld (release late %ld, signals lost %ld): wrong count %ld, stuck %ld, long press cut short %ld\n",taps,late,lost,wrong,stuck,longbad); return wrong||stuck||longbad; }
