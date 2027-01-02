#pragma once
// Self-contained Linux admission shim for Win32 locks, TLS, and strict XmlLite reader.
#include <cctype>
#include <chrono>
#include <cstdint>
#include <cstring>
#include <functional>
#include <mutex>
#include <new>
#include <shared_mutex>
#include <string>
#include <thread>
#include <utility>
#include <vector>

using DWORD = unsigned;
using UINT = unsigned;
using BYTE = unsigned char;
using BOOL = int;
using LPVOID = void *;
using HMODULE = void *;
using HINSTANCE = void *;
using FARPROC = void (*)();
using HRESULT = int32_t;
using ULONGLONG = unsigned long long;

#ifndef WINAPI
#define WINAPI
#endif
#ifndef TRUE
#define TRUE 1
#define FALSE 0
#endif
#ifndef DLL_PROCESS_DETACH
#define DLL_PROCESS_DETACH 0
#define DLL_PROCESS_ATTACH 1
#define DLL_THREAD_ATTACH 2
#define DLL_THREAD_DETACH 3
#endif

constexpr HRESULT S_OK = 0;
constexpr HRESULT S_FALSE = 1;
constexpr HRESULT E_FAIL = -1;
inline constexpr bool FAILED(HRESULT hr) noexcept { return hr < 0; }

using CRITICAL_SECTION = std::recursive_mutex;
inline void InitializeCriticalSection(CRITICAL_SECTION *) noexcept {}
inline void DeleteCriticalSection(CRITICAL_SECTION *) noexcept {}
inline void EnterCriticalSection(CRITICAL_SECTION *m) noexcept { m->lock(); }
inline void LeaveCriticalSection(CRITICAL_SECTION *m) noexcept { m->unlock(); }
inline BOOL TryEnterCriticalSection(CRITICAL_SECTION *m) noexcept { return m->try_lock() ? 1 : 0; }

struct SRWLOCK { void *Ptr = nullptr; };
#define SRWLOCK_INIT {nullptr}
inline std::shared_mutex &wsgSrwMutex(SRWLOCK *l) noexcept {
    static std::mutex tableGuard;
    std::lock_guard<std::mutex> g(tableGuard);
    if (!l->Ptr) l->Ptr = new std::shared_mutex();
    return *static_cast<std::shared_mutex *>(l->Ptr);
}
inline void InitializeSRWLock(SRWLOCK *l) noexcept { l->Ptr = nullptr; }
inline void AcquireSRWLockExclusive(SRWLOCK *l) noexcept { wsgSrwMutex(l).lock(); }
inline void ReleaseSRWLockExclusive(SRWLOCK *l) noexcept { wsgSrwMutex(l).unlock(); }
inline BOOL TryAcquireSRWLockExclusive(SRWLOCK *l) noexcept { return wsgSrwMutex(l).try_lock() ? 1 : 0; }
inline void AcquireSRWLockShared(SRWLOCK *l) noexcept { wsgSrwMutex(l).lock_shared(); }
inline void ReleaseSRWLockShared(SRWLOCK *l) noexcept { wsgSrwMutex(l).unlock_shared(); }

inline DWORD GetCurrentThreadId() noexcept {
    static thread_local DWORD tid = [] {
        static std::atomic<DWORD> seq{100u};
        return seq.fetch_add(1u, std::memory_order_relaxed);
    }();
    return tid;
}
inline ULONGLONG GetTickCount64() noexcept {
    const auto now = std::chrono::steady_clock::now().time_since_epoch();
    return static_cast<ULONGLONG>(std::chrono::duration_cast<std::chrono::milliseconds>(now).count());
}

constexpr DWORD TLS_OUT_OF_INDEXES = ~0u;
inline DWORD TlsAlloc() noexcept { return TLS_OUT_OF_INDEXES; }
inline BOOL TlsFree(DWORD) noexcept { return 1; }
inline void *TlsGetValue(DWORD) noexcept { return nullptr; }
inline BOOL TlsSetValue(DWORD, void *) noexcept { return 0; }

