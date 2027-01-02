#include "sfwp/process_xml.hpp"
#include "gui/viewport_transform.hpp"
#include "proxy_view_state.hpp"
#include <filesystem>
using sfbridge::code;
namespace {
double *scalingProperty(Slot &s,std::string_view name){
    if(name=="GUI_application_scaling_factor")return &s.applicationScale;
    if(name=="Primary:GUI_scaling_factor" || name=="GUI_scaling_factor")return &s.primaryScale;
    if(name=="Primary:GUI_actual_scaling_factor" || name=="GUI_actual_scaling_factor")
        return &s.native->actualScale;
    return nullptr;
}
int updateScale(Slot &s,double *property,double value){
    if(!std::isfinite(value) || !(value>=.25 && value<=8.))return SF_INVALID;
    auto &dpi = s.native->dpiState;
    const float fval = sfwp::gui::ViewportTransform::sanitizeScale(static_cast<float>(value));
    if(property==&s.native->actualScale){
        s.actualScaleKnown=true;
        dpi.actualScaleFactor=fval;
        dpi.recordDpiChange(fval, dpi.retinaScaleFactor);
    }else if(property==&s.primaryScale){
        if(dpi.guiScaleFactor!=fval){dpi.guiScaleFactor=fval;++dpi.lastDpiChangeCount;}
    }else if(property==&s.applicationScale){
        dpi.recordDpiChange(fval, dpi.retinaScaleFactor);
    }
    if(*property!=value){*property=value;s.native->invalidateViews();}
    return SF_OK;
}
int readScale(Slot &s,const double *property,double *out){
    if(*property==0 || (property==&s.native->actualScale && !s.actualScaleKnown))
        return SFWP_UNSUPPORTED;
    *out=*property;return SF_OK;
}
int setRefs(Control &access,int index,int64_t x,int64_t y){
    auto &s=*access.slot;
    int64_t a=0,b=0;
    if(!s.valid(index) || sfwpReadRefs(&s.h,index,&a,&b))return SF_INVALID;
    if(x==a && y==b)return SF_OK;
    if(!access.isTopLevel())return SF_STATE;
    sfinput::cancelBinding(access,index);
    return s.api().WP_SetAutomationRefCons(&s.h,index,x,y);
}
}
extern "C" int sfwpProxyScale(void *scope,void *instance,const char *name,bool set,double *value){
    if(!name || !sfwp::host::valid(value))return SF_INVALID;
    const auto *rpcAccess=static_cast<RpcAccess*>(scope);
    if(rpcAccess && rpcAccess->access.slot && &rpcAccess->access.slot->h==instance){
        auto &item=*rpcAccess->access.slot;
        auto property=scalingProperty(item,name);
        if(!property)return SFWP_UNSUPPORTED;
        return set?updateScale(item,property,*value):readScale(item,property,value);
    }
    return sfproxy::withSlotByHandle(instance,[name,set,value](Control &,Slot &item) -> int {
        auto property=scalingProperty(item,name);
        if(!property)return SFWP_UNSUPPORTED;
        return set?updateScale(item,property,*value):readScale(item,property,value);
    });
}
// Linked into this proxy build only. Reuse the top-level RpcAccess guard so
// API3 lifecycle calls never artificially inflate Slot::depth above 1.
extern "C" int sfwpProxyControl(void *scope,void *instance,const char *op,double value,uint64_t *sceneSize){
    if(!op || (sceneSize && !sfwp::host::valid(sceneSize)))return SF_INVALID;
    auto dispatchLocked=[&](Control &guard,Slot &item) -> int {
        if(sceneSize){
            if(!std::strcmp(op,"RawChunkSize"))return getChunkSizeLocked(item,sceneSize,false,0);
            if(!std::strcmp(op,"GetChunkSize"))return sfscene::output(item,sceneSize,nullptr);
            return SFWP_UNSUPPORTED;
        }
        if(!std::strcmp(op,"InitInstanceData"))return initInstanceDataLocked(guard,item);
        if(!std::strcmp(op,"InitAlg"))return initAlgLocked(guard,item);
        if(!std::strcmp(op,"ResetAudioBuffers"))return sfproxy::resetAudioBuffersLocked(item);
        if(!std::strcmp(op,"SetProcessActive"))return setProcessActiveLocked(item,value!=0);
        if(!std::strcmp(op,"ChangeSampleRate")){
            if(!(value>=SFWP_MIN_SAMPLE_RATE && value<=INT32_MAX) || value!=std::floor(value))return SF_INVALID;
            return changeSampleRateLocked(guard,item,int(value),true);
        }
        if(!std::strcmp(op,"SetActualScalingFactor"))return updateScale(item,&item.native->actualScale,value);
        if(std::strcmp(op,"SetNeedToRedrawGUI"))return SFWP_UNSUPPORTED;
        item.native->invalidateViews();
        return SF_OK;
    };
    const auto *rpcAccess=static_cast<RpcAccess*>(scope);
    if(rpcAccess && rpcAccess->access.slot && &rpcAccess->access.slot->h==instance){
        return dispatchLocked(rpcAccess->access,*rpcAccess->access.slot);
    }
    return sfproxy::withSlotByHandle(instance,[&](Control &guard,Slot &item) -> int {
        return dispatchLocked(guard,item);
    });
}
extern "C" int sfwpDispatchRpc(SfCall*,void*);
extern "C" int sfwpProxySetRefs(void *scope,void *instance,int index,int64_t x,int64_t y){
    const auto *rpcAccess=static_cast<RpcAccess*>(scope);
    if(!rpcAccess || !rpcAccess->access.slot || &rpcAccess->access.slot->h!=instance)return SF_STATE;
    return setRefs(rpcAccess->access,index,x,y);
}
extern "C" int sfwpProxySetup(void *scope,void *instance,uint32_t id){
    const auto *rpcAccess=static_cast<RpcAccess*>(scope);
    if(!rpcAccess || !rpcAccess->access.slot || &rpcAccess->access.slot->h!=instance)return SF_STATE;
    return switchSetup(rpcAccess->access,id);
}
extern "C" int sfwpProxyMutate(void *scope,void *instance,int kind,int index,double value){
    const auto *rpcAccess=static_cast<RpcAccess*>(scope);
    if(!rpcAccess || !rpcAccess->access.slot || &rpcAccess->access.slot->h!=instance)return SF_STATE;
    auto &access=rpcAccess->access;
    auto &s=*access.slot;
    int rc=SF_INVALID;
    if(kind==0){
        rc=s.api().WP_SetMute(&s.h,value!=0.);
    }else if(kind==1){
        rc=s.api().WP_SetBypass(&s.h,value!=0.);
    }else if(kind==2){
        if(!s.valid(index) || !sfwp::controls::validState(unsigned(index),value))return SF_INVALID;
        rc=s.api().WP_SetControllerValue(&s.h,index,s.physical(index,value));
    }
    if(rc)return rc;
    s.native->invalidateViews();
    s.controlsChanged();
    if(s.native->allocate && !s.native->paused && access.isTopLevel()){
        const int pushRc=updateAlgorithm(access);
        if(pushRc)return pushRc;
    }
    return SF_OK;
}
extern "C" int sfwpProxyMeter(void *scope,void *instance,bool reset,int meterId,double *outLevel,int *outClip){
    const auto *rpcAccess=static_cast<RpcAccess*>(scope);
    if(!rpcAccess || !rpcAccess->access.slot || &rpcAccess->access.slot->h!=instance)return SF_STATE;
    auto &access=rpcAccess->access;
    auto &s=*access.slot;
    if(meterId<0 || unsigned(meterId)>=s.b.outputs || unsigned(meterId)>=sfbridge::outputCapacity)return SF_INVALID;
    const uint32_t ch=uint32_t(meterId);
    auto &n=*s.native;
    if(reset)return sfproxy::resetClipChannel(access,ch);
    if(!sfwp::host::valid(outLevel) || !sfwp::host::valid(outClip))return SF_INVALID;
    const auto &m=(n.remoteMetersActive() || n.held)?n.meters:sfbridge::MeterValues{};
    *outLevel=m.peak[ch];
    *outClip=int(m.clip[ch]);
    return SF_OK;
}
extern "C" int sfwpProxyManagerXML(void *scope,const SfCall *call){
    const auto *rpcAccess=static_cast<RpcAccess*>(scope);
    if(!rpcAccess || &rpcAccess->local!=call)return SFWP_UNSUPPORTED;
    auto *s=rpcAccess->access.slot;
    if(!s || &s->h!=call->instance || !rpcAccess->access.isTopLevel())return SF_STATE;
    return sfwp::manager_xml::write(rpcAccess->original,*call,*s->native,s->b);
}
extern "C" const char* sfwpProxyPluginName() noexcept {
#ifdef SF_PLUGIN_NAME
    return SF_PLUGIN_NAME;
#else
    return nullptr;
#endif
}
#ifdef SFWP_CONTROL_MAPPING
extern "C" int sfwpProxyMapping(void *scope,const SfCall *call,int resource){
    if constexpr (!SF_RETURN_MEMOBJ) return SFWP_UNSUPPORTED;
    const auto *rpcAccess=static_cast<RpcAccess*>(scope);
    if(!rpcAccess || &rpcAccess->local!=call)return SFWP_UNSUPPORTED;
    auto *s=rpcAccess->access.slot;
    if(!s || &s->h!=call->instance || !rpcAccess->access.isTopLevel() || !s->b.assignBytes)return SF_STATE;
    // The typed API3 wrapper owns the output WCStMemObj and a separate
    // JSON acknowledgement. Never treat a plain SfCall as that wrapper.
    auto *wrapper=rpcAccess->original;
    using Wrapper=sfwp::manager_xml::ReturnMemobj;
    if(!sfwp::manager_xml::validWrapperEnvelope(wrapper,*call))return SFWP_UNSUPPORTED;
    auto assign=[&](const unsigned char *p,size_t bytes){
        return s->b.assignBytes(wrapper+offsetof(Wrapper,memory),reinterpret_cast<const char*>(p),bytes);
    };
    if(resource>0){
        std::string diskXml;
        if(sfwp::manager_xml::readBundleResourceBytes("PageTable/"+std::to_string(resource)+".xml",diskXml)){
            return assign(reinterpret_cast<const unsigned char*>(diskXml.data()),diskXml.size());
        }
    }
#include "mapping.inc"
}
#endif
API WP_PluginAPI3(void *request){
    if(!sfwp::host::validBytes(request,sizeof(SfCall)))return SF_INVALID;
    auto *wire=static_cast<unsigned char*>(request);
    auto call=sfwp::host::load<SfCall>(wire);
    Control access(call.instance);
    Slot *owner=access.slot;
    auto api=sfwpInternalTable(SFWP_VERSION,sizeof(SfApi));
    int32_t rc=SF_STATE;
    if(api && (!call.instance || owner)){
        call.instance=owner?&owner->h:nullptr;
        RpcAccess scope{access,wire,call};
        rc=sfwpDispatchRpc(&call,&scope);
    }
    sfwp::host::store(wire+offsetof(SfCall,status),rc);
    return rc;
}
API WP_GetPluginInfo_int32_t(void* key,uint32_t which,int32_t *out,int64_t){
    return sfproxy::withSlot(key,[which,out](Slot &s) -> int {
        if(!sfwp::host::valid(out))return SF_INVALID;
        if(which==code("Ctrl")){
            SfRect bounds{};
            if(s.api().WP_GetViewRect(&s.h,&bounds)!=SF_OK)return -5015;
            *out=s.native->selected;
        }
        else if(which==code("inpu"))*out=s.b.inputs;
        else if(which==code("outp"))*out=s.b.outputs;
        else if(which==code("mnch"))*out=sfbridge::outputCapacity;
        else if(which==code("nsci"))*out=s.native->sideInputs;
        else if(which==code("dlay"))*out=s.reportedDelay();
        else if(which==code("maxr"))*out=s.b.rateLimit;
        else if(which==code("gncf"))*out=s.native->coefficientWords;
        else if(which==code("cOfs"))*out=s.native->offset;
        else if(which==code("sofs"))*out=s.native->historyOffset;
        else return SFWP_UNSUPPORTED;
        return SF_OK;
    });
}
#include "proxy_ui.inc"
API WP_GetPluginInfo_uint32_t(void* key,uint32_t which,uint32_t *out,int64_t){
    return sfproxy::withReadOnlySlot(key,[which,out](const Slot &s) -> int {
        if(!sfwp::host::valid(out))return SF_INVALID;
        if(which==code("Orrt"))*out=sfpanel::customHooks().refreshHz;
        else if(which==code("Metr"))*out=s.b.outputs;
        else if(which==code("aCon")||which==code("gCon"))*out=s.api().descriptor->count;
        else return SFWP_UNSUPPORTED;
        return SF_OK;
    });
}
API WP_GetPluginInfo_bool(void* key,uint32_t which,bool *out,int64_t){
    return sfproxy::withSlot(key,[which,out](Slot &s) -> int {
        if(!out)return SF_INVALID;
        if(which==code("byps"))return s.api().WP_GetPluginInfo_bool(&s.h,SF_BYPASS,out,0);
        if(which==code("pact"))return s.api().WP_GetPluginInfo_bool(&s.h,SF_ACTIVE,out,0);
        if(which==code("PVio")){*out=false;return SF_OK;}
        return SFWP_UNSUPPORTED;
    });
}
API WP_GetPluginInfo_size_t(void* key,uint32_t which,uint64_t *out,int64_t){
    return sfproxy::withReadOnlySlot(key,[which,out](const Slot &) -> int {
        if(which!=code("FcPC") && which!=code("UsPC"))return SFWP_UNSUPPORTED;
        if(!sfwp::host::valid(out))return SF_INVALID;
        *out=0;return SF_OK;
    });
}
API WP_GetPluginValueBinary(void* key,const char *name,void *out,uint64_t bytes){
    return sfproxy::withSlot(key,[name,out,bytes](Slot &s) -> int {
        if(!name || !sfwp::host::validBytes(out,bytes))return SF_INVALID;
#ifdef SF_STATE_TRAILER
        if(!std::strcmp(name,"sf.state.v1"))return SFWP_UNSUPPORTED;
#endif
        if(auto scale=scalingProperty(s,name)){
            if(bytes!=sizeof(double))return SF_SIZE;
            double value=0;
            auto rc=readScale(s,scale,&value);
            if(!rc)sfwp::host::store(out,value);
            return rc;
        }
        if(!std::strcmp(name,"sf.params.v1") || !std::strcmp(name,"sf.state.v1"))
            return s.api().WP_GetPluginValueBinary(&s.h,name,out,bytes);
        int32_t val=0;
        if(!std::strcmp(name,"inputs:num"))val=s.b.inputs;
        else if(!std::strcmp(name,"outputs:num"))val=s.b.outputs;
        else if(!std::strcmp(name,"coefs:num"))val=s.native->coefficientWords;
        else if(!std::strcmp(name,"states:num"))val=s.native->stateWords;
        else if(!std::strcmp(name,"states:offset"))val=s.native->historyOffset;
        else if(!std::strcmp(name,"coefs:offset"))val=s.native->offset;
        else if(!std::strcmp(name,"samplerate:max"))val=s.b.rateLimit;
        else if(!std::strcmp(name,"through_delay"))val=s.reportedDelay();
        else if(!std::strcmp(name,"sidechain_inputs:num"))val=s.native->sideInputs;
        else return SFWP_UNSUPPORTED;
        if(bytes!=sizeof(int32_t))return SF_SIZE;
        sfwp::host::store(out,val);return SF_OK;
    });
}
API WP_SetPluginValueBinary(void* key,const char *name,const void *data,uint64_t bytes){
    return sfproxy::withControl(key,[name,data,bytes](Control &guard,Slot &s) -> int {
        if(!name || !sfwp::host::validBytes(data,bytes))return SF_INVALID;
#ifdef SF_STATE_TRAILER
        if(!std::strcmp(name,"sf.state.v1"))return SFWP_UNSUPPORTED;
#endif
        if(auto scale=scalingProperty(s,name)){
            if(bytes!=sizeof(double))return SF_SIZE;
            return updateScale(s,scale,sfwp::host::load<double>(data));
        }
        int rc=s.api().WP_SetPluginValueBinary(&s.h,name,data,bytes);
        if(!rc && !std::strcmp(name,"sf.state.v1")){recalled(guard);s.syncDelayTracking();}
        return rc;
    });
}
API WP_GetPluginValueStr(void* key,const char *name,void *fixed){
    return sfproxy::withSlot(key,[name,fixed](Slot &s) -> int {
        if(!fixed || !name)return SF_INVALID;
        if(!std::strcmp(name,"GUI_no_always_draw") || !std::strcmp(name,"Primary:GUI_no_always_draw"))
            return s.assignFixedText(fixed,"false");
        if(auto scale=scalingProperty(s,name)){
            double value=0;
            int rc=readScale(s,scale,&value);if(rc)return rc;
            char str[32]{};
            auto result=std::to_chars(str,str+sizeof(str)-1,value);
            if(result.ec!=std::errc())return SF_SIZE;
            return s.assignFixedText(fixed,str);
        }
        char text[128];SfText t{text,sizeof(text),0};
        int rc=s.api().WP_GetPluginValueStr(&s.h,name,&t);if(rc)return rc;
        return s.assignFixedText(fixed,text);
    });
}
API WP_SetPluginValueStr(void* key,const char* name,const char* text){
    return sfproxy::withSlot(key,[name,text](Slot &s) -> int {
        if(!name || !text)return SF_INVALID;
        int rc=s.api().WP_SetPluginValueStr(&s.h,name,text);
        if(!rc)s.controlsChanged();
        return rc;
    });
}
API WP_GetEqCurveData(void* key,const float* frequency,uint32_t count,float* out){
    return sfproxy::withSlot(key,[frequency,count,out](Slot &s) -> int {
        return s.api().WP_GetEqCurveData(&s.h,frequency,count,out);
    });
}
API WP_LoadFromBuffer(void *key,const void *states,uint32_t setup,int count){
    return sfproxy::withControl(key,[states,setup,count](Control &guard,Slot &s) -> int {
        uint32_t previous=0;int rc=s.api().WP_GetActiveSetupType(&s.h,&previous);if(rc)return rc;
        uint32_t target=setup==code("curS")?previous:setup;
        rc=sfwpLoadStates(&s.h,states,target,count);
        if(!rc && target==previous){recalled(guard);s.syncDelayTracking();}
        return rc;
    });
}
static int setSpan(void* key,int route,int first,int length){
    return sfproxy::withSlot(key,[route,first,length](Slot &s) -> int {
        if(route==2){
            if(first<-1 || length<-1 || (first>=0 && length>=0 && first>INT32_MAX-length))return SF_INVALID;
        }else{
            if(first<0 || length<0 || first>INT32_MAX-length)return SF_INVALID;
        }
        s.native->routes[route][0]=first;s.native->routes[route][1]=length;return SF_OK;
    });
}
API WP_SetChainerInputsOffset(void* key,int first,int length){return setSpan(key,0,first,length);}
API WP_SetChainerOutputsOffset(void* key,int first,int length){return setSpan(key,1,first,length);}
API WP_SetChainerSideChainOffset(void* key,int first,int length){return setSpan(key,2,first,length);}
API WP_ProcessMidi(void* key,const void *event){
    return sfproxy::withControl(key,[event](Control &guard,Slot &s) -> int {
        if(!event)return SF_INVALID;
        try{
            const auto &probes=s.native->probes;
            if(!probes.getMidiEventType || !probes.getMidiEventDataLength || !probes.getMidiEventData)
                return SF_INTERNAL;
            const auto type=probes.getMidiEventType(event);
            const auto len=probes.getMidiEventDataLength(event);
            const auto data=probes.getMidiEventData(event);
            if(!data || len<2 || type>0xffu)return SFWP_UNSUPPORTED;
            const uint8_t kind=uint8_t(type&0xf0u);
            if(kind!=0xb0u && kind!=0x90u && kind!=0x80u)return SFWP_UNSUPPORTED;
            if(data[0]>127 || data[1]>127)return SF_INVALID;
            if(kind!=0xb0u || data[0]==120u || data[0]==123u)return SF_OK;
            // Control Change continues through MIDI Learn and parameter mapping.
            SfMidi cc{uint8_t(type&0xffu),data[0],data[1]};
#ifdef SFWP_CUSTOM_VIEW
            if(s.native->view.learn){
                int rc=sfwpLearnControl(&s.h,s.native->focus,cc.data1);
                if(rc)return rc;
                s.native->view.learn=false;s.native->invalidateViews();
            }
#endif
            return sfproxy::commitMidiControlChange(guard,cc);
        }catch(...){return SF_INTERNAL;}
    });
}
API WP_GetPluginInfo_double(void* key,uint32_t which,double *out,int64_t i){
    return sfproxy::withSlot(key,[which,out,i](Slot &s) -> int {
        const bool toPhysical=which==code("prfs") || which==code("crfs");
        const bool toState=which==code("psfr") || which==code("csfr");
        if(!toPhysical && !toState && which!=code("prwv") && which!=code("pnst"))return SFWP_UNSUPPORTED;
        if(!sfwp::host::valid(out) || !s.valid(i))return SF_INVALID;
        const auto &p=s.api().descriptor->params[i];
        if(which==code("prwv"))return s.api().WP_GetParamState(&s.h,int(i),out);
        if(which==code("pnst")){*out=1000;return SF_OK;}
        if(toPhysical){
            if(!sfwp::controls::validState(unsigned(i),*out))return SF_INVALID;
            double x=s.physical(int(i),*out);
            *out=sfwp::controls::snap(p,unsigned(i),x);
            return SF_OK;
        }
        if(!sfwp::controls::validPhysical(p,unsigned(i),*out))return SF_INVALID;
        *out=s.state(int(i),*out);return SF_OK;
    });
}
API WP_GetPluginInfo_WCFixedString(void* key,uint32_t which,void *out,int64_t){
    return sfproxy::withReadOnlySlot(key,[which,out](const Slot &s) -> int {
        if(!out)return SF_INVALID;
        const char *value=nullptr;
        char label[64]{};
        if(which==code("icnf")){
            try {
                // Resolve once per loaded DLL, including queries before CreateGUI.
                static const std::string icon=[]()->std::string {
                    auto folder=sfbridge::root();
                    if(folder.empty())return {};
                    folder+="\\Contents\\Resources\\PNG_\\30000.png";
#if defined(__cpp_char8_t)
                    const std::filesystem::path iconPath(reinterpret_cast<const char8_t*>(folder.data()),
                                                         reinterpret_cast<const char8_t*>(folder.data()+folder.size()));
#else
                    const std::filesystem::path iconPath=std::filesystem::u8path(folder);
#endif
                    if(!std::filesystem::is_regular_file(iconPath))return {};
                    return folder;
                }();
                if(icon.empty())return SFWP_UNSUPPORTED;
                value=icon.c_str();
            }catch(...){return SF_INTERNAL;}
        }
        else if(which==code("sPFN"))value=s.native->entry.c_str();
        else if(which==code("sPTP"))value=s.native->processor.c_str();
        else if(which==code("sAlL") || which==code("sAlN")){
            const char *name=nullptr;
#ifdef SF_PLUGIN_NAME
            if(SF_PLUGIN_NAME[0])name=SF_PLUGIN_NAME;
#endif
            if(!name)name=s.api().descriptor->name;
            if(!name)return SF_FORMAT;
            int n=std::snprintf(label,sizeof(label),"%s",name);
            if(n<0 || size_t(n)>=sizeof(label))return SF_SIZE;
            value=label;
        }else if(which==code("algT")){
            value=!s.native->family.empty()?s.native->family.c_str():SF_FAMILY;
        }
        else return SFWP_UNSUPPORTED;
        return s.assignFixedText(out,value);
    });
}
API WP_GetControlNameOfLength(void* key,int index,int len,char **ptr){
    return sfproxy::withSlot(key,[index,len,ptr](Slot &s) -> int {
        if(!s.valid(index) || !sfwp::host::valid(ptr) || !*ptr || len<1)return SF_INVALID;
        SfText b{*ptr,uint32_t(len),0};
        return s.api().WP_GetControlNameOfLength(&s.h,index,len-1,&b);
    });
}
API WP_TranslateController(void* key,int index,double x,char *text,int len){
    return sfproxy::withSlot(key,[key,index,x,text,len](Slot &s) mutable -> int {
        if(!s.valid(index) || !sfwp::controls::validState(index,x) || !text || len<=0)return SF_INVALID;
        SfText b{text,uint32_t(len),0};
        int rc=WP_GetPluginInfo_double(key,code("prfs"),&x,index);
        return rc?rc:s.api().WP_TranslateController(&s.h,index,x,&b);
    });
}
API WP_SetAutomationRefCons(void* key,int index,int64_t x,int64_t y){
    return sfproxy::withControl(key,[index,x,y](Control &guard,Slot &) -> int {
        return setRefs(guard,index,x,y);
    });
}
API WP_SetControlHighlightInfo(void* key,int index,bool highlight,bool exclusive){
    return sfproxy::withSlot(key,[index,highlight,exclusive](Slot &s) -> int {
        return s.api().WP_SetControlHighlightInfo(&s.h,index,highlight,exclusive);
    });
}
extern "C" int sfwpLegacyTransport(void*,bool,bool,int,int);
API WP_TransportChange(void *key,bool playing,bool cycling,int start,int end){
    return sfproxy::withSlot(key,[playing,cycling,start,end](Slot &s) -> int {
        return sfwpLegacyTransport(&s.h,playing,cycling,start,end);
    });
}
static_assert(std::is_same_v<decltype(WP_TransportChange),Wp17TransportChange>);
API WP_InitAlgToHardware(void *key,Wp17ExecCallback allocate,int64_t reference,int rate){
    return sfproxy::withControl(key,[allocate,reference,rate](Control &guard,Slot &s) -> int {
        if(!allocate || rate<SFWP_MIN_SAMPLE_RATE || uint32_t(rate)>s.b.rateLimit)return SF_INVALID;
        if(!guard.isTopLevel())return SF_STATE;
        auto &n=*s.native;
        const bool previouslyLocated=n.located;
        n.located=false;
        int rc=changeSampleRateLocked(guard,s,rate,false);
        if(rc){n.located=previouslyLocated;return rc;}
        n.releaseCapture();
        for(auto &contact:n.fingers[1])contact={};
        endGestures(guard);
        if(n.pending){
            n.pending=false;
            if(n.meterBufAllocate!=allocate || n.meterBufReference!=reference){
                // Abandoned in-flight DMA on a torn-down hardware reference:
                // retire descriptor pointers without invoking oldAlloc on dead oldRef.
                n.clearMeterBufFields();
            }
        }
        sfproxy::releaseStaleMeterBuffer(guard);
        // A new allocator/reference is a new packet address space. SG child
        // instances start at offset 0 and can run without any LocateDSP call.
        n.offset=0;
        if(n.historyOffset)n.relocateTelemetry(0);
        sfwpResetTransport(&s.h);
#ifdef SFWP_RELEASE
        n.boundExternal.reset();
        n.resetExternalWordSizesToDeclared();
#endif
        n.telemetryLastRate=uint32_t(rate);
        const bool rebind=n.bindingGeneration!=0;
        n.advanceBinding();
        if(rebind || n.meterBuf || n.remoteTelemetry.active || n.spectrumActive){
            n.invalidateTelemetryLifecycle(false);
        }
        n.clearCoefBackoff();
        n.coefsDirty=true;
        s.image=0;s.processor=-1;
        n.allocate=allocate;n.reference=reference;
        return SF_OK;
    });
}
