// Window lifecycle and GUIXML control draw-instruction builder (`include/sfwp/view.inc`).
View *view(State *v,const char *name){
    if(!v)return nullptr;
    if(!name || !*name || eq(name,"Primary"))return &v->views[0];
    return eq(name,"Aux")?&v->views[1]:nullptr;
}
int WP_CreateGUI(void *h){
    REQUIRE_STATE;
    if(!v->initialized || v->views[0].phase)return SF_STATE;
    v->views[0].phase=1;return SF_OK;
}
int WP_InitGUI(void *h,bool noImages){
    REQUIRE_STATE;auto &p=v->views[0];if(p.phase!=1)return SF_STATE;
    p.noImages=noImages;p.phase=2;return SF_OK;
}
int WP_CreateAdditionalGUIs(void *h){
    REQUIRE_STATE;if(v->views[0].phase<2 || v->views[1].phase)return SF_STATE;
    v->views[1].noImages=v->views[0].noImages;v->views[1].phase=2;return SF_OK;
}
int WP_DisposeAdditionalGUIs(void *h){
    REQUIRE_STATE;if(!v->views[1].phase)return SF_STATE;
    v->views[1]={};return SF_OK;
}
int WP_DisposeGUI(void *h){
    REQUIRE_STATE;if(!v->views[0].phase)return SF_STATE;
    for(auto &p:v->views)p={};
    return SF_OK;
}
int WP_ActivateWindowForGui(void *h,const char *name,void *target){
    auto p=view(state(h),name);
    if(p && target && p->phase==3){p->target=target;return SF_OK;}
    if(!p || p->phase!=2 || !target)return SF_STATE;
    p->target=target;p->phase=3;return SF_OK;
}
int WP_ActivateWindow(void *h,void *target,uint32_t){
    return WP_ActivateWindowForGui(h,nullptr,target);
}
int WP_DeactivateWindowForGui(void *h,const char *name){
    auto p=view(state(h),name);
    if(p && p->phase==2)return SF_OK;
    if(!p || p->phase!=3)return SF_STATE;
    bool noImages=p->noImages;*p={};p->phase=2;p->noImages=noImages;return SF_OK;
}
int WP_DeactivateWindow(void *h){return WP_DeactivateWindowForGui(h,nullptr);}
int WP_GetViewRectForGui(void *h,const char *name,SfRect *out){
    auto p=view(state(h),name);if(!p || !p->phase || !host::valid(out))return SF_STATE;
    *out=PanelDefinition::bounds;
    return SF_OK;
}
int WP_GetViewRect(void *h,SfRect *out){return WP_GetViewRectForGui(h,nullptr,out);}
int WP_SetControlHighlightInfo(void *h,int i,bool on,bool exclusive){
    REQUIRE_STATE;if(!good(i))return SF_INVALID;
    if(exclusive)std::fill_n(v->highlight,N,false);
    v->highlight[i]=on;return SF_OK;
}
int draw(void *h,const char *name,int only,SfDrawList *out){
    REQUIRE_STATE;auto p=view(v,name);if(!p || p->phase<2 || !host::valid(out))return SF_STATE;
    out->count=0;
    const unsigned activeComponent=v->componentId();
    for(unsigned row=controls::offsets[v->page];row<controls::offsets[v->page+1];row++){
        if(!controls::viewVisibleForComponent(row,activeComponent))continue;
        const auto &binding=controls::views[row];
        const int i=binding.parameter;
        if(only>=0 && i!=only && binding.vertical!=only)continue;
        if(!good(i) || binding.vertical>=int(N) || out->count>=SFWP_VIEWS)return SF_FORMAT;
        auto &d=out->items[out->count++];d={};d.control=i;
        d.rect=binding.rect;
        d.readOnly=binding.readOnly;
        d.action=uint8_t(binding.action);
        d.vertical=binding.vertical;
        if(d.vertical>=0){
            const int j=d.vertical;
            const auto &vertical=desc.params[j];
            const double y=v->bank[v->selected][j];
            d.verticalPosition=controls::fraction(vertical,j,y);
            SfText title{d.verticalLabel,sizeof d.verticalLabel,0},valueY{d.verticalDisplay,sizeof d.verticalDisplay,0};
            if(text(&title,vertical.name) || format(j,y,&valueY))return SF_SIZE;
            d.highlighted=v->highlight[j];
        }
        const auto &meta=desc.params[i];double x=v->bank[v->selected][i];
        d.normalized=controls::fraction(meta,i,x);
        d.highlighted=d.highlighted || v->highlight[i];
        SfText label{d.label,sizeof(d.label),0},value{d.display,sizeof(d.display),0};
        if(text(&label,meta.name) || format(i,x,&value))return SF_SIZE;
    }
    return SF_OK;
}
int WP_GetDrawInstructionsForControl(void *h,uint64_t id,SfDrawList *out,const char *name){
    return id<N?draw(h,name,int(id),out):SF_INVALID;
}
int WP_GetDrawInstructionsForGui(void *h,const char *name,SfDrawList *out){return draw(h,name,-1,out);}
int WP_GetDrawInstructions(void *h,SfDrawList *out){return draw(h,nullptr,-1,out);}
int WP_ClearTouchEventsMapForGui(void *h,const char *name){
    auto p=view(state(h),name);
    return (!p || p->phase<2)?SF_STATE:SF_OK;
}
int WP_ClearTouchEventsMap(void *h){return WP_ClearTouchEventsMapForGui(h,nullptr);}
