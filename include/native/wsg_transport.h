#ifndef OPENWSG_WSG_TRANSPORT_H
#define OPENWSG_WSG_TRANSPORT_H
#include <stdint.h>
/* Control-side WP_TransportChange snapshot. Not a declaration of slot 10.
   A zero revision means the binding has not received a transport event. */
typedef struct WsgTransportEvent {
    uint64_t revision;
    uint32_t playing,recording,cycle_active;
    int32_t loop_start_samples,loop_end_samples;
    uint32_t recording_known;
} WsgTransportEvent;
#endif
