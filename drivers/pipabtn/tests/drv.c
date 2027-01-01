#include "../pipabtn.c"
LONGLONG clk; PDEVICE_OBJECT newdev; int held; IO_WORKITEM_ROUTINE*wq; PDEVICE_OBJECT wqd; DEVICE_OBJECT lower; ULONG trial; int saves,pmicdead,refuse; unsigned char phys;
static ULONG core[0x500],obs[0x4000]; PVOID mapit(LONGLONG a){return a==SPMI_CORE?(PVOID)core:(PVOID)obs;}
ULONG rd(volatile ULONG*p){ if(p>=obs&&p<obs+0x4000){ long o=((char*)p-(char*)obs)&0x7f; if(o==8)return pmicdead?0:1; if(o==0x18)return (phys&1)|((phys&4)>>1);} return *p; }
void wr(volatile ULONG*p,ULONG v){*p=v;}
// lower device = hidinterrupt: holds read requests, flips bits
static PIRP lq[16]; static int ln; static unsigned char bits; static int backlog; static unsigned char bl[64];
static void lcancel(PIRP i){ int k; for(k=0;k<ln;k++) if(lq[k]==i){ for(;k<ln-1;k++)lq[k]=lq[k+1]; ln--; i->pend=0; i->IoStatus.Status=STATUS_CANCELLED; i->IoStatus.Information=0; IoCompleteRequest(i,0); return; } }
static void lkick(void){ while(ln&&backlog){ PIRP i=lq[0]; int k; for(k=0;k<ln-1;k++)lq[k]=lq[k+1]; ln--; unsigned char b=bl[0]; for(k=0;k<backlog-1;k++)bl[k]=bl[k+1]; backlog--; i->pend=0; ((PUCHAR)i->UserBuffer)[0]=1; ((PUCHAR)i->UserBuffer)[1]=b; i->IoStatus.Status=0; i->IoStatus.Information=2; IoCompleteRequest(i,0);} }
static void edge(unsigned char b){ bits^=b; bl[backlog++]=bits; lkick(); }
NTSTATUS IoCallDriver(PDEVICE_OBJECT d,PIRP i){ assert(!held); i->cur--; i->S[i->cur].Dev=d; if(d!=&lower) return d->Drv->MajorFunction[i->S[i->cur].MajorFunction](d,i);
  if(i->S[i->cur].MajorFunction==IRP_MJ_INTERNAL_DEVICE_CONTROL){ if(refuse&&i->ctx==0){ i->IoStatus.Status=STATUS_NOT_SUPPORTED; IoCompleteRequest(i,0); return STATUS_NOT_SUPPORTED; } i->pend=1; i->cancelfn=lcancel; assert(ln<16); lq[ln++]=i; lkick(); return STATUS_PENDING; }
  i->IoStatus.Status=0; IoCompleteRequest(i,0); return 0; }
