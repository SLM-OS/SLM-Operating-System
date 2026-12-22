/* host harness: the REAL kernel/src/blob_autoload.c + FatFs + diskio.c on a RAM card, with power cuts between card writes */
#include <stdio.h>
#include <stdlib.h>
#include <stdarg.h>
#include <string.h>
#include "blkdev.h"
#include "fat32.h"
#include "blob_autoload.h"
#include "littlefs_slm.h"
#include "vfs.h"
#include "ff.h"
#define SECT (96u*2048u)
#define P1 2048u
static unsigned char *img; struct w{unsigned lba,n;unsigned char*d;}; static struct w lg[100000]; static int nlg; static int rec;
static int rd(struct blkdev*d,uint32_t b,uint32_t o,void*p,uint32_t s){memcpy(p,img+(size_t)b*512+o,s);return 0;}
static int pr(struct blkdev*d,uint32_t b,uint32_t o,const void*p,uint32_t s){
  if(rec) for(unsigned i=0;i<s/512;i++){lg[nlg].lba=b+i;lg[nlg].n=1;lg[nlg].d=malloc(512);memcpy(lg[nlg++].d,(char*)p+i*512,512);}
  memcpy(img+(size_t)b*512+o,p,s);return 0;}
static int sy(struct blkdev*d){return 0;}
static const struct blkdev_ops ops={.read=rd,.prog=pr,.sync=sy};
static struct blkdev dev={.block_size=512,.block_count=SECT,.ops=&ops};
struct blkdev*boot_media_acquire(void){return &dev;} void boot_media_release(struct blkdev*d){}
/* source file */
static unsigned char src[200000]; static unsigned srclen;
int vfs_stat_path(const char*p,struct vfs_entry_info*i){ if(strcmp(p,"/mnt/files/src"))return -1; i->type=0;i->size=srclen;return 0;}
int vfs_read_path(const char*p,char*b,size_t s,size_t o){ if(o>=srclen)return 0; if(s>srclen-o)s=srclen-o; memcpy(b,src+o,s);return s;}
void*vfs_get_mount_ctx(const char*p,const char**s){return NULL;}
int eviction_blob_validate_file(uint16_t k,const char*p,char*r,size_t c){strcpy(r,p);return 0;}
int sched_blob_validate_file(uint16_t k,const char*p,char*r,size_t c){strcpy(r,p);return 0;}
int eviction_blob_stage_file(uint16_t k,const char*p,char*r,size_t c){return 0;}
int sched_blob_stage_file(uint16_t k,const char*p,char*r,size_t c){return 0;}
int rust_eviction_blob_activate(uint16_t k){return 0;} 
int uart_printf(const char*f,...){return 0;}
int uart_snprintf(char*b,size_t n,const char*f,...){va_list a;va_start(a,f);int r=vsnprintf(b,n,f,a);va_end(a);return r;}
#define LS(r,n,...) r n(__VA_ARGS__){return LFS_ERR_INVAL;}
LS(int,littlefs_stat_path,struct lfs_mount*m,const char*p,struct lfs_entry_info*i)
LS(int,littlefs_file_open,struct lfs_mount*m,const char*p,int f) LS(int,littlefs_file_close,struct lfs_mount*m,int h)
LS(int,littlefs_file_read,struct lfs_mount*m,int h,void*b,size_t s) LS(int,littlefs_file_write,struct lfs_mount*m,int h,const void*b,size_t s)
LS(int,littlefs_mkdir,struct lfs_mount*m,const char*p) LS(int,littlefs_remove,struct lfs_mount*m,const char*p)
LS(int,littlefs_rename,struct lfs_mount*m,const char*a,const char*b)
static void mksrc(int seed,unsigned len){srand(seed);srclen=len;for(unsigned i=0;i<len;i++)src[i]=rand();}
/* fsck: owner of each cluster */
static FATFS ck; static unsigned g32(const unsigned char*p){return p[0]|p[1]<<8|p[2]<<16|(unsigned)p[3]<<24;}
static unsigned fatent(unsigned c){return g32(img+(size_t)ck.fatbase*512+c*4)&0x0fffffff;}
char*strdup(const char*);
static char *own[200000]; static int bad; static char msg[4000];
static void walk(const char*path){DIR d;FILINFO f; if(f_opendir(&d,path))return; while(!f_readdir(&d,&f)&&f.fname[0]){char p[300];snprintf(p,300,"%s/%s",path,f.fname);
  if(f.fattrib&AM_DIR){walk(p);continue;} FIL x; if(f_open(&x,p,FA_READ))continue; unsigned c=x.obj.sclust,left=(f.fsize+ck.csize*512-1)/(ck.csize*512); f_close(&x);
  while(left--){ unsigned nx=c>=2?fatent(c):0; if(c<2||c>=ck.n_fatent||nx==0){bad|=1; if(strlen(msg)<3000)sprintf(msg+strlen(msg),"   %s (%u bytes) uses FREE cluster %u\n",p,(unsigned)f.fsize,c);break;}
    if(own[c]){bad|=2; if(strlen(msg)<3000)sprintf(msg+strlen(msg),"   cluster %u belongs to %s AND %s\n",c,own[c],p);break;} own[c]=strdup(p); c=nx;}}
  f_closedir(&d);}
