#pragma once
#include <cstdio>
#include <cstdlib>
#define CHECK(expr) do { if(!(expr)){ std::fprintf(stderr,"control:%d %s\n",__LINE__,#expr); std::exit(1); } } while(false)
#define PROJECT_LIVE_LOCK_INDEX 2
#ifdef SINGLE_LOCK
#define PROJECT_LOCKED_TIER_INDEX 0
#define PROJECT_TRIGGER_INDEX 4
#else
constexpr unsigned PROJECT_LIVE_LOCKED_INDICES[]={0,1};
#endif
#define PROJECT_TELEMETRY_SEGMENTS {{0,0,24,50},{0,0,74,16}}
#include "control_entry.cpp"
#include "proxy_registry.cpp"
#include "proxy_transaction.cpp"
#include "proxy_telemetry.cpp"
extern "C" const unsigned char sfwp_xlmc_start[]={0},sfwp_xlmc_end[]={0};
extern "C" int WP_SetProcessActive(void* key,bool on){
    return sfproxy::withSlot(key,[=](Slot &s){return s.api().WP_SetProcessActive(&s.h,on);});
}

extern "C" int WP_GetPluginInfo_double(void* key,uint32_t which,double* out,int64_t i){
    CHECK(which==code("prfs"));
    auto &s=*sfproxy::find(key);
    *out=sfwp::snap(i,s.physical(i,*out));
    return SF_OK;
}

// The five reference controls play the roles of phase/tier, cue role,
// Live Lock, a panel-policy gain, and (in the single-index policy) reset.
namespace {
using Image=sfwp::Snapshot;
struct Host {
    Slot &slot=*sfproxy::cellAt(0);
    sfbridge::Native &n;
    Wp17Buffer packet{},segments[2]{};
    SfParams staging{},delivered{};
    WsgTelemetryFrame meter{};
    WsgComputeTelemetryV1 compute{};
    int inject=-1,submits=0,releases=0,liveMeters=0;
    bool edit=false,failSubmit=false,rejectChain=false;
    Image nested{};

