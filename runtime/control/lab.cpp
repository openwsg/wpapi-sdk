// Pure LV1 Control-Shell WP_* entry bridge (`SFWP_PROXY` + `SFWP_RELEASE`).
#include "sfwp/lab.h"
#include "sfwp/control_registry.hpp"
#include <algorithm>
#include <cmath>
#include <cstring>
#include <vector>
#include "proxy_internal.hpp"
#include "proxy_view_state.hpp"

using sfproxy::Slot;
using sfproxy::Control;
using sfproxy::endGestures;
using sfproxy::recalled;
using sfproxy::switchSetup;
using sfproxy::snapshotPacket;
using sfproxy::userEdit;
using sfproxy::userEdits;
using sfproxy::updateAlgorithm;
using sfproxy::RpcAccess;
#include "proxy_scene.hpp"

#define FORWARD0(name) API WP_##name(void *key){return sfproxy::withSlot(key,[](Slot &s)->int{return s.api().WP_##name(&s.h);});}
#define FORWARD1(name,type) API WP_##name(void *key,type x){return sfproxy::withSlot(key,[x](Slot &s)->int{return s.api().WP_##name(&s.h,x);});}

static int initInstanceDataLocked(Control &guard,Slot &s){
    if(!s.suspend())return SF_STATE;
    int rc=s.api().WP_SetProcessActive(&s.h,false);
    if(!rc)rc=s.api().WP_InitInstanceData(&s.h);
    if(!rc){
        s.prepared=false;
        s.clearLevels();
        recalled(guard,false);
        s.syncDelayTracking();
    }
    return rc;
}
static int initAlgLocked(Control &guard,Slot &s){
    if(!s.suspend())return SF_STATE;
    int rc=s.api().WP_SetProcessActive(&s.h,false);
    if(!rc)rc=s.api().WP_InitAlg(&s.h);
    s.prepared=!rc;
    bool bumpEpoch=false;
    if(!rc){
        s.clearLevels();
        bumpEpoch=s.native->bindingGeneration>0u && (s.native->located || s.native->remoteMetersActive());
        s.native->invalidateTelemetryLifecycle(bumpEpoch);
    }
    if(!rc)rc=s.api().WP_SetProcessActive(&s.h,s.requested);
    if(!rc && s.native->bindingGeneration>0u && s.native->located &&
       s.native->allocate && !s.native->paused && guard.isTopLevel()){
        (void)snapshotPacket(guard,nullptr);
    }
    return rc;
}
static int setProcessActiveLocked(Slot &s,bool on){
    if(!s.suspend())return SF_STATE;
    int rc=s.api().WP_SetProcessActive(&s.h,on && s.prepared);
    if(!rc)s.requested=on;
    return rc;
}
API WP_InitInstanceData(void *key){
    return sfproxy::withControl(key,[](Control &guard,Slot &s) -> int {
        return initInstanceDataLocked(guard,s);
    });
}
API WP_InitAlg(void *key){
    return sfproxy::withControl(key,[](Control &guard,Slot &s) -> int {
        return initAlgLocked(guard,s);
    });
}
API WP_SetProcessActive(void *key,bool on){
    return sfproxy::withSlot(key,[on](Slot &s) -> int {
        return setProcessActiveLocked(s,on);
    });
}
FORWARD0(CopySetup)
API WP_DoIdleAlg(void *key){
    const int rc=WP_MetersReadFromDSP(key);
    return sfproxy::withControl(key,[rc](Control &guard,Slot &s) -> int {
        const auto &hooks=sfpanel::customHooks();
        if(hooks.refresh){
            SfParams params{};
            if(!s.api().WP_UpdateAlgBuf(&s.h,&params) && params.count==s.api().descriptor->count){
                try{hooks.refresh(s,params);}catch(...){}
            }
        }
        sfproxy::flushDirtyCoefs(guard);
        return rc;
    });
}
FORWARD0(CreateGUI)
FORWARD0(CreateAdditionalGUIs)
FORWARD1(InitGUI,bool)
FORWARD1(GetViewRect,SfRect*)
API WP_SetActiveSetupType(void *key,uint32_t id){
    return sfproxy::withControl(key,[id](Control &guard,Slot &) -> int {
        return switchSetup(guard,id);
    });
}
FORWARD1(GetActiveSetupType,uint32_t*)
FORWARD1(GetNumChunks,int*)
API WP_SetMute(void *key,bool x){
    return sfproxy::withSlot(key,[x](Slot &s) -> int {
        int rc=s.api().WP_SetMute(&s.h,x);
        if(!rc){s.native->invalidateViews();s.controlsChanged();}
        return rc;
    });
}
API WP_SetBypass(void *key,bool x){
    return sfproxy::withSlot(key,[x](Slot &s) -> int {
        int rc=s.api().WP_SetBypass(&s.h,x);
        if(!rc){s.native->invalidateViews();s.controlsChanged();}
        return rc;
    });
}
#ifndef SFWP_MIN_SAMPLE_RATE
#define SFWP_MIN_SAMPLE_RATE 8000
#endif

