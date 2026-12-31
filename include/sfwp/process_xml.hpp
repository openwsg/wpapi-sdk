#pragma once
// V17 x64 adapter only, included after the private runtime binding. This is
// deliberately not a method of SF_Query's portable 64-byte SfCall contract.
#ifdef SFWP_PROXY
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <string_view>
namespace sfwp::manager_xml {
// Confirmed on the original ReturnMemobj wrappers in 17.1.42, 17.2.149
// and 17.3.50. The proxy constructs its own WCStMemObj and swaps the caller's
// memory into it before dispatch. Only the native caller may own this layout.
struct ReturnMemobj {
    SfCall call;
    alignas(8) unsigned char memory[24];
    unsigned char methodAndCreator[120];
    char request[1024];
};
static_assert(offsetof(ReturnMemobj,memory)==0x40 && offsetof(ReturnMemobj,request)==0xd0);
inline int write(unsigned char *wrapper,const SfCall &call,const sfbridge::Native &native,const SfLabBinding &binding) noexcept {
    if constexpr (!SF_RETURN_MEMOBJ) return SFWP_UNSUPPORTED;
    // Require the observed embedded request (not a standalone JSON string,
    // a scalar reply, an extra pointer, or a caller-supplied result buffer).
    if(!host::validBytes(wrapper,sizeof(ReturnMemobj)))return SFWP_UNSUPPORTED;
    auto base=reinterpret_cast<std::uintptr_t>(wrapper);
    // LV1 17.3.50 passes a scratch string, without a JSON id. It is not the
    // output object and its position on the caller's stack is not fixed.
    const bool proxy=!call.reply && !call.replyCapacity;
    const auto reply=reinterpret_cast<std::uintptr_t>(call.reply);
    const bool mixer=call.reply && call.replyCapacity==255 &&
        ((reply<base && base-reply>=256) || (reply>=base && reply-base>=sizeof(ReturnMemobj)));
    if(call.version!=1 || !call.instance || !(proxy || mixer) ||
       call.binary || call.binaryBytes || call.extra ||
       reinterpret_cast<std::uintptr_t>(call.request)!=base+offsetof(ReturnMemobj,request))
        return SFWP_UNSUPPORTED;
    if(!native.lib || !binding.getBytes || !binding.getLength || !binding.assignBytes)return SF_STATE;
    try {
        using sfbridge::resolve;
        auto lib=native.lib;
        sfbridge::Object doc,mem;
        doc.make(lib,"??0xml_document@WV_pugi_1_15@@QEAA@XZ","??1xml_document@WV_pugi_1_15@@QEAA@XZ");
        mem.make(lib,"??0WCStMemObj@Utils@" SF_TAG "@@QEAA@XZ","??1WCStMemObj@Utils@" SF_TAG "@@QEAA@XZ");
        // MS x64 class returns: the output node follows 'this', then the
        // input xml_node is passed by value (one pointer).
        auto append=resolve<void*(*)(void*,void**,const char*)>(lib,
            "?append_child@xml_node@WV_pugi_1_15@@QEAA?AV12@PEBD@Z");
        auto serialize=resolve<void*(*)(const void*,void**,void*)>(lib,
            "?WriteToXML@CProcessCodeManager@" SF_TAG "@@UEBA?AVxml_node@WV_pugi_1_15@@V34@@Z");
        auto save=resolve<void(*)(const void*,void*,const char*)>(lib,
            "?write_xml_to_mem_obj@PugiXML@" SF_TAG "@@YAXAEBVxml_document@WV_pugi_1_15@@AEAVWCStMemObj@Utils@2@PEBD@Z");
        void *node=nullptr,*returned=nullptr;
        if(append(doc.data,&node,"ProcessCodeManager")!=&node || !node ||
           serialize(native.manager.data,&returned,node)!=&returned || returned!=node)return SF_FORMAT;
        save(doc.data,mem.data," ");
        const auto n=binding.getLength(mem.data);
        constexpr std::string_view root="<ProcessCodeManager>";
        if(n<root.size() || n>1024*1024)return SF_FORMAT;
        const auto p=static_cast<const char*>(binding.getBytes(mem.data));
        if(!host::validBytes(p,n) || std::memcmp(p,root.data(),root.size()))return SF_FORMAT;
        // Deep copy through the runtime. Never move, retain, destruct, or
        // directly write the caller's object or expose the temporary data.
        return binding.assignBytes(wrapper+offsetof(ReturnMemobj,memory),p,n);
    }catch(...){return SF_INTERNAL;}
}
} // namespace sfwp::manager_xml
#endif