    Host():n(*(slot.native=std::make_unique<sfbridge::Native>())){
        slot.key.store(this);
        slot.b.api=sfwpInternalTable(SFWP_VERSION,sizeof(SfApi));
        slot.b.outputs=2;
        slot.gestures=std::make_unique<sfwp::automation::Gesture[]>(sfwp::N);
        CHECK(slot.api().WP_CreateInstance(&slot.h)==SF_OK);
        CHECK(sfwpBindTemplate(&slot.h,code(sfwp::desc.mono),2,96000)==SF_OK);
        CHECK(slot.api().WP_InitInstanceData(&slot.h)==SF_OK);
        CHECK(slot.api().WP_InitAlg(&slot.h)==SF_OK);
        slot.requested=slot.prepared=n.located=n.telemetryDeclared=true;
        n.advanceBinding();
        n.stateWords=90;
        n.reference=reinterpret_cast<int64_t>(this);
        n.allocate=callback;
    }
    ~Host(){
        CHECK(WP_DeleteInstance(this)==SF_OK);
        CHECK(!liveMeters && !slot.native && !slot.key.load());
    }
    Image save(){
        Image image{};
        SfBytes data{&image,sizeof(image),0};
        CHECK(slot.api().save(&slot.h,&data)==SF_OK);
        return image;
    }
    void recall(Image &image){
        Control access(this);
        SfBytes data{&image,sizeof(image),sizeof(image)};
        CHECK(slot.api().WP_SetChunk(&slot.h,sfwp::snapshotTag,&data)==SF_OK);
        sfproxy::recalled(access);
        slot.syncDelayTracking();
    }
    void set(unsigned i,double x){CHECK(WP_SetPluginInfo_double(this,SF_PROXY_REAL,x,i)==SF_OK);}
    static int callback(int op,int64_t ref,void *request,void *other,void *result){
        auto &h=*reinterpret_cast<Host*>(ref);
        if(op==36)return SF_OK; // WP17 presetModified notification (request is bank index)
        auto *p=static_cast<Wp17Buffer*>(request);
        auto **out=static_cast<Wp17Buffer**>(result);
        CHECK(p && p->reference==ref);
        if(p->memType==WP17_MEM_STATES && h.slot.h.object){
            // Re-entry while allocating or retiring a relocated chain must
            // neither start a DMA nor consume the outer call's pending DMA.
            const bool pending=h.n.pending;
            Wp17Buffer *nested=p;
            CHECK(WP_ReadMetersSend(&h,&nested)==SF_STATE && !nested);
            CHECK(WP_ReadMetersReceive(&h)==SF_STATE && h.n.pending==pending);
        }
        if(op==WP17_ALLOCATE){
            if(p->memType==WP17_MEM_COEFS){
                h.packet=*p;h.packet.data=&h.staging;*out=&h.packet;
            }else{
                CHECK(h.liveMeters<2 && p->memType==WP17_MEM_STATES);
                auto &seg=h.segments[h.liveMeters++];
                seg=*p;
                seg.data=p->words==50?static_cast<void*>(&h.meter):static_cast<void*>(&h.compute);
                *out=&seg;
            }
            return SF_OK;
        }
        if(op==WP17_CHAIN){
            CHECK(p==h.segments && other==h.segments+1);
            if(h.rejectChain)return SF_STATE;
            p->next=other;*out=p;return SF_OK;
        }
        if(p!=&h.packet){
            CHECK(op==WP17_RELEASE && h.liveMeters>0);
            --h.liveMeters;return SF_OK;
        }
        if(op==WP17_SUBMIT){
            ++h.submits;
            if(h.failSubmit)return SF_INTERNAL;
            h.delivered=h.staging;
        }else{
            CHECK(op==WP17_RELEASE);
            ++h.releases;
        }
        if(op==h.inject){
            h.inject=-1;
            CHECK(h.slot.dispatching && h.slot.depth==1);
            if(h.edit)h.set(3,2.);
            else h.recall(h.nested);
        }
        return SF_OK;
    }
    void liveLock();
    void reentry(){
        for(int op:{WP17_SUBMIT,WP17_RELEASE})for(bool parameter:{false,true}){
            const auto previous=n.desiredCoefRev;
            const int attempts=submits;
            auto outer=save();
            outer.values[0][3]=1.;outer.values[0][0]=1000.;
            nested=outer;
            nested.values[0][3]=2.;nested.values[0][0]=4000.;
            inject=op;edit=parameter;
            recall(outer);
            CHECK(inject==-1 && n.coefsDirty && n.desiredCoefRev>n.deliveredCoefRev);
            CHECK(n.deliveredCoefRev>previous && delivered.values[3]==1);
            CHECK(slot.reportedDelay()==(edit?0:1024));
            Control idle(this);
            sfproxy::flushDirtyCoefs(idle);
            CHECK(delivered.values[3]==2 && projectDelay(delivered)==slot.reportedDelay());
            CHECK(!n.coefsDirty && n.desiredCoefRev==n.deliveredCoefRev);
            CHECK(submits==attempts+2 && releases==submits);
        }
        failSubmit=true;
        auto image=save();image.values[0][3]=3.;
        recall(image);
        CHECK(n.coefsDirty && delivered.values[3]==2);
        failSubmit=false;
        Control idle(this);
        sfproxy::flushDirtyCoefs(idle);
        CHECK(!n.coefsDirty && delivered.values[3]==3 && releases==submits);
    }
    void telemetry(){
        int32_t offsets[2],words[2];
        n.telemetrySegmentCount=sfwpTelemetrySegments(nullptr,nullptr,offsets,words,2);
        CHECK(n.telemetrySegmentCount==2);
        for(int i=0;i<2;++i)n.telemetrySegments[i]={WP17_MEM_STATES,0,offsets[i],words[i]};
        auto relocate=[&](int x){CHECK(WP_SetPluginInfo_int32_t(this,code("sofs"),x,0)==SF_OK);};
        relocate(100);
        Wp17Buffer *head=nullptr;
        rejectChain=true;
        CHECK(WP_ReadMetersSend(this,&head)==SFWP_UNSUPPORTED && !head && !liveMeters);
        rejectChain=false;
        auto send=[&](uint32_t seq){
            CHECK(WP_ReadMetersSend(this,&head)==SF_OK && liveMeters==2);
            CHECK(head==segments && head->next==segments+1 && !segments[1].next);
            CHECK(head->offset==n.historyOffset+24 && head->words==50);
            CHECK(segments[1].offset==n.historyOffset+74 && segments[1].words==16);
            const float peak[]={0.25f,0.5f};
            wsg_telemetry_write(&meter,seq,1,0xabcd0001u,2,peak,nullptr,0,0,0,nullptr);
            compute={};compute.magic=WSG_COMPUTE_MAGIC;compute.version=1;
            compute.seq=compute.seq_commit=meter.seq;compute.epoch=meter.epoch;
            compute.topology=3;compute.active_backend=2;
        };
        send(WSG_TELEMETRY_SEQ_RING);
        CHECK(WP_ReadMetersReceive(this)==SF_OK && n.remoteTelemetry.lastSeq==0xfffffffeu);
        CHECK(n.segmentActive[0] && n.segmentActive[1] && n.meters.peak[1]==.5f);
        const auto a=n.rawTelemetry[0],b=n.rawTelemetry[1];
        CHECK(a.size()==sizeof(meter) && !std::memcmp(a.data(),&meter,sizeof(meter)));
        CHECK(b.size()==sizeof(compute) && !std::memcmp(b.data(),&compute,sizeof(compute)));
        for(int i=0;i<16;++i){
            send(1);
            meter.clip_mask=3;
            switch(i){
                case 0:compute.magic=0;break;
                case 1:compute.version=2;break;
                case 2:compute.seq|=1;break;
                case 3:compute.seq_commit=0;break;
                case 4:compute.epoch=2;break;
                case 5:compute.seq=compute.seq_commit=4;break;
                case 6:compute.backend_load_permille=1001;break;
                case 7:compute.live_locked=2;break;
                case 8:compute.pool_used_lanes=1;break;
                case 9:compute.fault_policy=3;break;
                case 10:compute.subcode=6;break;
                case 11:compute.active_backend=6;break;
                case 12:compute.topology=0;break;
                case 13:meter.seq_commit=0;break;
                case 14:meter.magic=0;break;
                case 15:meter.epoch=3;compute.epoch=2;break;
            }
            CHECK(WP_ReadMetersReceive(this)==SF_OK && n.segmentsDesynced);
            CHECK(n.remoteTelemetry.acceptedFrames==1 && n.segmentLastSeq[1]==0xfffffffeu);
            CHECK(!n.meters.clip[0] && n.rawTelemetry[0]==a && n.rawTelemetry[1]==b);
        }
        send(1);
        CHECK(WP_ReadMetersReceive(this)==SF_OK && !n.segmentsDesynced && n.remoteTelemetry.lastSeq==2);
        send(2);relocate(200);
        CHECK(WP_ReadMetersReceive(this)==SF_STATE && !liveMeters && !n.remoteTelemetry.active);
        send(3);relocate(100);relocate(200);
        CHECK(WP_ReadMetersSend(this,&head)==SF_STATE && liveMeters==2);
        CHECK(WP_ReadMetersReceive(this)==SF_STATE && !liveMeters);
        send(4);
        Wp17Location loc{};
        for(int x:{100,200}){
            loc.stateOffset=x;
            CHECK(WP_LocateDSP(this,&loc,nullptr,nullptr)==SF_OK);
        }
        CHECK(WP_ReadMetersReceive(this)==SF_STATE && !liveMeters);
        send(5);
        CHECK(WP_ReadMetersReceive(this)==SF_OK && n.segmentLastSeq[1]==10);
    }
};
} // namespace
