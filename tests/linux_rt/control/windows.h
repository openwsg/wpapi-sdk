#pragma once
// Minimal Win32 declarations for the Linux control fixture. No DLL loading:
// the test supplies the V17 host binding and invokes the real proxy code.
#include <mutex>
using DWORD=unsigned;
using HMODULE=void*;
using FARPROC=void(*)();
using CRITICAL_SECTION=std::recursive_mutex;
inline void InitializeCriticalSection(CRITICAL_SECTION*){}
inline void DeleteCriticalSection(CRITICAL_SECTION*){}
inline void EnterCriticalSection(CRITICAL_SECTION* m){m->lock();}
inline void LeaveCriticalSection(CRITICAL_SECTION* m){m->unlock();}
inline bool TryEnterCriticalSection(CRITICAL_SECTION* m){return m->try_lock();}
constexpr DWORD TLS_OUT_OF_INDEXES=~0u;
inline DWORD TlsAlloc(){return TLS_OUT_OF_INDEXES;}
inline void TlsFree(DWORD){}
void *TlsGetValue(DWORD);
void TlsSetValue(DWORD,void*);
constexpr unsigned GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS=4,GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT=2;
constexpr unsigned CP_UTF8=65001,WC_ERR_INVALID_CHARS=128;
FARPROC GetProcAddress(HMODULE,const char*);
HMODULE GetModuleHandleW(const wchar_t*);
int GetModuleHandleExW(DWORD,const wchar_t*,HMODULE*);
DWORD GetModuleFileNameW(HMODULE,wchar_t*,DWORD);
int WideCharToMultiByte(unsigned,DWORD,const wchar_t*,int,char*,int,const char*,int*);
