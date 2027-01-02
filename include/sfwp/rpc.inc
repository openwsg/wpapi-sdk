using Json=sfwp::MiniJson;
// WID / HTML WebView capability policy (GetUseWID / WCHtmlManager / WSWebView / Resources/HTML/).
#ifndef SFWP_ENABLE_WID
#define SFWP_ENABLE_WID 0
#endif
struct WidCapabilityPolicy {
    static constexpr bool enabled = (SFWP_ENABLE_WID != 0);
    static constexpr bool htmlManagerSupported = enabled;
    static constexpr bool webViewSupported = enabled;
    static constexpr const char *resourceDir = "Resources/HTML/";
    static constexpr const char *status = enabled
        ? "wid-enabled-experimental"
        : "wid-disabled-unverified-lv1-webview";
};
extern "C" int sfwpProxyControl(void*,void*,const char*,double,uint64_t*);
extern "C" int sfwpProxyScale(void*,void*,const char*,bool,double*);
extern "C" int sfwpProxySetRefs(void*,void*,int,int64_t,int64_t);
extern "C" int sfwpProxySetup(void*,void*,uint32_t);
extern "C" int sfwpProxyMutate(void*,void*,int,int,double);
extern "C" int sfwpProxyMeter(void*,void*,bool,int,double*,int*);
extern "C" int sfwpProxyUpdate(void*,const SfCall*);
extern "C" int sfwpProxyManagerXML(void*,const SfCall*);
extern "C" const char* sfwpProxyPluginName() noexcept;
#if SF_RETURN_MEMOBJ && defined(SFWP_CONTROL_MAPPING)
extern "C" int sfwpProxyMapping(void*,const SfCall*,int);
#endif

