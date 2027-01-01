#pragma once
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <wchar.h>
#include <assert.h>
typedef unsigned char UCHAR,*PUCHAR,KIRQL,*PKIRQL,BOOLEAN; typedef uint32_t ULONG; typedef int32_t LONG,NTSTATUS; typedef uint64_t ULONGLONG,ULONG_PTR,SIZE_T; typedef int64_t LONGLONG; typedef wchar_t WCHAR; typedef const WCHAR *PCWSTR; typedef uint16_t USHORT; typedef char CCHAR; typedef void *PVOID,*HANDLE;
#define VOID void
#define TRUE 1
#define FALSE 0
#define REG_BINARY 3
#define REG_DWORD 4
#define REG_NONE 0
typedef union{LONGLONG QuadPart;} LARGE_INTEGER,PHYSICAL_ADDRESS; typedef struct _LE{struct _LE*Flink,*Blink;} LIST_ENTRY,*PLIST_ENTRY;
typedef struct{USHORT Length,M;WCHAR*Buffer;} UNICODE_STRING,*PUNICODE_STRING; typedef struct{int x;} OBJECT_ATTRIBUTES;
#define STATUS_SUCCESS 0
#define STATUS_PENDING 0x103
#define STATUS_TIMEOUT 0x102
#define STATUS_CANCELLED ((NTSTATUS)0xC0000120)
#define STATUS_DELETE_PENDING ((NTSTATUS)0xC0000056)
#define STATUS_NOT_SUPPORTED ((NTSTATUS)0xC00000BB)
#define STATUS_BUFFER_TOO_SMALL ((NTSTATUS)0xC0000023)
#define STATUS_NAME_TOO_LONG ((NTSTATUS)0xC0000106)
#define STATUS_INSUFFICIENT_RESOURCES ((NTSTATUS)0xC000009A)
#define STATUS_REGISTRY_IO_FAILED ((NTSTATUS)0xC000014D)
#define STATUS_MORE_PROCESSING_REQUIRED ((NTSTATUS)0xC0000016)
#define NT_SUCCESS(s) ((s)>=0)
#define UNREFERENCED_PARAMETER(x) (void)(x)
#define _IRQL_raises_(x)
#define CONTAINING_RECORD(a,t,f) ((t*)((char*)(a)-offsetof(t,f)))
#include <stddef.h>
typedef struct _DEVICE_OBJECT DEVICE_OBJECT,*PDEVICE_OBJECT; typedef struct _IRP IRP,*PIRP;
typedef NTSTATUS IO_COMPLETION_ROUTINE(PDEVICE_OBJECT,PIRP,PVOID); typedef NTSTATUS DRIVER_DISPATCH(PDEVICE_OBJECT,PIRP);
typedef struct{UCHAR MajorFunction,MinorFunction,Ctl;struct{struct{ULONG OutputBufferLength,IoControlCode;}DeviceIoControl;}Parameters;PDEVICE_OBJECT Dev;IO_COMPLETION_ROUTINE*Cr;PVOID Cc;} IO_STACK_LOCATION,*PIO_STACK_LOCATION;
struct _IRP{IO_STACK_LOCATION S[8];int cur,top,done,freed,cancel,pend;void(*cancelfn)(PIRP);PVOID UserBuffer;struct{NTSTATUS Status;ULONG_PTR Information;}IoStatus;union{struct{LIST_ENTRY ListEntry;}Overlay;}Tail;void*ctx;};
typedef struct _DRV{DRIVER_DISPATCH*MajorFunction[28];struct{NTSTATUS(*AddDevice)(struct _DRV*,PDEVICE_OBJECT);}*DriverExtension;void(*DriverUnload)(struct _DRV*);} DRIVER_OBJECT,*PDRIVER_OBJECT;
struct _DEVICE_OBJECT{PVOID DeviceExtension;PDRIVER_OBJECT Drv;int StackSize;ULONG DeviceType,Characteristics,Flags;int deleted;};
typedef NTSTATUS DRIVER_ADD_DEVICE(PDRIVER_OBJECT,PDEVICE_OBJECT); typedef NTSTATUS DRIVER_INITIALIZE(PDRIVER_OBJECT,PUNICODE_STRING);
#define IRP_MJ_MAXIMUM_FUNCTION 27
#define IRP_MJ_INTERNAL_DEVICE_CONTROL 15
#define IRP_MJ_PNP 27
#define IRP_MJ_POWER 22
#define IRP_MN_START_DEVICE 0
#define IRP_MN_REMOVE_DEVICE 2
#define IRP_MN_STOP_DEVICE 4
#define IRP_MN_SURPRISE_REMOVAL 0x17
#define IO_KEYBOARD_INCREMENT 6
#define IO_NO_INCREMENT 0
// locks: single threaded, must never nest or be held across a completion
typedef int KSPIN_LOCK; extern int held; 
#define KeInitializeSpinLock(l) (*(l)=0)
#define KeAcquireSpinLock(l,q) do{assert(!*(l));*(l)=1;held++;*(q)=0;}while(0)
#define KeReleaseSpinLock(l,q) do{assert(*(l));*(l)=0;held--;(void)(q);}while(0)
#define KeAcquireSpinLockAtDpcLevel(l) do{assert(!*(l));*(l)=1;held++;}while(0)
#define KeReleaseSpinLockFromDpcLevel(l) do{assert(*(l));*(l)=0;held--;}while(0)
typedef struct{int n,rem;} IO_REMOVE_LOCK;
#define IoInitializeRemoveLock(l,a,b,c) ((l)->n=(l)->rem=0)
static inline NTSTATUS IoAcquireRemoveLock(IO_REMOVE_LOCK*l,PVOID t){(void)t;if(l->rem)return STATUS_DELETE_PENDING;l->n++;return 0;}
static inline void IoReleaseRemoveLock(IO_REMOVE_LOCK*l,PVOID t){(void)t;assert(l->n>0);l->n--;}
static inline void IoReleaseRemoveLockAndWait(IO_REMOVE_LOCK*l,PVOID t){(void)t;l->rem=1;l->n--;if(l->n){printf("remove would hang, count %d\n",l->n);abort();}}
typedef struct{int s;} KEVENT; enum{NotificationEvent,Executive,KernelMode,DelayedWorkQueue};
#define KeInitializeEvent(e,t,v) ((e)->s=(v))
#define KeSetEvent(e,a,b) ((e)->s=1)
#define KeClearEvent(e) ((e)->s=0)
#define KeWaitForSingleObject(e,a,b,c,w) ((void)(w),(e)->s?0:STATUS_TIMEOUT)
typedef struct{int on;} KTIMER; typedef struct _KDPC{void(*f)(struct _KDPC*,PVOID,PVOID,PVOID);PVOID c;} KDPC,*PKDPC; typedef void KDEFERRED_ROUTINE(PKDPC,PVOID,PVOID,PVOID);
#define KeInitializeTimer(t) ((t)->on=0)
#define KeInitializeDpc(d,a,b) ((d)->f=(a),(d)->c=(b))
#define KeSetTimer(t,q,d) ((void)(q),(t)->on=1)
#define KeCancelTimer(t) ((t)->on=0)
#define KeFlushQueuedDpcs() 
extern LONGLONG clk;
#define KeQueryTickCount(q) ((q)->QuadPart=clk)
#define KeQueryTimeIncrement() 1
#define KeStallExecutionProcessor(x)
typedef void IO_WORKITEM_ROUTINE(PDEVICE_OBJECT,PVOID); typedef struct{PDEVICE_OBJECT d;} *PIO_WORKITEM;
static inline PIO_WORKITEM IoAllocateWorkItem(PDEVICE_OBJECT d){PIO_WORKITEM w=malloc(sizeof(*w));w->d=d;return w;}
#define IoFreeWorkItem(w) free(w)
extern IO_WORKITEM_ROUTINE*wq;extern PDEVICE_OBJECT wqd;
#define IoQueueWorkItem(w,r,q,c) (wq=(r),wqd=(w)->d)
#define IoReuseIrp(i,s) do{assert(!(i)->pend);(i)->cur=(i)->top;(i)->cancel=0;(i)->done=0;}while(0)
#define IoGetCurrentIrpStackLocation(i) (&(i)->S[(i)->cur])
#define IoGetNextIrpStackLocation(i) (&(i)->S[(i)->cur-1])
#define IoSkipCurrentIrpStackLocation(i) ((i)->cur++)
#define IoCopyCurrentIrpStackLocationToNext(i) ((i)->S[(i)->cur-1]=(i)->S[(i)->cur],(i)->S[(i)->cur-1].Cr=NULL)
#define IoSetCompletionRoutine(i,f,c,a,b,d) (IoGetNextIrpStackLocation(i)->Cr=(f),IoGetNextIrpStackLocation(i)->Cc=(c))
NTSTATUS IoCallDriver(PDEVICE_OBJECT d,PIRP i); void IoCompleteRequest(PIRP i,int b); int IoCancelIrp(PIRP i); PIRP IoAllocateIrp(CCHAR n,int q); 
#define IoFreeIrp(i) ((i)->pend?abort():free(i))
typedef struct _CSQ{void(*I)(struct _CSQ*,PIRP);void(*R)(struct _CSQ*,PIRP);PIRP(*P)(struct _CSQ*,PIRP,PVOID);void(*L)(struct _CSQ*,PKIRQL);void(*U)(struct _CSQ*,KIRQL);void(*D)(struct _CSQ*,PIRP);} IO_CSQ,*PIO_CSQ;
#define IoCsqInitialize(c,a,b,d,e,f,g) ((c)->I=a,(c)->R=b,(c)->P=d,(c)->L=e,(c)->U=f,(c)->D=g)
static inline void IoCsqInsertIrp(PIO_CSQ c,PIRP i,PVOID x){KIRQL q;(void)x;c->L(c,&q);c->I(c,i);c->U(c,q);}
static inline PIRP IoCsqRemoveNextIrp(PIO_CSQ c,PVOID x){KIRQL q;PIRP i;c->L(c,&q);i=c->P(c,NULL,x);if(i)c->R(c,i);c->U(c,q);return i;}
#define InitializeListHead(h) ((h)->Flink=(h)->Blink=(h))
#define InsertTailList(h,e) ((e)->Flink=(h),(e)->Blink=(h)->Blink,(h)->Blink->Flink=(e),(h)->Blink=(e))
#define RemoveEntryList(e) ((e)->Blink->Flink=(e)->Flink,(e)->Flink->Blink=(e)->Blink)
#define RtlZeroMemory(a,n) memset(a,0,n)
#define RtlCopyMemory(a,b,n) memcpy(a,b,n)
#define ExAllocatePool2(f,n,t) calloc(1,n)
#define ExFreePoolWithTag(p,t) free(p)
extern PDEVICE_OBJECT newdev;
#define IoCreateDevice(dr,sz,a,b,c,e,out) (*(out)=calloc(1,sizeof(DEVICE_OBJECT)),(*(out))->DeviceExtension=calloc(1,sz),(*(out))->Drv=(dr),newdev=*(out),0)
#define IoDeleteDevice(d) ((d)->deleted=1)
extern DEVICE_OBJECT lower;
#define IoAttachDeviceToDeviceStack(d,p) ((d)->StackSize=lower.StackSize+1,&lower)
#define IoDetachDevice(d)
#define MmMapIoSpaceEx(a,n,p) mapit((a).QuadPart)
PVOID mapit(LONGLONG a); ULONG rd(volatile ULONG*p); void wr(volatile ULONG*p,ULONG v);
#define MmUnmapIoSpace(a,n)
#define READ_REGISTER_ULONG(p) rd(p)
#define WRITE_REGISTER_ULONG(p,v) wr(p,v)
typedef struct{PVOID r;ULONG Flags;const WCHAR*Name;PVOID EntryContext;ULONG DefaultType;} RTL_QUERY_REGISTRY_TABLE; extern ULONG trial;extern int saves;
#define RtlQueryRegistryValues(a,p,q,c,d) (!wcscmp((q)[0].Name,L"Trial")?(*(ULONG*)(q)[0].EntryContext=trial,0):0)
#define RtlCreateRegistryKey(a,p) 0
static inline NTSTATUS RtlWriteRegistryValue(ULONG a,PCWSTR p,PCWSTR n,ULONG t,PVOID v,ULONG l){(void)a;(void)p;(void)t;(void)l;if(!wcscmp(n,L"Trial"))trial=*(ULONG*)v;else saves++;return 0;}
#define RtlInitUnicodeString(u,s)
#define InitializeObjectAttributes(a,b,c,d,e)
#define ZwOpenKey(h,a,o) 0
#define ZwFlushKey(h) 0
#define ZwClose(h)
#define PoStartNextPowerIrp(i)
enum{RTL_QUERY_REGISTRY_DIRECT=1,RTL_QUERY_REGISTRY_TYPECHECK=2,RTL_QUERY_REGISTRY_TYPECHECK_SHIFT=24,RTL_REGISTRY_ABSOLUTE=0,POOL_FLAG_NON_PAGED=0,PAGE_READWRITE=0,PAGE_NOCACHE=0,KEY_ALL_ACCESS=0,FILE_DEVICE_UNKNOWN=0,DO_BUFFERED_IO=1,DO_DIRECT_IO=2,DO_POWER_PAGABLE=4,DO_POWER_INRUSH=8,DO_DEVICE_INITIALIZING=16};
#define __inline inline
