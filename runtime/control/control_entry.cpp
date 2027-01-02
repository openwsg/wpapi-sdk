/* Static C++17 Win64 LV1 Control Shell Translation Unit (zero DSP code compiled on Windows). */
#include "sfwp/api.h"
#ifdef SFWP_DIRECT
#include "processor/layout.h"
#include "native/wsg_latency.h"
#include "processor/route_contract.h"
#if defined(PROJECT_LATENCY) == defined(PROJECT_LATENCY_RULE)
#error "Declare exactly one of PROJECT_LATENCY or PROJECT_LATENCY_RULE in layout.h"
#endif
#ifdef PROJECT_LATENCY
static_assert((PROJECT_LATENCY) >= 0 && (PROJECT_LATENCY) <= INT32_MAX, "invalid fixed latency");
static constexpr unsigned defaultDelay = wsg_round_delay_samples(double(PROJECT_LATENCY));
#else
static constexpr unsigned defaultDelay = UINT32_MAX;
#endif
#endif
#include "plugin_desc.inc"
#define SFWP_XML_PANEL
#include "sfwp/host_controls.hpp"

#if defined(_WIN32) && defined(SFWP_PROXY)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
namespace sfproxy {
void noteProcessTerminating() noexcept;
} // namespace sfproxy
extern "C" BOOL WINAPI DllMain(HINSTANCE hinstDLL, DWORD fdwReason, LPVOID lpvReserved) {
    if (fdwReason == DLL_PROCESS_ATTACH) {
        DisableThreadLibraryCalls(hinstDLL);
    } else if (fdwReason == DLL_PROCESS_DETACH && lpvReserved != nullptr) {
        sfproxy::noteProcessTerminating();
    }
    return TRUE;
}
#endif
