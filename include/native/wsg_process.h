#ifndef OPENWSG_NATIVE_PROCESS_H
#define OPENWSG_NATIVE_PROCESS_H
#include "wsg_audio_buffer.h"
#if !defined(__x86_64__) && !defined(_M_X64)
#error Only x86-64 processor profiles are defined
#endif
#ifdef __cplusplus
extern "C" {
#endif
/* Only the identity of these borrowed pointers is available. Do not retain,
   dereference or invoke opaque slots. They are not function tables. */
typedef struct WsgExternal WsgExternal;
typedef struct WsgNativeShellInfo WsgNativeShellInfo;
typedef struct WsgLinuxEnvironment WsgLinuxEnvironment;
typedef struct WsgLinuxTime WsgLinuxTime;

/* Windows WCNativeProcessFunc as exercised through the V17 Windows proxy. */
typedef void WsgWinProcess(WsgAudioBuffer *input,int32_t total_inputs,int32_t frames,
    WsgAudioBuffer *output,int32_t outputs,int32_t *completed,
    char *coefficients,char *states,WsgExternal *external,WsgNativeShellInfo *shell);

/* Signature exposed by the Windows WCNativeProcessFunc accessors. The
   activation order, buffers and ownership are a separate host contract.
   No corresponding Linux declaration is implied by this typedef. */
typedef void WsgWinAuxiliary(char *first,char *second,WsgExternal *external);

/* Experimental Linux child auxiliary lifecycle profile (opt-in via
   PROJECT_LINUX_LIFECYCLE in layout.h). Matches the 3-argument
   (coefficients, states, external) SysV ABI observed in factory V17 Linux
   XLMC/XLAV modules; exact host call order, threading and ownership remain
   unconfirmed on physical SoundGrid servers. */
typedef void WsgLinuxAuxiliary(char *first,char *second,WsgExternal *external);

/* Experimental child processor profile. Exercised in WSL, not a confirmed
   SoundGrid server ABI. Slot 6 is NOT a completion count in this profile. */
typedef void WsgLinuxChildProcess(const WsgAudioBuffer *input,int64_t total_inputs,int64_t frames,
    WsgAudioBuffer *output,int64_t outputs,WsgLinuxEnvironment *environment,
    const char *coefficients,char *states,WsgExternal *external,const WsgLinuxTime *timing);

#if (defined(WSG_WINDOWS_V17) + defined(WSG_LINUX_XLMC_EXPERIMENTAL) + defined(WSG_LINUX_XLAV_EXPERIMENTAL)) != 1
#error Select exactly one supported WSG processor profile
#endif
#if defined(_WIN64) && defined(WSG_WINDOWS_V17)
typedef WsgWinProcess WsgProcess;
typedef WsgWinAuxiliary WsgAuxiliary;
#define WSG_PUBLIC __declspec(dllexport)
#elif defined(__linux__) && (defined(WSG_LINUX_XLMC_EXPERIMENTAL) || defined(WSG_LINUX_XLAV_EXPERIMENTAL))
typedef WsgLinuxChildProcess WsgProcess;
typedef WsgLinuxAuxiliary WsgAuxiliary;
#define WSG_PUBLIC __attribute__((visibility("default")))
#else
#error Select one supported processor profile matching the target
#endif
#ifdef __cplusplus
}
#endif
#endif
