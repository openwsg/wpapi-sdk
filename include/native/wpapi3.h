#ifndef OPENWSG_NATIVE_WPAPI3_H
#define OPENWSG_NATIVE_WPAPI3_H
#include "wsg_audio_buffer.h"
/* Measured x64 V17 call envelope only. Buffers are borrowed, not retained. */
typedef struct Wp17Api3Call {
    uint32_t version; int32_t status; void *instance;
    const char *request; char *reply; int32_t replyCapacity; uint32_t reserved;
    void *binary; int32_t binaryBytes; uint32_t reserved2; void *extra;
} Wp17Api3Call;
WSG_STATIC_ASSERT(sizeof(Wp17Api3Call)==64 && offsetof(Wp17Api3Call,binary)==40 &&
                  offsetof(Wp17Api3Call,extra)==56,"V17 API3 layout");
#endif
