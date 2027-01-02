#pragma once
// V17 x64 adapter only, included after the private runtime binding. This is
// deliberately not a method of SF_Query's portable 64-byte SfCall contract.
#ifdef SFWP_PROXY
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <string>
#include <string_view>

namespace sfwp::manager_xml {
// Confirmed on the original ReturnMemobj wrappers across 17.1.42 .. 17.4.67.
// The proxy constructs its own WCStMemObj and swaps the caller's memory into it
// before dispatch. Only the native caller may own this layout.
struct ReturnMemobj {
    SfCall call;
    alignas(8) unsigned char memory[24];
    unsigned char methodAndCreator[120];
    char request[1024];
};
static_assert(offsetof(ReturnMemobj,memory)==0x40 && offsetof(ReturnMemobj,request)==0xd0);

inline bool validWrapperEnvelope(const unsigned char *wrapper,const SfCall &call) noexcept {
    if(!host::validBytes(wrapper,sizeof(ReturnMemobj)))return false;
    const auto base=reinterpret_cast<std::uintptr_t>(wrapper);
    const bool proxy=!call.reply && !call.replyCapacity;
    const auto reply=reinterpret_cast<std::uintptr_t>(call.reply);
    const bool replySeparated=call.reply && (call.replyCapacity==255 || call.replyCapacity==1023) &&
        ((reply<base && base-reply>=std::size_t(call.replyCapacity)+1u) ||
         (reply>=base && reply-base>=sizeof(ReturnMemobj)));
    return call.version==1 && call.instance && (proxy || replySeparated) &&
           !call.binary && !call.binaryBytes && !call.extra &&
           reinterpret_cast<std::uintptr_t>(call.request)==base+offsetof(ReturnMemobj,request);
}

inline std::filesystem::path bundleResourcePath(std::string_view relativeUtf8) {
    const std::string folder=sfbridge::root();
    if(folder.empty())return {};
    std::string full=folder;
    full+="\\Contents\\Resources\\";
    for(char c:relativeUtf8)full.push_back(c=='/'?'\\':c);
#if defined(__cpp_char8_t)
    return std::filesystem::path(reinterpret_cast<const char8_t*>(full.data()),
                                 reinterpret_cast<const char8_t*>(full.data()+full.size()));
#else
    return std::filesystem::u8path(full);
#endif
}

inline bool readBundleResourceBytes(std::string_view relativeUtf8,std::string &out,
                                    std::size_t maxBytes=1024u*1024u) {
    out.clear();
    try {
        const auto path=bundleResourcePath(relativeUtf8);
        if(path.empty() || !std::filesystem::is_regular_file(path))return false;
        std::ifstream in(path,std::ios::binary);
        if(!in)return false;
        in.seekg(0,std::ios::end);
        const auto pos=in.tellg();
        if(pos<=0 || static_cast<std::uint64_t>(pos)>maxBytes)return false;
        out.resize(static_cast<std::size_t>(pos));
        in.seekg(0,std::ios::beg);
        return bool(in.read(out.data(),static_cast<std::streamsize>(out.size())));
    }catch(...){
        out.clear();
        return false;
    }
}

// Inspect bundle ProcessXML/1000.xml + 1001.xml directly on disk for <MIDIInput>true</MIDIInput>
// scoped to the active ProcessFunctionName, avoiding any dependency on CProcessCodeManager's
// private C++ member offsets or internal WV_pugi_1_15 exports.
inline bool probeMidiInputFromProcessXml(std::string_view entryName) noexcept {
    if(entryName.empty())return false;
    const std::string needle="<ProcessFunctionName>"+std::string(entryName)+"</ProcessFunctionName>";
    for(std::string_view rel:{"ProcessXML/1001.xml","ProcessXML/1000.xml"}){
        std::string xml;
        if(!readBundleResourceBytes(rel,xml,512u*1024u))continue;
        std::size_t pos=0;
        while((pos=xml.find("<ProcessCodeDescription",pos))!=std::string::npos){
            const auto closePos=xml.find("</ProcessCodeDescription>",pos);
            if(closePos==std::string::npos)break;
            const std::string_view block(xml.data()+pos,closePos-pos);
            if(block.find(needle)!=std::string_view::npos){
                if(block.find("<MIDIInput>true</MIDIInput>")!=std::string_view::npos ||
                   block.find("<MIDIInput>1</MIDIInput>")!=std::string_view::npos){
                    return true;
                }
                if(block.find("<MIDIInput>false</MIDIInput>")!=std::string_view::npos ||
                   block.find("<MIDIInput>0</MIDIInput>")!=std::string_view::npos){
                    return false;
                }
            }
            pos=closePos+25u;
        }
    }
    return false;
}

inline int write(unsigned char *wrapper,const SfCall &call,const sfbridge::Native &native,
                 const SfLabBinding &binding) noexcept {
    if constexpr (!SF_RETURN_MEMOBJ) return SFWP_UNSUPPORTED;
    if(!validWrapperEnvelope(wrapper,call))return SFWP_UNSUPPORTED;
    const auto *route=native.resourceRoute;
    if(!route || !binding.assignBytes)return SF_STATE;
    try {
        const std::string entryName=!native.entry.empty()
            ? native.entry
            : std::string(route->entry?route->entry:"");
        if(entryName.empty())return SF_FORMAT;
        const bool midiInput=probeMidiInputFromProcessXml(entryName);
        std::string xml;
        xml.reserve(768u+native.externalCount*160u);
        xml+="<ProcessCodeManager>\n <resBase>0</resBase>\n <ProcessCodeDescription>\n"
             "  <resType>?" "?" "?" "?</resType>\n  <ProcessFunctionName>";
        xml+=entryName;
        xml+="</ProcessFunctionName>\n  <resID>";
        xml+=std::to_string(route->resource);
        xml+="</resID>\n  <IdleCodeResID>0</IdleCodeResID>\n  <ProcessorFamily>x86</ProcessorFamily>\n  <States>";
        xml+=std::to_string(native.stateWords);
        xml+="</States>\n  <Coefs>";
        xml+=std::to_string(native.coefficientWords);
        xml+="</Coefs>\n  <InternalP>0</InternalP>\n  <IdleInternalP>0</IdleInternalP>\n  <NumInputs>";
        xml+=std::to_string(route->mainInputs+route->side);
        xml+="</NumInputs>\n  <NumSideChainInputs>";
        xml+=std::to_string(route->side);
        xml+="</NumSideChainInputs>\n  <NumOutputs>";
        xml+=std::to_string(route->outputs);
        xml+="</NumOutputs>\n  <MaxSampleRate>";
        xml+=std::to_string(route->maxRate);
        xml+="</MaxSampleRate>\n  <MIDIInput>";
        xml+=midiInput?"true":"false";
        xml+="</MIDIInput>\n  <CanRunOn>\n   <ProcessorSpecific>Generic</ProcessorSpecific>\n  </CanRunOn>\n";
        constexpr std::size_t totalReqs=std::size(sfproject::memoryRequests);
        for(unsigned i=0;i<native.externalCount;++i){
            if(route->externalStart>totalReqs || i>=totalReqs-route->externalStart)return SF_FORMAT;
            const auto &req=sfproject::memoryRequests[route->externalStart+i];
            const std::uint32_t words=(i<native.externalWordSizes.size() && native.externalWordSizes[i]>0u)
                ? native.externalWordSizes[i]
                : req.declared_size;
            const char space[5]={
                char((req.space_fourcc>>24)&0xffu),
                char((req.space_fourcc>>16)&0xffu),
                char((req.space_fourcc>>8)&0xffu),
                char(req.space_fourcc&0xffu),
                '\0'
            };
            xml+="  <ExternalReq>\n   <memSpace>";
            xml+=space;
            xml+="</memSpace>\n   <theSize>";
            xml+=std::to_string(words);
            xml+="</theSize>\n   <accessCount>";
            xml+=std::to_string(req.access_count);
            xml+="</accessCount>\n";
            if(req.cyclic)xml+="   <cyclic />\n";
            xml+="   <memAlign>0</memAlign>\n  </ExternalReq>\n";
        }
        xml+=" </ProcessCodeDescription>\n</ProcessCodeManager>\n";
        if(xml.size()>1024u*1024u)return SF_FORMAT;
        return binding.assignBytes(wrapper+offsetof(ReturnMemobj,memory),xml.data(),xml.size());
    }catch(...){return SF_INTERNAL;}
}
} // namespace sfwp::manager_xml
#endif
