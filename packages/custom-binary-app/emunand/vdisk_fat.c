/* vdisk_fat — FAT32 / exFAT raw file->LBA resolver for the a5000 emuNAND.
 *
 * Inspects a block device (the SD) or an image file READ-ONLY, WITHOUT mounting
 * it in the VFS, and resolves a named file in the root directory to its list of
 * coalesced absolute LBA extents on the volume. This is the SD-VDisk backing
 * step: a preallocated file (e.g. EMUNAND.IMG) on the FAT/exFAT SD becomes a
 * raw block region addressable below the filesystem, which loop_attach can then
 * expose (single contiguous extent) or a guard can shadow to.
 *
 * Why not just mount + loop the file: Sony's user-space Fsys owns the SD FAT,
 * and the stock kernel has no exFAT; reading raw avoids dual-FAT corruption and
 * supports exFAT SDXC. Logic ported from the a6400 sibling's
 * emunand_vdisk_ctl.c (MIT), trimmed to the resolver (no SHA/staging/loop here).
 *
 * Build: a5k-cross, static. Usage:
 *   vdisk_fat <device-or-image> <FILENAME>
 * Prints: fstype, geometry, the file's cluster/size, and each extent as
 *   EXT <i> lba=<start> sectors=<n> byteoff=<start*512> bytes=<n*512>
 * plus LOOPABLE <byteoff> <bytes> when the file is a single contiguous extent
 * (directly usable with loop_attach <loopdev> <device> <byteoff> <bytes> ro).
 */
#define _FILE_OFFSET_BITS 64
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <fcntl.h>
#include <unistd.h>
#include <stdint.h>

#define SECTOR        512u
#define IO_CHUNK      4096u
#define MAX_EXTENTS   128u
#define FAT32_EOC     0x0ffffff8u
#define EXFAT_EOC     0xfffffff8u

struct fs_info {
    unsigned is_exfat;
    uint32_t total_sectors;
    uint32_t fat_lba;
    uint32_t fat_sectors;
    uint32_t data_lba;
    uint32_t spc;           /* sectors per cluster */
    uint32_t max_cluster;
    uint32_t root_cluster;
};
struct dir_entry {
    uint32_t cluster;
    uint32_t bytes;
    unsigned directory;
    unsigned no_fat_chain;  /* exFAT NoFatChain flag -> contiguous */
};
struct extent { uint32_t start_lba; uint32_t sectors; };

static struct extent g_extents[MAX_EXTENTS];
static unsigned char sec_buf[SECTOR];
static unsigned char io_buf[IO_CHUNK];

static uint32_t le16(const unsigned char *p){ return (uint32_t)p[0] | ((uint32_t)p[1]<<8); }
static uint32_t le32(const unsigned char *p){ return le16(p) | (le16(p+2)<<16); }
static uint64_t le64(const unsigned char *p){ return (uint64_t)le32(p) | ((uint64_t)le32(p+4)<<32); }

static int eqb(const void *a,const void *b,unsigned n){ return memcmp(a,b,n)==0; }

static char lower_ascii(char c){ return (c>='A'&&c<='Z')?(char)(c+32):c; }
static int streq_ci(const char *a,const char *b){
    for(;;){ char ca=lower_ascii(*a), cb=lower_ascii(*b); if(ca!=cb) return 0; if(!ca) return 1; a++; b++; }
}

static int read_sectors(int fd,void *out,uint32_t lba,uint32_t sectors,uint32_t limit){
    if(!sectors || sectors > (IO_CHUNK/SECTOR)) return -1;
    if(limit && (lba>=limit || sectors>limit-lba)) return -1;
    uint64_t off=(uint64_t)lba*SECTOR; unsigned bytes=sectors*SECTOR;
    return pread(fd,out,bytes,(off_t)off)==(ssize_t)bytes ? 0 : -1;
}

static int valid_cluster(const struct fs_info *fs,uint32_t c){ return c>=2u && c<=fs->max_cluster; }
static uint32_t cluster_lba(const struct fs_info *fs,uint32_t c){ return fs->data_lba + (c-2u)*fs->spc; }

static int next_cluster(int fd,const struct fs_info *fs,uint32_t *cluster){
    uint32_t fat_sec_idx=(*cluster)>>7, ent_off=((*cluster)&127u)*4u;
    if(fat_sec_idx>=fs->fat_sectors) return -1;
    if(read_sectors(fd,sec_buf,fs->fat_lba+fat_sec_idx,1,fs->total_sectors)) return -1;
    uint32_t v=le32(sec_buf+ent_off);
    *cluster = fs->is_exfat ? v : (v & 0x0fffffffu);
    return 0;
}