int rpc(SfCall &call,const std::string& op,const Json &args,Json &result,[[maybe_unused]] void *scope){
    if(op=="GetAllWavesAPI3FunctionNames"){
        result["func-names"]=Json::array({"GetControlState","SetControllerValue","GetParamValueString",
                                          "ControlRealWorldToState","GetUseWID","GetAlgName","GetAutomationControlIndexByName",
                                          "SetActualScalingFactor","SetNeedToRedrawGUI",
#if SF_RETURN_MEMOBJ
                                          "GetProcessCodeManagerXML",
#endif
                                          "GetPluginValue_double","SetPluginValue_double","SetGuiScalingFactor"});
#if SF_RETURN_MEMOBJ && defined(SFWP_CONTROL_MAPPING)
        result["func-names"].push_back("GetControlMappingResource");
#endif
        return SF_OK;
    }
    auto h=call.instance;
    REQUIRE_STATE;
    auto integer=[&](const char* k){
        auto &x=args.at(k);
        if(!x.is_number_integer() || (x.is_number_unsigned() && x.get<uint64_t>()>uint64_t(INT64_MAX)))throw SF_INVALID;
        return x.get<int64_t>();
    };
    auto number=[&](const char* k){
        auto x=integer(k);if(x<INT32_MIN || x>INT32_MAX)throw SF_INVALID;
        return int(x);
    };
    auto flag=[&](const char* k){return args.at(k).get<bool>();};
    auto scalar=[&](const auto& data)->int{
        if(!call.binary || call.binaryBytes!=sizeof(data))return SF_SIZE;
        host::store(call.binary,data);return SF_OK;
    };
    const bool binary=call.binary||call.binaryBytes;
    if(op=="CreateGUI" || op=="InitGUI" || op=="DisposeGUI")return SFWP_UNSUPPORTED;
    if(op=="UpdateAlg"){
        if(binary || !args.empty())return SF_INVALID;
        return sfwpProxyUpdate(scope,&call);
    }
    if(op=="InitInstanceData" || op=="InitAlg" || op=="ResetAudioBuffers")
        return sfwpProxyControl(scope,h,op.c_str(),0,nullptr);
    if(op=="SetProcessActive")
        return sfwpProxyControl(scope,h,op.c_str(),flag("active"),nullptr);
    if(op=="ChangeSampleRate")
        return sfwpProxyControl(scope,h,op.c_str(),number("sample_rate"),nullptr);
    if(op=="GetUseWID"){result["use_wid"]=WidCapabilityPolicy::enabled;return SF_OK;}
#if SF_RETURN_MEMOBJ && defined(SFWP_CONTROL_MAPPING)
    if(op=="GetControlMappingResource"){
        if(args.size()!=1 || !args.contains("param_index"))return SF_INVALID;
        return sfwpProxyMapping(scope,&call,number("param_index"));
    }
#endif
    if(op=="SetActualScalingFactor" || op=="SetGuiScalingFactor" || op=="SetNeedToRedrawGUI"){
        if(args.contains("gui_name") && args.at("gui_name")!="" && args.at("gui_name")!="Primary")
            return SFWP_UNSUPPORTED;
        if(op=="SetNeedToRedrawGUI")return sfwpProxyControl(scope,h,op.c_str(),0,nullptr);
        bool primary=op=="SetGuiScalingFactor";
        auto &input=args.at(primary?"gui_scaling_factor":"actual_scaling_factor");
        if(!input.is_number())return SF_INVALID;
        double scale=input.get<double>();
        if(primary)return sfwpProxyScale(scope,h,"Primary:GUI_scaling_factor",true,&scale);
        return sfwpProxyControl(scope,h,op.c_str(),scale,nullptr);
    }
    if(op=="SetPluginValue_double" || op=="SetPluginValueEx_double"){
        auto key=args.at("key").get<std::string>();
        if(key.find('\0')!=std::string::npos)return SF_INVALID;
        double value=0;
        if(op=="SetPluginValueEx_double"){
            if(!call.binary || call.binaryBytes!=sizeof(value))return SF_SIZE;
            value=host::load<double>(call.binary);
        }else{
            const auto &input=args.at("value");
            if(input.is_number())value=input.get<double>();
            else if(input.is_string()){
                const auto& str=input.get_ref<const std::string&>();
                if(str.empty() || str.size()>32)return SF_INVALID;
                auto parsed=std::from_chars(str.data(),str.data()+str.size(),value);
                if(parsed.ec!=std::errc() || parsed.ptr!=str.data()+str.size())return SF_INVALID;
            }else return SF_INVALID;
        }
        if(!std::isfinite(value))return SF_INVALID;
        return sfwpProxyScale(scope,h,key.c_str(),true,&value);
    }
    auto normalized=[](int i,double value){
        return controls::state(desc.params[i],i,value);
    };
    if(op=="ControlRealWorldToState"){
        int i=number("control_index");
        const auto& input=args.at("readworld");
        if(!input.is_number()||!legal(i,input.get<double>()))return SF_INVALID;
        result["state"]=normalized(i,input.get<double>());
        return SF_OK;
    }
    if(op=="GetAlgName"){
        int n=args.contains("max_size")?number("max_size"):64;
        if(n<1)return SF_INVALID;
        const char *official=sfwpProxyPluginName();
        std::string name=(official && official[0])?std::string(official):std::string(desc.name?desc.name:"");
        if(name.size()>=size_t(n) && desc.name && desc.name[0])name=desc.name;
        if(name.size()>=size_t(n) && n>4){
            auto split=name.find_last_of(' ');
            if(split!=name.npos && name.size()-split+2<size_t(n)){
                std::string tag;
                if(desc.vendor && desc.vendor[0]){
                    for(const char *p=desc.vendor;*p && tag.size()<2;++p)
                        if(*p>='A' && *p<='Z')tag.push_back(*p);
                    if(tag.size()<2){
                        tag.clear();
                        for(const char *p=desc.vendor;*p && tag.size()<2;++p)
                            if((*p>='A' && *p<='Z') || (*p>='a' && *p<='z'))tag.push_back(*p);
                    }
                }
                if(!tag.empty())name=tag+name.substr(split);
            }
        }
        result["alg_name"]=name.substr(0,size_t(n-1));return SF_OK;
    }
    if(op=="GetMIDIControlID" || op=="SetMIDIControlID"){
        int i=number("control_index");if(!good(i))return SF_INVALID;
        if(op=="GetMIDIControlID")result["midi_control_id"]=v->midi[i];
        else{
            int id=number("midi_control_id");if(id<-1 || id>127)return SF_INVALID;
            for(int j=0;j<int(N);j++)if(j!=i && id>=0 && v->midi[j]==id)return SF_INVALID;
            v->midi[i]=id;
        }
        return SF_OK;
    }
    if(op=="IsMidiMapEmpty"){
        result["isMidiMapEmpty"]=std::all_of(v->midi,v->midi+N,[](int x){return x<0;});
        return SF_OK;
    }
    if(op=="GetPresetCompatibleSubComps"){
        const auto sources=controls::presetSources(v->componentId());
        if(!sources.count)return SF_STATE;
        auto &ids=result["sub_comps"]=Json::array();
        for(unsigned j=0;j<sources.count;j++)ids.push_back(sources.ids[j]);
        return SF_OK;
    }
    if(op=="GetPluginValue_double"||op=="GetPluginValue_c_str"||op=="HasPluginValueEx"){
        auto key=args.at("key").get<std::string>();
        if(key.find('\0')!=std::string::npos)return SF_INVALID;
        int i=lookup(key.c_str());
        if(op=="HasPluginValueEx"){
            result["has_value"]=i>=0 || key=="Name" || key=="Vendor" || key=="sf.wid.policy";
            return SF_OK;
        }
        if(op=="GetPluginValue_c_str" && key=="sf.wid.policy"){
            result["value"]=WidCapabilityPolicy::status;
            return SF_OK;
        }
        if(op=="GetPluginValue_double"){
            double value=0;
            int rc=sfwpProxyScale(scope,h,key.c_str(),false,&value);
            if(rc==SFWP_UNSUPPORTED && i>=0)value=v->bank[v->selected][i];
            else if(rc)return rc;
            if(binary)return scalar(value);
            result["value"]=value;return SF_OK;
        }
        char buf[128];SfText t{buf,sizeof(buf),0};
        int rc=WP_GetPluginValueStr(h,key.c_str(),&t);
        if(!rc)result["value"]=buf;
        return rc;
    }
    if(op=="SetMute")return sfwpProxyMutate(scope,h,0,0,flag("mute")?1.:0.);
    if(op=="SetBypass")return sfwpProxyMutate(scope,h,1,0,flag("bypass")?1.:0.);
    if(op=="SetActiveSetupType"){
        auto &id=args.at("active_setup");
        const uint32_t bank=id=="setA"?SFWP_SETUP_A:id=="setB"?SFWP_SETUP_B:0;
        return sfwpProxySetup(scope,h,bank);
    }
    if(op=="GetActiveSetupType"){result["active_setup"]=v->selected?"setB":"setA";return SF_OK;}
    if(op=="CopySetup")return WP_CopySetup(h);
    if(op=="SetControllerValue"){
        auto &x=args.at("new_value");if(!x.is_number())return SF_INVALID;
        return sfwpProxyMutate(scope,h,2,number("control_index"),x.get<double>());
    }
    if(op=="GetControlState"||op=="GetParamState"){
        const bool param=op=="GetParamState";
        int index=number(param?"param_index":"control_index");
        double x;int rc=WP_GetParamState(h,index,&x);
        if(rc)return rc;
        x=normalized(index,x);
        if(binary)return scalar(x);
        result[param?"param_state":"control_state"]=x;return SF_OK;
    }
    if(op=="GetParamValueString"||op=="GetControlNameOfLength"){
        char buf[96];SfText t{buf,sizeof(buf),0};
        const bool param=op=="GetParamValueString";
        int rc=param?WP_GetParamValueString(h,number("param_index"),&t):
                     WP_GetControlNameOfLength(h,number("control_index"),number("name_length"),&t);
        if(!rc)result[param?"param_text":"name"]=buf;
        return rc;
    }
    if(op=="GetAutomationControlIndexByName"){
        const auto &s=args.at("control_name");
        if(!s.is_string())return SF_INVALID;
        const auto &key=s.get_ref<const std::string&>();
        if(key.find('\0')!=key.npos)return SF_INVALID;
        int i=lookup(key.c_str());
        if(i>=0){result["control_index"]=i;return SF_OK;}
        return SFWP_UNSUPPORTED;
    }
    if(op=="GetAutomationRefCons"||op=="GetAutomationControlResetState"||op=="SetAutomationRefCons"){
        int i=number("control_index");if(!good(i))return SF_INVALID;
        if(op=="SetAutomationRefCons")
            return sfwpProxySetRefs(scope,h,i,integer("refCon1"),integer("refCon2"));
        if(op=="GetAutomationControlResetState")
            result["reset_state"]=normalized(i,controls::reset(desc.params[i],i));
        else {result["refCon1"]=v->refs[i][0];result["refCon2"]=v->refs[i][1];}
        return SF_OK;
    }
    if(op=="GetNumChunks"){
        if(binary)return scalar(int32_t(1));
        result["num_chunks"]=1;return SF_OK;
    }
    if(op=="GetChunkSize"){
        if(args.value("chunk_type","")=="XPst"){
            uint64_t size=0;
            auto rc=sfwpProxyControl(scope,h,op.c_str(),0,&size);
            if(!rc)result["chunk_size"]=size;
            return rc;
        }
        if(args.value("is_specific_chunk",false)&&args.value("chunk_type","")!="SFW1")return SFWP_UNSUPPORTED;
        uint64_t size=0;
        auto rc=sfwpProxyControl(scope,h,"RawChunkSize",0,&size);
        if(!rc)result["chunk_size"]=size;
        return rc;
    }
    if(op=="MetersResetClip")return sfwpProxyMeter(scope,h,true,number("meter_id"),nullptr,nullptr);
    if(op=="MetersGetValue"){
        double peak=0.;int clip=0;
        int rc=sfwpProxyMeter(scope,h,false,number("meter_id"),&peak,&clip);
        if(!rc){result["level"]=peak;result["clip"]=clip;}
        return rc;
    }
    if(op=="TransportChange")return WP_TransportChange(h,flag("playing"),flag("recording"),
                flag("cycle_active"),number("loop_start_samples"),number("loop_end_samples"));
    if(op=="GetViewRect"){
        auto name=args.value("gui_name","Primary");
        if(name.find('\0')!=std::string::npos)return SF_INVALID;
        SfRect r{};int rc=WP_GetViewRectForGui(h,name.c_str(),&r);if(rc)return rc;
        if(binary)return scalar(r);
        result["view_rect"]=Json::object({{"top",r.top},{"left",r.left},{"bottom",r.bottom},{"right",r.right}});
        return SF_OK;
    }
    return SFWP_UNSUPPORTED;
}
static int dispatchRpc(SfCall *c,void *scope){
    if(!host::valid(c))return SF_INVALID;
    c->status=SF_INVALID;
    if(c->version!=1 || !c->request || c->replyCapacity<0 || c->binaryBytes<0 ||
       (c->replyCapacity && !host::valid(c->reply,c->replyCapacity)) ||
       (c->binaryBytes && !host::validBytes(c->binary,c->binaryBytes)))return SF_INVALID;
    if(c->replyCapacity)c->reply[0]=0;
    try{
        size_t n=0;while(n<8192 && c->request[n])++n;
        if(!n || n==8192)return SF_INVALID;
        auto req=Json::parse(c->request,c->request+n,8);
        if(req.is_discarded() || !req.is_object() || !req.contains("method") || !req.at("method").is_string() ||
           (req.contains("jsonrpc") && req.at("jsonrpc")!="2.0"))return SF_INVALID;
        auto op=req.at("method").get<std::string>();auto args=req.value("params",Json::object());
        if(!args.is_object())return SF_INVALID;
        if(op=="GetProcessCodeManagerXML"){
            if(req.contains("id") || !req.contains("params") || !args.empty() || !req.contains("jsonrpc"))
                return c->status=SFWP_UNSUPPORTED;
            return c->status=sfwpProxyManagerXML(scope,c);
        }
        Json result=Json::object({{"jsonrpc","2.0"},{"method",op},{"result",Json::object()}});
        bool respond=req.contains("id");
        if(respond){
            const auto& id=req.at("id");
            if(!(id.is_number_integer()||id.is_string()||id.is_null()))return SF_INVALID;
            result["id"]=id;
            if(result.dump().size()>=size_t(c->replyCapacity))return c->status=SF_SIZE;
        }
        int rc=SF_INVALID;
        try{rc=rpc(*c,op,args,result["result"],scope);}catch(const Json::exception&){}
        catch(decltype(SF_INVALID)){}
        if(respond){
            if(rc){result.erase("result");result["error"]=Json::object({{"code",rc},{"message",rc==SFWP_UNSUPPORTED?"Unsupported":"Invalid call"}});}
            auto s=result.dump();
            if(s.size()>=size_t(c->replyCapacity))return c->status=SF_SIZE;
            std::memcpy(c->reply,s.c_str(),s.size()+1);
        }
        return c->status=rc;
    }catch(...){return c->status=SF_INVALID;}
}
extern "C" int sfwpDispatchRpc(SfCall *c,void *scope){return dispatchRpc(c,scope);}
