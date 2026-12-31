// Private to a Windows DLL linked with its own static copy of libstdc++.
// libsupc++/eh_alloc.cc in GCC 15.2 allocates the emergency pool on load.
// Do not disable it, or touch any shared runtime. Release at final module
// teardown only, after normal C++ object destructors, never per instance.
#if !defined(__MINGW64__) || !defined(SFWP_STATIC_LIBSTDCXX)
#error "static_runtime.cpp is for the SDK's static MinGW-w64 DLL link only"
#endif
namespace __gnu_cxx { void __freeres() noexcept; }
namespace {
struct ModuleLifetime {
    ~ModuleLifetime()noexcept{__gnu_cxx::__freeres();}
};
ModuleLifetime lifetime __attribute__((init_priority(101)));
}
