#ifndef OPENWSG_NATIVE_WSG_MEMORY_H
#define OPENWSG_NATIVE_WSG_MEMORY_H
#include <stddef.h>
#include <stdint.h>
#include <string.h>

/* Read-only Windows V17 *request metadata*. This is NOT the ExternStruct
   passed to a processor, not an allocation, and not a Linux wire record.
   Only use on a copy from a supported resource reader. Leave all other
   bytes opaque. No conversion from declared sizes to bytes is implied. */
enum { WSG_WIN17_REQUEST_RECORD_BYTES=48 };
/* Offsets within runtime-constructed V17 request objects, not a definition
   of an STL vector or the processor's slot 9. Never free these with CRT free. */
enum { WSG_WIN17_REQR_LIST=40, WSG_WIN17_PMRQ_LIST=16, WSG_WIN17_PMRQ_REFERENCE=128 };
enum {
    WSG_XMEM=0x584d454d, WSG_YMEM=0x594d454d,
    WSG_LMEM=0x4c4d454d, WSG_EMEM=0x454d454d
};
typedef struct {
    uint32_t space_fourcc;
    uint32_t declared_size;
    uint32_t access_count;
    uint8_t cyclic;
} WsgWin17RequestFields;

static inline int wsg_win17_request_fields(const unsigned char *records,size_t bytes,
                                            size_t index,WsgWin17RequestFields *out){
    if(!records || !out || bytes%WSG_WIN17_REQUEST_RECORD_BYTES ||
       index>=bytes/WSG_WIN17_REQUEST_RECORD_BYTES)return 0;
    const unsigned char* p=records+index*WSG_WIN17_REQUEST_RECORD_BYTES;
    if(p[8]>1)return 0;
    memcpy(&out->space_fourcc,p,4);
    memcpy(&out->declared_size,p+4,4);
    memcpy(&out->access_count,p+32,4);
    out->cyclic=p[8];
    return 1;
}
#endif