static int parse_fs(int fd,struct fs_info *fs){
    memset(fs,0,sizeof(*fs));
    if(read_sectors(fd,sec_buf,0,1,0) || le16(sec_buf+510)!=0xaa55u) return -1;
    if(eqb(sec_buf+3,"EXFAT   ",8)){
        unsigned bps_shift=sec_buf[108],spc_shift=sec_buf[109],nfats=sec_buf[110];
        uint64_t vol_len=le64(sec_buf+72);
        uint32_t fat_off=le32(sec_buf+80),fat_len=le32(sec_buf+84);
        uint32_t heap_off=le32(sec_buf+88),clu_cnt=le32(sec_buf+92),root_clu=le32(sec_buf+96);
        if(bps_shift!=9u || spc_shift>12u || (nfats!=1u&&nfats!=2u)) return -1;
        if(fat_off<24u || !fat_len || !clu_cnt || root_clu<2u || root_clu>clu_cnt+1u) return -1;
        uint32_t spc=1u<<spc_shift;
        uint64_t min_heap=(uint64_t)fat_off+(uint64_t)nfats*fat_len;
        uint64_t end_lba=(uint64_t)heap_off+(uint64_t)clu_cnt*spc;
        if(heap_off<min_heap || end_lba>0xffffffffULL || (vol_len&&end_lba>vol_len)) return -1;
        fs->is_exfat=1;
        fs->total_sectors = vol_len&&vol_len<=0xffffffffULL ? (uint32_t)vol_len : (uint32_t)end_lba;
        fs->fat_lba=fat_off; fs->fat_sectors=fat_len; fs->data_lba=heap_off;
        fs->spc=spc; fs->max_cluster=clu_cnt+1u; fs->root_cluster=root_clu;
        return 0;
    }
    uint32_t bps=le16(sec_buf+11),spc=sec_buf[13],rsvd=le16(sec_buf+14);
    uint32_t nfats=sec_buf[16],root_ent=le16(sec_buf+17),tot16=le16(sec_buf+19);
    uint32_t fatsz16=le16(sec_buf+22),tot32=le32(sec_buf+32);
    uint32_t tot_sec=tot32?tot32:tot16;
    uint32_t fatsz32=le32(sec_buf+36),root_clu=le32(sec_buf+44);
    if(bps!=SECTOR || !spc || (spc&(spc-1u)) || spc>128u) return -1;
    if(!rsvd || (nfats!=1u&&nfats!=2u) || root_ent!=0u || (tot16&&tot32) || fatsz16!=0u) return -1;
    if(tot_sec<2048u || !fatsz32 || root_clu<2u) return -1;
    uint64_t data_lba=(uint64_t)rsvd+(uint64_t)nfats*fatsz32;
    if(data_lba>=tot_sec) return -1;
    uint32_t data_secs=tot_sec-(uint32_t)data_lba;
    for(uint32_t s=spc;s>1u;s>>=1) data_secs>>=1;
    if(data_secs<1u || root_clu>data_secs+1u) return -1;
    fs->is_exfat=0; fs->total_sectors=tot_sec; fs->fat_lba=rsvd; fs->fat_sectors=fatsz32;
    fs->data_lba=(uint32_t)data_lba; fs->spc=spc; fs->max_cluster=data_secs+1u; fs->root_cluster=root_clu;
    return 0;
}

static unsigned char fat_sfn_checksum(const unsigned char sfn[11]){
    unsigned char sum=0; for(unsigned i=0;i<11;i++) sum=(unsigned char)(((sum&1u)?0x80u:0u)+(sum>>1)+sfn[i]);
    return sum;
}
static void format_sfn(const unsigned char d[32],char out[13]){
    unsigned p=0; unsigned char nt=d[12];
    for(unsigned i=0;i<8&&d[i]!=' ';i++){ char c=(char)d[i]; if(i==0&&d[0]==0x05) c=(char)0xe5;
        if((nt&0x08u)&&c>='A'&&c<='Z') c=(char)(c+32); out[p++]=c; }
    if(d[8]!=' '){ out[p++]='.'; for(unsigned i=8;i<11&&d[i]!=' ';i++){ char c=(char)d[i];
        if((nt&0x10u)&&c>='A'&&c<='Z') c=(char)(c+32); out[p++]=c; } }
    out[p]='\0';
}
static int lfn_put(char lfn[66],unsigned idx,uint16_t ch){
    if(ch==0x0000u||ch==0xffffu){ if(idx<65u) lfn[idx]='\0'; return 0; }
    if(ch<0x20u||ch>0x7eu||idx>=65u) return -1; lfn[idx]=(char)ch; return 0;
}

