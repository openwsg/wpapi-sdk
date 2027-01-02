#pragma once
#ifndef NOMINMAX
#define NOMINMAX
#endif
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <atomic>
#include <chrono>
#include <cstring>
#include <memory>
#include <cstdio>
#include <string>
#include <stdexcept>
#include <vector>
#include "native/wpapi_control.h"
#include "sfwp/control_registry.hpp"
#include "sfwp/host_buffer.hpp"
#include "sfwp/parameter_locks.hpp"
#include "sfwp/meter_bus.hpp"
#include "gui/viewport_transform.hpp"
#include "native/wsg_memory.h"
#include "profile.inc"
struct ProjectView;
extern "C" const SfApi* sfwpInternalTable(uint32_t,uint32_t);
extern "C" int sfwpCommitControls(void*,const sfwp::controls::Change*,unsigned);
extern "C" uint32_t sfwpTelemetrySegments(int32_t*,int32_t*,int32_t*,int32_t*,uint32_t) noexcept;
#ifdef SFWP_DIRECT
#include "native/wsg_latency.h"
extern "C" int sfwpBindLayout(void*,uint32_t,uint32_t,uint32_t) noexcept;
extern "C" bool sfwpPlanDelay(const WsgDelayConfig*,WsgDelayPlan*) noexcept;
extern "C" int sfwpEncodeControl(void*,const sfwp::controls::Change*,unsigned,void*,size_t,const WsgDelayPlan*) noexcept;
extern "C" bool sfwpAllowsMainOnly();
#endif
namespace sfwpDpi {
struct RuntimeProbes {
    using ViewScaleFn = float (*)(void *);
    using EventScaleFn = double (*)(const void *);
    using MouseLocationFn = void *(*)(const void *, void *);
    using MouseButtonFn = bool *(*)(const void *);
    using MouseClickCountFn = int (*)(const void *);
    using KeyModifiersFn = bool *(*)(const void *);
    using AllKeyModifiersFn = void (*)(const void *, bool *);
    using MouseWheelAxisFn = int (*)(const void *);
    using MouseWheelDeltaFn = int (*)(const void *);
    using KeyCodeFn = int (*)(const void *);
    using KeyCharFn = char (*)(const void *);
    using MidiTypeFn = unsigned (*)(const void *);
    using MidiLenFn = uint64_t (*)(const void *);
    using MidiDataFn = const uint8_t *(*)(const void *);

    bool hasIsHostSupportDpiScaling = false;
    bool hasSetActualScalingFactor = false;
    ViewScaleFn getDpiScaleFactor = nullptr;
    ViewScaleFn getRetinaScaleFactor = nullptr;
    EventScaleFn getEventScalingFactor = nullptr;
    MouseLocationFn getMouseLocation = nullptr;
    MouseButtonFn getMouseButtonPressed = nullptr;
    MouseClickCountFn getMouseClickCount = nullptr;
    KeyModifiersFn getKeyModifiers = nullptr;
    AllKeyModifiersFn getAllKeyModifiers = nullptr;
    MouseWheelAxisFn getMouseWheelAxis = nullptr;
    MouseWheelDeltaFn getMouseWheelDelta = nullptr;
    KeyCodeFn getKeyCode = nullptr;
    KeyCharFn getKeyChar = nullptr;
    MidiTypeFn getMidiEventType = nullptr;
    MidiLenFn getMidiEventDataLength = nullptr;
    MidiDataFn getMidiEventData = nullptr;
};
} // namespace sfwpDpi

namespace sfview {
// Per-instance telemetry revision tuple so 30 Hz remote RTA/GR/meter updates
// reliably invalidate cached graphic streams without altering partial/full parity.
struct TelemetryRevision {
    std::uint32_t telemSeq = 0;
    std::uint64_t telemAccepted = 0;
    std::uint32_t specSeq = 0;
    std::uint64_t specAccepted = 0;
    std::uint64_t rawUpdates = 0;
    std::uint64_t meterSignature = 0;
    std::uint32_t surfaceW = 0;
    std::uint32_t surfaceH = 0;
    std::uint8_t scaleMode = 0;

    bool operator==(const TelemetryRevision &o) const noexcept {
        return telemSeq == o.telemSeq &&
               telemAccepted == o.telemAccepted &&
               specSeq == o.specSeq &&
               specAccepted == o.specAccepted &&
               rawUpdates == o.rawUpdates &&
               meterSignature == o.meterSignature &&
               surfaceW == o.surfaceW &&
               surfaceH == o.surfaceH &&
               scaleMode == o.scaleMode;
    }
};
} // namespace sfview

namespace sfproxy {
bool isProcessTerminating() noexcept;
} // namespace sfproxy

