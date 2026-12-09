/* cap_so.c - Track B route (b): in-process SDCom camera-command sender for the
 * emulator capture-trigger experiment (RE_CAPTURE_TRIGGER §3.7).
 *
 * A resident worker in im.elf polls /android/a5k/cap.txt (~0.5 s) and, for each
 * line "<hexmsgid>" (e.g. "1008" = CameraTakePicture, "1006" = AutoFocus,
 * "1027" = StopTakePicture), issues the SDCom message through the stock path:
 *
 *   util = scalar::CameraSeqUtil::getInstance()            (libcameraseq 0xd448)
 *   int result = 0;
 *   util->sendSDComMsg(msgid, NULL, &result, 0, 0, 0)      (libcameraseq 0xd6a8)
 *
 * sendSDComMsg's single-SDComMsgParam overload wraps NULL into an *empty* param
 * vector (`if (a3 != 0)` guard), so a no-arg command like TakePicture needs no
 * params.  getInstance() is the lazy singleton (returns the global instance).
 * This is exactly what im.elf's CommandProcessorCamera does for 0x1008; driving
 * it posts TakePicture into the engine -> capture job + first stage message ->
 * the CapSeqID x phase machine -> the develop pass (DCV/NR/AE/WB CalcParam).
 *
 * The send is an osal queue enqueue (SDComIPC::send -> osal_snd_msg), so a
 * worker-thread call is a safe cross-thread post (same property mset_so.c relies
 * on).  RAM-only (/android tmpfs), reverts nothing, self-gates to im.elf.
 *
 * Build (a5k-cross):
 *   arm-linux-gnueabi-gcc -std=gnu99 -O2 -fPIC -shared -fno-stack-protector \
 *     -o cap.so emulator/tools/cap_so.c -lpthread
 */
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <stdio.h>
#include <fcntl.h>
#include <unistd.h>
#include <pthread.h>
#include <time.h>

/* libcameraseq.so offsets (nflasha15 decompile) - Thumb, so OR 1 when calling. */
#define GETINST_OFF   0xd448UL   /* scalar::CameraSeqUtil::getInstance() */
#define SENDMSG_OFF   0xd6a8UL   /* sendSDComMsg(msgid, SDComMsgParam*, int*, p,p,p) */
#define CAM_LIB       "libcameraseq.so"
#define CTL  "/android/a5k/cap.txt"
#define OUT  "/android/a5k/cap.out"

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

typedef void*(*gi_fn)(void);
typedef int  (*snd_fn)(void*,int,void*,int*,void*,void*,void*);

static unsigned long g_base;

static int send_cmd(int msgid){
    gi_fn  gi =(gi_fn )((g_base+GETINST_OFF)|1UL);
    snd_fn sm =(snd_fn)((g_base+SENDMSG_OFF)|1UL);
    void *util=gi();
    if(!util){outf("msg 0x%x: getInstance=NULL\n",msgid);return -1;}
    int result=0;
    int rc=sm(util,msgid,(void*)0,&result,(void*)0,(void*)0,(void*)0);
    outf("msg 0x%x: util=%p rc=%d result=%d\n",msgid,util,rc,result);
    return rc;
}

static void handle(char *line){
    while(*line==' ')line++;
    char *e=line+strlen(line);while(e>line&&(e[-1]=='\n'||e[-1]=='\r'||e[-1]==' '))*--e=0;
    if(!*line)return;
    int msgid=(int)strtol(line,0,16);
    if(msgid<=0){outf("bad line '%s'\n",line);return;}
    send_cmd(msgid);
}

static void *worker(void *a){
    (void)a;
    g_base=find_base(CAM_LIB);
    outf("cap_so up: %s base=0x%lx\n",CAM_LIB,g_base);
    if(!g_base){out("no libcameraseq base - abort\n");return 0;}
    time_t last=0;
    for(;;){
        struct stat st;int fd=open(CTL,O_RDONLY);
        if(fd>=0){
            char buf[256];int r=read(fd,buf,sizeof buf-1);close(fd);
            if(r>0){buf[r]=0;
                /* only act when the control file changed (truncate after read by host) */
                unlink(CTL);
                char *p=buf,*nl;
                while((nl=strchr(p,'\n'))||*p){if(nl)*nl=0;handle(p);if(!nl)break;p=nl+1;}
            }
        }
        (void)last;(void)st;
        nap(500);
    }
    return 0;
}

__attribute__((constructor))
static void init(void){
    char c[64];comm(c,sizeof c);
    if(!strstr(c,"im.elf"))return;          /* self-gate: only run inside im.elf */
    pthread_t t;pthread_create(&t,0,worker,0);
}