static int changeSampleRateLocked(Control &guard,Slot &s,int rate,bool pushToDsp=true){
    if(rate<SFWP_MIN_SAMPLE_RATE || uint32_t(rate)>s.b.rateLimit)return SF_INVALID;
#ifdef SFWP_DIRECT
    const bool rateChanged=(s.native->delayConfig.rate!=uint32_t(rate));
    WsgDelayPlan next{};
    if(!s.native->planDelay(uint32_t(rate),next))return SF_FORMAT;
#elif defined(SFWP_PARAMETER_DELAY)
    const bool rateChanged=(s.native->telemetryLastRate!=0u && s.native->telemetryLastRate!=uint32_t(rate));
    SfParams candidate{};
    if(s.api().WP_UpdateAlgBuf(&s.h,&candidate))return SF_STATE;
    candidate.rate=uint32_t(rate);
    if(!sfwpCheckDelay(&candidate))return SF_FORMAT;
#else
    const bool rateChanged=(s.native->telemetryLastRate!=0u && s.native->telemetryLastRate!=uint32_t(rate));
#endif
    if(!s.suspend())return SF_STATE;
    int rc=s.api().WP_SetProcessActive(&s.h,false);
    if(!rc)rc=s.api().WP_ChangeSampleRate(&s.h,rate);
    if(!rc)rc=s.api().WP_SetProcessActive(&s.h,s.requested && s.prepared);
    if(!rc){
#ifdef SFWP_DIRECT
        s.native->delayConfig.rate=uint32_t(rate);
        s.native->delay=next;
#endif
        s.native->telemetryLastRate=uint32_t(rate);
        s.clearLevels();
        s.native->invalidateTelemetryLifecycle(rateChanged && s.native->bindingGeneration>0u);
        s.syncDelayTracking();
    }
#ifdef SFWP_DIRECT
    if(!rc && rateChanged){
        s.native->invalidateViews();
        if(pushToDsp && s.native->allocate && !s.native->paused && guard.isTopLevel()){
            (void)updateAlgorithm(guard);
        }
    }
#else
    (void)guard;(void)pushToDsp;
#endif
    return rc;
}
API WP_ChangeSampleRate(void *key,int rate){
    return sfproxy::withControl(key,[rate](Control &guard,Slot &s) -> int {
        return changeSampleRateLocked(guard,s,rate,true);
    });
}
API WP_GetPluginInfo_struct(void *key,uint32_t type,void *out,int64_t index){
    return sfproxy::withSlot(key,[&](Slot &s)->int{
        if(!out)return SF_INVALID;
        if(type==sfbridge::code("caui") && index==0){
            const auto& desc=*s.api().descriptor;
            const int i=sfwp::control_info::index(out,desc.count);
            if(i<0)return SF_INVALID;
            double x=0;int64_t a=0,b=0;
            char buffer[96]{};SfText text{buffer,sizeof(buffer),0};
            if(s.api().WP_GetParamState(&s.h,i,&x)!=SF_OK ||
               s.api().WP_GetParamValueString(&s.h,i,&text)!=SF_OK ||
               sfwpReadRefs(&s.h,i,&a,&b)!=SF_OK)return SF_STATE;
            const SfParam& param=desc.params[i];
            return sfwp::control_info::write(out,desc.count,i,param.name,param.unit?param.unit:"",
                                             buffer,s.state(i,x),x,a,b,s.state(i,sfwp::controls::reset(param,i)),
                                             sfwp::control_info::bytes,sfwp::controls::choices(i))?SF_OK:SF_INVALID;
        }
        if(type==sfbridge::code("PmRq") && index==0){
            if(int rc=s.native->deliverRequests(s.b,out,WSG_WIN17_PMRQ_LIST))return rc;
            const int64_t sizes[]={s.native->coefficientWords,s.native->stateWords};
            std::memcpy(out,sizes,sizeof(sizes));
            std::memcpy(static_cast<unsigned char*>(out)+WSG_WIN17_PMRQ_REFERENCE,&s.native->reference,sizeof(int64_t));
            return SF_OK;
        }
        if(type!=0x72657152 || index!=0)return SFWP_UNSUPPORTED; // reqR
        if(!s.b.request)return SF_STATE;
        if(int rc=s.native->deliverRequests(s.b,out,WSG_WIN17_REQR_LIST))return rc;
        auto *dst=static_cast<unsigned char*>(out);
        auto *src=static_cast<const unsigned char*>(s.b.request);
        std::memcpy(dst+8,src+8,32);
        std::memcpy(dst+64,src+64,24);
        return SF_OK;
    });
}
static int getChunkSizeLocked(Slot &s,uint64_t *n,bool specific,uint32_t type){
    if(!sfwp::host::valid(n))return SF_INVALID;
    if(type==sfscene::id){
        *n=0;return sfscene::output(s,n,nullptr);
    }
    int rc=s.api().WP_GetChunkSize(&s.h,n,specific,type);
#ifdef SF_STATE_TRAILER
    if(!rc)*n+=sizeof(SF_STATE_TRAILER)-1;
#endif
    return rc;
}
API WP_GetChunkSize(void *key,uint64_t *n,bool specific,uint32_t type){
    return sfproxy::withSlot(key,[&](Slot &s)->int{
        return getChunkSizeLocked(s,n,specific,type);
    });
}
API WP_GetChunk(void *key,uint32_t type,void *out,bool specific){
    return sfproxy::withSlot(key,[&](Slot &s)->int{
        if(!out)return SF_INVALID;
        if(!s.b.assignBytes)return SF_STATE;
        if(type==sfscene::id)return sfscene::output(s,nullptr,out);
        uint64_t n=0;
        int rc=getChunkSizeLocked(s,&n,specific,type);if(rc)return rc;
        if(!n || n>1024*1024)return SF_SIZE;
        try{
            std::vector<char> data(n);
            SfBytes b{data.data(),n,0};
            rc=s.api().WP_GetChunk(&s.h,type,&b,specific);
            if(rc)return rc;
#ifdef SF_STATE_TRAILER
            const size_t extra=sizeof(SF_STATE_TRAILER)-1;
            if(b.length!=n-extra)return SF_FORMAT;
            std::memcpy(data.data()+b.length,SF_STATE_TRAILER,extra);
            b.length+=extra;
#endif
            return s.b.assignBytes(out,data.data(),b.length);
        }catch(...){return SF_INTERNAL;}
    });
}
API WP_SetChunk(void *key,uint32_t type,const void *in){
    return sfproxy::withControl(key,[type,in](Control &guard,Slot &s) -> int {
        if(!in)return SF_INVALID;
        // Reject unknown selectors and short records before asking the host
        // for a borrowed pointer, including builds with a resource trailer.
        uint64_t size=0;
        const bool scene=type==sfscene::id;
        if(!scene){
            int rc=s.api().WP_GetChunkSize(&s.h,&size,true,type);
            if(rc)return rc;
        }
#ifdef SF_STATE_TRAILER
        constexpr std::string_view trailer=SF_STATE_TRAILER;
#else
        constexpr std::string_view trailer{};
#endif
        SfBytes b{};
        const auto total=size+trailer.size();
        if(total>1024*1024)return SF_SIZE;
        int rc=s.borrowBytes(in,b,scene?1:total,scene?512*1024:total);
        if(rc==SF_SIZE && (scene || !trailer.empty()))return SF_FORMAT;
        if(rc)return rc;
        if(!scene && !trailer.empty()){
            if(std::string_view(static_cast<char*>(b.data)+size,trailer.size())!=trailer)return SF_FORMAT;
            b.length=size;
        }
        rc=scene?sfscene::restore(s,b):s.api().WP_SetChunk(&s.h,type,&b);
        if(!rc){recalled(guard);s.syncDelayTracking();}
        return rc;
    });
}
API WP_GetParamState(void *key,int index,double *value){
    return sfproxy::withSlot(key,[&](Slot &s)->int{
        if(!sfwp::host::valid(value) || !s.valid(index))return SF_INVALID;
        double x;int rc=s.api().WP_GetParamState(&s.h,index,&x);
        if(!rc)*value=s.state(index,x);
        return rc;
    });
}
API WP_GetControlState(void *key,int i,double *out){return WP_GetParamState(key,i,out);}
API WP_SetControllerValue(void *key,int index,double state){
    return sfproxy::withSlot(key,[&](Slot &s)->int{
        if(!s.valid(index) || !sfwp::controls::validState(index,state))return SF_INVALID;
        int rc=s.api().WP_SetControllerValue(&s.h,index,s.physical(index,state));
        if(!rc)s.controlsChanged();
        return rc;
    });
}
API WP_GetParamValueString(void *key,int index,void *fixed){
    return sfproxy::withSlot(key,[&](Slot &s)->int{
        if(!fixed)return SF_INVALID;
        char text[128];SfText out{text,sizeof(text),0};
        int rc=s.api().WP_GetParamValueString(&s.h,index,&out);if(rc)return rc;
        return s.assignFixedText(fixed,text);
    });
}
API WP_SetControllerValueFromText(void *key,int index,const char *text,bool *ok){
    return sfproxy::withSlot(key,[&](Slot &s)->int{
        if(!ok)return SF_INVALID;
        int status=SF_INVALID;int rc=s.api().WP_SetControllerValueFromText(&s.h,index,text,&status);
        *ok=!rc && !status;
        if(*ok)s.controlsChanged();
        return rc;
    });
}
static int linuxTarget(int processor,int os){
    if(os!=4)return 0;
    switch(processor){
        case 11:
#ifdef SFWP_HAS_XLAV
            return SF_X64_AVX;
#else
            return SF_X64;
#endif
        case 0:case 10:case 12:return SF_X64;
        default:return 0;
    }
}
API WP_GetNSProcessSize(void *key,int proc,int os,uint64_t *n){
    return sfproxy::withSlot(key,[&](Slot &s)->int{
        s.image=0;s.processor=-1;
        if(!sfwp::host::valid(n))return SF_INVALID;
        *n=0;
        const int target=linuxTarget(proc,os);
        if(!target)return SFWP_UNSUPPORTED;
        int rc=s.api().WP_GetNSProcessSize(&s.h,target,SF_LINUX,n);
        if(!rc){s.image=*n;s.processor=proc;}
        return rc;
    });
}
API WP_RetrieveNSProcessCode(void *key,int proc,int os,char *data){
    return sfproxy::withSlot(key,[&](Slot &s)->int{
        const auto bytes=s.image;
        const int expected=s.processor;
        s.image=0;s.processor=-1;
        const int target=linuxTarget(proc,os);
        if(!data || !bytes || !target || proc!=expected)return SF_INVALID;
        SfBytes b{data,bytes,0};
        return s.api().WP_RetrieveNSProcessCode(&s.h,target,SF_LINUX,&b);
    });
}
API WP_MetersGetValue(void *key,uint32_t i,double *level,int *clip){
    return sfproxy::withSlot(key,[&](Slot &s)->int{
        if(i>=s.b.outputs || i>=sfbridge::outputCapacity ||
           !sfwp::host::valid(level) || !sfwp::host::valid(clip))return SF_INVALID;
        const auto &n=*s.native;
        const auto &m=(n.remoteMetersActive() || n.held)?n.meters:sfbridge::MeterValues{};
        *level=m.peak[i];
        *clip=int(m.clip[i]);
        return SF_OK;
    });
}
#include "proxy_ops.inc"