namespace sfbridge {
inline constexpr unsigned outputCapacity=sfproject::maxOutputs;
using MeterValues=sfwp::meter::Values<outputCapacity>;
inline std::atomic<uint64_t> &coefBackoffClockBiasMs() noexcept {
    static std::atomic<uint64_t> bias{0};
    return bias;
}
inline uint64_t monotonicMs() noexcept {
    const uint64_t extra=coefBackoffClockBiasMs().load(std::memory_order_relaxed);
#ifdef _WIN32
    return uint64_t(GetTickCount64())+extra;
#else
    using namespace std::chrono;
    return uint64_t(duration_cast<milliseconds>(steady_clock::now().time_since_epoch()).count())+extra;
#endif
}
inline bool callableAddressAlive(const void *fn) noexcept {
    if(!fn || sfproxy::isProcessTerminating())return false;
#ifdef _WIN32
    MEMORY_BASIC_INFORMATION mbi{};
    if(VirtualQuery(fn,&mbi,sizeof(mbi))!=sizeof(mbi))return false;
    if(mbi.State!=MEM_COMMIT)return false;
    if(mbi.Protect & (PAGE_NOACCESS | PAGE_GUARD))return false;
    constexpr DWORD kExecMask=PAGE_EXECUTE | PAGE_EXECUTE_READ |
                              PAGE_EXECUTE_READWRITE | PAGE_EXECUTE_WRITECOPY;
    return (mbi.Protect & kExecMask)!=0;
#else
    return true;
#endif
}
template<typename T>
T tryResolve(HMODULE module,const char *name) noexcept {
    FARPROC address=module && name?GetProcAddress(module,name):nullptr;
    if(!address)return nullptr;
    T fn;static_assert(sizeof(fn)==sizeof(address));
    std::memcpy(&fn,&address,sizeof(fn));return fn;
}
template<typename T>
T resolve(HMODULE module,const char *name){
    if(auto fn=tryResolve<T>(module,name))return fn;
    throw std::runtime_error(name);
}
struct Object {
    alignas(16) unsigned char data[2048]{};
    using Destructor=void (*)(void*);
    Destructor destroy=nullptr;
    Object()=default;
    Object(const Object&)=delete;
    Object& operator=(const Object&)=delete;
    template<class... Args>
    void make(HMODULE lib,const char *ctor,const char *dtor,Args... values){
        auto release=resolve<Destructor>(lib,dtor);
        auto init=resolve<void* (*)(void*,Args...)>(lib,ctor);
        if(init(data,values...)!=data)throw std::runtime_error("runtime construction failed");
        destroy=release;
    }
    template<class T> T read(unsigned pos)const{
        if(pos+sizeof(T)>sizeof(data))throw std::out_of_range("runtime member");
        return sfwp::host::load<T>(data+pos);
    }
    ~Object(){
        if(destroy && callableAddressAlive(reinterpret_cast<const void*>(destroy)))destroy(data);
    }
};
inline uint32_t code(const char *s) noexcept {
    uint32_t value=0;
    for(unsigned i=0;i<4;++i){
        if(!s || !s[i])return 0;
        value=(value<<8)|uint8_t(s[i]);
    }
    return value;
}
inline std::string root(){
    HMODULE m=nullptr;
    static const wchar_t anchor[]=L"WPAPI proxy adapter";
    if(!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS |
                          GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,anchor,&m))return {};
    std::wstring path(32768,L'\0');
    auto n=GetModuleFileNameW(m,path.data(),DWORD(path.size()));
    if(!n || n>=path.size())return {};
    path.resize(n);
    for(int i=0;i<3;i++){
        auto cut=path.find_last_of(L'\\');
        if(cut==std::wstring::npos)return {};
        path.resize(cut);
    }
    int len=WideCharToMultiByte(CP_UTF8,WC_ERR_INVALID_CHARS,path.c_str(),int(path.size()),nullptr,0,nullptr,nullptr);
    if(len<=0)return {};
    std::string out(len,'\0');
    if(WideCharToMultiByte(CP_UTF8,WC_ERR_INVALID_CHARS,path.c_str(),int(path.size()),out.data(),len,nullptr,nullptr)!=len)return {};
    return out;
}
struct EventDetails {
    static constexpr uint32_t kModShift = 1u << 0;
    static constexpr uint32_t kModCtrl  = 1u << 1;
    static constexpr uint32_t kModAlt   = 1u << 2;
    static constexpr uint32_t kModSuper = 1u << 3;

