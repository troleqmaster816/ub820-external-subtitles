/* play_dat in apl_meda_dvdv with Helper: the controller's 8-byte subtitle record (the layout of BD's stock record,
 * hosts/bdplay/playdat.c: b0 position, b2 size, b3 sync seconds, b4 character code, b5 External On) kept in this
 * process's memory. Stock apl_meda_dvdv has no external-subtitle record and reads none, so nothing outside Helper
 * reads these bytes: the viewer's On/Off and sync outlive a title change inside one process, and engage's disc memory
 * (the start-up hint's start bytes) carries them to the next. All zero at the process start (Off). Called on the
 * controller's thread only; the lock is tried once without blocking, as BD's file lock is (-2 busy). */
#define _GNU_SOURCE
#include <pthread.h>
#include "features/subtitles/host/sub_host.h"

/* the record and its lock */
static struct playdat_mem { pthread_mutex_t mx; unsigned char record[8]; } pm={PTHREAD_MUTEX_INITIALIZER,{0}};

void ub_playdat_end(struct ub_playdat *h){
 if(h->lock_fd>=0)pthread_mutex_unlock(&pm.mx);
 h->lock_fd=-1;
}
/* The lock (one try) and the record: 0 locked, -2 held right now. */
int ub_playdat_begin(struct ub_playdat *h){
 unsigned i;
 h->lock_fd=h->data_fd=-1;
 if(pthread_mutex_trylock(&pm.mx))return -2;
 for(i=0;i<8;i++)h->record[i]=pm.record[i];
 h->lock_fd=0;
 return 0;
}
int ub_playdat_write(struct ub_playdat *h,unsigned offset,unsigned char value){
 if(h->lock_fd<0||offset>=8)return -1;
 pm.record[offset]=value;h->record[offset]=value;
 return 0;
}
int ub_playdat_set_byte5(unsigned char value){
 struct ub_playdat h;int rc=ub_playdat_begin(&h);
 if(rc)return rc;
 rc=ub_playdat_write(&h,5,value);ub_playdat_end(&h);return rc;
}
int ub_playdat_set_sync(int8_t sync){
 struct ub_playdat h;int rc=ub_playdat_begin(&h);
 if(rc)return rc;
 rc=ub_playdat_write(&h,3,(unsigned char)sync);ub_playdat_end(&h);return rc;
}
/* the start bytes from the start-up hint: b0, b2, b3, b4 and, when on >= 0, b5; bytes 1, 6 and 7 as they are */
int ub_playdat_start(int8_t position,uint8_t size,int8_t sync,uint8_t code,int on){
 struct ub_playdat h;int rc=ub_playdat_begin(&h);
 if(rc)return rc;
 rc=ub_playdat_write(&h,0,(unsigned char)position)|ub_playdat_write(&h,2,size)|ub_playdat_write(&h,3,(unsigned char)sync)|
    ub_playdat_write(&h,4,code);
 if(on>=0)rc|=ub_playdat_write(&h,5,on?1:0);
 ub_playdat_end(&h);return rc?-1:0;
}
/* the record as BD's stock Open would read it: {0, code b4, position -b0, size b2, 0} and On when b5 == 1 */
int ub_playdat_attrs(int32_t attributes[5],uint32_t *display){
 struct ub_playdat h;int rc;
 if((rc=ub_playdat_begin(&h))!=0)return rc;
 ub_playdat_end(&h);
 attributes[0]=0;attributes[1]=(signed char)h.record[4];attributes[2]=-(int32_t)(signed char)h.record[0];
 attributes[3]=(signed char)h.record[2];attributes[4]=0;*display=h.record[5]==1;
 return 0;
}
#ifdef UB_HOST_TEST
void ub_playdat_test_reset(void) UB_BD_LOCAL;
void ub_playdat_test_reset(void){pm=(struct playdat_mem){PTHREAD_MUTEX_INITIALIZER,{0}};}
#endif