static int fsck(void){memset(own,0,sizeof own);bad=0;msg[0]=0;fatfs_disk_attach(&dev);if(f_mount(&ck,"0:",1)){sprintf(msg,"   no mount\n");return 8;}walk("0:");f_mount(NULL,"0:",0);return bad;}
static const char*K[][2]={{"eviction","xgboost"},{"eviction","mlp"},{"eviction","cacheus_config"},{"sched","mlp"},{"sched","ppo"},{"sched","config"},{"sched","thresholds"},{"sched","rebalance"}};
int main(int ac,char**av){ int nk=ac>1?atoi(av[1]):2; size_t sz=(size_t)SECT*512; img=calloc(1,sz);
  static BYTE wk[4096]; fatfs_disk_attach(&dev); LBA_t pt[]={100,0,0,0}; int r=f_fdisk(0,pt,wk); MKFS_PARM o={FM_FAT32,2,0,0,512}; if(!r)r=f_mkfs("0:",&o,wk,sizeof wk); 
  FATFS fs; if(r||(r=f_mount(&fs,"0:",1))){printf("mk %d\n",r);return 1;} printf("fs_type %d csize %u\n",fs.fs_type,fs.csize); 
  FIL f; f_mkdir("0:/slmstore"); f_open(&f,"0:/slmstore/files.lfs",FA_WRITE|FA_CREATE_NEW); f_lseek(&f,1<<20); f_close(&f); f_open(&f,"0:/kernel_2712.img",FA_WRITE|FA_CREATE_NEW);f_lseek(&f,300000);f_close(&f); f_mount(NULL,"0:",0);
  for(int i=0;i<nk;i++){mksrc(10+i,20000+i*700); r=blob_autoload_set(K[i][0],K[i][1],"/mnt/files/src"); if(r){printf("set %d\n",r);return 1;}}
  if(fsck()){printf("base bad\n%s",msg);return 1;}
  unsigned char*base=malloc(sz);memcpy(base,img,sz);
  int up=nk-1; /* the change that is cut: replace blob `up` */
  mksrc(99,26000); rec=1;nlg=0; r=blob_autoload_set(K[up][0],K[up][1],"/mnt/files/src"); rec=0; int W=nlg; printf("%d kinds configured; replacing %s %s: rc %d, %d card sector writes\n",nk,K[up][0],K[up][1],r,W);
  int cb=0,mism=0,after=0,shown=0;
  for(int k=0;k<=W;k++){ memcpy(img,base,sz); for(int i=0;i<k;i++)memcpy(img+(size_t)lg[i].lba*512,lg[i].d,512);
    int c=fsck(); char m0[4000];strcpy(m0,msg); cb+=!!c;
    struct blob_autoload_info in; int g=blob_autoload_info_get(K[up][0],K[up][1],&in); int ok=0;
    if(!g){ FATFS q;FIL x;UINT n;static unsigned char b[200000];fatfs_disk_attach(&dev);f_mount(&q,"0:",1); if(!f_open(&x,in.path,FA_READ)){f_read(&x,b,sizeof b,&n);unsigned h=0x811C9DC5u;for(UINT i=0;i<n;i++){h^=b[i];h*=0x01000193u;} ok=(n==in.size_bytes&&h==in.checksum);f_close(&x);} f_mount(NULL,"0:",0);}
    mism+=!ok;
    /* the operator repeats the command, then sets another policy */
    mksrc(99,26000); int r1=blob_autoload_set(K[up][0],K[up][1],"/mnt/files/src"); mksrc(5,30000); int r2=blob_autoload_set(K[0][0],K[0][1],"/mnt/files/src");
    int a=fsck(); after+=!!a; if(a&&shown++<3) printf(" cut after write %d/%d: fsck right after the cut: %d\n%s  then set again rc %d, set %s %s rc %d; fsck: %d\n%s",k,W,c,m0,r1,K[0][0],K[0][1],r2,a,msg);
  }
  printf("of %d cut points: %d leave two names/bad chains at once, %d leave the policy without a blob that matches its config entry, %d end in a damaged volume after the next two successful sets\n",W+1,cb,mism,after); return 0;}