    float eventScale=0.f;
    int button=0;
    int clickCount=1;
    uint32_t modifiers=0;
    int wheelAxis=0;
    int keyCode=0;
    bool hasButton=false;
    bool hasClickCount=false;
    bool hasModifiers=false;
    bool hasWheelAxis=false;
    bool hasKeyCode=false;
};
struct Native {
    HMODULE lib=nullptr;
    Object request;
    std::string kernel,processor,entry,family;
    int32_t stateWords=0;
    int32_t coefficientWords=int32_t(sizeof(SfParams)/4);
    unsigned sideInputs=0;
    unsigned externalCount=0;
    std::vector<uint32_t> externalWordSizes;
    std::unique_ptr<Object> boundExternal;
    const sfproject::Route *resourceRoute=nullptr;
    struct RequestSpan {
        uintptr_t begin,end,limit;
        bool valid() const noexcept {
            constexpr unsigned width=WSG_WIN17_REQUEST_RECORD_BYTES;
            return (!begin && !end && !limit) ||
                (begin && begin<=end && end<=limit &&
                 (end-begin)%width==0 && (limit-begin)%width==0 && (limit-begin)/width<=4096);
        }
    };
    static_assert(sizeof(RequestSpan)==24);
    void recordExternalWordSizes(const RequestSpan &span,unsigned count) noexcept {
        try{
            externalWordSizes.assign(count,0u);
            if(!span.valid() || !span.begin)return;
            const size_t bytes=span.end-span.begin;
            for(unsigned i=0;i<count;++i){
                WsgWin17RequestFields got{};
                if(wsg_win17_request_fields(reinterpret_cast<const unsigned char*>(span.begin),bytes,i,&got)){
                    externalWordSizes[i]=got.declared_size;
                }
            }
        }catch(...){
            externalWordSizes.clear();
        }
    }
    void resetExternalWordSizesToDeclared() noexcept {
        if(!externalCount){
            externalWordSizes.clear();
            return;
        }
        try{
            recordExternalWordSizes(request.read<RequestSpan>(WSG_WIN17_REQR_LIST),externalCount);
        }catch(...){
            externalWordSizes.clear();
        }
    }
    static bool checkRequests(const sfproject::Route &route,const RequestSpan &span,bool binding=false) noexcept {
        constexpr size_t count=std::size(sfproject::memoryRequests);
        if(!span.valid() || (span.end-span.begin)/WSG_WIN17_REQUEST_RECORD_BYTES!=route.externalCount ||
           route.externalStart>count || route.externalCount>count-route.externalStart)return false;
        for(unsigned i=0;i<route.externalCount;i++){
            const auto &expected=sfproject::memoryRequests[route.externalStart+i];
            WsgWin17RequestFields got{};
            if(!wsg_win17_request_fields(reinterpret_cast<const unsigned char*>(span.begin),span.end-span.begin,i,&got) ||
               got.space_fourcc!=expected.space_fourcc || got.cyclic!=expected.cyclic ||
               got.declared_size<expected.declared_size || got.access_count<expected.access_count ||
               (!binding && (got.declared_size!=expected.declared_size || got.access_count!=expected.access_count)))
                return false;
        }
        return true;
    }
    void newRequest(Object &obj) const {
        obj.make(lib,"??0SDSPReqRes@ProcessMemory@" SF_TAG "@@QEAA@XZ",
                 "??1SDSPReqRes@ProcessMemory@" SF_TAG "@@QEAA@XZ");
    }
    int bindRequests(const SfLabBinding &b,const void *value) noexcept {
        if(!resourceRoute || !externalCount)return SFWP_UNSUPPORTED;
        if(!sfwp::host::validBytes(value,sizeof(RequestSpan)))return SF_INVALID;
        const auto provided=sfwp::host::load<RequestSpan>(value);
        if(!checkRequests(*resourceRoute,provided,true))return SF_FORMAT;
        try {
            Object borrowed;
            newRequest(borrowed);
            const auto empty=borrowed.read<RequestSpan>(WSG_WIN17_REQR_LIST);
            if(empty.begin || empty.end || empty.limit)return SF_FORMAT;
            auto owned=std::make_unique<Object>();
            newRequest(*owned);
            // The input list belongs to the caller. The borrowed view is
            // cleared before the native destructor, even on assignment failure.
            struct Restore {
                unsigned char *list;
                ~Restore(){std::memset(list,0,sizeof(RequestSpan));}
            } restore{borrowed.data+WSG_WIN17_REQR_LIST};
            std::memcpy(restore.list,&provided,sizeof provided);
            if(b.copyRequest(owned->data,borrowed.data)!=owned->data ||
               !checkRequests(*resourceRoute,owned->read<RequestSpan>(WSG_WIN17_REQR_LIST),true))return SF_FORMAT;
            boundExternal=std::move(owned);
            recordExternalWordSizes(boundExternal->read<RequestSpan>(WSG_WIN17_REQR_LIST),externalCount);
            return SF_OK;
        }catch(...){return SF_INTERNAL;}
    }
    int deliverRequests(const SfLabBinding &b,void *out,unsigned offset) const noexcept {
        // SDSPReqRes and WSProcessMemoryRequest own matching sEXT_BUFF lists.
        // Let the runtime deep-copy all fields, including its opaque data.
        // Swap only that list; the temporary retires the old destination.
        if constexpr(!sfproject::hasExternal)return SF_OK;
        auto *dst=static_cast<unsigned char*>(out)+offset;
        RequestSpan prior{};
        std::memcpy(&prior,dst,sizeof prior);
        const Object &source=offset==WSG_WIN17_PMRQ_LIST && boundExternal?*boundExternal:request;
        if(!prior.valid() || (prior.begin && prior.begin==source.read<uintptr_t>(WSG_WIN17_REQR_LIST)))
            return SF_FORMAT;
        if(!prior.begin && !externalCount)return SF_OK;
        try {
            Object temporary;
            newRequest(temporary);
            if(b.copyRequest(temporary.data,source.data)!=temporary.data)return SF_INTERNAL;
            auto next=temporary.read<RequestSpan>(WSG_WIN17_REQR_LIST);
            if(!next.valid() || (next.end-next.begin)/WSG_WIN17_REQUEST_RECORD_BYTES!=externalCount)
                return SF_FORMAT;
            std::memcpy(temporary.data+WSG_WIN17_REQR_LIST,&prior,sizeof prior);
            std::memcpy(dst,&next,sizeof next);
            return SF_OK;
        }catch(...){return SF_INTERNAL;}
    }
#ifdef SFWP_DIRECT
    WsgDelayConfig delayConfig{};
    WsgDelayPlan delay{};
    bool planDelay(uint32_t rate,WsgDelayPlan& candidate)const noexcept {
        auto config=delayConfig;
        config.rate=rate;
        return sfwpPlanDelay(&config,&candidate);
    }
#endif
    bool mainOnlyFallback=false;
    bool acceptsInputs(int count,unsigned total)const noexcept {
        return count>0 && (unsigned(count)==total ||
            (mainOnlyFallback && sideInputs && unsigned(count)==total-sideInputs));
    }
    Wp17ExecCallback allocate=nullptr;
    int64_t reference=0;
    uint64_t bindingGeneration=0;
    bool located=false,paused=false;
    int32_t offset=0;
    int32_t historyOffset=0;
    int32_t lastNotifiedDelay=0;
    uint64_t delayChangeGeneration=0;
    // Guarded by Slot::control. Host callbacks run unlocked and can edit the
    // desired state again before the earlier packet is released.
    static constexpr uint64_t kCoefOfflineBackoffMs=250u;
    uint64_t desiredCoefRev=0,deliveredCoefRev=0;
    int32_t deliveredCoefOffset=-1;
    uint64_t deliveredCoefGen=0;
    uint64_t coefRetryNotBeforeMs=0;
    uint64_t coefRetryGen=0,coefRetryReloc=0;
    bool coefRetryCooldownActive=false;
    bool coefsDirty=false;
    void clearCoefBackoff() noexcept {
        coefRetryCooldownActive=false;
        coefRetryNotBeforeMs=0;
    }
    void armCoefBackoff() noexcept {
        coefRetryCooldownActive=true;
        coefRetryGen=bindingGeneration;
        coefRetryReloc=telemetryRelocation;
        coefRetryNotBeforeMs=monotonicMs()+kCoefOfflineBackoffMs;
    }
    bool inCoefBackoff() const noexcept {
        if(!coefRetryCooldownActive)return false;
        if(coefRetryGen!=bindingGeneration || coefRetryReloc!=telemetryRelocation)return false;
        return monotonicMs()<coefRetryNotBeforeMs;
    }
    void markCoefsDirty() noexcept {
        ++desiredCoefRev;
        coefsDirty=true;
    }
    void deliveredCoefs(uint64_t revision) noexcept {
        deliveredCoefs(revision,offset,bindingGeneration);
    }
    void deliveredCoefs(uint64_t revision,int32_t atOffset,uint64_t atGen) noexcept {
        // Compare age relative to the desired revision, including across wrap.
        const uint64_t age=desiredCoefRev-revision;
        const uint64_t prevAge=desiredCoefRev-deliveredCoefRev;
        if(age<prevAge || (age==prevAge && (deliveredCoefOffset!=atOffset || deliveredCoefGen!=atGen))){
            deliveredCoefRev=revision;
            deliveredCoefOffset=atOffset;
            deliveredCoefGen=atGen;
        }
        coefsDirty=(desiredCoefRev!=deliveredCoefRev) ||
                   (deliveredCoefOffset!=offset) ||
                   (deliveredCoefGen!=bindingGeneration);
        if(!coefsDirty)clearCoefBackoff();
    }
    bool hostDelayNotifyAvailable=false;
    MeterValues meters{};
    bool pending=false,held=false;
    static constexpr uint32_t kMaxTelemetrySegments=4u;
    static constexpr int32_t kMaxTelemetryWords=65536;
    struct TelemetrySegmentSpec {
        int32_t memType=WP17_MEM_STATES;
        int32_t extIndex=0;
        int32_t offsetWords=-1;
        int32_t words=0;
        bool operator==(const TelemetrySegmentSpec &o) const noexcept {
            return memType==o.memType && extIndex==o.extIndex &&
                   offsetWords==o.offsetWords && words==o.words;
        }
        bool operator!=(const TelemetrySegmentSpec &o) const noexcept { return !(*this==o); }
    };
    Wp17Buffer *meterBuf=nullptr;
    Wp17Buffer *meterBufTail=nullptr;
    Wp17Buffer *meterBufs[kMaxTelemetrySegments]{};
    uint32_t meterBufCount=0;
    uint64_t meterSendCalls=0;
    uint64_t meterReceiveCalls=0;
    TelemetrySegmentSpec meterBufSpecs[kMaxTelemetrySegments]{};
    Wp17ExecCallback meterBufAllocate=nullptr;
    int64_t meterBufReference=0;
    uint64_t meterBufGeneration=0,meterBufRelocation=0;
    int32_t meterBufAccess=WP17_RW_READ;
    enum class TelemetryStatus { Undeclared, LocalFallback, AllocRejected, StaleBinding, RemoteActive };
    bool telemetryDeclared=false;
    uint32_t telemetrySegmentCount=0;
    TelemetrySegmentSpec telemetrySegments[kMaxTelemetrySegments]{};
    int32_t telemetryAccess=WP17_RW_READ;
    TelemetryStatus telemetryStatus=TelemetryStatus::Undeclared;
    uint32_t telemetryEpoch=0;
    uint32_t telemetryLastRate=0;
    uint64_t telemetryBindingGeneration=0;
    uint32_t clipResetGen[2]{0u,0u};
    uint32_t spectrumLatchedClipMask=0;
    uint32_t meterPendingEpoch=0;
    uint64_t meterPendingConfigGen=0;
    uint64_t telemetryConfigGeneration=0,telemetryRelocation=0;
    void relocateTelemetry(int32_t stateOffset) noexcept {
        historyOffset=stateOffset;
        ++telemetryRelocation;
        ++telemetryConfigGeneration;
    }
    int computeLastError=WSG_TELEM_OK;
    bool segmentsDesynced=false;
    sfwp::meter::RemoteTelemetry remoteTelemetry{};
    bool spectrumActive=false;
    WsgSpectrumHeader spectrumHeader{};
    uint32_t spectrumLastSeq=0;
    uint64_t spectrumAcceptedFrames=0;
    uint64_t spectrumRejectedFrames=0;
    int spectrumLastError=WSG_TELEM_OK;
    std::vector<float> spectrumRta,spectrumBandGr,spectrumDyn;
    enum class SegmentKind : uint8_t { Unknown=0, Raw, Telem, Compute, Spectrum };
    SegmentKind segmentKind[kMaxTelemetrySegments]{};
    bool segmentActive[kMaxTelemetrySegments]{};
    uint32_t segmentLastSeq[kMaxTelemetrySegments]{};
    std::vector<uint8_t> rawTelemetry[kMaxTelemetrySegments];
    uint64_t rawTelemetryUpdates=0;
    uint32_t packedClipResetGen() const noexcept {
        return (clipResetGen[0]&0x0FFFu)|((clipResetGen[1]&0x0FFFu)<<12u);
    }
    uint32_t bumpClipResetGen(uint32_t channel) noexcept {
        auto bumpOne=[](uint32_t &g) noexcept {
            g=(g&0x0FFFu)+1u;
            if(g==0u || g>0x0FFFu)g=1u;
        };
        if(channel==0u){
            bumpOne(clipResetGen[0]);
        }else if(channel==1u){
            bumpOne(clipResetGen[1]);
        }else{
            bumpOne(clipResetGen[0]);
            bumpOne(clipResetGen[1]);
        }
        return packedClipResetGen();
    }
    void advanceTelemetryEpoch() noexcept {
        // Zero is unbound. Increment the wire epoch itself so a wrap never
        // maps two consecutive binding or lifecycle changes to epoch 1.
        if(!++telemetryEpoch)++telemetryEpoch;
    }
    void advanceBinding() noexcept {
        if(!++bindingGeneration)++bindingGeneration;
        advanceTelemetryEpoch();
    }
    uint32_t activeTelemetryEpoch() const noexcept {return telemetryEpoch;}
    uint32_t wireTelemetryEpoch() const noexcept {
#ifdef SFWP_DIRECT
        return activeTelemetryEpoch();
#else
        return 0u;
#endif
    }
    uint32_t encodeBindingEpoch() const noexcept {
        const uint32_t ep=activeTelemetryEpoch();
        return ep?ep:1u;
    }
    void resetSegmentTracking() noexcept {
        segmentsDesynced=false;
        computeLastError=WSG_TELEM_OK;
        for(uint32_t i=0;i<kMaxTelemetrySegments;++i){
            rawTelemetry[i].clear();
            segmentKind[i]=SegmentKind::Unknown;
            segmentActive[i]=false;
            segmentLastSeq[i]=0u;
        }
    }
    void clearMeterDisplay() noexcept {
        held=false;
        meters={};
    }
    void resetTelemetryReadback() noexcept {
        clearMeterDisplay();
        remoteTelemetry.reset(wireTelemetryEpoch());
        resetSpectrumState();
        resetSegmentTracking();
        if(telemetryDeclared)telemetryStatus=TelemetryStatus::StaleBinding;
    }
    void invalidateTelemetryReadback() noexcept {
        // Invalidate the sample, not the host's ownership of a pending DMA.
        ++telemetryConfigGeneration;
        resetTelemetryReadback();
    }
    void invalidateTelemetryLifecycle(bool bumpEpoch) noexcept {
        if(bumpEpoch)advanceTelemetryEpoch();
        invalidateTelemetryReadback();
        markCoefsDirty();
    }
    bool syncTelemetryRateEpoch() noexcept {
#ifdef SFWP_DIRECT
        if(delayConfig.rate==0u)return false;
        if(telemetryLastRate==0u){
            telemetryLastRate=delayConfig.rate;
            return false;
        }
        if(telemetryLastRate==delayConfig.rate)return false;
        telemetryLastRate=delayConfig.rate;
        if(bindingGeneration>0u){
            invalidateTelemetryLifecycle(true);
            return true;
        }
#endif
        return false;
    }
    bool remoteMetersActive() const noexcept {
        return telemetryBindingGeneration==bindingGeneration &&
               (remoteTelemetry.active || spectrumActive);
    }
    bool validTelemetrySegment(const TelemetrySegmentSpec &seg) const noexcept {
        if(seg.offsetWords<0 || seg.words<=0 || seg.words>kMaxTelemetryWords)return false;
        if(seg.memType==WP17_MEM_STATES){
            if(seg.extIndex!=0)return false;
            if(stateWords<seg.words || seg.offsetWords>stateWords-seg.words)return false;
            if(historyOffset<0 || historyOffset>INT32_MAX-(seg.offsetWords+seg.words))return false;
            return true;
        }
        if(seg.memType==WP17_MEM_EXTERNAL || seg.memType==WP17_MEM_EXTERNAL_LMEM_HI){
            if(seg.extIndex<0 || unsigned(seg.extIndex)>=externalCount)return false;
            if(seg.offsetWords>INT32_MAX-seg.words)return false;
            if(unsigned(seg.extIndex)>=externalWordSizes.size())return false;
            const uint32_t maxWords=externalWordSizes[seg.extIndex];
            if(maxWords==0u)return false;
            const uint64_t endWords=uint64_t(seg.offsetWords)+uint64_t(seg.words);
            if(endWords>uint64_t(maxWords))return false;
            return true;
        }
        return false;
    }
    void resetSpectrumState() noexcept {
        spectrumActive=false;
        spectrumHeader={};
        spectrumLastSeq=0;
        spectrumAcceptedFrames=0;
        spectrumRejectedFrames=0;
        spectrumLastError=WSG_TELEM_OK;
        spectrumLatchedClipMask=0u;
        segmentsDesynced=false;
        spectrumRta.clear();
        spectrumBandGr.clear();
        spectrumDyn.clear();
    }
    void clearMeterBufFields() noexcept {
        if(meterBufTail)meterBufTail->next=nullptr;
        meterBuf=nullptr;
        meterBufTail=nullptr;
        for(auto &p:meterBufs)p=nullptr;
        meterBufCount=0;
        for(auto &sp:meterBufSpecs)sp={};
        meterBufAllocate=nullptr;
        meterBufReference=0;
        meterBufGeneration=meterBufRelocation=0;
        meterBufAccess=WP17_RW_READ;
    }
    static void releasePackets(Wp17ExecCallback alloc,int64_t ref,Wp17Buffer *const *bufs,uint32_t count,
                               Wp17Buffer *extraHead=nullptr) noexcept {
        if(!alloc || !callableAddressAlive(reinterpret_cast<const void*>(alloc)))return;
        for(uint32_t i=0;i<count && i<kMaxTelemetrySegments;++i){
            if(bufs[i])bufs[i]->next=nullptr;
        }
        if(extraHead){
            bool inList=false;
            for(uint32_t i=0;i<count && i<kMaxTelemetrySegments;++i){
                if(bufs[i]==extraHead){inList=true;break;}
            }
            if(!inList){
                extraHead->next=nullptr;
                try{(void)alloc(WP17_RELEASE,ref,extraHead,nullptr,nullptr);}
                catch(...){}
            }
        }
        for(uint32_t i=0;i<count && i<kMaxTelemetrySegments;++i){
            if(!bufs[i])continue;
            try{(void)alloc(WP17_RELEASE,ref,bufs[i],nullptr,nullptr);}
            catch(...){}
        }
    }
    ~Native(){
        if(meterBufTail)meterBufTail->next=nullptr;
        releasePackets(meterBufAllocate,meterBufReference,meterBufs,meterBufCount,meterBuf);
    }
    struct Anchor {
        sfwp::controls::Action action=sfwp::controls::Action::absolute;
        double position=0,x=0,y=0;
    };
    struct Contact { uint32_t id=0;bool active=false;SfRect rect{};int vertical=-1,owner=-1;Anchor origin{}; };
    struct PanelCache {
        SfRect bounds{};
        SfParams frame{};
        SfDrawList content{};
        sfview::TelemetryRevision telemetry{};
        int page=-1;
        uint32_t rate=0;
        int control=-1;
        uint64_t lruTick=0;
        bool dirty=true;
        std::vector<char> bytes;
    };
    struct GraphCache {
        SfParams params{};
        int control=-1;
        sfview::TelemetryRevision telemetry{};
        bool dirty=true;
        std::vector<char> bytes;
    };
    struct GuiRuntimeState {
        static constexpr unsigned kMaxTouchContacts=32u;
        static constexpr unsigned kControlCacheSlots=4u;
        Contact contacts[2][kMaxTouchContacts]{};
        PanelCache panel{};
        PanelCache controlSlots[kControlCacheSlots]{};
        uint64_t controlClock=0;
        GraphCache graph{};
        SfDrawList renderListScratch{};
        SfDrawList inputListScratch{};
        SfParams paramsScratch{};
        float curveScratch[256]{};
        alignas(8) unsigned char touchPacketScratch[72*128]{};
        std::vector<char> streamScratch{};
        bool renderScratchBusy=false;
        float lastMouseX=0.f,lastMouseY=0.f;
        bool hasLastMouse=false;
        uint64_t lastTouchDownMs=0;
        float lastTouchDownX=0.f,lastTouchDownY=0.f;
        uint64_t lastRefreshEpoch=UINT64_MAX;
        bool refreshedFromIdle=false;
        bool hasRefreshedOnce=false;

