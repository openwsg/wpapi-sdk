#ifndef OPENWSG_NATIVE_WPAPI_CONTROL_H
#define OPENWSG_NATIVE_WPAPI_CONTROL_H
#include "wsg_audio_buffer.h"
#ifndef __cplusplus
#include <stdbool.h>
#endif
/* Win64 V17 export, distinct from the six-argument instance-proxy method. */
typedef int Wp17TransportChange(void *instance,bool playing,bool cycle_active,
                               int32_t loop_start_samples,int32_t loop_end_samples);
/* Verified portions of the Windows x64 V17 control ABI. Offsets and counts
   refer to 32-bit words. No ownership of opaque fields is implied. */
typedef int (*Wp17ExecCallback)(int,int64_t,void*,void*,void*);
enum {
    WP17_SUBMIT   = 0,
    WP17_CHAIN    = 3,
    WP17_RELEASE  = 4,
    WP17_ALLOCATE = 5
};
enum {
    WP17_MEM_STATES           = 0,
    WP17_MEM_COEFS            = 1,
    WP17_MEM_EXTERNAL         = 100,
    WP17_MEM_EXTERNAL_LMEM_HI = 500
};
enum {
    WP17_RW_WRITE          = 0,
    WP17_RW_READ           = 1,
    WP17_RW_READ_AND_RESET = 2,
    WP17_RW_ZERO           = 4
};
typedef struct Wp17Location {
    uint32_t opaque[11];
    int32_t engine,reserved,segment,stateOffset,coefficientOffset,auxiliary;
} Wp17Location;
typedef struct Wp17Buffer {
    void *data,*next;
    int32_t memType,access,extIndex,reserved;
    int64_t reference;
    uint64_t extra;
    int32_t offset,words;
} Wp17Buffer;
WSG_STATIC_ASSERT(sizeof(Wp17Buffer)==56 &&
                  offsetof(Wp17Buffer,next)==8 &&
                  offsetof(Wp17Buffer,memType)==16 &&
                  offsetof(Wp17Buffer,access)==20 &&
                  offsetof(Wp17Buffer,extIndex)==24 &&
                  offsetof(Wp17Buffer,reference)==32 &&
                  offsetof(Wp17Buffer,extra)==40 &&
                  offsetof(Wp17Buffer,offset)==48 &&
                  offsetof(Wp17Buffer,words)==52,"V17 buffer layout");
WSG_STATIC_ASSERT(sizeof(Wp17Location)==68 && offsetof(Wp17Location,coefficientOffset)==60,
                  "V17 location layout");
#endif
