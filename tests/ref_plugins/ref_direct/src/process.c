#include "native/wsg_process.h"
#include "native/wsg_buffer_checks.h"
#include "native/wsg_rt_guard.h"
#include "layout.h"
#include <string.h>

/* Pure Linux SoundGrid Server DSP entry shared by mono and stereo routes. */
void ProcessLevel(const WsgAudioBuffer* in,int64_t ni,int64_t frames,WsgAudioBuffer* out,
                  int64_t no,WsgLinuxEnvironment* env,const char* coefficients,char* state,
                  WsgExternal* external,const WsgLinuxTime* timing){
    (void)env;(void)timing;(void)external;
    const unsigned csr=wsg_fp_guard_enter();
    if(!in || !out || !coefficients || !state || ni!=no || (ni!=1 && ni!=2) ||
       frames<=0 || frames>65536)goto silence;
    if(!wsg_check_audio(in,(unsigned)ni,out,(unsigned)no,(unsigned)frames,(unsigned)ni))goto silence;
    ProjectCoefficients k;
    ProjectHistory h;
    memcpy(&k,coefficients,sizeof k);
    memcpy(&h,state,sizeof h);
    if(!(k.amplitude>=0 && k.amplitude<=4) || k.mode>2 || k.rate<44100 || k.rate>96000)goto silence;
    if(!h.initialized){
        h.current=h.target=k.amplitude;h.increment=0;h.left=0;h.initialized=1;
    }else if(h.target!=k.amplitude){
        h.target=k.amplitude;h.left=k.rate/200;h.increment=(h.target-h.current)/h.left;
    }
    for(int64_t i=0;i<frames;i++){
        if(h.left){h.current+=h.increment;if(!--h.left)h.current=h.target;}
        for(int c=0;c<ni;c++){
            const float x=wsg_load_sample(in+c,(unsigned)i);
            wsg_store_sample(out+c,(unsigned)i,k.mode==2?0:k.mode==1?x:x*h.current);
        }
    }
    memcpy(state,&h,sizeof h);
    wsg_fp_guard_leave(csr);
    return;
silence:
    wsg_zero_outputs(out,no,frames);
    wsg_fp_guard_leave(csr);
}