        PanelCache &selectControlCache(int controlId) noexcept {
            for(auto &slot:controlSlots){
                if(slot.control==controlId && !slot.bytes.empty()){
                    slot.lruTick=++controlClock;
                    return slot;
                }
            }
            PanelCache *victim=&controlSlots[0];
            for(auto &slot:controlSlots){
                if(slot.bytes.empty()){
                    victim=&slot;
                    break;
                }
                if(slot.lruTick<victim->lruTick)victim=&slot;
            }
            if(victim->control!=controlId){
                victim->control=controlId;
                victim->dirty=true;
            }
            victim->lruTick=++controlClock;
            return *victim;
        }
    };
    struct FingerSpan {
        Contact *first=nullptr;
        Contact *last=nullptr;
        Contact *begin() const noexcept {return first;}
        Contact *end() const noexcept {return last;}
        Contact &operator[](std::size_t idx) const noexcept {return first[idx];}
    };
    struct FingersAccessor {
        std::unique_ptr<GuiRuntimeState> *owner=nullptr;
        FingerSpan operator[](std::size_t viewIdx) noexcept {
            if(!owner || !*owner || viewIdx>=2u)return {};
            auto *arr=(*owner)->contacts[viewIdx];
            return {arr,arr+GuiRuntimeState::kMaxTouchContacts};
        }
        FingerSpan operator[](std::size_t viewIdx) const noexcept {
            if(!owner || !*owner || viewIdx>=2u)return {};
            auto *arr=(*owner)->contacts[viewIdx];
            return {arr,arr+GuiRuntimeState::kMaxTouchContacts};
        }
    };
    struct CustomViewLifecycle {
        using CreateFn=void *(*)();
        using DestroyFn=void (*)(void *) noexcept;
        using DetachFn=void (*)(void *) noexcept;
        CreateFn create=nullptr;
        DestroyFn destroy=nullptr;
        DetachFn detach=nullptr;
    };
    static CustomViewLifecycle &customViewOps() noexcept {
        static CustomViewLifecycle ops{};
        return ops;
    }
    struct CustomViewOwner {
        void *ptr=nullptr;
        CustomViewOwner():ptr(customViewOps().create?customViewOps().create():nullptr){}
        ~CustomViewOwner(){
            if(ptr && customViewOps().destroy)customViewOps().destroy(ptr);
        }
        CustomViewOwner(const CustomViewOwner &)=delete;
        CustomViewOwner &operator=(const CustomViewOwner &)=delete;
        void detach() noexcept {
            if(ptr && customViewOps().detach)customViewOps().detach(ptr);
        }
        static ProjectView &bind(void *p) noexcept {
            alignas(64) static unsigned char fallback[64]{};
            return *reinterpret_cast<ProjectView *>(p?p:static_cast<void *>(fallback));
        }
    };
    std::unique_ptr<GuiRuntimeState> gui{};
    FingersAccessor fingers{&gui};
    int dropSource=-1,dropTarget=-1;
    int drag=-1,secondDrag=-1;
    SfRect dragRect{};
    Anchor dragOrigin{};
    int page=0;
    CustomViewOwner customViewOwner{};
    void *customView=customViewOwner.ptr;
    ProjectView &view=CustomViewOwner::bind(customView);
    int focus=0,selected=-1;
    int originX=0,originY=0;
    double actualScale=1.0;
    sfwp::gui::DpiNegotiationState dpiState{};
    sfwpDpi::RuntimeProbes probes{};
    float viewLogicalW=0.f,viewLogicalH=0.f;
    void *primaryView=nullptr;
    int routes[3][2]{};
    uint64_t lastRefreshEpoch=UINT64_MAX;
    bool idleRefreshedPending=false;
    bool hasRefreshedOnce=false;
    GuiRuntimeState &ensureGui(){
        if(!gui)gui=std::make_unique<GuiRuntimeState>();
        return *gui;
    }
    void markRefreshedFromIdle(uint64_t epoch) noexcept {
        idleRefreshedPending=true;
        hasRefreshedOnce=true;
        lastRefreshEpoch=epoch;
    }
    void invalidateViews() noexcept {
        if(!gui)return;
        gui->panel.dirty=true;
        for(auto &c:gui->controlSlots)c.dirty=true;
        gui->graph.dirty=true;
    }
    void releaseCapture() noexcept {
        drag=dropTarget=dropSource=-1;
        secondDrag=-1;
        dragRect={};dragOrigin={};
        if(gui){
            for(auto &contact:gui->contacts[0])contact={};
            gui->hasLastMouse=false;
        }
    }
    void resetPrimaryInput() noexcept {
        customViewOwner.detach();
        releaseCapture();
        primaryView=nullptr;selected=-1;
        focus=originX=originY=0;
    }
    bool open(void* key,SfLabBinding &b){
        if(!sfwp::host::validBytes(key,40))return false;
        lib=GetModuleHandleW(SF_PROFILE_LIB);
        if(!lib)return false;
        auto folder=root();
        if(folder.empty())return false;
        b.api=sfwpInternalTable(SFWP_VERSION,sizeof(SfApi));
        if(!b.api)return false;
        uint32_t ids[2];
        std::memcpy(ids,static_cast<const unsigned char*>(key)+32,8);
        if(ids[0]!=code("raPI") && ids[0]!=code("nsPI"))return false;
        const auto* route=sfproject::lookup(ids[1],ids[0]);
        if(!route)return false;
        kernel=route->component;
        family=route->family && *route->family ? route->family : SF_FAMILY;
        b.inputs=route->mainInputs;b.outputs=route->outputs;
#ifdef SFWP_DIRECT
        coefficientWords=route->coefs;
        mainOnlyFallback=sfwpAllowsMainOnly();
#endif
        Object path,container,component,manager;
        path.make(lib,"??0WCStPath@FM@" SF_TAG "@@QEAA@PEBD_N@Z",
                  "??1WCStPath@FM@" SF_TAG "@@UEAA@XZ",folder.c_str(),false);
        if(path.read<int>(8))return false;
        container.make(lib,"??0WCStResContainer@RM@" SF_TAG "@@QEAA@AEBVWCStPath@FM@2@HI@Z",
                       "??1WCStResContainer@RM@" SF_TAG "@@UEAA@XZ",path.data,0,0u);
        if(container.read<int>(8) || !container.read<void*>(56))return false;
        component.make(lib,"??0WavesComponentInfo@" SF_TAG "@@QEAA@XZ",
                       "??1WavesComponentInfo@" SF_TAG "@@QEAA@XZ");
        std::memcpy(component.data+32,ids,8);
        manager.make(lib,"??0CProcessCodeManager@" SF_TAG "@@QEAA@XZ",
                     "??1CProcessCodeManager@" SF_TAG "@@UEAA@XZ");
        request.make(lib,"??0SDSPReqRes@ProcessMemory@" SF_TAG "@@QEAA@XZ",
                     "??1SDSPReqRes@ProcessMemory@" SF_TAG "@@QEAA@XZ");
        auto read=resolve<int(*)(void*,void*,void*)>(lib,
          "?ReadProcCodeDescForComponent@CProcessCodeManager@" SF_TAG "@@QEAAHAEAUWavesComponentInfo@2@AEAVWCResContainerUser@RM@2@@Z");
        auto select=resolve<bool(*)(void*,void*)>(lib,
          "?FindWeakestProcessor@CProcessCodeManager@" SF_TAG "@@QEAA_NAEAUSProcessorSpec@2@@Z");
        auto query=resolve<bool(*)(void*,void*,void*)>(lib,
          "?GetDSPReqResForSpecificProcessor@CProcessCodeManager@" SF_TAG "@@QEAA_NAEBUSProcessorSpec@2@AEAUSDSPReqRes@ProcessMemory@2@@Z");
        auto symbol=resolve<const char*(*)(void*)>(lib,
          "?GetProcessFuncName@CProcCodeDesc@ProcessMemory@" SF_TAG "@@QEBAPEBDXZ");
        uint32_t cpu[2]{};
        if(read(manager.data,component.data,container.data+16) ||
           !select(manager.data,cpu) || !query(manager.data,cpu,request.data))return false;
        auto begin=manager.read<uintptr_t>(8),end=manager.read<uintptr_t>(16);
        constexpr size_t descriptorBytes=200; // verified V17 CProcCodeDesc stride
        if(!begin || end<=begin || (end-begin)%descriptorBytes)return false;
        const auto expected=sfproject::find(kernel,ids[0]);
        if(!expected)return false;
        for(uintptr_t cur=begin; cur<end; cur+=descriptorBytes){
            auto candidate=symbol(reinterpret_cast<void*>(cur));
            if(candidate && *candidate && !std::strcmp(expected->entry,candidate)){
                entry=expected->entry;
                break;
            }
        }
        if(entry.empty())return false;
        if(request.read<int>(68)!=expected->resource ||
           request.read<int>(8)!=expected->states || request.read<int>(20)!=expected->maxRate)return false;
        const auto reqSpan=request.read<RequestSpan>(WSG_WIN17_REQR_LIST);
        if(!checkRequests(*expected,reqSpan))return false;
        resourceRoute=expected;
        externalCount=expected->externalCount;
        recordExternalWordSizes(reqSpan,externalCount);
        sideInputs=unsigned(expected->side);
#ifdef SFWP_BLOCK_EFFECT
        mainOnlyFallback=sideInputs!=0;
#endif
#ifdef SFWP_DIRECT
        delayConfig={ids[1],ids[0],std::min(48000u,unsigned(expected->maxRate)),b.inputs,sideInputs,b.outputs,expected->entry};
        if(!planDelay(delayConfig.rate,delay))return false;
#endif
        b.inputs+=sideInputs;
        if(request.read<unsigned>(24)!=b.inputs ||
           request.read<unsigned>(32)!=b.outputs || request.read<unsigned>(28)!=sideInputs ||
           request.read<int>(12)!=coefficientWords)return false;
        stateWords=request.read<int>(8);b.rateLimit=request.read<unsigned>(20);
#ifdef SFWP_DIRECT
        if(stateWords<0 || b.rateLimit<8000 || b.rateLimit>192000)return false;
#else
        if(stateWords<=0 || b.rateLimit<8000 || b.rateLimit>192000)return false;
#endif
        {
            int32_t mTypes[kMaxTelemetrySegments]{};
            int32_t eIdxs[kMaxTelemetrySegments]{};
            int32_t ofss[kMaxTelemetrySegments]{};
            int32_t wds[kMaxTelemetrySegments]{};
            const uint32_t segCount=sfwpTelemetrySegments(mTypes,eIdxs,ofss,wds,kMaxTelemetrySegments);
            if(segCount>kMaxTelemetrySegments)return false;
            if(segCount>0u){
                for(uint32_t i=0;i<segCount;++i){
                    TelemetrySegmentSpec seg{mTypes[i],eIdxs[i],ofss[i],wds[i]};
                    if(!validTelemetrySegment(seg))return false;
                    telemetrySegments[i]=seg;
                }
                telemetrySegmentCount=segCount;
                telemetryDeclared=true;
                telemetryStatus=TelemetryStatus::LocalFallback;
            }
        }
        processor=folder+"\\Contents\\Win64\\GenericMultiCoreProcessor.dll";
        b.symbol=kernel.c_str();b.request=request.data;
        b.copyRequest=resolve<decltype(b.copyRequest)>(lib,
            "??4SDSPReqRes@ProcessMemory@" SF_TAG "@@QEAAAEAU012@AEBU012@@Z");
        b.assignBytes=resolve<decltype(b.assignBytes)>(lib,
            "?Assign@WCStMemObj@Utils@" SF_TAG "@@QEAAHPEBD_K@Z");
        b.getBytes=resolve<decltype(b.getBytes)>(lib,
            "?GetPtr@WCStConstMemObj@Utils@" SF_TAG "@@QEBAPEAXXZ");
        b.getLength=resolve<decltype(b.getLength)>(lib,
            "?GetPtrSize@WCStConstMemObj@Utils@" SF_TAG "@@QEBA_KXZ");
        b.assignText=resolve<decltype(b.assignText)>(lib,"??4WCFixedStringBase@@QEAAAEAV0@PEBD@Z");
        return true;
    }
};
}