static void client_done(PIRP i);
void IoCompleteRequest(PIRP i,int b){ (void)b; assert(!held); assert(!i->done); while(i->cur<i->top){ IO_STACK_LOCATION*s=&i->S[i->cur]; IO_COMPLETION_ROUTINE*c=s->Cr; PVOID cc=s->Cc; s->Cr=NULL; i->cur++; if(c&&c(NULL,i,cc)==STATUS_MORE_PROCESSING_REQUIRED) return; } i->done=1; if(i->ctx) client_done(i); }
int IoCancelIrp(PIRP i){ i->cancel=1; if(i->pend) i->cancelfn(i); return 1; }
PIRP IoAllocateIrp(CCHAR n,int q){ PIRP i=calloc(1,sizeof(*i)); (void)q; i->top=i->cur=n; return i; }
// client = hidclass: always two reads outstanding, re-sends inside the completion
static PDEVICE_OBJECT flt; static unsigned char last; static int presses[3],rel[3],stopc,failed; static unsigned char cb[2][8]; static PIRP ci[2];
static void csend(int k){ PIRP i=ci[k]; i->cur=i->top; i->done=0; i->UserBuffer=cb[k]; IO_STACK_LOCATION*s=&i->S[i->cur-1]; memset(s,0,sizeof*s); s->MajorFunction=IRP_MJ_INTERNAL_DEVICE_CONTROL; s->Parameters.DeviceIoControl.IoControlCode=IOCTL_HID_READ_REPORT; s->Parameters.DeviceIoControl.OutputBufferLength=2; IoCallDriver(flt,i); }
static void client_done(PIRP i){ int k=(int)(size_t)i->ctx-1,b; if(i->IoStatus.Status){failed++;return;} assert(i->IoStatus.Information==2&&cb[k][0]==1); unsigned char v=cb[k][1]; for(b=0;b<3;b++){ if((v&~last)>>b&1)presses[b]++; if((last&~v)>>b&1)rel[b]++; } last=v; if(!stopc) csend(k); }
static void tick(void){ clk+=1500000; EXT*x=flt->DeviceExtension; if(x->T.on){x->T.on=0;x->D.f(&x->D,x->D.c,NULL,NULL);} if(wq){IO_WORKITEM_ROUTINE*w=wq;wq=NULL;w(wqd,NULL);} }
static void pnp(int m){ PIRP i=IoAllocateIrp(flt->StackSize,0); i->S[i->cur-1].MajorFunction=IRP_MJ_PNP; i->S[i->cur-1].MinorFunction=m; IoCallDriver(flt,i); assert(i->done); free(i); }
int main(void){ int run; long taps=0; srand(3); core[0x240+5]=0x008<<8; 
 for(run=0;run<400;run++){ DRIVER_OBJECT d; memset(&d,0,sizeof d); void*ex=calloc(1,64); d.DriverExtension=ex; WCHAR rb[]=L"\\R"; UNICODE_STRING u={4,0,rb}; lower.StackSize=2; ln=backlog=0; bits=last=phys=0; stopc=failed=0; wq=NULL; memset(presses,0,sizeof presses); memset(rel,0,sizeof rel); trial=run%5==0?1:0; refuse=(run%7==6); pmicdead=(run%7==5); if(run%11==10)trial=2; int guard=trial==2;
  assert(!DriverEntry(&d,&u)); 
  // find the new device: IoCreateDevice keeps it in d via Drv; grab through wrapper
  assert(!d.DriverExtension->AddDevice(&d,&lower)); flt=newdev; EXT*x=flt->DeviceExtension;
  assert(x->Apid==5); if(run%5==0&&!guard)assert(trial==2);
  pnp(IRP_MN_START_DEVICE); for(int k=0;k<2;k++){ ci[k]=IoAllocateIrp(flt->StackSize,0); ci[k]->ctx=(void*)(size_t)(k+1); csend(k);} int exp[3]={0},loss=!(refuse||pmicdead||guard);
  for(int t=0;t<60;t++){ int b=rand()%3,m=(loss&&b!=1)?rand()%5:0; unsigned char v=1<<b; taps++; exp[b]++; clk+=50000000;
   phys|=v; if(m==0||m==1||m==2) edge(v); if(m!=3&&rand()%3==0){tick();} phys&=~v; if(m!=1) edge(v); if(m==4){} tick(); tick(); 
   if(loss&&(b!=1)) assert(!(last&v)); if(rand()%50==0){ IoCancelIrp(lq[0]?lq[0]:ci[0]); if(failed){ failed=0; for(int k=0;k<2;k++) if(ci[k]->done) csend(k);} } }
  for(int b=0;b<3;b++) if(presses[b]!=exp[b]){ printf("run %d button %d: %d of %d (refuse %d dead %d guard %d)\n",run,b,presses[b],exp[b],refuse,pmicdead,guard); return 1; }
  if(refuse) assert(x->Pass||guard); stopc=1; if(run%2){ for(int k=0;k<2;k++) if(ci[k]->pend) IoCancelIrp(ci[k]); pnp(IRP_MN_SURPRISE_REMOVAL);} else if(refuse||guard) for(int k=0;k<2;k++) if(ci[k]->pend) IoCancelIrp(ci[k]);
  tick(); pnp(IRP_MN_REMOVE_DEVICE); assert(ci[0]->done&&ci[1]->done&&!held&&!ln&&flt->deleted); free(ci[0]);free(ci[1]);free(flt->DeviceExtension);free(flt);free(ex); }
 printf("driver code: %ld taps in %d device lifetimes, every tap arrived once, nothing stuck, nothing left behind\n",taps,run); return 0; }
