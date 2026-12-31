#pragma once
// Control-thread codec for OpenWSG two-bank V17 scenes. Convert through
// the existing SFW1 snapshot so no active state is touched until validation ends.
#include <shlwapi.h>
#include <xmllite.h>
#include <charconv>
#include <array>
#include <string_view>
namespace sfscene {
constexpr uint32_t id=0x58507374u; // XPst
namespace tags {
inline constexpr std::string_view kResources = "OpenWSGResources";
inline constexpr std::string_view kParameterSchema = "OpenWSGParameterSchema";
inline constexpr std::string_view kBypass = "OpenWSGBypass";
inline constexpr std::string_view kMute = "OpenWSGMute";
inline constexpr std::wstring_view kResourcesW = L"OpenWSGResources";
inline constexpr std::wstring_view kParameterSchemaW = L"OpenWSGParameterSchema";
inline constexpr std::wstring_view kBypassW = L"OpenWSGBypass";
inline constexpr std::wstring_view kMuteW = L"OpenWSGMute";
} // namespace tags
struct Image {
    uint32_t magic,version,count,active,flags;
    char code[4];
    double values[SFWP_PARAMS*2];
    size_t bytes()const{return offsetof(Image,values)+2*count*sizeof(double);}
};
static_assert(offsetof(Image,values)==24);
inline bool snapshot(Slot &slot,Image &image){
    SfBytes b{&image,sizeof(image),0};
    return !slot.api().save(&slot.h,&b) && image.count==slot.api().descriptor->count &&
           image.count && image.count<=SFWP_PARAMS && image.magic==0x31574653 && image.version==1 &&
           image.active<=1 && b.length==image.bytes();
}
inline std::string family(const Slot &slot){
    return slot.native && !slot.native->family.empty() ? slot.native->family : std::string(SF_FAMILY);
}
inline std::string label(const Slot &slot){
#ifdef SF_PLUGIN_NAME
    if(SF_PLUGIN_NAME[0])return std::string(SF_PLUGIN_NAME);
#endif
    const char *n=slot.api().descriptor->name;
    return n?std::string(n):std::string{};
}
inline bool matchesPluginName(const Slot &slot,const std::wstring &text){
    const std::string primary=label(slot);
    return text==std::wstring(primary.begin(),primary.end());
}
inline int output(Slot &slot,uint64_t *size,void *dest)noexcept{
    if(size && !sfwp::host::valid(size))return SF_INVALID;
    try{
        Image img{};
        if(!snapshot(slot,img))return SF_STATE;
        auto name=label(slot);
        if(name.find_first_of("<>&\"'")!=std::string::npos)return SF_FORMAT;
        std::string xml="<PresetChunkXMLTree version=\"3\"><Preset Name=\"\" GenericType=\""+family(slot)+
            "\"><PresetHeader><PluginName>"+name+"</PluginName><PluginSubComp>"+slot.native->kernel+
            "</PluginSubComp><PluginVersion>" SF_PLUGIN_VERSION "</PluginVersion><ActiveSetup>"+
            (img.active?"SETUP_B":"SETUP_A")+"</ActiveSetup><LoadMenuCategory>User</LoadMenuCategory>"
            "<ReadOnly>false</ReadOnly></PresetHeader>";
        for(unsigned bank=0;bank<2;bank++){
            xml+=bank?"<PresetData Setup=\"SETUP_B\">":"<PresetData Setup=\"SETUP_A\">";
            xml+="<Parameters Type=\"RealWorld\">";
            for(unsigned i=0;i<img.count;i++){
                const double value=img.values[bank*img.count+i];
                if(!std::isfinite(value))return SF_FORMAT;
                char digits[64];auto last=std::to_chars(digits,digits+sizeof(digits),value);
                if(last.ec!=std::errc())return SF_FORMAT;
                if(i)xml+=' ';
                xml.append(digits,last.ptr);
            }
            xml+="</Parameters><PluginSpecificXMLData><";
            xml+=tags::kBypass;
            xml+='>';
            xml+=(img.flags&1)?'1':'0';
            xml+="</";
            xml+=tags::kBypass;
            xml+="><";
            xml+=tags::kMute;
            xml+='>';
            xml+=(img.flags&2)?'1':'0';
            xml+="</";
            xml+=tags::kMute;
            xml+='>';
#ifdef SFWP_HAS_PARAMETER_SCHEMA
            xml+='<';
            xml+=tags::kParameterSchema;
            xml+='>';
            xml+=sfproject::schemas[img.count-1];
            xml+="</";
            xml+=tags::kParameterSchema;
            xml+='>';
#endif
#ifdef SF_RESOURCE_DIGEST
            xml+='<';
            xml+=tags::kResources;
            xml+='>';
            xml+=SF_RESOURCE_DIGEST;
            xml+="</";
            xml+=tags::kResources;
            xml+='>';
#endif
            xml+="</PluginSpecificXMLData></PresetData>";
        }
        xml+="</Preset></PresetChunkXMLTree>";
        if(size)*size=xml.size();
        return dest?slot.b.assignBytes(dest,xml.data(),xml.size()):SF_OK;
    }catch(...){return SF_INTERNAL;}
}
struct Release {void operator()(IUnknown *x)const noexcept{if(x)x->Release();}};
inline std::wstring attr(IXmlReader *r,const wchar_t *key){
    if(r->MoveToAttributeByName(key,nullptr)!=S_OK)return {};
    const wchar_t *raw=nullptr;UINT count=0;std::wstring value;
    if(r->GetValue(&raw,&count)==S_OK && raw && count<128)value.assign(raw,count);
    r->MoveToElement();return value;
}
inline std::wstring wide(const std::string &s){return {s.begin(),s.end()};}
inline int bankOf(const std::wstring &s){return s==L"SETUP_A"?0:s==L"SETUP_B"?1:-1;}
inline bool numbers(const std::wstring &s,Image &img,unsigned bank,const SfDescriptor &desc){
    if(s.find_first_not_of(L"0123456789.eE+- \t\r\n")!=s.npos)return false;
    std::string text(s.begin(),s.end());
    std::string_view rest(text);
    for(unsigned i=0;i<img.count;i++){
        size_t first=rest.find_first_not_of(" \t\r\n");
        if(first==rest.npos)return false;
        rest.remove_prefix(first);
        const auto last=rest.find_first_of(" \t\r\n");
        auto token=rest.substr(0,last);
        if(token.front()=='+'){
            token.remove_prefix(1);
            if(token.empty() || token.front()=='-')return false;
        }
        double value=0;
        auto res=std::from_chars(token.data(),token.data()+token.size(),value);
        auto &p=desc.params[i];
        if(res.ec!=std::errc() || res.ptr!=token.data()+token.size() ||
           !sfwp::controls::validPhysical(p,i,value))return false;
        img.values[bank*img.count+i]=value;
        rest.remove_prefix(last==rest.npos?rest.size():last);
    }
    return rest.find_first_not_of(" \r\n\t")==rest.npos;
}
inline int restore(Slot &slot,const SfBytes &bytes)noexcept{
    try{
        if(bytes.length>bytes.capacity)return SF_SIZE;
        if(!bytes.data || bytes.length==0 || bytes.length>512*1024)return SF_FORMAT;
        auto data=static_cast<const BYTE*>(bytes.data);
        UINT size=UINT(bytes.length);
        if(!data[size-1])--size;
        if(!size || std::memchr(data,0,size))return SF_FORMAT;
        std::unique_ptr<IStream,Release> stream(SHCreateMemStream(data,size));
        IXmlReader *r=nullptr;
        if(!stream || FAILED(CreateXmlReader(__uuidof(IXmlReader),reinterpret_cast<void**>(&r),nullptr)))return SF_INTERNAL;
        std::unique_ptr<IXmlReader,Release> reader(r);
        if(FAILED(r->SetProperty(XmlReaderProperty_DtdProcessing,DtdProcessing_Prohibit)) ||
           FAILED(r->SetProperty(XmlReaderProperty_MaxElementDepth,8)) || FAILED(r->SetInput(stream.get())))return SF_FORMAT;
        Image img{};
        if(!snapshot(slot,img))return SF_STATE;
        const Image beforeRestore=img;
        std::array<std::wstring,8> path{},content{};
        std::wstring loadCategory;
        bool root=false,preset=false,header=false,comp=false,title=false,hasVersion=false;
        int bank=-1,active=-1;
        bool present[2]{},parsed[2]{};
#ifdef SF_RESOURCE_DIGEST
        bool expectedResources[2]{};
#endif
#ifdef SFWP_HAS_PARAMETER_SCHEMA
        std::wstring schema[2];
#endif
        int flags[2][2]={{-1,-1},{-1,-1}};
        XmlNodeType type{};HRESULT result;
        while((result=r->Read(&type))==S_OK){
            UINT depth=0;
            if(FAILED(r->GetDepth(&depth)) || depth>=path.size())return SF_FORMAT;
            if(type==XmlNodeType_Element){
                const wchar_t *name=nullptr;UINT length=0;
                if(r->GetLocalName(&name,&length)!=S_OK || !name || length>80)return SF_FORMAT;
                auto &tag=path[depth];tag.assign(name,length);content[depth].clear();
                if(depth==0){
                    if(root || tag!=L"PresetChunkXMLTree" || attr(r,L"version")!=L"3")return SF_FORMAT;
                    root=true;
                }else if(depth==1){
                    if(preset || tag!=L"Preset" || attr(r,L"GenericType")!=wide(family(slot)))return SF_FORMAT;
                    preset=true;
                }else if(depth==2){
                    bank=-1;
                    if(tag==L"PresetHeader"){
                        if(header)return SF_FORMAT;
                        header=true;
                    }else if(tag==L"PresetData"){
                        bank=bankOf(attr(r,L"Setup"));
                        if(bank<0 || present[bank])return SF_FORMAT;
                        present[bank]=true;
                    }else return SF_FORMAT;
                }else if(depth==3 && path[2]==L"PresetData"){
                    if(tag==L"Parameters"){
                        if(parsed[bank] || attr(r,L"Type")!=L"RealWorld" || r->IsEmptyElement())return SF_FORMAT;
                    }else if(tag!=L"PluginSpecificXMLData")return SF_FORMAT;
                }else if(depth>=4 && (depth!=4 || path[3]!=L"PluginSpecificXMLData" ||
                          path[2]!=L"PresetData"))return SF_FORMAT;
            }else if(type==XmlNodeType_Text || type==XmlNodeType_CDATA || type==XmlNodeType_Whitespace){
                if(!depth)continue;
                const wchar_t *s=nullptr;UINT length=0;
                const size_t limit=depth==4 && path[3]==L"Parameters"?256*1024:2048;
                if(r->GetValue(&s,&length)!=S_OK || !s || content[depth-1].size()+length>limit)return SF_FORMAT;
                content[depth-1].append(s,length);
            }else if(type==XmlNodeType_EndElement){
                // XmlLite counts the current element until after its closing tag.
                if(!depth)return SF_FORMAT;
                --depth;
                auto &tag=path[depth];auto &text=content[depth];
                if(depth==3 && path[2]==L"PresetHeader"){
                    if(tag==L"PluginSubComp"){
#ifdef SFWP_RELEASE
                        if(comp || text.size()!=4)return SF_FORMAT;
                        const auto list=sfwp::controls::presetSources(sfbridge::code(slot.native->kernel.c_str()));
                        for(unsigned j=0;j<list.count;j++)if(text==wide(list.ids[j])){comp=true;break;}
                        if(!comp)return SF_FORMAT;
#else
                        if(comp || text!=wide(slot.native->kernel))return SF_FORMAT;
                        comp=true;
#endif
                    }else if(tag==L"PluginName"){
                        if(title || !matchesPluginName(slot,text))return SF_FORMAT;
                        title=true;
                    }else if(tag==L"PluginVersion"){
                        if(hasVersion)return SF_FORMAT;
                        hasVersion=true;
                    }else if(tag==L"ActiveSetup"){
                        if(active>=0 || (active=bankOf(text))<0)return SF_FORMAT;
                    }else if(tag==L"LoadMenuCategory"){
                        loadCategory=text;
                    }
                }else if(depth==3 && path[2]==L"PresetData" && tag==L"Parameters"){
                    if(bank<0 || !numbers(text,img,unsigned(bank),*slot.api().descriptor))return SF_FORMAT;
                    parsed[bank]=true;
                }else if(depth==4){
#ifdef SF_RESOURCE_DIGEST
                    if(tag==tags::kResourcesW){
                        if(bank<0 || expectedResources[bank] || text!=wide(SF_RESOURCE_DIGEST))return SF_FORMAT;
                        expectedResources[bank]=true;
                        continue;
                    }
#endif
#ifdef SFWP_HAS_PARAMETER_SCHEMA
                    if(tag==tags::kParameterSchemaW){
                        if(bank<0 || !schema[bank].empty() || text.size()!=64)return SF_FORMAT;
                        schema[bank]=text;
                        continue;
                    }
#endif
                    int which=tag==tags::kBypassW?0:tag==tags::kMuteW?1:-1;
                    if(bank<0 || which<0 || flags[bank][which]!=-1 || (text!=L"0" && text!=L"1"))return SF_FORMAT;
                    flags[bank][which]=text==L"1";
                }
            }
        }
        if(result!=S_FALSE || !root || !preset || !header || !comp || !title || active<0 ||
           !parsed[0] || !parsed[1])return SF_FORMAT;
#ifdef SF_RESOURCE_DIGEST
        if(!expectedResources[0] || !expectedResources[1])return SF_FORMAT;
#endif
#ifdef SFWP_HAS_PARAMETER_SCHEMA
        if(!hasVersion || !img.count ||
           schema[0]!=schema[1] || schema[0]!=wide(sfproject::schemas[img.count-1]))return SF_FORMAT;
#endif
        img.flags=0;
        for(unsigned i=0;i<2;i++){
            if(flags[0][i]<0 || flags[0][i]!=flags[1][i])return SF_FORMAT;
            img.flags|=uint32_t(flags[0][i])<<i;
        }
        img.active=uint32_t(active);
        if(loadCategory==L"Factory" || loadCategory==L"UserPreset"){
            for(unsigned b=0;b<2;b++){
                for(unsigned i=0;i<img.count;i++){
                    if(sfwp::controls::ignoreOnPresetLoad(i))
                        img.values[b*img.count+i]=beforeRestore.values[b*img.count+i];
                }
            }
        }
        SfBytes src{&img,img.bytes(),img.bytes()};
        return slot.api().restore(&slot.h,&src);
    }catch(...){return SF_FORMAT;}
}
}
