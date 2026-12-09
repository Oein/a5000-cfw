/*
 * camshoot.c - ptrace capture-trigger for the emulator (RE_CAPTURE_TRIGGER §3.12).
 *
 *   camshoot <cam_pid> [takepic_off_hex=16f4c] [vtbl_off_hex=2a4d8]
 *
 * Standalone guest ARM executable (NOT injected into bionic - built with the
 * glibc a5k-cross).  It ptraces the camera-service process (the one mapping
 * libcamera.so, e.g. mediaserver), locates the already-open
 * android::CameraHardwareDiadem instance by heap-scanning /proc/<pid>/mem for
 * its vtable pointer (libcamera_base + 0x2a4d8 + 8), and ptrace-calls
 * takePicture() (libcamera_base + 0x16f4c, Thumb) on it with r0 = instance.
 *
 * This avoids loading any payload .so (fresh dlopen fails from an injected
 * context - §3.12) and reuses the registered connection (so the ScalarDaemon
 * honours the TakePicture, unlike cap2.so's rejected 2nd client - §3.10).
 * On any failure it restores the saved registers and detaches so the camera
 * service is never left stopped.  RAM-only, no flash writes.
 *
 * Build (a5k-cross):
 *   arm-linux-gnueabi-gcc -std=gnu99 -O2 -static -fno-stack-protector \
 *     -o camshoot tools/camshoot.c
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <errno.h>
#include <fcntl.h>
#include <unistd.h>
#include <sys/ptrace.h>
#include <sys/wait.h>
#include <sys/types.h>

#define NREG 18
#define R_SP 13
#define R_LR 14
#define R_PC 15
#define R_CPSR 16
#define CPSR_T 0x20u

#define VTBL_OFF_DEF 0x2a4d8UL   /* vtable for CameraHardwareDiadem */
#define TP_OFF_DEF   0x16f4cUL   /* CameraHardwareDiadem::takePicture() (Thumb) */
#define MAXREG 64
#define MAXCAND 32

static long xp(int req, pid_t pid, void *a, void *d, const char *w){
    errno=0; long r=ptrace(req,pid,a,d);
    if(r==-1&&errno) fprintf(stderr,"camshoot: ptrace(%s): %s\n",w,strerror(errno));
    return r;
}

struct region { unsigned long s,e; };