static int find_fat32(int fd,const struct fs_info *fs,const char *wanted,struct dir_entry *m){
    char lfn[66]; memset(lfn,0,sizeof(lfn));
    unsigned remaining=0,sequence=0; unsigned char checksum=0;
    uint32_t clu=fs->root_cluster;
    for(unsigned iter=0;iter<512u;iter++){
        if(!valid_cluster(fs,clu)) return -1;
        uint32_t base=cluster_lba(fs,clu);
        for(uint32_t s=0;s<fs->spc;s++){
            if(read_sectors(fd,io_buf,base+s,1,fs->total_sectors)) return -1;
            for(unsigned off=0;off<SECTOR;off+=32u){
                const unsigned char *d=io_buf+off;
                if(d[0]==0x00u) return 1;
                if(d[0]==0xe5u){ remaining=0; continue; }
                if(d[11]==0x0fu){
                    unsigned ord=d[0]&0x1fu;
                    if(!ord||ord>5u){ remaining=0; continue; }
                    if(d[0]&0x40u){ memset(lfn,0,sizeof(lfn)); remaining=ord; sequence=ord; checksum=d[13]; }
                    else if(remaining!=ord||checksum!=d[13]){ remaining=0; continue; }
                    unsigned b=(ord-1u)*13u;
                    static const unsigned pos[13]={1,3,5,7,9,14,16,18,20,22,24,28,30};
                    int bad=0; for(unsigned k=0;k<13;k++) if(lfn_put(lfn,b+k,(uint16_t)le16(d+pos[k]))) bad=1;
                    if(bad) remaining=0; else remaining--; continue;
                }
                if(d[11]&0x08u){ remaining=0; continue; }
                char sfn[13]; format_sfn(d,sfn);
                int has_lfn=(sequence>0&&remaining==0&&checksum==fat_sfn_checksum(d));
                remaining=0; sequence=0;
                if(streq_ci(sfn,wanted)||(has_lfn&&streq_ci(lfn,wanted))){
                    m->cluster=(le16(d+20)<<16)|le16(d+26); m->bytes=le32(d+28);
                    m->directory=(d[11]&0x10u)?1u:0u; m->no_fat_chain=0u; return 0;
                }
            }
        }
        if(next_cluster(fd,fs,&clu)) return -1;
        if(clu>=FAT32_EOC) return 1;
    }
    return -1;
}

static int find_exfat(int fd,const struct fs_info *fs,const char *wanted,struct dir_entry *m){
    char nb[66]; unsigned sec_need=0,name_need=0,name_pos=0,is_dir=0,no_chain=0,bad=0;
    uint32_t start_clu=0; uint64_t data_len=0; uint32_t clu=fs->root_cluster;
    for(unsigned iter=0;iter<512u;iter++){
        if(!valid_cluster(fs,clu)) return -1;
        uint32_t base=cluster_lba(fs,clu);
        for(uint32_t s=0;s<fs->spc;s++){
            if(read_sectors(fd,io_buf,base+s,1,fs->total_sectors)) return -1;
            for(unsigned off=0;off<SECTOR;off+=32u){
                const unsigned char *d=io_buf+off; unsigned char t=d[0];
                if(t==0x00u) return 1;
                if(t==0x85u){ sec_need=d[1]; is_dir=(le16(d+4)&0x10u)?1u:0u; name_need=0; name_pos=0;
                    bad=(sec_need<2u||sec_need>18u); memset(nb,0,sizeof(nb)); }
                else if(t==0xc0u&&sec_need>0){ no_chain=(d[1]&0x02u)?1u:0u; name_need=d[3];
                    start_clu=le32(d+20); data_len=le64(d+24); if(!name_need||name_need>64u) bad=1; sec_need--; }
                else if(t==0xc1u&&sec_need>0){
                    for(unsigned k=0;k<15u&&name_pos<name_need;k++){ uint16_t ch=(uint16_t)le16(d+2+k*2);
                        if(ch<0x20u||ch>0x7eu||name_pos>=65u) bad=1; else nb[name_pos++]=(char)ch; }
                    sec_need--;
                    if(sec_need==0&&!bad&&name_pos==name_need){ nb[name_pos]='\0';
                        if(streq_ci(nb,wanted)){ if(data_len>0xffffffffULL) return -1;
                            m->cluster=start_clu; m->bytes=(uint32_t)data_len; m->directory=is_dir;
                            m->no_fat_chain=no_chain; return 0; } }
                }
                else if(sec_need>0){ sec_need--; }
            }
        }
        if(next_cluster(fd,fs,&clu)) return -1;
        if(clu>=EXFAT_EOC) return 1;
    }
    return -1;
}

