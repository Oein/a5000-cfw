/* cap2_so.c - Track B route (b): in-process SDCom camera-command sender via a
 * SELF-CONSTRUCTED SDComIPC client in im.elf (RE_CAPTURE_TRIGGER §3.9 option C).
 *
 * §3.8 showed CameraSeqUtil (libcameraseq) is NOT in im.elf; only libObj + a
 * glibc libsdcom.so are.  So instead of CameraSeqUtil, this builds its own
 * SDComIPC client against im.elf's libsdcom and replays the exact send sequence
 * that scalar::CameraSeqUtil::sendSDComMsg uses (libcameraseq @0xcef4):
 *
 *   listener = { vptr = libsdcom_base + 0x1a260 + 8 }   // SDComIPCListener vtable
 *   ipc = malloc(0x44);  SDComIPC::SDComIPC(ipc, &listener)      // 0xc6ea
 *   SDComIPC::connect(ipc, 0x1540432, 3)                         // 0xd03c (camera channel)
 *   SDComIPC::createNewTransactionId(ipc, &tid)                  // 0xbc44
 *   msg = SDComMsgUtil::createNewMessage(0x1540432, 5, tid)      // 0x10cc8 (type 5 = cmd req)
 *   SDComMsgUtil::setMessageId(msg, <msgid>)                     // 0x10ba4 (0x1008 = TakePicture)
 *   SDComIPC::sendSync(ipc, msg, &result, 0)                     // 0xcc64
 *
 * Control: /android/a5k/cap.txt lines "<hexmsgid>" (e.g. 1006 then 1008). The
 * client is connected once at worker start; each line sends one message.  This
 * is the SECOND client on the camera channel (the stock camera service is the
 * first); whether ScalarDaemon honours it is the open question §3.9 names.
 * RAM-only, self-gated to im.elf, reverts nothing.  Build (a5k-cross):
 *   arm-linux-gnueabi-gcc -std=gnu99 -O2 -fPIC -shared -fno-stack-protector \
 *     -o cap2.so emulator/tools/cap2_so.c -lpthread
 */
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <stdio.h>
#include <fcntl.h>
#include <unistd.h>
#include <pthread.h>
#include <time.h>

/* libsdcom.so offsets (nflasha15 decompile), Thumb -> OR 1 when calling */
#define O_IPC_CTOR   0xc6eaUL   /* SDComIPC::SDComIPC(SDComIPCListener*) */
#define O_CONNECT    0xd03cUL   /* SDComIPC::connect(uint,uchar) */
#define O_NEWTID     0xbc44UL   /* SDComIPC::createNewTransactionId(uint*) */
#define O_NEWMSG     0x10cc8UL  /* SDComMsgUtil::createNewMessage(uint,uchar,uint) */
#define O_SETMSGID   0x10ba4UL  /* SDComMsgUtil::setMessageId(SDComMsg*,ushort) */
#define O_SENDSYNC   0xcc64UL   /* SDComIPC::sendSync(SDComMsg*,SDComMsg**,int) */
#define O_SEND       0xbf5cUL   /* SDComIPC::send(SDComMsg*) */
#define O_LISTVT     0x1a260UL  /* vtable for SDComIPCListener (.data.rel.ro) */
#define CAM_CHANNEL  0x1540432UL
#define SDLIB        "libsdcom.so"
#define CTL  "/android/a5k/cap.txt"
#define OUT  "/android/a5k/cap2.out"

static void out(const char *s){int fd=open(OUT,O_WRONLY|O_CREAT|O_APPEND,0644);if(fd>=0){(void)!write(fd,s,strlen(s));close(fd);}}
static void outf(const char *f,...){char b[192];__builtin_va_list a;__builtin_va_start(a,f);vsnprintf(b,sizeof b,f,a);__builtin_va_end(a);out(b);}
static void nap(int ms){struct timespec t={ms/1000,(ms%1000)*1000000L};nanosleep(&t,0);}

