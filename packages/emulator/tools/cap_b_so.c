/* cap_b_so.c - Track B route (b), OPTION B payload (RE_CAPTURE_TRIGGER §3.12).
 *
 * Built with the BIONIC NDK toolchain (a5k-ndk, arm-linux-androideabi) so the
 * bionic linker accepts it (a glibc a5k-cross .so is rejected - §3.12 go/no-go).
 * Injected into the camera-service process that maps libcamera.so (the Android
 * CameraService, e.g. mediaserver) via the recovered do_dlopen @0x3f058e4:
 *   a5kinject <pid> /android/a5k/cap_b.so 48e4 linker
 *
 * It finds the process's already-open android::CameraHardwareDiadem instance
 * (which owns the daemon-accepted camera SDComIPC) by heap-scanning for its
 * vtable pointer, and calls takePicture() on it - one call that reuses the
 * registered connection, so the daemon honours it (unlike cap2.so's rejected
 * 2nd client, §3.10).  Control-file driven so the av-cam develop probes can be
 * armed first.  RAM-only, reverts nothing.
 *
 *   obj vptr  == libcamera_base + 0x2a4d8 + 8   (vtable for CameraHardwareDiadem)
 *   takePicture = libcamera_base + 0x16f4c  (Thumb -> |1)
 *   SDComMsg_Basic(this, id, 0) = libcamera_base + 0x16c28  (alt, by msgid)
 *
 * Build (once a5k-ndk exists):
 *   docker run --rm -v "$PWD":/work -w /work a5k-ndk \
 *     arm-linux-androideabi-gcc -std=gnu99 -O2 -fPIC -shared -fno-stack-protector \
 *     --sysroot=$NDK/platforms/android-9/arch-arm \
 *     -o tools/cap_b.so tools/cap_b_so.c
 */
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <stdio.h>
#include <fcntl.h>
#include <unistd.h>
#include <pthread.h>
#include <time.h>

#define VTBL_OFF   0x2a4d8UL   /* vtable for CameraHardwareDiadem (.data.rel.ro) */
#define TAKEPIC_OFF 0x16f4cUL  /* CameraHardwareDiadem::takePicture()  (Thumb)   */
#define BASIC_OFF  0x16c28UL   /* CameraHardwareDiadem::SDComMsg_Basic(id,vec)   */
#define CAM_LIB    "libcamera.so"
#define CTL  "/android/a5k/cap_b.txt"
#define OUT  "/android/a5k/cap_b.out"

static void out(const char *s){int fd=open(OUT,O_WRONLY|O_CREAT|O_APPEND,0644);if(fd>=0){ssize_t w=write(fd,s,strlen(s));(void)w;close(fd);}}
static void outf(const char *f,...){char b[256];__builtin_va_list a;__builtin_va_start(a,f);vsnprintf(b,sizeof b,f,a);__builtin_va_end(a);out(b);}
static void nap(int ms){struct timespec t={ms/1000,(ms%1000)*1000000L};nanosleep(&t,0);}

/* --- /proc/self/maps parsing --- */
static char g_maps[1<<20];
static int load_maps(void){
    int fd=open("/proc/self/maps",O_RDONLY);if(fd<0)return 0;
    int o=0,r;while(o<(int)sizeof g_maps-1&&(r=read(fd,g_maps+o,sizeof g_maps-1-o))>0)o+=r;
    close(fd);if(o<=0)return 0;g_maps[o]=0;return 1;
}
/* lowest r-xp base of a named object */
static unsigned long lib_base(const char*name){
    unsigned long base=0;
    for(char*p=g_maps;p&&*p;){char*nl=strchr(p,'\n');if(nl)*nl=0;
        if(strstr(p,name)&&strstr(p,"r-xp")){unsigned long s=strtoul(p,0,16);if(!base||s<base)base=s;}
        if(nl)*nl='\n';p=nl?nl+1:0;}
    return base;
}
static int maps_has(const char*name){return strstr(g_maps,name)!=0;}

static void comm(char*o,int n){o[0]=0;int fd=open("/proc/self/comm",O_RDONLY);if(fd<0)return;int r=read(fd,o,n-1);close(fd);if(r<0)r=0;while(r&&(o[r-1]=='\n'||o[r-1]==' '))r--;o[r]=0;}

