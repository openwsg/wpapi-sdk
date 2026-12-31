#ifndef OPENWSG_WSG_ROUTE_H
#define OPENWSG_WSG_ROUTE_H
#include "wsg_latency.h"
#include "wsg_memory.h"
#include "wsg_transport.h"
/* Control-thread input to an author's encoder, not a WaveShell structure.
   Pointers and values are borrowed for one call. No prefix is written into
   the processor's coefficient or state bytes by the SDK. */
typedef struct WsgControlRoute {
    uint32_t component,kind,rate,max_rate;
    uint32_t main_inputs,side_inputs,outputs;
    uint32_t coefficient_words,state_words,generation;
    const char *windows_entry,*linux_entry;
    uint32_t external_count;
    const WsgWin17RequestFields *external_requests;
    const WsgTransportEvent *transport;
} WsgControlRoute;
#endif
