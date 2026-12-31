// Little-endian SFW1 preset snapshot and key/text lookup (`include/sfwp/state.inc`).
struct Snapshot {
    uint32_t magic,version,count,bank,flags;
    char code[4];
    double values[2][N];
};
static_assert(sizeof(Snapshot)==24+16*N);
constexpr uint32_t snapshotTag=0x31574653; // SFW1
int save(void *h,SfBytes *out){
    REQUIRE_STATE;
    Snapshot p{snapshotTag,1,N,uint32_t(v->selected),uint32_t(v->bypass)|(uint32_t(v->mute)<<1),{},{}};
    const auto id=v->componentId();
    for(unsigned j=0;j<4;j++)p.code[j]=char(id>>(24-8*j));
    std::memcpy(p.values,v->bank,sizeof(p.values));
    return bytes(out,&p,sizeof(p));
}
int loadFromBuffer(void *h,const void *src,uint64_t n){
    REQUIRE_STATE;
    if(n!=sizeof(Snapshot) || !host::validBytes(src,n))return SF_SIZE;
    auto s=host::load<Snapshot>(src);
    if(s.magic!=snapshotTag || s.version!=1 || s.count!=N || s.bank>1 || s.flags>3)return SF_FORMAT;
    const auto sources=controls::presetSources(v->componentId());
    bool allowed=false;
    for(unsigned j=0;j<sources.count;j++)if(!std::memcmp(s.code,sources.ids[j],4)){allowed=true;break;}
    if(!allowed)return SF_FORMAT;
    for(auto &a:s.values)for(unsigned i=0;i<N;i++){
        if(!legal(i,a[i]))return SF_FORMAT;
        a[i]=v->recallValue(i,a[i]);
    }
#ifdef SFWP_PARAMETER_DELAY
    if(State::evaluateDelay(v->candidate(s.values[1-s.bank],s.flags&2,s.flags&1))<0 ||
       !v->acceptDelay(v->candidate(s.values[s.bank],s.flags&2,s.flags&1)))return SF_FORMAT;
#endif
    std::memcpy(v->bank,s.values,sizeof(v->bank));
    v->selected=int(s.bank);v->mute=s.flags&2;v->bypass=s.flags&1;
#if defined(PROJECT_RESET_ON_RECALL) && PROJECT_RESET_ON_RECALL
    v->discardHistory();
#endif
    return SF_OK;
}
int restore(void *h,const SfBytes *src){
    if(!host::valid(src) || src->length>src->capacity)return SF_SIZE;
    return loadFromBuffer(h,src->data,src->length);
}
int WP_GetNumChunks(void *h,int *count){
    if(!state(h)||!host::valid(count))return SF_INVALID;
    *count=1;return SF_OK;
}
int WP_GetChunkSize(void *h,uint64_t *n,bool specific,uint32_t type){
    if(!state(h)||!host::valid(n))return SF_INVALID;
    *n=0;if(specific && type && type!=snapshotTag)return SFWP_UNSUPPORTED;
    *n=sizeof(Snapshot);return SF_OK;
}
int WP_GetChunk(void *h,uint32_t type,SfBytes *out,bool specific){
    if(specific && type && type!=snapshotTag)return SFWP_UNSUPPORTED;
    return save(h,out);
}
int WP_SetChunk(void *h,uint32_t type,const SfBytes *in){
    if(type && type!=snapshotTag)return SFWP_UNSUPPORTED;
    return restore(h,in);
}
int WP_GetPluginValueBinary(void *h,const char *key,void *out,uint64_t n){
    SfBytes b{out,n,0};
    if(eq(key,"sf.state.v1"))return save(h,&b);
    REQUIRE_STATE;
    if(eq(key,"sf.params.v1")){auto p=v->snapshot();return bytes(&b,&p,sizeof(p));}
    return SFWP_UNSUPPORTED;
}
int WP_SetPluginValueBinary(void *h,const char *key,const void *src,uint64_t n){
    return eq(key,"sf.state.v1")?loadFromBuffer(h,src,n):SFWP_UNSUPPORTED;
}
int WP_GetPluginValueStr(void *h,const char *key,SfText *out){
    if(!state(h))return SF_STATE;
    if(eq(key,"Name"))return text(out,desc.name);
    if(eq(key,"Vendor"))return text(out,desc.vendor);
    return WP_GetParamValueString(h,lookup(key),out);
}
int WP_SetPluginValueStr(void *h,const char *key,const char *s){
    int status;return WP_SetControllerValueFromText(h,lookup(key),s,&status);
}
int WP_GetPluginInfo_bool(void *h,uint32_t key,bool *out,int64_t){
    REQUIRE_STATE;if(!out)return SF_INVALID;
    if(key==SF_BYPASS)*out=v->bypass;
    else if(key==SF_ACTIVE)*out=v->active;
    else return SFWP_UNSUPPORTED;
    return SF_OK;
}
int WP_TextCommandWithReply(void *h,const char *cmd,SfText *out){
    REQUIRE_STATE;if(!cmd || !host::valid(out))return SF_INVALID;
    if(std::strncmp(cmd,"get ",4)==0)return WP_GetPluginValueStr(h,cmd+4,out);
    if(eq(cmd,"name"))return text(out,desc.name);
    if(eq(cmd,"setup"))return text(out,v->selected?"setB":"setA");
    if(eq(cmd,"reset")){
#ifdef SFWP_PARAMETER_DELAY
        auto next=v->snapshot();
        for(unsigned i=0;i<N;i++)next.values[i]=float(v->recallValue(i,controls::reset(desc.params[i],i)));
        const int delay=State::evaluateDelay(next);
        if(delay<0)return SF_FORMAT;
#endif
        int rc=text(out,"OK");if(rc)return rc;
#ifdef SFWP_PARAMETER_DELAY
        v->delay=delay;
#endif
        for(unsigned i=0;i<N;i++){
            v->bank[v->selected][i]=v->recallValue(i,controls::reset(desc.params[i],i));
            ++v->revisions[i];
        }
        return SF_OK;
    }
    return SFWP_UNSUPPORTED;
}