constexpr unsigned GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS = 4;
constexpr unsigned GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT = 2;
constexpr unsigned CP_UTF8 = 65001;
constexpr unsigned WC_ERR_INVALID_CHARS = 128;
inline FARPROC GetProcAddress(HMODULE, const char *) noexcept { return nullptr; }
inline HMODULE GetModuleHandleW(const wchar_t *) noexcept { return nullptr; }
inline BOOL GetModuleHandleExW(DWORD, const wchar_t *, HMODULE *out) noexcept {
    if (out) *out = nullptr;
    return 0;
}
inline DWORD GetModuleFileNameW(HMODULE, wchar_t *, DWORD) noexcept { return 0; }
inline int WideCharToMultiByte(unsigned, DWORD, const wchar_t *, int, char *, int, const char *, int *) noexcept {
    return 0;
}
inline BOOL DisableThreadLibraryCalls(HMODULE) noexcept { return 1; }

constexpr DWORD MEM_COMMIT = 0x1000u;
constexpr DWORD PAGE_NOACCESS = 0x01u;
constexpr DWORD PAGE_GUARD = 0x100u;
constexpr DWORD PAGE_EXECUTE = 0x10u;
constexpr DWORD PAGE_EXECUTE_READ = 0x20u;
constexpr DWORD PAGE_EXECUTE_READWRITE = 0x40u;
constexpr DWORD PAGE_EXECUTE_WRITECOPY = 0x80u;
struct MEMORY_BASIC_INFORMATION {
    void *BaseAddress = nullptr;
    void *AllocationBase = nullptr;
    DWORD AllocationProtect = PAGE_EXECUTE_READ;
    size_t RegionSize = 4096;
    DWORD State = MEM_COMMIT;
    DWORD Protect = PAGE_EXECUTE_READ;
    DWORD Type = 0x1000000u;
};
inline size_t VirtualQuery(const void *addr, MEMORY_BASIC_INFORMATION *mbi, size_t len) noexcept {
    if (!addr || !mbi || len < sizeof(MEMORY_BASIC_INFORMATION)) return 0;
    *mbi = MEMORY_BASIC_INFORMATION{const_cast<void *>(addr), const_cast<void *>(addr),
                                    PAGE_EXECUTE_READ, 4096, MEM_COMMIT, PAGE_EXECUTE_READ, 0x1000000u};
    return sizeof(MEMORY_BASIC_INFORMATION);
}

struct IUnknown {
    virtual ~IUnknown() = default;
    virtual unsigned Release() noexcept = 0;
};

struct IStream : IUnknown {
    std::string data;
    unsigned Release() noexcept override { delete this; return 0; }
};

inline IStream *SHCreateMemStream(const BYTE *p, UINT n) noexcept {
    auto *s = new (std::nothrow) IStream();
    if (!s) return nullptr;
    if (p && n) s->data.assign(reinterpret_cast<const char *>(p), n);
    return s;
}

enum XmlNodeType {
    XmlNodeType_None = 0,
    XmlNodeType_Element = 1,
    XmlNodeType_Text = 3,
    XmlNodeType_CDATA = 4,
    XmlNodeType_Whitespace = 13,
    XmlNodeType_EndElement = 15,
};
enum XmlReaderProperty {
    XmlReaderProperty_DtdProcessing = 1,
    XmlReaderProperty_MaxElementDepth = 4,
};
enum DtdProcessing {
    DtdProcessing_Prohibit = 0,
};
#ifndef __uuidof
#define __uuidof(T) (0)
#endif

struct IXmlReader : IUnknown {
    virtual HRESULT SetProperty(UINT prop, intptr_t value) noexcept = 0;
    virtual HRESULT SetInput(IUnknown *input) noexcept = 0;
    virtual HRESULT Read(XmlNodeType *type) noexcept = 0;
    virtual HRESULT GetDepth(UINT *depth) noexcept = 0;
    virtual HRESULT GetLocalName(const wchar_t **name, UINT *len) noexcept = 0;
    virtual HRESULT GetValue(const wchar_t **val, UINT *len) noexcept = 0;
    virtual HRESULT MoveToAttributeByName(const wchar_t *name, const wchar_t *ns) noexcept = 0;
    virtual HRESULT MoveToElement() noexcept = 0;
    virtual BOOL IsEmptyElement() noexcept = 0;
};

struct WsgMiniXmlReader final : IXmlReader {
    struct Token {
        XmlNodeType type = XmlNodeType_None;
        UINT depth = 0;
        bool empty = false;
        std::wstring name, value;
        std::vector<std::pair<std::wstring, std::wstring>> attrs;
    };
    UINT maxDepth = 32;
    bool prohibitDtd = true, bad = false;
    std::vector<Token> tokens;
    size_t cursor = 0;
    int attrIdx = -1;

