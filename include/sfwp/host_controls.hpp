#pragma once
#include "api.h"
#include "control_registry.hpp"
#include "host_buffer.hpp"
#include "parameter_locks.hpp"
#include <algorithm>
#include <array>
#include <atomic>
#include <charconv>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <memory>
#include <new>
#include <string_view>
#include <type_traits>
#include "mini_json.hpp"
#ifndef SF_RETURN_MEMOBJ
#include "native/wsg_memory.h"
#include "profile.inc"
#endif
#if defined(SFWP_BLOCK_EFFECT) && __has_include("project_delay.hpp")
#include "project_delay.hpp"
#define SFWP_PARAMETER_DELAY
static_assert(std::is_same_v<decltype(&projectDelay),int(*)(const SfParams&)> ||
              std::is_same_v<decltype(&projectDelay),int(*)(const SfParams&) noexcept>,
              "project_delay.hpp requires int projectDelay(const SfParams&)");
#endif
#if __has_include("project_eq.hpp")
#include "project_eq.hpp"
#define SFWP_HAS_PROJECT_EQ 1
static_assert(std::is_same_v<decltype(&projectEqResponse),float(*)(const SfParams&,float)> ||
              std::is_same_v<decltype(&projectEqResponse),float(*)(const SfParams&,float) noexcept>,
              "project_eq.hpp requires float projectEqResponse(const SfParams&, float)");
#endif

extern "C" const unsigned char sfwp_xlmc_start[];
extern "C" const unsigned char sfwp_xlmc_end[];
#ifdef SFWP_HAS_XLAV
extern "C" const unsigned char sfwp_xlav_start[];
extern "C" const unsigned char sfwp_xlav_end[];
#endif