typedef void (*tp_fn)(void*);
typedef int  (*basic_fn)(void*,int,void*);

static unsigned long g_cam;        /* libcamera base */
static unsigned long g_vptr;       /* expected CameraHardwareDiadem vptr */

/* scan writable regions for an object whose first word == g_vptr; return it */
static void* find_instance(void){
    for(char*p=g_maps;p&&*p;){char*nl=strchr(p,'\n');if(nl)*nl=0;
        /* parse "start-end perms ... path" ; want rw-p, anon or [heap] */
        unsigned long s=0,e=0;char perms[8]={0};
        if(sscanf(p,"%lx-%lx %7s",&s,&e,perms)==3 && perms[0]=='r'&&perms[1]=='w'){
            /* skip device/file-backed mmaps that are huge; scan anon + heap */
            char*path=strchr(p,'/'); char*brk=strstr(p,"[heap]");
            int anon = (!path) || brk;
            if(anon && e>s && (e-s)<=0x2000000UL){
                for(unsigned long a=s;a+4<=e;a+=4){
                    unsigned long w=*(volatile unsigned long*)a;
                    if(w==g_vptr){
                        if(nl)*nl='\n';
                        outf("candidate obj=0x%lx (+12 ipc=0x%lx)\n",a,*(volatile unsigned long*)(a+12));
                        return (void*)a;
                    }
                }
            }
        }
        if(nl)*nl='\n';p=nl?nl+1:0;
    }
    return 0;
}

static void do_trigger(int msgid){
    void*obj=find_instance();
    if(!obj){out("no CameraHardwareDiadem instance found\n");return;}
    if(msgid==0x1008){
        tp_fn tp=(tp_fn)((g_cam+TAKEPIC_OFF)|1UL);
        outf("calling takePicture(obj=%p) @0x%lx\n",obj,(g_cam+TAKEPIC_OFF));
        tp(obj);
        out("takePicture returned\n");
    }else{
        basic_fn bb=(basic_fn)((g_cam+BASIC_OFF)|1UL);
        outf("SDComMsg_Basic(obj=%p, id=0x%x)\n",obj,msgid);
        bb(obj,msgid,(void*)0);
        out("SDComMsg_Basic returned\n");
    }
}

static void handle(char*line){
    while(*line==' ')line++;char*e=line+strlen(line);
    while(e>line&&(e[-1]=='\n'||e[-1]=='\r'||e[-1]==' '))*--e=0;
    if(!*line)return;int id=(int)strtol(line,0,16);
    if(id<=0){outf("bad '%s'\n",line);return;}
    do_trigger(id);
}

static void *worker(void *a){
    (void)a;
    if(!load_maps()){out("maps read fail\n");return 0;}
    g_cam=lib_base(CAM_LIB);
    outf("cap_b up: %s base=0x%lx\n",CAM_LIB,g_cam);
    if(!g_cam){out("no libcamera base - abort\n");return 0;}
    g_vptr=g_cam+VTBL_OFF+8;
    outf("expect vptr=0x%lx\n",g_vptr);
    for(;;){
        int fd=open(CTL,O_RDONLY);
        if(fd>=0){char buf[256];int r=read(fd,buf,sizeof buf-1);close(fd);
            if(r>0){buf[r]=0;unlink(CTL);
                /* reload maps each trigger (heap grows) */
                load_maps();g_cam=lib_base(CAM_LIB);g_vptr=g_cam+VTBL_OFF+8;
                char*p=buf,*nl;while((nl=strchr(p,'\n'))||*p){if(nl)*nl=0;handle(p);if(!nl)break;p=nl+1;}
            }}
        nap(500);
    }
    return 0;
}

__attribute__((constructor))
static void init(void){
    if(!load_maps())return;
    if(!maps_has(CAM_LIB))return;        /* self-gate: only the libcamera process */
    char c[64];comm(c,sizeof c);
    out("---\n");outf("cap_b injected into comm=%s\n",c);
    pthread_t t;pthread_create(&t,0,worker,0);
}
