// Capability gates, with no application name, fixed size, URL or layer identity.
static bool eligible024ColorFmt(PixelFormat fmt) {
    // Allow all 4- and 8-byte float color formats that render::gmemPlan supports,
    // including CoreAnimation wide-gamut/HDR/blur targets (RGBA16Float, XR, RGB10A2, RG11B10F).
    return fmt == PixelFormat::kBGRA8Unorm || fmt == PixelFormat::kBGRA8UnormSrgb ||
           fmt == PixelFormat::kRGBA8Unorm || fmt == PixelFormat::kRGBA8UnormSrgb ||
           fmt == PixelFormat::kRGBA16Float ||
           fmt == PixelFormat::kBGRA10_XR || fmt == PixelFormat::kBGRA10_XR_sRGB ||
           fmt == PixelFormat::kBGR10_XR || fmt == PixelFormat::kBGR10_XR_sRGB ||
           fmt == PixelFormat::kBGR10A8_2P_XR || fmt == PixelFormat::kBGR10A8_2P_XR_sRGB ||
           fmt == PixelFormat::kRGB10A2Unorm || fmt == PixelFormat::kBGR10A2Unorm ||
           fmt == PixelFormat::kRG11B10Float || fmt == PixelFormat::kRG16Float ||
           fmt == PixelFormat::kR32Float;
}
static bool eligible024(const Program& p,const RenderPass& rp,const Draw& d,const Bindings& vs,const Bindings& fs) {
    // Keep depth-buffered passes on GMEM+LRZ (avoids DRAM depth writeback on DontCare
    // and avoids sub-1.5ms multi-pass depth passes stalling in sysmem).
    // Allow multi-MRT (e.g. CoreAnimation main pass carrying color0 + RGBA16F + R32F mask)
    // and fbRead programmable blending: in GMEM, fbRead reads on-chip SRAM with rasterizer
    // ordering instead of flushing 16-32 MB through DRAM per draw, and likelyTouched narrows
    // GMEM bins to only drawn attachments. adaptive024 only switches if GMEM saves >=500us & >=12.5%.
    if(!rp.color0||rp.depth||rp.stencil||d.indirect||d.visibilityMode||d.visibility||
       d.primitive!=Primitive::kTriangle||p.fs.dualSrcBlend||
       p.vs.k.numSsbos||p.fs.k.numSsbos||p.vs.k.numIbos||p.fs.k.numIbos)return false;
    if(rp.level||rp.slice)return false;
    for(unsigned i=0;i<kMaxColorOutputs;i++) {
        const Texture* t = i==0 ? rp.color0 : rp.more[i-1].texture;
        if(!t)continue;
        const uint32_t lv = i==0 ? rp.level : rp.more[i-1].level;
        const uint32_t sl = i==0 ? rp.slice : rp.more[i-1].slice;
        if(lv||sl||!eligible024ColorFmt(t->format())||t->type()!=TextureType::k2D||t->samples()!=1||t->levels()!=1||t->staging())return false;
    }
    for(const Kernel*k:{&p.vs.k,&p.fs.k})for(unsigned i=0;i<k->numTextureSlots&&i<kMaxTextureSlots;i++)
        if(k->textures[i].kind==kTexImage)return false;
    auto overlap=[](const Buffer*a,const Buffer*b){
        if(!a||!b)return false;
        if(a==b||a->bo().handle()==b->bo().handle())return true;
        uint64_t l=a->gpuAddress(),r=b->gpuAddress();return l<=r?r-l<a->bo().size():l-r<b->bo().size();
    };
    for(unsigned i=0;i<kMaxColorOutputs;i++) {
        const Texture* ti = i==0 ? rp.color0 : rp.more[i-1].texture;
        if(!ti)continue;
        for(unsigned j=i+1;j<kMaxColorOutputs;j++) {
            const Texture* tj = rp.more[j-1].texture;
            if(tj&&overlap(ti->buffer().get(),tj->buffer().get()))return false;
        }
        if(overlap(ti->buffer().get(),d.indexBuffer))return false;
        for(const Bindings*b:{&vs,&fs}) {
            for(const auto&x:b->buffers)if(overlap(ti->buffer().get(),x.buffer))return false;
            for(const Texture*x:b->textures)if(x&&(overlap(ti->buffer().get(),x->buffer().get())||(x->staging()&&overlap(ti->buffer().get(),x->staging()->buffer().get()))))return false;
        }
    }
    return true;
}
static uint64_t signature024(uint64_t hash,const Program&p,const RenderPass&rp,const Draw&d,const Bindings&vs,const Bindings&fs) {
    using adaptive024::mix;
    (void)vs; (void)fs;
    // Hash structural pass properties only — exclude animated drawArea/vertexCount/sampled-texture sizes
    // so scrolling animations (App Library / Widgets) do not wipe adaptive024 history on every frame.
    hash=mix(hash,uintptr_t(p.vs.k.words));hash=mix(hash,uintptr_t(p.fs.k.words));
    hash=mix(hash,uint64_t(p.vs.k.numWords)<<32|p.fs.k.numWords);
    hash=mix(hash,uint32_t(d.primitive));hash=mix(hash,p.blend.enabled);
    hash=mix(hash,(rp.depth?1u:0u)|(rp.color0&&rp.color0->compressed()?2u:0u));
    hash=mix(hash,render::drawnAttachments(p,rp));
    return hash?hash:1;
}