    unsigned Release() noexcept override { delete this; return 0; }
    HRESULT SetProperty(UINT prop, intptr_t val) noexcept override {
        if (prop == XmlReaderProperty_DtdProcessing) prohibitDtd = (val == DtdProcessing_Prohibit);
        else if (prop == XmlReaderProperty_MaxElementDepth) maxDepth = val > 0 ? UINT(val) : 1u;
        return S_OK;
    }
    static std::wstring widen(std::string_view s) { return std::wstring(s.begin(), s.end()); }
    static bool decodeEntities(std::string_view raw, std::wstring &out) {
        out.clear();
        for (size_t i = 0; i < raw.size(); ++i) {
            if (raw[i] == '<') return false;
            if (raw[i] != '&') { out.push_back(wchar_t(static_cast<unsigned char>(raw[i]))); continue; }
            const auto semi = raw.find(';', i + 1);
            if (semi == std::string_view::npos) return false;
            const auto ent = raw.substr(i + 1, semi - i - 1);
            if (ent == "lt") out.push_back(L'<');
            else if (ent == "gt") out.push_back(L'>');
            else if (ent == "amp") out.push_back(L'&');
            else if (ent == "quot") out.push_back(L'"');
            else if (ent == "apos") out.push_back(L'\'');
            else return false;
            i = semi;
        }
        return true;
    }
    static bool isNameChar(char c) noexcept {
        const auto u = static_cast<unsigned char>(c);
        return std::isalnum(u) || c == '_' || c == '-' || c == '.' || c == ':';
    }
    HRESULT SetInput(IUnknown *in) noexcept override {
        tokens.clear(); cursor = 0; attrIdx = -1; bad = false;
        auto *s = static_cast<IStream *>(in);
        if (!s || s->data.empty()) { bad = true; return E_FAIL; }
        std::string_view src(s->data);
        std::vector<std::wstring> stack;
        bool sawRoot = false;
        size_t p = 0;
        while (p < src.size()) {
            if (src[p] == '<') {
                if (p + 1 >= src.size()) { bad = true; return E_FAIL; }
                if (src.substr(p, 4) == "<!--") {
                    const auto end = src.find("-->", p + 4);
                    if (end == std::string_view::npos) { bad = true; return E_FAIL; }
                    p = end + 3; continue;
                }
                if (src.substr(p, 2) == "<?") {
                    const auto end = src.find("?>", p + 2);
                    if (end == std::string_view::npos) { bad = true; return E_FAIL; }
                    p = end + 2; continue;
                }
                if (src.substr(p, 9) == "<!DOCTYPE" || src[p + 1] == '!') {
                    bad = true; return E_FAIL;
                }
                if (src[p + 1] == '/') {
                    p += 2;
                    const size_t ns = p;
                    while (p < src.size() && isNameChar(src[p])) ++p;
                    const auto name = widen(src.substr(ns, p - ns));
                    while (p < src.size() && std::isspace(static_cast<unsigned char>(src[p]))) ++p;
                    if (name.empty() || p >= src.size() || src[p] != '>' || stack.empty() || stack.back() != name) {
                        bad = true; return E_FAIL;
                    }
                    ++p;
                    tokens.push_back(Token{XmlNodeType_EndElement, UINT(stack.size()), false, name, {}, {}});
                    stack.pop_back();
                    continue;
                }
                if (sawRoot && stack.empty()) { bad = true; return E_FAIL; }
                ++p;
                const size_t ns = p;
                while (p < src.size() && isNameChar(src[p])) ++p;
                if (p == ns) { bad = true; return E_FAIL; }
                const UINT depth = UINT(stack.size());
                if (depth >= maxDepth) { bad = true; return E_FAIL; }
                Token tok{XmlNodeType_Element, depth, false, widen(src.substr(ns, p - ns)), {}, {}};
                while (p < src.size()) {
                    while (p < src.size() && std::isspace(static_cast<unsigned char>(src[p]))) ++p;
                    if (p < src.size() && src[p] == '/') {
                        if (p + 1 >= src.size() || src[p + 1] != '>') { bad = true; return E_FAIL; }
                        tok.empty = true; p += 2; break;
                    }
                    if (p < src.size() && src[p] == '>') { ++p; break; }
                    const size_t as = p;
                    while (p < src.size() && isNameChar(src[p])) ++p;
                    const auto akey = widen(src.substr(as, p - as));
                    while (p < src.size() && std::isspace(static_cast<unsigned char>(src[p]))) ++p;
                    if (akey.empty() || p >= src.size() || src[p] != '=') { bad = true; return E_FAIL; }
                    ++p;
                    while (p < src.size() && std::isspace(static_cast<unsigned char>(src[p]))) ++p;
                    if (p >= src.size() || (src[p] != '"' && src[p] != '\'')) { bad = true; return E_FAIL; }
                    const char quote = src[p++];
                    const size_t vs = p;
                    while (p < src.size() && src[p] != quote) ++p;
                    if (p >= src.size()) { bad = true; return E_FAIL; }
                    std::wstring aval;
                    if (!decodeEntities(src.substr(vs, p - vs), aval)) { bad = true; return E_FAIL; }
                    for (const auto &kv : tok.attrs) if (kv.first == akey) { bad = true; return E_FAIL; }
                    tok.attrs.emplace_back(akey, std::move(aval));
                    ++p;
                }
                sawRoot = true;
                const bool isEmpty = tok.empty;
                const auto ename = tok.name;
                tokens.push_back(std::move(tok));
                if (!isEmpty) stack.push_back(ename);
            } else {
                const size_t ts = p;
                while (p < src.size() && src[p] != '<') ++p;
                const auto seg = src.substr(ts, p - ts);
                bool allWs = true;
                for (char c : seg) if (!std::isspace(static_cast<unsigned char>(c))) { allWs = false; break; }
                if (stack.empty()) {
                    if (!allWs) { bad = true; return E_FAIL; }
                    continue;
                }
                std::wstring text;
                if (!decodeEntities(seg, text)) { bad = true; return E_FAIL; }
                tokens.push_back(Token{allWs ? XmlNodeType_Whitespace : XmlNodeType_Text,
                                       UINT(stack.size()), false, {}, std::move(text), {}});
            }
        }
        if (!sawRoot || !stack.empty()) { bad = true; return E_FAIL; }
        return S_OK;
    }
    HRESULT Read(XmlNodeType *type) noexcept override {
        attrIdx = -1;
        if (bad) return E_FAIL;
        if (cursor >= tokens.size()) { if (type) *type = XmlNodeType_None; return S_FALSE; }
        if (type) *type = tokens[cursor].type;
        ++cursor;
        return S_OK;
    }
    const Token *cur() const noexcept { return (cursor && cursor <= tokens.size()) ? &tokens[cursor - 1] : nullptr; }
    HRESULT GetDepth(UINT *depth) noexcept override {
        const auto *t = cur();
        if (!t || !depth) return E_FAIL;
        *depth = t->depth + (attrIdx >= 0 ? 1u : 0u);
        return S_OK;
    }
    HRESULT GetLocalName(const wchar_t **name, UINT *len) noexcept override {
        const auto *t = cur();
        if (!t || !name || !len) return E_FAIL;
        const auto &s = attrIdx >= 0 ? t->attrs[size_t(attrIdx)].first : t->name;
        *name = s.c_str(); *len = UINT(s.size());
        return S_OK;
    }
    HRESULT GetValue(const wchar_t **val, UINT *len) noexcept override {
        const auto *t = cur();
        if (!t || !val || !len) return E_FAIL;
        const auto &s = attrIdx >= 0 ? t->attrs[size_t(attrIdx)].second : t->value;
        *val = s.c_str(); *len = UINT(s.size());
        return S_OK;
    }
    HRESULT MoveToAttributeByName(const wchar_t *name, const wchar_t *) noexcept override {
        const auto *t = cur();
        if (!t || t->type != XmlNodeType_Element || !name) return S_FALSE;
        for (size_t i = 0; i < t->attrs.size(); ++i) {
            if (t->attrs[i].first == name) { attrIdx = int(i); return S_OK; }
        }
        return S_FALSE;
    }
    HRESULT MoveToElement() noexcept override { attrIdx = -1; return cur() ? S_OK : E_FAIL; }
    BOOL IsEmptyElement() noexcept override {
        const auto *t = cur();
        return (t && t->type == XmlNodeType_Element && t->empty) ? 1 : 0;
    }
};

inline HRESULT CreateXmlReader(int, void **out, void *) noexcept {
    if (!out) return E_FAIL;
    *out = static_cast<IXmlReader *>(new (std::nothrow) WsgMiniXmlReader());
    return *out ? S_OK : E_FAIL;
}
