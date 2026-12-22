/* the REAL kernel/fs/littlefs_slm.c + littlefs_vfs.c + vendored lfs.c on a RAM device */
#include <stdio.h>
#include <stdlib.h>
#include <stdarg.h>
#include <string.h>
#include "littlefs_slm.h"
#include "littlefs_vfs.h"
#include "vfs.h"
#include "pi_mutex.h"
#define N 1024
static unsigned char ram[N][4096];
static int rd(struct blkdev*d,uint32_t b,uint32_t o,void*p,uint32_t s){memcpy(p,ram[b]+o,s);return 0;}
static int pr(struct blkdev*d,uint32_t b,uint32_t o,const void*p,uint32_t s){memcpy(ram[b]+o,p,s);return 0;}
static int er(struct blkdev*d,uint32_t b){memset(ram[b],255,4096);return 0;} static int sy(struct blkdev*d){return 0;}
static const struct blkdev_ops ops={rd,pr,er,sy}; static struct blkdev dev={.name="ram",.read_size=1,.prog_size=512,.block_size=4096,.block_count=N,.ops=&ops};
void fs_lock(pi_mutex_t*l){} void fs_unlock(pi_mutex_t*l){} bool fs_lock_timeout(pi_mutex_t*l,uint32_t w){return true;}
int uart_printf(const char*f,...){return 0;} 
struct vfs_node*vfs_mount(const char*p,const struct vfs_fs_ops*o,void*c){return NULL;}
void pi_mutex_init(pi_mutex_t*m){memset(m,0,sizeof*m);}
static void ls(struct lfs_mount*m,const char*p){int h=littlefs_dir_open(m,p);printf("  ls %s:",p);if(h<0){printf(" error %d\n",h);return;}struct lfs_entry_info i;while(littlefs_dir_read(m,h,&i)>0)if(i.name[0]!='.')printf(" %s",i.name);printf("\n");littlefs_dir_close(m,h);}
uint64_t timer_get_count(void){return 1;} uint64_t timer_get_frequency(void){return 1000000;}
int main(void){ littlefs_init(); struct lfs_mount*m=littlefs_mount(&dev,true); 
 puts("== mv a directory into itself"); littlefs_mkdir(m,"/d"); printf("put %d\n",littlefs_put_file(m,"/d/keep.txt","precious",8)); ls(m,"/");ls(m,"/d");
 printf("littlefs_rename(/d, /d/sub) = %d\n",littlefs_rename(m,"/d","/d/sub")); ls(m,"/");ls(m,"/d"); struct lfs_entry_info i; printf("stat /d/keep.txt = %d\n",littlefs_stat_path(m,"/d/keep.txt",&i));
 littlefs_unmount(m); m=littlefs_mount(&dev,false); printf("after remount: "); ls(m,"/"); 
 puts("== handle generation"); littlefs_put_file(m,"/f","hello",5); char b[8]; long n=0,fails=0; 
 for(n=1;n<=200000;n++){ int r=littlefs_vfs_ops.read(m,"/f",b,5,0); if(r!=5){fails++; if(fails<=6)printf("read %ld of a good file returned %d\n",n,r);} }
 printf("200000 reads: %ld failed\n",fails); printf("put_file now: %d\n",littlefs_put_file(m,"/g","x",1)); 
 long df=0,first=0; struct vfs_entry_info v; for(n=1;n<=200000;n++){int h=littlefs_dir_open(m,"/"); if(h<0){df++; if(!first)first=n;} else littlefs_dir_close(m,h);} printf("200000 dir opens: %ld failed, first at %ld\n",df,first); return 0;}