int main(int argc,char**argv){
    if(argc<2){ fprintf(stderr,"usage: %s <cam_pid> [takepic_off=16f4c] [vtbl_off=2a4d8]\n",argv[0]); return 2; }
    pid_t pid=(pid_t)atoi(argv[1]);
    unsigned long tp_off = argc>2?strtoul(argv[2],0,16):TP_OFF_DEF;
    unsigned long vt_off = argc>3?strtoul(argv[3],0,16):VTBL_OFF_DEF;

    /* parse maps: libcamera base (lowest r-xp) + writable scan regions */
    char path[64]; snprintf(path,sizeof path,"/proc/%d/maps",(int)pid);
    FILE*f=fopen(path,"r"); if(!f){perror("open maps");return 1;}
    char line[512]; unsigned long cam=0;
    struct region rg[MAXREG]; int nrg=0;
    while(fgets(line,sizeof line,f)){
        unsigned long s=0,e=0; char perms[8]={0}; char*nm=0;
        if(sscanf(line,"%lx-%lx %7s",&s,&e,perms)!=3) continue;
        if(strstr(line,"libcamera.so")&&strstr(line,"r-xp")){ if(!cam||s<cam) cam=s; }
        /* writable regions (broadened): any rw-p up to 256MB */
        if(perms[0]=='r'&&perms[1]=='w'){
            (void)nm;
            if(e>s && (e-s)<=0x10000000UL && nrg<MAXREG){ rg[nrg].s=s; rg[nrg].e=e; nrg++; }
        }
    }
    fclose(f);
    if(!cam){ fprintf(stderr,"camshoot: libcamera.so not mapped in pid %d\n",(int)pid); return 1; }
    unsigned long vptr=cam+vt_off+8;
    unsigned long tgt=cam+tp_off;
    printf("camshoot: pid=%d libcamera=0x%lx vptr=0x%lx takePicture=0x%lx regions=%d\n",
           (int)pid,cam,vptr,tgt,nrg);

    if(xp(PTRACE_ATTACH,pid,0,0,"ATTACH")==-1) return 1;
    int st; if(waitpid(pid,&st,0)<0){perror("waitpid attach"); return 1;}
    if(!WIFSTOPPED(st)){fprintf(stderr,"not stopped\n"); return 1;}

    /* scan /proc/pid/mem for words == vptr */
    snprintf(path,sizeof path,"/proc/%d/mem",(int)pid);
    int mfd=open(path,O_RDONLY);
    unsigned long cand[MAXCAND]; int nc=0; long total_hits=0;
    /* diagnostic: read the vtable at cam+vt_off; its entries should be code ptrs into libcamera */
    if(mfd>=0){
        unsigned long vt[4]={0}; pread(mfd,vt,16,(off_t)(cam+vt_off));
        printf("camshoot: vtable@0x%lx = %08lx %08lx %08lx %08lx (expect code ptrs ~0x177xxxxx)\n",
               cam+vt_off,vt[0],vt[1],vt[2],vt[3]);
    }
    if(mfd>=0){
        static unsigned long buf[4096]; /* 16KB chunks */
        for(int i=0;i<nrg && nc<MAXCAND;i++){
            for(unsigned long a=rg[i].s; a+sizeof buf<=rg[i].e || a<rg[i].e; a+=sizeof buf){
                unsigned long want = (rg[i].e-a < sizeof buf)?(rg[i].e-a):sizeof buf;
                ssize_t r=pread(mfd,buf,want,(off_t)a);
                if(r<=0) break;
                for(unsigned long j=0;j*4+4<=(unsigned long)r;j++){
                    /* match any word pointing into the vtable's method window [vt+8, vt+0x40) */
                    if(buf[j]>=cam+vt_off+8 && buf[j]<cam+vt_off+0x40){ total_hits++;
                        unsigned long obj=a+j*4;
                        unsigned long ipc=0; pread(mfd,&ipc,4,(off_t)(obj+12));
                        printf("camshoot: candidate obj=0x%lx vptr=0x%lx ipc@+12=0x%lx\n",obj,buf[j],ipc);
                        if(nc<MAXCAND) cand[nc++]=obj;
                    }
                }
            }
        }
        close(mfd);
    } else perror("open mem");

    if(nc==0){ fprintf(stderr,"camshoot: no instance (total vptr hits=%ld)\n",total_hits); goto detach; }

    unsigned long regs[NREG],saved[NREG];
    if(xp(PTRACE_GETREGS,pid,0,regs,"GETREGS")==-1) goto detach;
    memcpy(saved,regs,sizeof regs);

    /* call takePicture on the first candidate */
    unsigned long obj=cand[0];
    printf("camshoot: calling takePicture(0x%lx)\n",obj);
    regs[0]=obj;
    regs[R_SP]=(saved[R_SP]-0x800)&~7UL;
    regs[R_LR]=0;                       /* return to NULL -> SIGSEGV catch */
    regs[R_PC]=tgt&~1UL;
    regs[R_CPSR]=saved[R_CPSR]|CPSR_T;  /* Thumb */
    if(xp(PTRACE_SETREGS,pid,0,regs,"SETREGS")==-1) goto restore;
    if(xp(PTRACE_CONT,pid,0,0,"CONT")==-1) goto restore;
    if(waitpid(pid,&st,0)<0){perror("waitpid call"); goto restore;}
    if(WIFSTOPPED(st)){
        unsigned long rr[NREG];
        if(xp(PTRACE_GETREGS,pid,0,rr,"GETREGS result")!=-1)
            printf("camshoot: takePicture returned, stopsig=%d pc=0x%lx r0=0x%lx\n",
                   WSTOPSIG(st),rr[R_PC],rr[0]);
    }else if(WIFEXITED(st)){ fprintf(stderr,"camshoot: TARGET EXITED code %d\n",WEXITSTATUS(st)); return 1; }
    else if(WIFSIGNALED(st)){ fprintf(stderr,"camshoot: TARGET KILLED sig %d\n",WTERMSIG(st)); return 1; }

restore:
    xp(PTRACE_SETREGS,pid,0,saved,"SETREGS restore");
detach:
    xp(PTRACE_DETACH,pid,0,0,"DETACH");
    printf("camshoot: detached\n");
    return 0;
}
