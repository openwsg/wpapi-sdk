#ifndef SFWP_PROXY_EXTENSIONS_H
#define SFWP_PROXY_EXTENSIONS_H
#include "api.h"
/* OpenWSG-owned selectors. These IDs do not claim third-party semantics. */
enum {
    SF_PROXY_BYPASS=0x53466270u, /* SFbp bool */
    SF_PROXY_MUTE=0x53466d75u,   /* SFmu bool */
    SF_PROXY_TEXT=0x53467478u,   /* SFtx text in display units, index = parameter */
    SF_PROXY_REAL=0x53467277u,   /* SFrw double, direct adapter extension */
    SF_PROXY_SETUP=0x53466162u,  /* SFab uint32_t, setA or setB */
    SF_PROXY_TRANSPORT=0x53467472u /* SFtr SfProxyTransport* */
};
typedef struct { uint32_t size,flags; int32_t first,last; } SfProxyTransport;
/* Flags 1: playing, 2: recording, 4: cycling. */
typedef struct {
    uint32_t channel,type,options,reserved,clipFlag,format;
    char name[64];
    uint32_t extra;
} SfProxyMeterInfo;
/* Adapter's V17 test profile. Preserves unused bytes from the runtime constructor. */
typedef struct {
    uint32_t action,contact;
    float x,y;
    uint8_t reserved[24],ignored,tail[31];
} SfProxyTouch;
#ifdef __cplusplus
static_assert(sizeof(SfProxyTouch)==72 && offsetof(SfProxyTouch,ignored)==40);
static_assert(sizeof(SfProxyMeterInfo)==92 && offsetof(SfProxyMeterInfo,name)==24);
static_assert(sizeof(SfProxyTransport)==16);
#endif
#endif