static int lookup_root(int fd,const struct fs_info *fs,const char *w,struct dir_entry *m){
    return fs->is_exfat ? find_exfat(fd,fs,w,m) : find_fat32(fd,fs,w,m);
}

/* cluster chain -> coalesced LBA extents */
static int resolve_extents(int fd,const struct fs_info *fs,const struct dir_entry *ent,uint32_t *out_n){
    if(ent->directory || ent->bytes==0) return -1;
    if((ent->bytes&(SECTOR-1u))!=0) return -1;       /* require sector-multiple */
    if(!valid_cluster(fs,ent->cluster)) return -1;
    uint32_t clu_bytes=fs->spc*SECTOR, ext=0, rem=ent->bytes, clu=ent->cluster;
    for(uint32_t seen=0; rem>0; seen++){
        if(seen>=0x100000u || !valid_cluster(fs,clu)) return -1;
        uint32_t lba=cluster_lba(fs,clu);
        uint32_t take=(rem<clu_bytes)?rem:clu_bytes, secs=take>>9;
        if(ext>0 && g_extents[ext-1].start_lba+g_extents[ext-1].sectors==lba) g_extents[ext-1].sectors+=secs;
        else { if(ext>=MAX_EXTENTS) return -1; g_extents[ext].start_lba=lba; g_extents[ext].sectors=secs; ext++; }
        rem-=take; if(rem==0) break;
        if(ent->no_fat_chain){ clu+=1u; }
        else { if(next_cluster(fd,fs,&clu)) return -1;
               uint32_t eoc=fs->is_exfat?EXFAT_EOC:FAT32_EOC; if(clu>=eoc) return -1; }
    }
    *out_n=ext; return 0;
}

int main(int argc,char **argv){
    if(argc<3){ fprintf(stderr,"usage: %s <device-or-image> <FILENAME>\n",argv[0]); return 2; }
    int fd=open(argv[1],O_RDONLY);
    if(fd<0){ fprintf(stderr,"open %s failed\n",argv[1]); return 3; }
    struct fs_info fs;
    if(parse_fs(fd,&fs)){ fprintf(stderr,"not a FAT32/exFAT volume\n"); close(fd); return 4; }
    printf("FSTYPE %s\n", fs.is_exfat?"exfat":"fat32");
    printf("GEOM total_sectors=%u fat_lba=%u fat_sectors=%u data_lba=%u spc=%u max_cluster=%u root_cluster=%u\n",
           fs.total_sectors,fs.fat_lba,fs.fat_sectors,fs.data_lba,fs.spc,fs.max_cluster,fs.root_cluster);
    struct dir_entry ent;
    int r=lookup_root(fd,&fs,argv[2],&ent);
    if(r!=0){ fprintf(stderr,"file '%s' not found in root (r=%d)\n",argv[2],r); close(fd); return 5; }
    printf("FILE name=%s cluster=%u bytes=%u dir=%u no_fat_chain=%u\n",
           argv[2],ent.cluster,ent.bytes,ent.directory,ent.no_fat_chain);
    uint32_t n=0;
    if(resolve_extents(fd,&fs,&ent,&n)){ fprintf(stderr,"extent resolve failed\n"); close(fd); return 6; }
    for(uint32_t i=0;i<n;i++)
        printf("EXT %u lba=%u sectors=%u byteoff=%llu bytes=%llu\n", i,
               g_extents[i].start_lba,g_extents[i].sectors,
               (unsigned long long)g_extents[i].start_lba*SECTOR,
               (unsigned long long)g_extents[i].sectors*SECTOR);
    if(n==1)
        printf("LOOPABLE byteoff=%llu bytes=%llu\n",
               (unsigned long long)g_extents[0].start_lba*SECTOR,
               (unsigned long long)g_extents[0].sectors*SECTOR);
    else
        printf("FRAGMENTED extents=%u (not loop-attachable as one offset)\n",n);
    close(fd);
    return 0;
}
