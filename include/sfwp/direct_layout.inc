// Direct-mode coefficient packet encoder table (`include/sfwp/direct_layout.inc`).
struct DirectLayout {
    WsgControlRoute route;
    size_t alignment;
    int (*encode)(void*,void*,size_t,const WsgControlRoute&,const double*,int,int,const WsgDelayPlan*) noexcept;
};
inline int encodeEmpty(void*,void*,size_t bytes,const WsgControlRoute &route,const double*,
                       int,int,const WsgDelayPlan*) noexcept {
    return (route.coefficient_words==0 && bytes==0) ? SF_OK : SF_SIZE;
}
template<class Record,auto Encoder=nullptr>
int encodeRecord(void *scratch,void *dst,size_t bytes,const WsgControlRoute &route,const double *values,
                 int mute,int bypass,const WsgDelayPlan *delay) noexcept {
    static_assert(std::is_trivial_v<Record> && std::is_standard_layout_v<Record>);
    if(!scratch || bytes!=sizeof(Record))return SF_SIZE;
    try {
        std::memset(scratch,0,bytes);
        Record &encoded=*::new(scratch) Record{};
#ifdef SFWP_ROUTE_LAYOUTS
        if(!Encoder(&encoded,&route,values,N,mute,bypass,delay))return SF_FORMAT;
#else
#ifdef PROJECT_LATENCY_RULE
        if(!project_encode_at(&encoded,route.rate,values,N,mute,bypass,delay))return SF_FORMAT;
#else
        (void)delay;
        if(!project_encode(&encoded,route.rate,values,N,mute,bypass))return SF_FORMAT;
#endif
#ifdef PROJECT_STAMP_HISTORY
        PROJECT_STAMP_HISTORY(&encoded,route.generation);
#endif
#endif
        std::memcpy(dst,&encoded,sizeof encoded);
    }catch(...){return SF_INTERNAL;}
    return SF_OK;
}
inline constexpr DirectLayout directLayouts[]={
#include "route_bindings.inc"
};
