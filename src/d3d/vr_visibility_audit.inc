// Read-only inventory at the native draw boundary. No guest emitter runs here.
// Included by hle.cpp inside its anonymous namespace, only in the VR build.
void VisibilityAudit(const gpu::State& state) {
    static const bool on = std::getenv("NGB_VR_VISIBILITY_AUDIT") != nullptr;
    if (!on || gpu::g_draw_node < 0xD28680 || gpu::g_draw_node >= 0xD52680) return;
    const uint32_t frame = R32(0xD21734);
    static uint32_t last = ~0u;
    if (last != ~0u && frame - last < 240) return;
    last = frame;
    auto pointer = [](uint32_t p, uint32_t size) {
        return (p >= 0x10000 && uint64_t(p)+size <= 0x4000000) ||
            (p >= 0x80000000 && uint64_t(p)+size <= 0x88000000);
    };
    unsigned records=0, parts=0;
    std::fprintf(stderr,"[vr-vis-audit] frame=%u node=%08x rt=%08x world=%08x scheduler=%u queues=%u/%u/%u/%u pool=%08x\n",
        frame,gpu::g_draw_node,state.rt.data,R32(0x977BD4),R32(0xD21E4C),
        R32(0xBCD2F0),R32(0xBCD2F8),R32(0xC05E38),R32(0xC05E3C),R32(0x954724));
    for (uint32_t rec=0xD28680; rec<0xD52680; rec+=0x54) {
        if (!kernel::R8(rec+0x11)) continue;
        uint32_t piece=R32(rec+0x14), world=R32(rec+0x1C);
        if (!pointer(piece,0x90) || !pointer(world,64)) continue;
        uint32_t count=R32(piece+8);
        if (!count || count>4096 || !pointer(piece,0x90+count*0x20)) continue;
        ++records;
        std::fprintf(stderr,"[vr-vis-record] frame=%u record=%08x piece=%08x chunk=%08x count=%u classes=%02x split=%u overrides=%08x dynamic_vb=%08x fade=%08x lights=%u\n",
            frame,rec,piece,R32(rec+8),count,kernel::R8(piece+0x11),kernel::R8(piece+0x12),
            R32(rec+0x18),R32(rec+0x3C),R32(rec+0x24),R32(rec+0x2C));
        for (uint32_t i=0;i<count;++i) {
            uint32_t part=piece+0x90+i*0x20, mesh=R32(part+4);
            if (!pointer(mesh,0xB0)) continue;
            uint32_t vb=R32(mesh+4), stages=R32(mesh+8), lit=R32(mesh+0x20);
            if (!pointer(vb,0x1C) || stages>4 || !pointer(mesh,0xB0+stages*0x40)) continue;
            ++parts;
            std::fprintf(stderr,"[vr-vis-mesh] frame=%u record=%08x part=%u class=%02x mesh=%08x fvf=%08x type=%u stages=%u lit=%u scripts=%08x blend=%u zwrite=%u stencil=%u drawable=%u",
                frame,rec,i,kernel::R8(part+1),mesh,R32(vb),R32(mesh+0x10),stages,lit,R32(mesh+0x50),
                R32(mesh+0x28),R32(mesh+0x2C),R32(mesh+0x40),R32(mesh+0x1C));
            for(uint32_t s=0;s<stages;++s) {
                uint32_t t=mesh+(lit?0xB0:0x60)+s*0x40;
                std::fprintf(stderr," stage%u=%08x/%u/%08x/%u",s,R32(t+4),R32(t+0x10),R32(t+0x38),R32(t+0x3C));
            }
            std::fprintf(stderr,"\n");
        }
    }
    std::fprintf(stderr,"[vr-vis-audit-end] frame=%u records=%u parts=%u\n",frame,records,parts);
}
