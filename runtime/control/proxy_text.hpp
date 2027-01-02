#pragma once
#include "sfwp/graphic_stream.hpp"

// Native V17 text is embedded in a bounded frame. The caller owns neither
// a bitmap resource nor a font handle. No desktop, DC or OS DPI override.
// WaveShell1-WPAPI_2 requires a DataHere('RURL') resource context declaration
// before the first DrawTheText (dTXT) command so FrameState[-8] is initialized.
namespace sfpanel {
struct Typography {
    using Begin=void*(*)(void*,void*,const int32_t*,int64_t);
    using Font=void*(*)(void*,const char*,int,const unsigned char*,int);
    using Text=void*(*)(void*,const char*,int64_t,int,int);
    using DataBytes=void*(*)(void*,const signed char*,uint64_t,int);
    Begin begin;
    sfbridge::Object::Destructor end;
    Font font;
    Text draw;
    DataBytes dataBytes;
    int panelWidth,panelHeight;
    void *stream;
    mutable bool rurlEmitted=false;
    Typography(void *out,HMODULE lib,int w,int h):
        begin(sfbridge::resolve<Begin>(lib,"??0WCStGSFrameStructWriter@" SF_GS_TAG "@@QEAA@AEAVWCGraphicStreamBinaryWriter@1@AEBV?$WURect@H@@_J@Z")),
        end(sfbridge::resolve<sfbridge::Object::Destructor>(lib,"??1WCStGSFrameStructWriter@" SF_GS_TAG "@@UEAA@XZ")),
        font(sfbridge::resolve<Font>(lib,"?Font@WCGraphicStreamBinaryWriter@" SF_GS_TAG "@@QEAAAEAV12@PEBDHAEBVWCRGBAColor@@H@Z")),
        draw(sfbridge::resolve<Text>(lib,"?DrawTheText@WCGraphicStreamBinaryWriter@" SF_GS_TAG "@@QEAAAEAV12@PEBD_JHH@Z")),
        dataBytes(sfbridge::resolve<DataBytes>(lib,"?DataHere@WCGraphicStreamBinaryWriter@" SF_GS_TAG "@@QEAAAEAV12@PEBC_KH@Z")),
        panelWidth(w),panelHeight(h),stream(out){}
    static const char *resourceUrl(size_t &length)noexcept{
        struct CachedUrl {
            char data[1025]{};
            size_t len=0;
        };
        static const CachedUrl kUrl=[]()noexcept->CachedUrl{
            CachedUrl res{};
#if defined(SF_BUNDLE_NAME)
            const char *fallback=SF_BUNDLE_NAME;
#elif defined(SF_PLUGIN_NAME)
            const char *fallback=SF_PLUGIN_NAME ".bundle";
#else
            const char *fallback="Plugin.bundle";
#endif
            size_t outLen=std::strlen(fallback);
            if(outLen==0 || outLen>=sizeof(res.data) || std::strcmp(fallback,".bundle")==0 ||
               !sfwp::graphics::validUtf8Text(fallback,outLen)){
                fallback="Plugin.bundle";
                outLen=std::strlen(fallback);
            }
            std::memcpy(res.data,fallback,outLen+1);
            try{
                const std::string folder=sfbridge::root();
                if(!folder.empty() && folder.size()<sizeof(res.data) &&
                   sfwp::graphics::validUtf8Text(folder.data(),folder.size())){
                    std::memcpy(res.data,folder.data(),folder.size());
                    res.data[folder.size()]='\0';
                    outLen=folder.size();
                }
            }catch(...){}
            res.len=outLen;
            return res;
        }();
        length=kUrl.len;
        return kUrl.data;
    }
    void emitResourceUrlOnce()const{
        if(rurlEmitted || !dataBytes)return;
        size_t len=0;
        const char *url=resourceUrl(len);
        if(!url || !len)return;
        if(dataBytes(stream,reinterpret_cast<const signed char*>(url),uint64_t(len),0x4c525552)!=stream)
            throw std::runtime_error("rurl");
        rurlEmitted=true;
    }
    void label(int x,int y,int w,int h,const char *str,int size,unsigned rgb,bool centered=false)const{
        if(!str || !*str || w<=0 || h<=0)return;
        if(x<0 || y<0 || x>=panelWidth || y>=panelHeight || w>panelWidth-x || h>panelHeight-y ||
           size<8 || size>64 || std::strlen(str)>127)throw std::out_of_range("text frame");
        emitResourceUrlOnce();
        const int32_t bounds[]={y,x,y+h,x+w};
        unsigned char color[]={uint8_t(rgb>>16),uint8_t(rgb>>8),uint8_t(rgb),255};
        sfbridge::Object frame;
        if(begin(frame.data,stream,bounds,0)!=frame.data)throw std::runtime_error("frame");
        frame.destroy=end;
        if(font(stream,"Segoe UI",size,color,0)!=stream ||
           draw(stream,str,0,sfbridge::code(centered?"hctr":"hlft"),sfbridge::code("vctr"))!=stream)
            throw std::runtime_error("text");
    }
    void text(int x,int y,const char *str,int limit,int zoom,unsigned rgb)const{
        if(!str || limit<1 || zoom<1)return;
        char value[128]{};
        const size_t rawLen=std::strlen(str);
        size_t n=std::min<size_t>({127u,size_t(limit),rawLen});
        if(n<rawLen){
            while(n>0u && (static_cast<unsigned char>(str[n])&0xc0u)==0x80u)--n;
        }
        if(n==0u)return;
        std::memcpy(value,str,n);
        const int top=std::max(0,y-(zoom==1?2:4));
        label(x,top,std::min(panelWidth-x,limit*6*zoom),std::min(panelHeight-top,zoom==1?11:22),
              value,zoom==1?10:16,rgb);
    }
};
}
