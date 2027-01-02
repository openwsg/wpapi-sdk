// V17 telemetry, meter buffer allocation, and SetPluginInfo exports.
#ifdef SFWP_PROXY
#include "proxy_internal.hpp"
#include "native/wsg_compute_telemetry.h"
#include "sfwp/proxy_extensions.h"
#include <cstdio>
#include <cstring>
#include <vector>

using sfbridge::code;
using sfproxy::BufferDescription;
using sfproxy::Control;
using sfproxy::Slot;

API WP_CallProcessSideAlloc(void *key){
    return sfproxy::withSlot(key,[](Slot &s) -> int {
        SfRequirements req{};
        int rc=s.api().WP_LocateDSP(&s.h,&req);
        if(rc)return rc;
        if(req.stateBytes!=uint64_t(s.native->stateWords)*4 ||
           req.coefBytes!=uint64_t(s.native->coefficientWords)*4)return SF_FORMAT;
        if(!s.suspend())return SF_STATE;
        rc=s.api().WP_CallProcessSideAlloc(&s.h);
        if(!rc){
            s.native->invalidateTelemetryReadback();
            rc=s.api().WP_SetProcessActive(&s.h,s.requested);
            s.prepared=!rc;
        }
        return rc;
    });
}
namespace sfproxy {
int resetAudioBuffersLocked(Slot &s){
    if(!s.suspend())return SF_STATE;
    int rc=s.api().WP_SetProcessActive(&s.h,false);
    if(!rc)rc=s.api().WP_ResetAudioBuffers(&s.h);
    if(!rc)s.native->invalidateTelemetryReadback();
    const int resume=s.api().WP_SetProcessActive(&s.h,s.requested && s.prepared);
    if(resume){s.prepared=false;return resume;}
    return rc;
}
} // namespace sfproxy
API WP_ResetAudioBuffers(void *key){
    return sfproxy::withSlot(key,[](Slot &s) -> int {
        return sfproxy::resetAudioBuffersLocked(s);
    });
}
API WP_MetersGetInfo(void *key,uint32_t ch,void *out){
    return sfproxy::withReadOnlySlot(key,[ch,out](const Slot &s) -> int {
        if(!out || ch>=s.b.outputs)return SF_INVALID;
        constexpr uint32_t meterType=5;
        auto *bytes=static_cast<unsigned char*>(out);
        std::memcpy(bytes+offsetof(SfProxyMeterInfo,channel),&ch,sizeof(ch));
        std::memcpy(bytes+offsetof(SfProxyMeterInfo,type),&meterType,sizeof(meterType));
        char numbered[24]{};
        std::snprintf(numbered,sizeof(numbered),"Out %u",ch+1);
        const char *name=s.b.outputs>2?numbered:s.b.outputs==1?"Mono":ch?"Right":"Left";
        std::memcpy(bytes+offsetof(SfProxyMeterInfo,name),name,std::strlen(name)+1);
        return SF_OK;
    });
}
API WP_MetersReadFromDSP(void *key){
    return sfproxy::withSlot(key,[](Slot &s) -> int {
        auto &n=*s.native;
        if(n.remoteTelemetry.active && n.telemetryBindingGeneration==n.bindingGeneration){
            n.remoteTelemetry.syncClipResets(n.meters,s.b.outputs);
            n.remoteTelemetry.applyTo(n.meters,s.b.outputs);
            n.held=true;
            return SF_OK;
        }
        if(n.spectrumActive && n.telemetryBindingGeneration==n.bindingGeneration){
            const unsigned maxCh=s.b.outputs<sfbridge::outputCapacity?s.b.outputs:sfbridge::outputCapacity;
            const unsigned srcCh=n.spectrumHeader.channels<WSG_TELEMETRY_MAX_CHANNELS?n.spectrumHeader.channels:uint32_t(WSG_TELEMETRY_MAX_CHANNELS);
            for(unsigned ch=0;ch<maxCh;++ch){
                n.meters.peak[ch]=(ch<srcCh)?n.spectrumHeader.peak[ch]:0.0f;
                n.meters.clip[ch]=(ch<WSG_TELEMETRY_MAX_CHANNELS && ((n.spectrumLatchedClipMask>>ch)&1u))?1u:0u;
            }
            n.held=true;
            return SF_OK;
        }
        n.meters={};n.held=true;return SF_OK;
    });
}
namespace sfproxy {
void releaseStaleMeterBuffer(Control &guard){
    auto &slot=*guard.slot;
    auto &n=*slot.native;
    // On rebind, Receive still needs the old allocation and its executor.
    // Instance teardown closes the internal handle before releasing packets.
    if(n.pending && slot.h.object)return;
    if(!n.meterBuf && n.meterBufCount==0u)return;
    const auto oldAlloc=n.meterBufAllocate;
    const auto oldRef=n.meterBufReference;
    Wp17Buffer *const oldHead=n.meterBuf;
    Wp17Buffer *oldBufs[sfbridge::Native::kMaxTelemetrySegments]{};
    const uint32_t count=n.meterBufCount;
    for(uint32_t i=0;i<count && i<sfbridge::Native::kMaxTelemetrySegments;++i)oldBufs[i]=n.meterBufs[i];
    n.clearMeterBufFields();
    slot.dispatching=true;
    guard.lock.unlock();
    sfbridge::Native::releasePackets(oldAlloc,oldRef,oldBufs,count,oldHead);
    guard.lock.lock();
    slot.dispatching=false;
}
} // namespace sfproxy
static bool telemetrySpecsStale(const sfbridge::Native &n,int32_t reqAccess) noexcept {
    if(!n.meterBuf && n.meterBufCount==0u)return false;
    if(n.meterBufGeneration!=n.bindingGeneration ||
       n.meterBufRelocation!=n.telemetryRelocation ||
       n.meterBufAccess!=reqAccess ||
       n.meterBufCount!=n.telemetrySegmentCount)return true;
    for(uint32_t i=0;i<n.meterBufCount;++i){
        if(n.meterBufSpecs[i]!=n.telemetrySegments[i])return true;
    }
    return false;
}
// The descriptor is typed, but the completed DMA payload can be a byte slice.
static bool validMeterBuffer(const BufferDescription *buf,const sfbridge::Native::TelemetrySegmentSpec &seg,
                             int32_t access,int64_t reference,int32_t historyOffset) noexcept {
    const int64_t base=seg.memType==WP17_MEM_STATES?historyOffset:0;
    return sfwp::host::valid(buf) && seg.words>0 && buf->words>=seg.words &&
           buf->memType==seg.memType && buf->access==access && buf->extIndex==seg.extIndex &&
           buf->offset==base+seg.offsetWords && buf->reference==reference &&
           sfwp::host::validBytes(buf->data,size_t(seg.words)*4);
}
static bool validMeterPackets(const sfbridge::Native &n) noexcept {
    for(uint32_t i=0;i<n.meterBufCount;++i){
        if(!validMeterBuffer(n.meterBufs[i],n.meterBufSpecs[i],n.meterBufAccess,
                             n.meterBufReference,n.historyOffset))return false;
    }
    return true;
}
API WP_ReadMetersSend(void *key,BufferDescription **dst){
    if(!sfwp::host::valid(dst))return SF_INVALID;
    *dst=nullptr;
    return sfproxy::withControl(key,[dst](Control &guard,Slot &s) -> int {
        if(!guard.isTopLevel())return SF_STATE;
        auto &n=*s.native;
        ++n.meterSendCalls;
        // Reject before unlocking for coefficient callbacks: Receive may be due.
        if(n.pending)return SF_STATE;
        sfproxy::flushDirtyCoefs(guard);
        if(!n.telemetryDeclared || n.telemetrySegmentCount==0u){
            if(n.meterBuf || n.meterBufCount>0u){
                sfproxy::releaseStaleMeterBuffer(guard);
            }
            n.telemetryStatus=sfbridge::Native::TelemetryStatus::LocalFallback;
            n.meterPendingEpoch=n.activeTelemetryEpoch();
            n.meterPendingConfigGen=n.telemetryConfigGeneration;
            n.pending=true;
            return SF_OK;
        }
        const int32_t reqAccess=(n.telemetryAccess==WP17_RW_READ_AND_RESET)?WP17_RW_READ_AND_RESET:WP17_RW_READ;
        const bool rateBumped=n.syncTelemetryRateEpoch();
        const bool bindingChanged=(n.telemetryBindingGeneration!=n.bindingGeneration);
        const bool bufferStale=telemetrySpecsStale(n,reqAccess);
        if(bufferStale || bindingChanged || rateBumped){
            if(bufferStale){
                sfproxy::releaseStaleMeterBuffer(guard);
            }
            n.telemetryBindingGeneration=n.bindingGeneration;
            n.remoteTelemetry.reset(n.wireTelemetryEpoch());
            n.resetSpectrumState();
            n.resetSegmentTracking();
            if((bindingChanged && n.bindingGeneration>1u) || rateBumped)
                n.telemetryStatus=sfbridge::Native::TelemetryStatus::StaleBinding;
        }
        n.remoteTelemetry.expectedEpoch=n.wireTelemetryEpoch();
        if(!n.allocate){
            n.telemetryStatus=sfbridge::Native::TelemetryStatus::LocalFallback;
            n.meterPendingEpoch=n.activeTelemetryEpoch();
            n.meterPendingConfigGen=n.telemetryConfigGeneration;
            n.pending=true;
            return SF_OK;
        }
        const uint32_t segCount=n.telemetrySegmentCount;
        if(segCount==0u || segCount>sfbridge::Native::kMaxTelemetrySegments){
            n.telemetryStatus=sfbridge::Native::TelemetryStatus::AllocRejected;
            return SFWP_UNSUPPORTED;
        }
        for(uint32_t i=0;i<segCount;++i){
            if(!n.validTelemetrySegment(n.telemetrySegments[i])){
                n.telemetryStatus=sfbridge::Native::TelemetryStatus::AllocRejected;
                return SFWP_UNSUPPORTED;
            }
        }
        // A host may replace or shrink a cached packet after a transfer.
        // Reallocation alone must not clear the last checked frame or sequence.
        if(n.meterBuf && !validMeterPackets(n))sfproxy::releaseStaleMeterBuffer(guard);
        if(!n.meterBuf){
            const auto exec=n.allocate;
            const auto refId=n.reference;
            const auto gen=n.bindingGeneration;
            const auto histOfs=n.historyOffset;
            const auto cfgGen=n.telemetryConfigGeneration;
            sfbridge::Native::TelemetrySegmentSpec specs[sfbridge::Native::kMaxTelemetrySegments]{};
            for(uint32_t i=0;i<segCount;++i)specs[i]=n.telemetrySegments[i];
            BufferDescription *allocatedList[sfbridge::Native::kMaxTelemetrySegments]{};
            uint32_t allocatedCount=0u;
            bool staleDetected=false;
            bool allocFailed=false;
            auto releaseLocal=[&](uint32_t count,BufferDescription *extraHead){
                s.dispatching=true;
                guard.lock.unlock();
                sfbridge::Native::releasePackets(exec,refId,allocatedList,count,extraHead);
                guard.lock.lock();
                s.dispatching=false;
            };
            for(uint32_t i=0;i<segCount;++i){
                const auto &seg=specs[i];
                BufferDescription req{};
                req.memType=seg.memType;   // +0x10: 0=States, 100=ExternalReq, 500=LMEM_HI
                req.access=reqAccess;      // +0x14: 1=READ, 2=READ_AND_RESET (explicit opt-in only)
                req.extIndex=seg.extIndex; // +0x18: 0 for States; 0..N-1 for ExternalReq
                req.reserved=0;
                req.reference=refId;       // +0x20
                req.extra=0;               // +0x28
                req.offset=(seg.memType==WP17_MEM_STATES)?(histOfs+seg.offsetWords):seg.offsetWords; // +0x30
                req.words=seg.words;       // +0x34
                BufferDescription *allocated=nullptr;
                s.dispatching=true;
                guard.lock.unlock();
                int rc=SF_INTERNAL;
                try{rc=exec(WP17_ALLOCATE,refId,&req,nullptr,&allocated);}
                catch(...){rc=SF_INTERNAL;}
                guard.lock.lock();
                s.dispatching=false;
                const bool bindingCurrent=(n.bindingGeneration==gen && n.historyOffset==histOfs &&
                                           n.telemetryConfigGeneration==cfgGen && n.telemetryDeclared);
                if(rc || !allocated){
                    if(!bindingCurrent)staleDetected=true;
                    allocFailed=true;
                    break;
                }
                allocatedList[allocatedCount++]=allocated;
                if(!bindingCurrent || !validMeterBuffer(allocated,seg,reqAccess,refId,histOfs)){
                    if(!bindingCurrent)staleDetected=true;
                    allocFailed=true;
                    break;
                }
            }
            BufferDescription *chainHead=allocatedCount>0u?allocatedList[0]:nullptr;
            if(!allocFailed && segCount>1u){
                for(uint32_t i=1u;i<segCount;++i){
                    BufferDescription *chained=nullptr;
                    s.dispatching=true;
                    guard.lock.unlock();
                    int chainRc=SF_INTERNAL;
                    try{chainRc=exec(WP17_CHAIN,refId,chainHead,allocatedList[i],&chained);}
                    catch(...){chainRc=SF_INTERNAL;}
                    guard.lock.lock();
                    s.dispatching=false;
                    if(n.bindingGeneration!=gen || n.historyOffset!=histOfs ||
                       n.telemetryConfigGeneration!=cfgGen || !n.telemetryDeclared){
                        staleDetected=true;
                        allocFailed=true;
                        break;
                    }
                    if(chainRc || !sfwp::host::validBytes(chained,sizeof(BufferDescription))){
                        allocFailed=true;
                        break;
                    }
                    chainHead=chained;
                }
            }
            if(allocFailed || !chainHead){
                if(allocatedCount>0u)releaseLocal(allocatedCount,chainHead);
                n.telemetryStatus=staleDetected
                    ? sfbridge::Native::TelemetryStatus::StaleBinding
                    : sfbridge::Native::TelemetryStatus::AllocRejected;
                return staleDetected ? SF_STATE : SFWP_UNSUPPORTED;
            }
            n.meterBuf=chainHead;
            n.meterBufTail=allocatedList[allocatedCount-1u];
            for(uint32_t i=0;i<allocatedCount;++i){
                if(allocatedList[i] && allocatedList[i]->next==nullptr){
                    n.meterBufTail=allocatedList[i];
                    break;
                }
            }
            n.meterBufCount=allocatedCount;
            for(uint32_t i=0;i<allocatedCount;++i){
                n.meterBufs[i]=allocatedList[i];
                n.meterBufSpecs[i]=specs[i];
            }
            n.meterBufAllocate=exec;
            n.meterBufReference=refId;
            n.meterBufGeneration=gen;
            n.meterBufRelocation=n.telemetryRelocation;
            n.meterBufAccess=reqAccess;
            n.telemetryBindingGeneration=gen;
            if(segCount>1 && !validMeterPackets(n)){
                sfproxy::releaseStaleMeterBuffer(guard);
                n.telemetryStatus=sfbridge::Native::TelemetryStatus::AllocRejected;
                return SFWP_UNSUPPORTED;
            }
        }
        if(n.meterBufTail)n.meterBufTail->next=nullptr;
        *dst=n.meterBuf;
        n.meterPendingEpoch=n.activeTelemetryEpoch();
        n.meterPendingConfigGen=n.telemetryConfigGeneration;
        n.pending=true;
        return SF_OK;
    });
}
API WP_ReadMetersReceive(void *key){
    return sfproxy::withControl(key,[](Control &guard,Slot &s) -> int {
        auto &n=*s.native;
        if(!n.pending)return SF_STATE;
        const bool relocated=n.meterBuf && (n.meterBufGeneration!=n.bindingGeneration ||
                                            n.meterBufRelocation!=n.telemetryRelocation);
        const bool stale=n.meterPendingEpoch!=n.activeTelemetryEpoch() ||
                         n.meterPendingConfigGen!=n.telemetryConfigGeneration || relocated;
        // A late completion on another thread can retire an invalidated request
        // during a host call. Never consume synchronous re-entry or nest a release.
        if(!guard.isTopLevel() && (!stale || s.outerThread==std::this_thread::get_id()))return SF_STATE;
        ++n.meterReceiveCalls;
        n.pending=false;
        if(n.meterBufTail)n.meterBufTail->next=nullptr;
        if(stale){
            if(relocated && guard.isTopLevel())sfproxy::releaseStaleMeterBuffer(guard);
            n.telemetryBindingGeneration=n.bindingGeneration;
            n.resetTelemetryReadback();
            return SF_STATE;
        }
        if(n.meterBuf && n.meterBufCount>0u){
            const uint32_t expEpoch=n.wireTelemetryEpoch();
            n.remoteTelemetry.expectedEpoch=expEpoch;
            n.remoteTelemetry.syncClipResets(n.meters,s.b.outputs);
            bool sawEpochErr=false;
            // Structured frames share a binding epoch. WSGT + WSGC companion
            // pairs commit at identical sequence numbers; WSG2 spectrum segments
            // may advance at an independent monotonic rate under the same epoch.
            bool valid=true,stagedCompute=false;
            uint32_t stagedComputeIdx=0u;
            WsgComputeTelemetryV1 compute{};
            bool hasEpoch=false;
            uint32_t sharedEpoch=0;
            uint32_t telemComputeSeq=0;
            auto matchesEpoch=[&](uint32_t frameEpoch){
                if(hasEpoch && sharedEpoch!=frameEpoch)return false;
                hasEpoch=true;sharedEpoch=frameEpoch;
                return true;
            };
            auto matchesCompanion=[&](uint32_t frameSeq,uint32_t frameEpoch){
                if(!matchesEpoch(frameEpoch))return false;
                if(telemComputeSeq && telemComputeSeq!=frameSeq)return false;
                telemComputeSeq=frameSeq;
                return true;
            };
            auto saveRaw=[&](uint32_t i,const void *data,size_t bytes){
                n.rawTelemetry[i].resize(bytes);
                std::memcpy(n.rawTelemetry[i].data(),data,bytes);
                ++n.rawTelemetryUpdates;
            };
            using Kind=sfbridge::Native::SegmentKind;
            bool sawComputeSeg=false;
            bool stagedTelem=false,staleTelemOnly=false;
            uint32_t stagedTelemIdx=0u;
            WsgTelemetryFrame stagedTelemFrame{};
            bool stagedSpec=false,staleSpecOnly=false;
            uint32_t stagedSpecIdx=0u;
            WsgSpectrumHeader stagedSpecHdr{};
            std::vector<float> stagedRtaBuf,stagedGrBuf,stagedDynBuf;
            struct StagedRaw { const void *ptr=nullptr; size_t bytes=0; bool present=false; };
            StagedRaw stagedRaw[sfbridge::Native::kMaxTelemetrySegments]{};
            for(uint32_t i=0;i<n.meterBufCount && i<sfbridge::Native::kMaxTelemetrySegments;++i){
                const auto *segBuf=n.meterBufs[i];
                const int32_t words=n.meterBufSpecs[i].words;
                if(!validMeterBuffer(segBuf,n.meterBufSpecs[i],n.meterBufAccess,n.meterBufReference,n.historyOffset)){
                    valid=false;
                    if(n.segmentKind[i]==Kind::Compute || words==WSG_COMPUTE_WORDS)n.computeLastError=WSG_TELEM_ERR_NULL;
                    continue;
                }
                const size_t bytes=size_t(words)*4u;
                const void *srcPtr=segBuf->data;
                const uint32_t magic=wsg_telemetry_load_u32(srcPtr);
                if(magic==WSG_COMPUTE_MAGIC){
                    sawComputeSeg=true;
                    // The host owns a stable copy between Receive and the next Send.
                    // Only WSGC uses typed word arithmetic; WSGT/WSG2 read bytes.
                    uint32_t aligned[WSG_COMPUTE_WORDS];
                    if(words==WSG_COMPUTE_WORDS && uintptr_t(srcPtr)%alignof(uint32_t)){
                        std::memcpy(aligned,srcPtr,sizeof(aligned));
                        srcPtr=aligned;
                    }
                    int rc=words!=WSG_COMPUTE_WORDS || stagedCompute ? WSG_TELEM_ERR_RANGE :
                        wsg_compute_read(static_cast<const uint32_t*>(srcPtr),bytes,expEpoch,
                                         n.segmentLastSeq[i],&compute);
                    if(rc==WSG_TELEM_OK && !matchesCompanion(compute.seq,compute.epoch))rc=WSG_TELEM_ERR_STALE_SEQ;
                    n.computeLastError=rc;
                    if(rc==WSG_TELEM_OK){
                        stagedCompute=true;
                        stagedComputeIdx=i;
                    }else{
                        valid=false;
                        if(rc==WSG_TELEM_ERR_EPOCH)sawEpochErr=true;
                    }
                }else if(magic==WSG_SPECTRUM_MAGIC){
                    WsgSpectrumHeader hdr{};
                    std::vector<float> rtaBuf,grBuf,dynBuf;
                    try{
                        uint32_t rtaN=0,grN=0,dynN=0;
                        WsgSpectrumHeader peek{};
                        if(bytes>=sizeof(WsgSpectrumHeader)){
                            std::memcpy(&peek,srcPtr,sizeof(peek));
                            if(peek.rta_bins<=WSG_SPECTRUM_MAX_RTA_BINS)rtaN=peek.rta_bins;
                            if(peek.band_gr_count<=WSG_SPECTRUM_MAX_BAND_GR)grN=peek.band_gr_count;
                            if(peek.spectral_bins<=WSG_SPECTRUM_MAX_SPEC_BINS)dynN=peek.spectral_bins;
                        }
                        rtaBuf.resize(rtaN);
                        grBuf.resize(grN);
                        dynBuf.resize(dynN);
                        int src=wsg_spectrum_read_checked(
                            srcPtr,bytes,expEpoch,n.spectrumLastSeq,&hdr,
                            rtaN?rtaBuf.data():nullptr,rtaN,
                            grN?grBuf.data():nullptr,grN,
                            dynN?dynBuf.data():nullptr,dynN);
                        if(src==WSG_TELEM_OK &&
                           (rtaBuf.size()!=hdr.rta_bins ||
                            grBuf.size()!=hdr.band_gr_count ||
                            dynBuf.size()!=hdr.spectral_bins)){
                            src=WSG_TELEM_ERR_RANGE;
                        }
                        if(src==WSG_TELEM_OK && !matchesEpoch(hdr.epoch)){
                            src=WSG_TELEM_ERR_EPOCH;
                        }
                        n.spectrumLastError=src;
                        if(src==WSG_TELEM_OK && !stagedSpec){
                            stagedSpec=true;
                            stagedSpecIdx=i;
                            stagedSpecHdr=hdr;
                            stagedRtaBuf.swap(rtaBuf);
                            stagedGrBuf.swap(grBuf);
                            stagedDynBuf.swap(dynBuf);
                        }else if(src==WSG_TELEM_ERR_STALE_SEQ && !stagedSpec && n.spectrumActive &&
                                 peek.seq==n.spectrumLastSeq && matchesEpoch(peek.epoch)){
                            staleSpecOnly=true;
                        }else{
                            valid=false;
                            ++n.spectrumRejectedFrames;
                            if(src==WSG_TELEM_ERR_EPOCH)sawEpochErr=true;
                        }
                    }catch(...){
                        valid=false;
                        ++n.spectrumRejectedFrames;
                    }
                }else if(magic==WSG_TELEMETRY_MAGIC){
                    WsgTelemetryFrame candidate{};
                    const int rc=wsg_telemetry_read_checked(srcPtr,bytes,expEpoch,n.remoteTelemetry.lastSeq,&candidate);
                    int effRc=rc;
                    if(effRc==WSG_TELEM_OK && !stagedTelem && !matchesCompanion(candidate.seq,candidate.epoch)){
                        effRc=WSG_TELEM_ERR_STALE_SEQ;
                    }
                    n.remoteTelemetry.lastError=effRc;
                    if(effRc==WSG_TELEM_OK && !stagedTelem){
                        stagedTelem=true;
                        stagedTelemIdx=i;
                        stagedTelemFrame=candidate;
                    }else if(rc==WSG_TELEM_ERR_STALE_SEQ && !stagedTelem && n.remoteTelemetry.active &&
                             bytes>=sizeof(WsgTelemetryFrame)){
                        WsgTelemetryFrame peek{};
                        std::memcpy(&peek,srcPtr,sizeof(peek));
                        if(peek.seq==n.remoteTelemetry.lastSeq && matchesEpoch(peek.epoch)){
                            staleTelemOnly=true;
                        }else{
                            valid=false;
                            ++n.remoteTelemetry.rejectedFrames;
                        }
                    }else{
                        valid=false;
                        ++n.remoteTelemetry.rejectedFrames;
                        if(effRc==WSG_TELEM_ERR_EPOCH)sawEpochErr=true;
                    }
                }else if(n.segmentKind[i]==Kind::Compute){
                    sawComputeSeg=true;
                    n.computeLastError=WSG_TELEM_ERR_MAGIC;
                    valid=false;
                }else if(n.segmentKind[i]==Kind::Spectrum){
                    n.spectrumLastError=WSG_TELEM_ERR_MAGIC;
                    ++n.spectrumRejectedFrames;
                    valid=false;
                }else if(n.segmentKind[i]==Kind::Telem){
                    n.remoteTelemetry.lastError=WSG_TELEM_ERR_MAGIC;
                    ++n.remoteTelemetry.rejectedFrames;
                    valid=false;
                }else{
                    stagedRaw[i]={srcPtr,bytes,true};
                }
            }
            if(valid && sawComputeSeg && staleTelemOnly){
                valid=false;
                ++n.remoteTelemetry.rejectedFrames;
            }
            if(valid && (staleTelemOnly || staleSpecOnly) && !stagedTelem && !stagedSpec && !stagedCompute){
                // Both structured segments repeated already-committed frames (no new sample).
                valid=false;
                if(staleTelemOnly)++n.remoteTelemetry.rejectedFrames;
                if(staleSpecOnly)++n.spectrumRejectedFrames;
            }
            // Keep the previous checked pair available to the panel on error.
            if(valid){
                try{
                    if(stagedCompute)n.rawTelemetry[stagedComputeIdx].reserve(sizeof(compute));
                    const size_t specBytes=stagedSpec?size_t(n.meterBufSpecs[stagedSpecIdx].words)*4u:0u;
                    if(stagedSpec)n.rawTelemetry[stagedSpecIdx].reserve(specBytes);
                    for(uint32_t i=0;i<n.meterBufCount && i<sfbridge::Native::kMaxTelemetrySegments;++i){
                        if(stagedRaw[i].present){
                            saveRaw(i,stagedRaw[i].ptr,stagedRaw[i].bytes);
                            n.segmentKind[i]=Kind::Raw;
                            n.segmentActive[i]=true;
                        }
                    }
                    if(stagedTelem)saveRaw(stagedTelemIdx,&stagedTelemFrame,sizeof(stagedTelemFrame));
                    if(stagedSpec)saveRaw(stagedSpecIdx,n.meterBufs[stagedSpecIdx]->data,specBytes);
                    if(stagedCompute)saveRaw(stagedComputeIdx,&compute,sizeof(compute));
                }catch(...){valid=false;}
            }
            const bool pureStaleRepeat=!valid && (staleTelemOnly || staleSpecOnly) && !sawComputeSeg &&
                                       !sawEpochErr && !stagedTelem && !stagedSpec;
            n.segmentsDesynced=!valid && !pureStaleRepeat && n.meterBufCount>1u;
            const bool commitTelem=valid && stagedTelem;
            const bool commitSpec=valid && stagedSpec;
            if(valid && stagedCompute){
                n.segmentKind[stagedComputeIdx]=Kind::Compute;
                n.segmentActive[stagedComputeIdx]=true;
                n.segmentLastSeq[stagedComputeIdx]=compute.seq;
            }
            if(commitTelem){
                n.remoteTelemetry.commitFrame(stagedTelemFrame);
                n.remoteTelemetry.applyTo(n.meters,s.b.outputs);
                n.segmentKind[stagedTelemIdx]=Kind::Telem;
                n.segmentActive[stagedTelemIdx]=true;
                n.segmentLastSeq[stagedTelemIdx]=stagedTelemFrame.seq;
            }
            if(commitSpec){
                n.spectrumHeader=stagedSpecHdr;
                n.spectrumLastSeq=stagedSpecHdr.seq;
                n.spectrumRta.swap(stagedRtaBuf);
                n.spectrumBandGr.swap(stagedGrBuf);
                n.spectrumDyn.swap(stagedDynBuf);
                n.spectrumLatchedClipMask|=stagedSpecHdr.clip_mask;
                for(uint32_t c=0;c<stagedSpecHdr.channels && c<WSG_TELEMETRY_MAX_CHANNELS;++c){
                    if(stagedSpecHdr.peak[c]>=1.0f)n.spectrumLatchedClipMask|=(1u<<c);
                }
                n.spectrumActive=true;
                n.segmentKind[stagedSpecIdx]=Kind::Spectrum;
                n.segmentActive[stagedSpecIdx]=true;
                n.segmentLastSeq[stagedSpecIdx]=stagedSpecHdr.seq;
                ++n.spectrumAcceptedFrames;
                if(!n.remoteTelemetry.active){
                    const unsigned maxCh=s.b.outputs<sfbridge::outputCapacity?s.b.outputs:sfbridge::outputCapacity;
                    const unsigned srcCh=stagedSpecHdr.channels<WSG_TELEMETRY_MAX_CHANNELS?stagedSpecHdr.channels:uint32_t(WSG_TELEMETRY_MAX_CHANNELS);
                    for(unsigned ch=0;ch<maxCh;++ch){
                        n.meters.peak[ch]=(ch<srcCh)?stagedSpecHdr.peak[ch]:0.0f;
                        n.meters.clip[ch]=(ch<WSG_TELEMETRY_MAX_CHANNELS && ((n.spectrumLatchedClipMask>>ch)&1u))?1u:0u;
                    }
                }
            }
            if(sawEpochErr){
                n.telemetryStatus=sfbridge::Native::TelemetryStatus::StaleBinding;
                if(!commitTelem && !commitSpec && !n.remoteTelemetry.active && !n.spectrumActive){
                    n.meters={};
                }
                n.held=true;
            }else if(commitTelem || commitSpec){
                n.telemetryStatus=sfbridge::Native::TelemetryStatus::RemoteActive;
                n.held=true;
            }else if(n.remoteTelemetry.active || n.spectrumActive){
                if(n.segmentsDesynced)n.telemetryStatus=sfbridge::Native::TelemetryStatus::RemoteActive;
                n.held=true;
            }else{
                n.telemetryStatus=sfbridge::Native::TelemetryStatus::LocalFallback;
                n.meters={};
                n.held=true;
            }
            return SF_OK;
        }
        n.meters={};n.held=true;return SF_OK;
    });
}
API WP_SetPluginInfo_bool(void *key,uint32_t sel,bool value,int64_t index){
    if(sel!=SF_PROXY_BYPASS && sel!=SF_PROXY_MUTE)return SFWP_UNSUPPORTED;
    if(index)return SF_INVALID;
    return sel==SF_PROXY_BYPASS?WP_SetBypass(key,value):WP_SetMute(key,value);
}
API WP_SetPluginInfo_int32_t(void *key,uint32_t sel,int32_t value,int64_t index){
    if(sel!=code("sdly") && sel!=code("sofs") && sel!=code("cofs"))return SFWP_UNSUPPORTED;
    return sfproxy::withSlot(key,[sel,value,index](Slot &s) -> int {
        if(index || value<0)return SF_INVALID;
        if(sel==code("sdly"))return value==s.reportedDelay()?SF_OK:SFWP_UNSUPPORTED;
        if(s.dispatching)return SF_STATE;
        bool active=false;
        if(s.api().WP_GetPluginInfo_bool(&s.h,SF_ACTIVE,&active,0) || active)return SF_STATE;
        int limit=sel==code("sofs")?s.native->stateWords:s.native->coefficientWords;
        if(value>INT32_MAX-limit)return SF_INVALID;
        if(sel==code("cofs")){
            if(value!=s.native->offset){
                s.native->offset=value;
                s.native->coefsDirty=true;
                s.native->clearCoefBackoff();
            }
        }
        else if(value!=s.native->historyOffset)s.native->relocateTelemetry(value);
        return SF_OK;
    });
}
API WP_SetPluginInfo_uint32_t(void *key,uint32_t sel,uint32_t value,int64_t index){
    if(sel!=SF_PROXY_SETUP)return SFWP_UNSUPPORTED;
    return index?SF_INVALID:WP_SetActiveSetupType(key,value);
}
API WP_SetPluginInfo_c_str(void *key,uint32_t sel,const char *value,int64_t index){
    if(sel!=SF_PROXY_TEXT)return SFWP_UNSUPPORTED;
    return sfproxy::withReadOnlySlot(key,[key,value,index](const Slot &s) -> int {
        if(!value || !s.valid(index))return SF_INVALID;
        bool ok=false;return WP_SetControllerValueFromText(key,int(index),value,&ok);
    });
}
API WP_SetPluginInfo_double(void *key,uint32_t sel,double value,int64_t index){
    if(sel!=SF_PROXY_REAL)return SFWP_UNSUPPORTED;
    return sfproxy::withSlot(key,[value,index](Slot &s) -> int {
        if(!s.valid(index))return SF_INVALID;
        int rc=s.api().WP_SetControllerValue(&s.h,int(index),value);
        if(!rc)s.controlsChanged();
        return rc;
    });
}
API WP_SetPluginInfo_struct(void *key,uint32_t sel,const void *value,int64_t index){
    if(sel==code("exbf")){
        return sfproxy::withSlot(key,[value,index](Slot &s) -> int {
            if(index || !value)return SF_INVALID;
            if(s.depth!=1 || !s.suspend())return SF_STATE;
            return s.native->bindRequests(s.b,value);
        });
    }
    if(sel!=SF_PROXY_TRANSPORT)return SFWP_UNSUPPORTED;
    if(!value || index)return SF_INVALID;
    uint32_t size;std::memcpy(&size,value,sizeof(size));
    if(size!=sizeof(SfProxyTransport))return SF_SIZE;
    SfProxyTransport t;std::memcpy(&t,value,sizeof(t));
    if(t.flags&~7u)return SF_INVALID;
    return sfproxy::withSlot(key,[t](Slot &s) -> int {
        return s.api().WP_TransportChange(&s.h,t.flags&1,t.flags&2,t.flags&4,t.first,t.last);
    });
}
#endif // SFWP_PROXY
