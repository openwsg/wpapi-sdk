int WP_LocateDSP(void *h,SfRequirements *req){
    if(!state(h)||!host::valid(req))return SF_INVALID;
#ifdef SFWP_DIRECT
    const auto *layout=state(h)->layout;
    if(!layout)return SF_STATE;
    const auto &r=layout->route;
    *req={r.outputs,65536,uint64_t(r.state_words)*4,uint64_t(r.coefficient_words)*4};
#else
    if(!state(h)->routeOutputs)return SF_STATE;
    *req={state(h)->routeOutputs,65536,NativeDescription::stateBytes,sizeof(SfParams)};
#endif
    return SF_OK;
}
int WP_CallProcessSideAlloc(void *h){
    REQUIRE_STATE;if(v->active || !v->initialized)return SF_STATE;
    v->reset();v->prepared=true;return SF_OK;
}
int WP_GetNSProcessSize(void *h,int cpu,int system,uint64_t *out){
    if(!state(h)||!host::valid(out))return SF_INVALID;
    *out=0;if(system!=SF_LINUX)return SFWP_UNSUPPORTED;
#ifdef SFWP_HAS_XLAV
    if(cpu==SF_X64_AVX){*out=uint64_t(sfwp_xlav_end-sfwp_xlav_start);return *out?SF_OK:SFWP_UNSUPPORTED;}
#endif
    if(cpu!=SF_X64)return SFWP_UNSUPPORTED;
    *out=uint64_t(sfwp_xlmc_end-sfwp_xlmc_start);return *out?SF_OK:SFWP_UNSUPPORTED;
}
int WP_RetrieveNSProcessCode(void *h,int cpu,int system,SfBytes *dst){
    uint64_t n;int rc=WP_GetNSProcessSize(h,cpu,system,&n);
#ifdef SFWP_HAS_XLAV
    if(!rc && cpu==SF_X64_AVX)return bytes(dst,sfwp_xlav_start,n);
#endif
    return rc?rc:bytes(dst,sfwp_xlmc_start,n);
}
int WP_ResetAudioBuffers(void *h){
    REQUIRE_STATE;if(v->active)return SF_STATE;
    v->reset();return SF_OK;
}
int WP_ProcessFunctionLock(void *h,bool b){
    REQUIRE_STATE;if(v->locked.exchange(b)==b)return SF_STATE;return SF_OK;
}
int WP_GetEqCurveData(void *h,const float *hz,uint32_t n,float *db){
    REQUIRE_STATE;if(n>65536 || !host::valid(hz,n) || !host::valid(db,n))return SF_INVALID;
    auto p=v->snapshot();
    for(unsigned i=0;i<n;i++)if(!(hz[i]>=0 && hz[i]<=p.rate/2.f))return SF_INVALID;
#ifdef SFWP_HAS_PROJECT_EQ
    try{
        for(unsigned i=0;i<n;i++){
            const float value=p.muted?-180.f:p.bypassed?0.f:projectEqResponse(p,hz[i]);
            if(!std::isfinite(value))return SFWP_UNSUPPORTED;
            db[i]=value;
        }
    }catch(...){return SF_INTERNAL;}
    return SF_OK;
#else
    (void)db;
    return SFWP_UNSUPPORTED;
#endif
}
int WP_GetGraphDataAsGraphicStream(void *h,SfBytes *out){
    REQUIRE_STATE;
    float hz[128],db[128],pairs[256];
    for(int i=0;i<128;i++)hz[i]=20*std::pow(std::min(20000.f,v->rate*.5f)/20,i/127.f);
    hz[127]=std::min(20000.f,v->rate*.5f);
    int rc=WP_GetEqCurveData(h,hz,128,db);if(rc)return rc;
    for(unsigned i=0;i<128;i++){pairs[2*i]=hz[i];pairs[2*i+1]=db[i];}
    return bytes(out,pairs,sizeof(pairs));
}
int WP_GetGraphDataAsGraphicStreamForControl(void *h,uint64_t id,SfBytes *out){
    return id<N?WP_GetGraphDataAsGraphicStream(h,out):SF_INVALID;
}