namespace sfwp {
namespace {
using PanelDefinition=NativeDescription;
inline constexpr auto desc=[]{
    auto d=PanelDefinition::descriptor;
#ifdef SFWP_PARAMETER_DELAY
    d.latency=UINT32_MAX;
#endif
    return d;
}();
static_assert(desc.count>0 && desc.count<=SFWP_PARAMS);
static_assert(desc.count==std::size(PanelDefinition::knobs));
static_assert(std::atomic<uint32_t>::is_always_lock_free && std::atomic<float>::is_always_lock_free);
#define SF_SLOT(n,a) int WP_##n a;
#include "slots.def"
#undef SF_SLOT

using std::string_view;
constexpr uint32_t N=desc.count;
static_assert(N==std::size(controls::parameters));
inline bool good(int64_t i) {return i>=0 && i<N;}
inline bool eq(const char *p,const char *q){return p && std::strcmp(p,q)==0;}
inline int lookup(const char *k){
    for(unsigned i=0;i<N;i++)if(eq(k,controls::parameters[i].id))return int(i);
    for(const auto &b:controls::views)if(b.vertical<0 && eq(k,b.name))return b.parameter;
    for(unsigned i=0;i<N;i++)if(eq(k,desc.params[i].name))return int(i);
    return -1;
}
inline bool legal(unsigned i,double x){
    return i<N && controls::validPhysical(desc.params[i],i,x);
}
inline double snap(unsigned i,double x){
    return controls::snap(desc.params[i],i,x);
}
inline int text(SfText *out,string_view s){
    if(!host::valid(out) || s.size()>=UINT32_MAX)return SF_INVALID;
    out->length=uint32_t(s.size());
    if(out->capacity<=s.size() || !host::valid(out->data,s.size()+1))return SF_SIZE;
    if(!s.empty())std::memmove(out->data,s.data(),s.size());
    out->data[s.size()]=0;return SF_OK;
}
inline int bytes(SfBytes *out,const void *src,size_t n){
    if(!host::valid(out) || !src)return SF_INVALID;
    out->length=n;
    if(out->capacity<n || !host::validBytes(out->data,n))return SF_SIZE;
    std::memmove(out->data,src,n);return SF_OK;
}
inline int parse(unsigned i,const char *input,double &x){
    size_t n=0;
    while(n<=96 && input[n])++n;
    if(!n || n>96)return SF_INVALID;
    string_view t(input,n);
    for(unsigned n=0;n<controls::choices(i);n++){
        auto label=controls::caption(i,n);
        if(label && t==label){x=n;return SF_OK;}
    }
    if(t.front()=='+'){
        t.remove_prefix(1);
        if(t.empty() || t.front()=='-')return SF_INVALID;
    }
    auto r=std::from_chars(t.data(),t.data()+t.size(),x);
    if(r.ec!=std::errc() || !legal(i,x))return SF_INVALID;
    t.remove_prefix(size_t(r.ptr-t.data()));
    while(!t.empty() && t.front()==' ')t.remove_prefix(1);
    return t.empty() || t==desc.params[i].unit ? SF_OK:SF_INVALID;
}
inline int format(unsigned i,double x,SfText *out){
    if(!legal(i,x))return SF_INVALID;
    if(controls::choices(i)){
        if(auto label=controls::caption(i,unsigned(x)))return text(out,label);
    }
    const int precision=controls::precision(i);
    char buf[96];auto r=std::to_chars(buf,buf+sizeof(buf),x,std::chars_format::fixed,precision<0?3:precision);
    if(r.ec!=std::errc())return SF_SIZE;
    if(precision>=0)return text(out,string_view(buf,size_t(r.ptr-buf)));
    char* q=r.ptr;while(q>buf && q[-1]=='0')--q;
    if(q>buf && q[-1]=='.')--q;
    string_view unit=desc.params[i].unit;
    if(!unit.empty()){
        if(unit.size()+1>size_t(buf+sizeof(buf)-q))return SF_SIZE;
        *q++=' ';std::memcpy(q,unit.data(),unit.size());q+=unit.size();
    }
    return text(out,string_view(buf,size_t(q-buf)));
}
struct View {
    int phase=0;
    void *target=nullptr;
    bool noImages=false;
};
#ifdef SFWP_DIRECT
#include "direct_layout.inc"
#endif
#ifdef PROJECT_LIVE_LOCK_INDEX
#if defined(PROJECT_LOCKED_TIER_INDEX) && !defined(PROJECT_LIVE_LOCKED_INDICES)
constexpr unsigned PROJECT_LIVE_LOCKED_INDICES[]={PROJECT_LOCKED_TIER_INDEX};
#endif
static_assert([]{
    if(unsigned(PROJECT_LIVE_LOCK_INDEX)>=N)return false;
    std::array<bool,N> used{};
    used[PROJECT_LIVE_LOCK_INDEX]=true;
#ifdef PROJECT_TRIGGER_INDEX
    if(unsigned(PROJECT_TRIGGER_INDEX)>=N || used[PROJECT_TRIGGER_INDEX])return false;
    used[PROJECT_TRIGGER_INDEX]=true;
#endif
    bool any=false;
    for(unsigned i:PROJECT_LIVE_LOCKED_INDICES){
        if(i>=N || used[i])return false;
        used[i]=true;
        any=true;
    }
    return any;
}(),"Live Lock requires distinct, in-range parameter indices");
#endif
struct State {
#ifdef SFWP_LOCK_POLICY
    std::array<bool,N> parameterLocked=[]{
        std::array<bool,N> flags{};
        for(const auto &rule:projectLocks)flags[rule.index]=rule.initiallyLocked;
        return flags;
    }();
#endif
    // Panel edits preserve the current host value, including after a scene change.
    bool liveLocked()const noexcept {
#ifdef PROJECT_LIVE_LOCK_INDEX
        return bank[selected][PROJECT_LIVE_LOCK_INDEX] != 0.;
#else
        return false;
#endif
    }
    double panelValue(unsigned i,double x)const noexcept {
#ifdef PROJECT_LIVE_LOCK_INDEX
        if(liveLocked())for(unsigned index:PROJECT_LIVE_LOCKED_INDICES)if(i==index)return bank[selected][i];
#endif
#ifdef SFWP_LOCK_POLICY
        if(parameterLocked[i])return bank[selected][i];
#else
        (void)i;
#endif
        return x;
    }
#ifdef SFWP_DIRECT
    const DirectLayout *layout=nullptr;
    std::unique_ptr<unsigned char[]> recordStorage;
    void *record=nullptr;
    void *validateRecord=nullptr;
#else
    uint32_t routeOutputs=0,routeMaxRate=0;
    uint32_t component=0;
#endif
#if defined(PROJECT_STAMP_HISTORY) || defined(SFWP_ROUTE_LAYOUTS)
    uint32_t historyGeneration=1;
    void discardHistory() noexcept {
        if(!++historyGeneration)++historyGeneration;
    }
#endif
    unsigned componentId() const noexcept {
#ifdef SFWP_DIRECT
        return layout?layout->route.component:0;
#else
        return component;
#endif
    }
    double bank[2][N]{};
    static double recallValue([[maybe_unused]] unsigned i,double x) noexcept {
#ifdef PROJECT_TRIGGER_INDEX
        static_assert(unsigned(PROJECT_TRIGGER_INDEX)<N);
        if(i==PROJECT_TRIGGER_INDEX)return 0.; // never replay a trigger
#endif
        return x;
    }
    uint64_t revisions[N]{};
    int selected=0;
    bool bypass=false,mute=false,initialized=false,prepared=false,highlight[N]{};
    int64_t refs[N][2]{};
    int midi[N]{};
    SfTransport transport{};
    uint64_t transportRevision=0;
    bool recordingKnown=false;
    uint32_t rate=48000;
    View views[2]{};
    int page=0;
    std::atomic<bool> active{false},locked{false};
#ifdef SFWP_PARAMETER_DELAY
    int delay=-1;
    static int evaluateDelay(const SfParams &candidate) noexcept {
        if(candidate.count!=N)return -1;
        try{return ::projectDelay(candidate);}catch(...){return -1;}
    }
    bool acceptDelay(const SfParams &candidate) noexcept {
        const int proposed=evaluateDelay(candidate);
        if(proposed<0)return false;
        delay=proposed;
        return true;
    }
#endif
    SfParams candidate(const double *values,bool muted,bool bypassed)const noexcept {
        SfParams p{rate,N,uint32_t(muted),uint32_t(bypassed),{}};
        for(unsigned i=0;i<N;i++)p.values[i]=float(values[i]);
        return p;
    }
    SfParams snapshot()const noexcept {
        return candidate(bank[selected],mute,bypass);
    }
    void reset(){
#if defined(PROJECT_STAMP_HISTORY) || defined(SFWP_ROUTE_LAYOUTS)
        discardHistory();
#endif
    }
};
inline State *state(const void *h){
    const auto *handle=static_cast<const SfHandle*>(h);
    if(!host::valid(handle))return nullptr;
    auto *s=static_cast<State*>(handle->object);
    return host::valid(s)?s:nullptr;
}
#ifdef SFWP_PARAMETER_DELAY
extern "C" int sfwpCommittedDelay(const SfHandle *handle)noexcept{
    const auto *s=state(handle);
    return s?s->delay:-1;
}
extern "C" bool sfwpCheckDelay(const SfParams *p)noexcept{
    return host::valid(p) && State::evaluateDelay(*p)>=0;
}
#endif
#define REQUIRE_STATE auto *v=state(h); if(!v)return SF_STATE
extern "C" void sfwpResetTransport(void *h) noexcept {
    if(auto *v=state(h)){v->transport={};v->transportRevision=0;v->recordingKnown=false;}
}
extern "C" uint32_t sfwpTelemetrySegments(int32_t *memTypes,int32_t *extIndices,
                                          int32_t *offsets,int32_t *wordCounts,
                                          uint32_t capacity) noexcept {
#if defined(PROJECT_TELEMETRY_SEGMENTS)
    struct Seg { int32_t memType,extIndex,offsetWords,words; };
    static constexpr Seg kSegs[]=PROJECT_TELEMETRY_SEGMENTS;
    constexpr uint32_t kCount=uint32_t(sizeof(kSegs)/sizeof(kSegs[0]));
    static_assert(kCount>=1u && kCount<=4u,"PROJECT_TELEMETRY_SEGMENTS must have 1..4 entries");
    const uint32_t n=kCount<capacity?kCount:capacity;
    for(uint32_t i=0;i<n;++i){
        if(memTypes)memTypes[i]=kSegs[i].memType;
        if(extIndices)extIndices[i]=kSegs[i].extIndex;
        if(offsets)offsets[i]=kSegs[i].offsetWords;
        if(wordCounts)wordCounts[i]=kSegs[i].words;
    }
    return kCount;
#elif defined(PROJECT_TELEMETRY_OFFSET_WORDS) && defined(PROJECT_TELEMETRY_WORDS)
    static_assert(int64_t(PROJECT_TELEMETRY_OFFSET_WORDS)>=0 && int64_t(PROJECT_TELEMETRY_WORDS)>0,
                  "invalid PROJECT_TELEMETRY_OFFSET_WORDS / PROJECT_TELEMETRY_WORDS");
    if(capacity>=1u){
#ifdef PROJECT_TELEMETRY_MEM_TYPE
        if(memTypes)memTypes[0]=int32_t(PROJECT_TELEMETRY_MEM_TYPE);
#else
        if(memTypes)memTypes[0]=0;
#endif
#ifdef PROJECT_TELEMETRY_EXT_INDEX
        if(extIndices)extIndices[0]=int32_t(PROJECT_TELEMETRY_EXT_INDEX);
#else
        if(extIndices)extIndices[0]=0;
#endif
        if(offsets)offsets[0]=int32_t(PROJECT_TELEMETRY_OFFSET_WORDS);
        if(wordCounts)wordCounts[0]=int32_t(PROJECT_TELEMETRY_WORDS);
    }
    return 1u;
#elif !defined(SFWP_DIRECT) && defined(PROJECT_TELEMETRY_TAIL_WORDS)
    static_assert(int64_t(PROJECT_TELEMETRY_TAIL_WORDS)>0 &&
                  size_t(PROJECT_TELEMETRY_TAIL_WORDS)*4u<=NativeDescription::stateBytes,
                  "invalid PROJECT_TELEMETRY_TAIL_WORDS");
    if(capacity>=1u){
        if(memTypes)memTypes[0]=0;
        if(extIndices)extIndices[0]=0;
        if(offsets)offsets[0]=int32_t(NativeDescription::stateBytes/4u)-int32_t(PROJECT_TELEMETRY_TAIL_WORDS);
        if(wordCounts)wordCounts[0]=int32_t(PROJECT_TELEMETRY_TAIL_WORDS);
    }
    return 1u;
#else
    (void)memTypes;(void)extIndices;(void)offsets;(void)wordCounts;(void)capacity;
    return 0u;
#endif
}
// A lock toggle is an explicit, isolated gesture; a batch never changes
// the constraint under which its other edits were encoded.
extern "C" bool sfwpValidEdit(unsigned index,unsigned count) noexcept {
    if(index>=N || !count || count>N)return false;
#ifdef PROJECT_LIVE_LOCK_INDEX
    return count==1 || index!=PROJECT_LIVE_LOCK_INDEX;
#else
    return true;
#endif
}
#ifndef SFWP_DIRECT
extern "C" int sfwpBindTemplate(void *h,unsigned component,unsigned outputs,unsigned maxRate) noexcept {
    REQUIRE_STATE;
    if(v->routeOutputs || v->initialized || !outputs || maxRate<8000)return SF_STATE;
    v->component=component;v->routeOutputs=outputs;v->routeMaxRate=maxRate;
    v->rate=std::min(48000u,maxRate);
    return SF_OK;
}
#else
extern "C" int sfwpBindLayout(void *h,uint32_t component,uint32_t kind,uint32_t initialRate) noexcept {
    REQUIRE_STATE;
    if(v->layout || v->initialized || v->active)return SF_STATE;
    for(const auto &record:directLayouts){
        if(record.route.component!=component || record.route.kind!=kind)continue;
        if(initialRate<8000 || initialRate>record.route.max_rate)return SF_INVALID;
        const size_t bytes=size_t(record.route.coefficient_words)*4;
        if(bytes){
            const size_t align=std::max<size_t>(record.alignment,1u);
            const size_t stride=((bytes+align-1u)/align)*align;
            size_t room=2u*stride+align-1u;
            v->recordStorage.reset(new(std::nothrow) unsigned char[room]);
            if(!v->recordStorage)return SF_INTERNAL;
            void *base=v->recordStorage.get();
            v->record=std::align(align,2u*stride,base,room);
            if(!v->record)return SF_INTERNAL;
            v->validateRecord=static_cast<unsigned char*>(v->record)+stride;
        }else{
            v->recordStorage.reset();
            v->record=nullptr;
            v->validateRecord=nullptr;
        }
        v->layout=&record;
        v->rate=initialRate;
        return SF_OK;
    }
    return SF_FORMAT;
}
extern "C" bool sfwpPlanDelay(const WsgDelayConfig* config,WsgDelayPlan* out) noexcept {
    if(!host::valid(config) || !host::valid(out))return false;
#ifdef PROJECT_LATENCY_RULE
    try{return wsg_make_delay_plan(PROJECT_LATENCY_RULE(config),out)!=0;}
    catch(...){return false;}
#else
    return wsg_make_delay_plan(PROJECT_LATENCY,out)!=0;
#endif
}
extern "C" bool sfwpAllowsMainOnly(){
#ifdef PROJECT_MAIN_ONLY_FALLBACK
    return PROJECT_MAIN_ONLY_FALLBACK!=0;
#else
    return false;
#endif
}
extern "C" int sfwpEncodeControl(void* h,const controls::Change* changes,unsigned count,void* dst,size_t bytes,
                                 const WsgDelayPlan* delay) noexcept {
    REQUIRE_STATE;
    if(!v->layout || !host::valid(delay))return SF_STATE;
    if(count>N || (count && !host::valid(changes,count)))return SF_INVALID;
    auto route=v->layout->route;
    if(bytes!=size_t(route.coefficient_words)*4 || (bytes && !host::validBytes(dst,bytes)))return SF_SIZE;
    if(v->rate<8000 || v->rate>route.max_rate)return SF_INVALID;
    if(!bytes)return SF_OK;
    route.rate=v->rate;
    const auto &t=v->transport;
    const WsgTransportEvent event{v->transportRevision,uint32_t(t.playing),uint32_t(t.recording),
                                  uint32_t(t.cycling),t.first,t.last,uint32_t(v->recordingKnown)};
    route.transport=&event;
#if defined(PROJECT_STAMP_HISTORY) || defined(SFWP_ROUTE_LAYOUTS)
    route.generation=v->historyGeneration;
#endif
    std::array<double,N> values;
    std::copy_n(v->bank[v->selected],N,values.begin());
    for(unsigned k=0;k<count;++k){
        auto &c=changes[k];
        if(!legal(c.index,c.value))return SF_INVALID;
        // The caller has already resolved panel edits or converted a host state.
        values[c.index]=c.value;
    }
    return v->layout->encode(v->record,dst,bytes,route,values.data(),v->mute,v->bypass,delay);
}
#endif
int WP_CreateInstance(void *h){
    auto *handle=static_cast<SfHandle*>(h);
    if(!host::valid(handle) || handle->object)return SF_STATE;
#ifdef SFWP_LOCK_POLICY
    for(const auto &rule:projectLocks)
        if(!legal(rule.index,rule.value) || std::abs(snap(rule.index,rule.value)-rule.value)>
           1e-12*std::max(1.,std::abs(rule.value)))return SF_FORMAT;
#endif
    auto *s=new(std::nothrow) State{};
    if(!s)return SF_INTERNAL;
    handle->object=s;
    return SF_OK;
}
int WP_DeleteInstance(void *h){
    REQUIRE_STATE;
    if(v->active)return SF_STATE;
    delete v;static_cast<SfHandle*>(h)->object=nullptr;return SF_OK;
}
int WP_InitInstanceData(void *h){
    REQUIRE_STATE;
    if(v->active)return SF_STATE;
#ifdef SFWP_PARAMETER_DELAY
    SfParams initial{v->rate,N,0,0,{}};
    for(unsigned i=0;i<N;i++)initial.values[i]=float(desc.params[i].initial);
    if(!v->acceptDelay(initial))return SF_FORMAT;
#endif
    v->selected=0;v->mute=v->bypass=false;
    for(unsigned i=0;i<N;i++){
        v->bank[0][i]=v->bank[1][i]=desc.params[i].initial;
        v->midi[i]=desc.params[i].cc;
    }
    v->initialized=true;v->prepared=false;return SF_OK;
}
int WP_ChangeSampleRate(void *h,int rate){
    REQUIRE_STATE;
    if(rate<8000 || rate>192000)return SF_INVALID;
#ifdef SFWP_DIRECT
    if(!v->layout || uint32_t(rate)>v->layout->route.max_rate)return SF_INVALID;
#else
    if(uint32_t(rate)>v->routeMaxRate)return SF_INVALID;
#endif
    if(v->active)return SF_STATE;
#ifdef SFWP_PARAMETER_DELAY
    auto next=v->snapshot();next.rate=uint32_t(rate);
    if(!v->acceptDelay(next))return SF_FORMAT;
#endif
    if(v->rate!=uint32_t(rate)){v->transport={};v->transportRevision=0;v->recordingKnown=false;}
    v->rate=uint32_t(rate);v->reset();return SF_OK;
}
int WP_InitAlg(void *h){
    REQUIRE_STATE;
    if(v->active || !v->initialized)return SF_STATE;
    v->reset();v->prepared=true;return SF_OK;
}
int WP_SetProcessActive(void *h,bool enabled){
    REQUIRE_STATE;
    if(enabled && !v->prepared)return SF_STATE;
    v->active=enabled;return SF_OK;
}
int WP_UpdateAlg(void *h){REQUIRE_STATE;(void)v;return SF_OK;}
int WP_UpdateAlgBuf(void *h,SfParams *p){
    REQUIRE_STATE;if(!host::valid(p))return SF_INVALID;
    *p=v->snapshot();return SF_OK;
}
int WP_SetControllerValue(void *h,int i,double value){
    REQUIRE_STATE;
    if(!v->initialized || !legal(i,value))return SF_INVALID;
    value=snap(i,value);
#ifdef SFWP_PARAMETER_DELAY
    auto next=v->snapshot();next.values[i]=float(value);
    if(!v->acceptDelay(next))return SF_FORMAT;
#endif
    v->bank[v->selected][i]=value;++v->revisions[i];return SF_OK;
}
int WP_GetParamState(void *h,int i,double *x){
    REQUIRE_STATE;if(!good(i) || !host::valid(x))return SF_INVALID;
    *x=v->bank[v->selected][i];return SF_OK;
}
int WP_GetParamValueString(void *h,int i,SfText *out){
    double x;int e=WP_GetParamState(h,i,&x);return e?e:format(i,x,out);
}
int WP_TranslateController(void *h,int i,double x,SfText *out){
    if(!state(h) || !good(i))return SF_INVALID;
    return format(i,x,out);
}
int WP_GetControlNameOfLength(void *h,int i,int limit,SfText *out){
    if(!state(h) || !good(i) || limit<0)return SF_INVALID;
    string_view s=desc.params[i].name;size_t n=std::min(size_t(limit),s.size());
    while(n && n<s.size() && (uint8_t(s[n])&0xc0)==0x80)--n;
    return text(out,s.substr(0,n));
}
int WP_SetControllerValueFromText(void *h,int i,const char *s,int *status){
    if(!s || !host::valid(status) || !good(i))return SF_INVALID;
    double x;int rc=parse(i,s,x);*status=rc?rc:WP_SetControllerValue(h,i,x);return *status;
}
int WP_GetActiveSetupType(void *h,uint32_t *out){
    REQUIRE_STATE;if(!host::valid(out))return SF_INVALID;
    *out=v->selected?SFWP_SETUP_B:SFWP_SETUP_A;return SF_OK;
}
int WP_SetActiveSetupType(void *h,uint32_t id){
    REQUIRE_STATE;if(id!=SFWP_SETUP_A && id!=SFWP_SETUP_B)return SF_INVALID;
    auto &target=v->bank[id==SFWP_SETUP_B];
    std::array<double,N> pending;
    for(unsigned i=0;i<N;++i)pending[i]=v->recallValue(i,target[i]);
#ifdef SFWP_PARAMETER_DELAY
    if(!v->acceptDelay(v->candidate(pending.data(),v->mute,v->bypass)))return SF_FORMAT;
#endif
    std::copy_n(pending.begin(),N,target);
    v->selected=id==SFWP_SETUP_B;return SF_OK;
}
int WP_CopySetup(void *h){
    REQUIRE_STATE;std::copy_n(v->bank[v->selected],N,v->bank[1-v->selected]);return SF_OK;
}
int WP_SetBypass(void *h,bool x){
    REQUIRE_STATE;
#ifdef SFWP_PARAMETER_DELAY
    auto next=v->snapshot();next.bypassed=x;
    if(!v->acceptDelay(next))return SF_FORMAT;
#endif
    v->bypass=x;return SF_OK;
}
int WP_SetMute(void *h,bool x){
    REQUIRE_STATE;
#ifdef SFWP_PARAMETER_DELAY
    auto next=v->snapshot();next.muted=x;
    if(!v->acceptDelay(next))return SF_FORMAT;
#endif
    v->mute=x;return SF_OK;
}
int WP_SetAutomationRefCons(void *h,int i,int64_t a,int64_t b){
    REQUIRE_STATE;if(!good(i))return SF_INVALID;
    v->refs[i][0]=a;v->refs[i][1]=b;return SF_OK;
}
extern "C" bool sfwpLiveLocked(void* h) noexcept {
    auto *v=state(h);
    return v && v->liveLocked();
}
extern "C" double sfwpPanelValue(void* h,unsigned i,double value){
    auto *v=state(h);
    return v && i<N?v->panelValue(i,value):value;
}
extern "C" double sfwpConstrained(void* h,unsigned i,double value){
#ifdef SFWP_LOCK_POLICY
    // Custom panels query the lock target independently of the current host value.
    if(auto *v=state(h);v && i<N && v->parameterLocked[i])
        for(const auto &rule:projectLocks)if(rule.index==i)return rule.value;
#endif
    return sfwpPanelValue(h,i,value);
}
extern "C" int sfwpSetParamLock(void* h,unsigned i,bool locked){
    REQUIRE_STATE;
#ifdef SFWP_LOCK_POLICY
    for(const auto &rule:projectLocks)if(i==rule.index){
        if(v->parameterLocked[i]==locked)return SF_OK;
        if(locked && std::abs(v->bank[v->selected][i]-rule.value)>
           1e-12*std::max(1.,std::abs(rule.value)))return SF_STATE;
        v->parameterLocked[i]=locked;
        ++v->revisions[i];
        return SF_OK;
    }
#else
    (void)i;(void)locked;
#endif
    return SFWP_UNSUPPORTED;
}
extern "C" uint64_t sfwpRevision(void *h,int index){
    auto *v=state(h);
    return v && good(index)?v->revisions[index]:0;
}
extern "C" int sfwpCommitControls(void *h,const controls::Change* changes,unsigned count){
    REQUIRE_STATE;
    if(!v->initialized || !count || count>N || !host::valid(changes,count))return SF_INVALID;
    for(unsigned k=0;k<count;k++){
        const auto &c=changes[k];
        if(!legal(c.index,c.value))return SF_INVALID;
        if(!sfwpValidEdit(c.index,count))return SF_STATE;
        for(unsigned j=0;j<k;j++)if(changes[j].index==c.index)return SF_INVALID;
    }
#ifdef SFWP_DIRECT
    if(!v->layout)return SF_STATE;
    {
        auto route=v->layout->route;
        if(v->rate<8000 || v->rate>route.max_rate)return SF_INVALID;
        const size_t bytes=size_t(route.coefficient_words)*4;
        const WsgDelayConfig cfg{route.component,route.kind,v->rate,
                                 route.main_inputs,route.side_inputs,route.outputs,
                                 route.windows_entry};
        WsgDelayPlan delayPlan{};
        if(!sfwpPlanDelay(&cfg,&delayPlan))return SF_FORMAT;
        if(bytes){
            if(!v->record || !v->validateRecord)return SF_INTERNAL;
            route.rate=v->rate;
            const auto &t=v->transport;
            const WsgTransportEvent event{v->transportRevision,uint32_t(t.playing),uint32_t(t.recording),
                                          uint32_t(t.cycling),t.first,t.last,uint32_t(v->recordingKnown)};
            route.transport=&event;
#if defined(PROJECT_STAMP_HISTORY) || defined(SFWP_ROUTE_LAYOUTS)
            route.generation=v->historyGeneration;
#endif
            std::array<double,N> candidate;
            std::copy_n(v->bank[v->selected],N,candidate.begin());
            for(unsigned k=0;k<count;++k){
                const int i=changes[k].index;
                candidate[i]=v->panelValue(unsigned(i),changes[k].value);
            }
            const int encRc=v->layout->encode(v->record,v->validateRecord,bytes,route,
                                              candidate.data(),v->mute,v->bypass,&delayPlan);
            if(encRc)return encRc;
        }
    }
#endif
#ifdef SFWP_PARAMETER_DELAY
    auto next=v->snapshot();
    for(unsigned k=0;k<count;k++)next.values[changes[k].index]=float(v->panelValue(changes[k].index,changes[k].value));
    if(!v->acceptDelay(next))return SF_FORMAT;
#endif
    for(unsigned k=0;k<count;k++){
        const int i=changes[k].index;
        v->bank[v->selected][i]=v->panelValue(i,changes[k].value);
        ++v->revisions[i];
    }
    return SF_OK;
}
extern "C" int sfwpLearnControl(void* h,int i,int cc){
    REQUIRE_STATE;
    if(!good(i) || cc<0 || cc>127)return SF_INVALID;
    for(auto& m:v->midi)if(m==cc)m=-1;
    v->midi[i]=cc;return SF_OK;
}
extern "C" int sfwpPanelPage(void *h,int page){
    REQUIRE_STATE;
    if(page>=controls::pages || page< -1)return SF_INVALID;
    if(page>=0)v->page=page;
    return v->page;
}
extern "C" int sfwpLoadStates(void *h,const void *states,uint32_t setup,int count){
    REQUIRE_STATE;
    if(count<int(N) || !host::validBytes(states,N*sizeof(int32_t)) || !v->initialized)return SF_INVALID;
    const int bank=setup==SFWP_SETUP_A?0:setup==SFWP_SETUP_B?1:-1;
    if(bank<0)return SF_INVALID;
    std::array<double,N> pending;
    for(unsigned i=0;i<N;i++){
        const auto x=host::load<int32_t>(static_cast<const char*>(states)+i*sizeof(int32_t));
        if(x>=0 && !controls::validState(i,x))return SF_INVALID;
        pending[i]=x<0?v->bank[bank][i]:snap(i,controls::physical(desc.params[i],i,x));
        if(!legal(i,pending[i]))return SF_FORMAT;
        pending[i]=v->recallValue(i,pending[i]);
    }
#ifdef SFWP_PARAMETER_DELAY
    const auto values=v->candidate(pending.data(),v->mute,v->bypass);
    if(v->selected==bank?!v->acceptDelay(values):State::evaluateDelay(values)<0)return SF_FORMAT;
#endif
    std::copy_n(pending.begin(),N,v->bank[bank]);
    return SF_OK;
}
extern "C" int sfwpReadRefs(void *h,int i,int64_t *a,int64_t *b){
    REQUIRE_STATE;if(!good(i) || !host::valid(a) || !host::valid(b))return SF_INVALID;
    *a=v->refs[i][0];*b=v->refs[i][1];return SF_OK;
}
int WP_TransportChange(void *h,bool play,bool rec,bool cycle,int first,int last){
    REQUIRE_STATE;if(cycle && last<=first)return SF_INVALID;
    v->transport={play,rec,cycle,first,last};
    v->recordingKnown=true;
    if(!++v->transportRevision)++v->transportRevision;
    return SF_OK;
}
extern "C" int sfwpLegacyTransport(void *h,bool play,bool cycle,int first,int last){
    REQUIRE_STATE;
    int rc=WP_TransportChange(h,play,false,cycle,first,last);
    if(!rc)v->recordingKnown=false;
    return rc;
}
int WP_ProcessMidi(void *h,const SfMidi *event){
    REQUIRE_STATE;
    if(!event || event->data1>127 || event->data2>127)return SF_INVALID;
    if((event->status&0xf0)!=0xb0)return SFWP_UNSUPPORTED;
    for(unsigned i=0;i<N;i++){
        auto &p=desc.params[i];
        if(v->midi[i]==event->data1)return WP_SetControllerValue(h,i,controls::fromFraction(p,i,event->data2/127.));
    }
    return SFWP_UNSUPPORTED;
}

#include "state.inc"
#include "audio.inc"
#include "view.inc"
#include "rpc.inc"
#undef REQUIRE_STATE
const SfApi table={SFWP_VERSION,sizeof(SfApi),&desc,save,restore,
#define SF_SLOT(n,a) WP_##n,
#include "slots.def"
#undef SF_SLOT
};
}
}
extern "C" const SfApi* sfwpInternalTable(uint32_t version,uint32_t bytes){
    return version==SFWP_VERSION && bytes==sizeof(SfApi)?&sfwp::table:nullptr;
}
