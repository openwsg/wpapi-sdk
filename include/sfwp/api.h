#ifndef SFWP_API_H
#define SFWP_API_H
/* Internal LV1 Control-Shell Core State Contract (`include/sfwp/api.h`). */
#include <stdint.h>
#include <stddef.h>
#include "../native/wsg_audio_buffer.h"
#include "../native/wpapi3.h"
#ifndef __cplusplus
#include <stdbool.h>
#else
extern "C" {
#endif
#ifdef _WIN32
#define SFWP_EXPORT __declspec(dllexport)
#else
#define SFWP_EXPORT __attribute__((visibility("default")))
#endif
#define SFWP_VERSION 0x00010002u
#ifdef SFWP_PROJECT_CAPACITY
#define SFWP_PARAMS SFWP_PROJECT_CAPACITY
#else
#define SFWP_PARAMS 16
#endif
#define SFWP_SETUP_A 0x73657441u
#define SFWP_SETUP_B 0x73657442u
enum { SF_OK=0, SF_INVALID=-1, SF_SIZE=-2, SF_STATE=-3, SF_FORMAT=-4,
       SFWP_UNSUPPORTED=-25, SF_INTERNAL=-99 };
enum { SF_X64=0x53463634, SF_LINUX=0x53464c58, SF_FLOAT32=WSG_FLOAT32, SF_PCM16=WSG_PCM16 };
#ifdef SFWP_HAS_XLAV
enum { SF_X64_AVX=0x584c4156 };
#endif
enum { SF_BYPASS=2, SF_ACTIVE=10 };
typedef struct { const char *name, *unit; double minimum, maximum, initial, step; int32_t cc; } SfParam;
typedef struct {
    const char *name,*vendor,*mono,*stereo;
    uint32_t count,latency;
    const SfParam *params;
    const char *monoToStereo;
} SfDescriptor;
typedef struct { char *data; uint32_t capacity, length; } SfText;
typedef struct { void *data; uint64_t capacity, length; } SfBytes;
typedef WsgAudioBuffer SfChannel;
typedef struct { int16_t top,left,bottom,right; } SfRect;
typedef Wp17Api3Call SfCall;
typedef struct { bool playing,recording,cycling; int32_t first,last; } SfTransport;
typedef struct { uint8_t status,data1,data2; } SfMidi;
#ifdef SFWP_VIEW_CAPACITY
#define SFWP_VIEWS SFWP_VIEW_CAPACITY
#else
#define SFWP_VIEWS SFWP_PARAMS
#endif
typedef struct {
    int32_t control;
    SfRect rect;
    double normalized;
    bool highlighted;
    bool readOnly;
    uint8_t action;
    int32_t vertical;
    double verticalPosition;
    char verticalLabel[64],verticalDisplay[64];
    char label[64],display[64];
} SfDraw;
typedef struct { uint32_t count; SfDraw items[SFWP_VIEWS]; } SfDrawList;
typedef struct { uint32_t rate,count,muted,bypassed; float values[SFWP_PARAMS]; } SfParams;
typedef struct { uint32_t channels,maxFrames; uint64_t stateBytes,coefBytes; } SfRequirements;
typedef struct {
    uint32_t version,size;
    const SfDescriptor *descriptor;
    int (*save)(void *,SfBytes *);
    int (*restore)(void *,const SfBytes *);
#define SF_SLOT(name, args) int (*WP_##name) args;
#include "slots.def"
#undef SF_SLOT
} SfApi;
typedef struct { void *object; } SfHandle;
#ifdef __cplusplus
}
static_assert(sizeof(void*)==8 && sizeof(SfCall)==64 && offsetof(SfCall,binary)==40);
static_assert(sizeof(SfChannel)==32 && sizeof(SfRect)==8 && sizeof(SfParams)==(4+SFWP_PARAMS)*4);
#endif
#endif