static unsigned long find_base(const char *name){
    int fd=open("/proc/self/maps",O_RDONLY);if(fd<0)return 0;
    static char b[1<<20];int o=0,r;
    while(o<(int)sizeof b-1&&(r=read(fd,b+o,sizeof b-1-o))>0)o+=r;close(fd);if(o<=0)return 0;b[o]=0;
    unsigned long base=0;
    for(char *p=b;p;){char *nl=strchr(p,'\n');if(nl)*nl=0;
        if(strstr(p,name)&&strstr(p,"r-xp")){unsigned long s=strtoul(p,0,16);if(!base||s<base)base=s;}
        if(!nl)break;p=nl+1;}
    return base;
}
static void comm(char *o,int n){o[0]=0;int fd=open("/proc/self/comm",O_RDONLY);if(fd<0)return;int r=read(fd,o,n-1);close(fd);if(r<0)r=0;while(r&&(o[r-1]=='\n'||o[r-1]==' '))r--;o[r]=0;}

typedef void (*ctor_fn)(void *ipc, void *listener);
typedef int  (*conn_fn)(void *ipc, unsigned int ch, unsigned char f);
typedef int  (*tid_fn )(void *ipc, unsigned int *tid);
typedef void*(*nmsg_fn)(unsigned int ch, unsigned char type, unsigned int tid);
typedef int  (*smid_fn)(void *msg, unsigned short id);
typedef int  (*ssnc_fn)(void *ipc, void *msg, void **reply, int to);

static unsigned long B;
static void *g_ipc;
static unsigned long g_listener[4];   /* fake SDComIPCListener: [0]=vptr */

#define FP(T,off) ((T)((B+(off))|1UL))

static int connect_once(void){
    g_listener[0]=B+O_LISTVT+8;        /* vptr -> first virtual method */
    g_ipc=malloc(0x44);
    if(!g_ipc){out("malloc ipc failed\n");return -1;}
    memset(g_ipc,0,0x44);
    FP(ctor_fn,O_IPC_CTOR)(g_ipc,g_listener);
    int rc=FP(conn_fn,O_CONNECT)(g_ipc,CAM_CHANNEL,3);
    outf("connect(ch=0x%lx,3) rc=%d ipc=%p\n",CAM_CHANNEL,rc,g_ipc);
    return rc;
}

static void send_msg(int msgid){
    unsigned int tid=0;
    int rc=FP(tid_fn,O_NEWTID)(g_ipc,&tid);
    if(rc!=0){outf("msg 0x%x: newTransId rc=%d\n",msgid,rc);return;}
    void *msg=FP(nmsg_fn,O_NEWMSG)(CAM_CHANNEL,5,tid);
    if(!msg){outf("msg 0x%x: createNewMessage=NULL (tid=%u)\n",msgid,tid);return;}
    int sm=FP(smid_fn,O_SETMSGID)(msg,(unsigned short)msgid);
    void *reply=0;int res=0;
    int sr=FP(ssnc_fn,O_SENDSYNC)(g_ipc,msg,&reply,0);
    (void)res;
    outf("msg 0x%x: tid=%u setId=%d sendSync=%d reply=%p\n",msgid,tid,sm,sr,reply);
}

static void handle(char *line){
    while(*line==' ')line++;
    char *e=line+strlen(line);while(e>line&&(e[-1]=='\n'||e[-1]=='\r'||e[-1]==' '))*--e=0;
    if(!*line)return;
    int msgid=(int)strtol(line,0,16);
    if(msgid<=0){outf("bad '%s'\n",line);return;}
    send_msg(msgid);
}

static void *worker(void *a){
    (void)a;
    B=find_base(SDLIB);
    outf("cap2 up: %s base=0x%lx\n",SDLIB,B);
    if(!B){out("no libsdcom base - abort\n");return 0;}
    if(connect_once()!=0){out("connect failed - will still poll\n");}
    for(;;){
        int fd=open(CTL,O_RDONLY);
        if(fd>=0){char buf[256];int r=read(fd,buf,sizeof buf-1);close(fd);
            if(r>0){buf[r]=0;unlink(CTL);
                char *p=buf,*nl;
                while((nl=strchr(p,'\n'))||*p){if(nl)*nl=0;handle(p);if(!nl)break;p=nl+1;}
            }}
        nap(500);
    }
    return 0;
}

__attribute__((constructor))
static void init(void){
    char c[64];comm(c,sizeof c);
    if(!strstr(c,"im.elf"))return;
    pthread_t t;pthread_create(&t,0,worker,0);
}
