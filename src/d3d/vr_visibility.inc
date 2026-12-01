// Included by hle.cpp. The observers copy selected map inputs, never execute
// guest callbacks, and never change the game's lists or visibility result.
// The VR set lives in host storage only: candidates, pending packets and the
// retained frame's extra draws. Nothing here writes guest memory.
namespace vr_visibility {
// On in the VR title by default. NGB_VR_VISIBILITY=0 turns the whole VR set
// off (no observers do any work); =observe keeps the observers and the
// decode comparison but emits nothing.
const char* Mode() { static const char* mode=std::getenv("NGB_VR_VISIBILITY"); return mode; }
bool Configured() {
    static bool on = ngb_vr_enabled() && !(Mode() && !std::strcmp(Mode(),"0"));
    return on;
}
// Test only: while NGB_VR_VISIBILITY_OFF_FILE exists the VR set does no work,
// for on/off cost windows in one run. Latched at the map frame boundary.
bool paused=false;
bool Enabled() { return Configured() && !paused; }
bool Widen() {
    static bool on = !(Mode() && !std::strcmp(Mode(),"observe"));
    return on && Enabled();
}
bool Compare() {
    static bool check=std::getenv("NGB_VR_VISIBILITY_COMPARE") || (Mode() && !std::strcmp(Mode(),"observe"));
    return check && Enabled();
}
bool Range(uint32_t p, uint32_t size) {
    return (p >= 0x10000 && uint64_t(p)+size <= 0x4000000) ||
           (p >= 0x80000000 && uint64_t(p)+size <= 0x88000000);
}
float Float(uint32_t p) { float f; std::memcpy(&f,HostPtr(p),4); return f; }
uint32_t Bits(float f) { uint32_t u; std::memcpy(&u,&f,4); return u; }
struct Candidate {
    uint32_t record=0, piece=0, group=0, insertion=0;
    std::array<float,16> world{}, view{}, projection{};
    bool native_visible=false;
    float depth=0, scale=1;
    std::vector<uint8_t> children;
    std::vector<uint32_t> child_insertion;
};
std::vector<Candidate> candidates;
uint32_t mesh=0, group=~0u, bucket=~0u, frame=0;
uint32_t node_record=0;
std::set<uint32_t> random_addresses;
std::mutex random_mutex;
std::unique_ptr<gpu::State> base;
uint32_t validated=0, mismatches=0, extras=0;
double cpu_ms=0, audit_ms=0;
struct CpuScope {
    std::chrono::steady_clock::time_point start=std::chrono::steady_clock::now();
    double audit_start=audit_ms;
    ~CpuScope() {
        cpu_ms+=std::chrono::duration<double,std::milli>(std::chrono::steady_clock::now()-start).count()-(audit_ms-audit_start);
    }
};
std::map<std::string,uint32_t> omitted;
// The guest audit (test only): NGB_VR_GUEST_AUDIT=<path> writes one row per
// game frame. While <path>.on exists, every VR hook also snapshots the guest
// state it could disturb on entry and compares it on exit, and each emission
// boundary is written to <path>.native (before) and <path>.wide (after).
const char* AuditPath() { static const char* path=std::getenv("NGB_VR_GUEST_AUDIT"); return path; }
bool audit_on=false;
uint32_t checks=0, changes=0, checks_total=0, changes_total=0;
uint32_t RandomState() {
    std::lock_guard lock(random_mutex);
    uint32_t hash=2166136261u;
    for (uint32_t address:random_addresses) hash=(hash^R32(address))*16777619u;
    return hash;
}
void ObserveRandom(uint32_t address) {
    if (!AuditPath()) return;
    std::lock_guard lock(random_mutex);
    random_addresses.insert(address);
}
std::array<uint32_t,8> Counters() {
    return {R32(0xBCD2F0),R32(0xBCD2F4),R32(0xBCD2F8),R32(0xBCD2FC),
            R32(0xC05E38),R32(0xC05E3C),R32(0x954724),RandomState()};
}
uint64_t EffectState() {
    uint64_t hash=1469598103934665603ull;
    auto mix=[&](uint32_t value) { for (int i=0;i<4;++i) { hash^=(value>>(8*i))&255; hash*=1099511628211ull; } };
    for (uint32_t i=0;i<512;++i) {
        const uint32_t p=0x5BA540+0x1a0*i;
        mix(R32(p)); mix(R32(p+0x20)); mix(R32(p+0x38));
    }
    for (uint32_t i=0;i<1000;++i) {
        const uint32_t p=0x605B00+0x240*i;
        mix(kernel::R8(p+0x22f)); mix(R32(p+0x1e0)); mix(R32(p+0x1e4));
    }
    for (uint32_t p=0x5EEDE0;p<0x5EEEE4;p+=4) mix(R32(p));
    return hash;
}
// The render-list storage the native frame owns: part and outer queues, the
// node pool with its bucket heads and next pointer, the queue counts and
// limits, and the published camera.
uint64_t ListState() {
    uint64_t hash=0x9E3779B97F4A7C15ull;
    auto range=[&](uint32_t from,uint32_t to) {
        for (uint32_t p=from;p<to;p+=8) {
            uint64_t v; std::memcpy(&v,HostPtr(p),8);
            hash=(hash^v)*0x100000001B3ull; hash^=hash>>29;
        }
    };
    range(0x8C1558,0x8C1558+0x100*16); range(0x8C2558,0x8C2558+0x180*24);
    range(0x950A78,0x954728); range(0xBCD2F0,0xBCD300); range(0xC05E38,0xC05E40);
    range(0x977BD0,0x977E40);
    return hash;
}
struct Snapshot {
    std::array<uint32_t,8> counts{}; uint64_t effects=0, lists=0;
    bool operator==(const Snapshot&) const = default;
};
Snapshot Take() { return {Counters(),EffectState(),ListState()}; }
struct GuestCheck {
    const char* where; bool on=audit_on; Snapshot before;
    explicit GuestCheck(const char* w): where(w) {
        if (!on) return;
        auto t=std::chrono::steady_clock::now(); before=Take();
        audit_ms+=std::chrono::duration<double,std::milli>(std::chrono::steady_clock::now()-t).count();
    }
    ~GuestCheck() {
        if (!on) return;
        auto t=std::chrono::steady_clock::now();
        const Snapshot after=Take();
        ++checks;
        if (!(after==before)) {
            ++changes;
            static unsigned logged=0;
            if (logged++<16) std::fprintf(stderr,"[vr-vis-audit] guest state changed across %s at frame %u\n",where,R32(0xD21734));
        }
        audit_ms+=std::chrono::duration<double,std::milli>(std::chrono::steady_clock::now()-t).count();
    }
};
void AuditFrame(uint32_t candidate_count,uint32_t extra_count) {
    static FILE* file=AuditPath()?std::fopen(AuditPath(),"w"):nullptr;
    if (!file) return;
    const auto s=Take();
    std::fprintf(file,"%u",R32(0xD21734));
    for (auto value:s.counts) std::fprintf(file," %08x",value);
    std::fprintf(file," %016llx %016llx %u %u %u %u %u",(unsigned long long)s.effects,(unsigned long long)s.lists,
                 candidate_count,extra_count,audit_on?1u:0u,checks,changes);
    {
        std::lock_guard lock(random_mutex);
        for (uint32_t address:random_addresses) std::fprintf(file," %08x:%08x",address,R32(address));
    }
    std::fputc('\n',file);
    std::fflush(file);
    checks_total+=checks; changes_total+=changes; checks=changes=0;
    if (FILE* f=std::fopen((std::string(AuditPath())+".on").c_str(),"r")) { audit_on=true; std::fclose(f); }
    else audit_on=false;
}
struct Pending { size_t candidate=0; uint32_t part=0; float priority=0; uint32_t insertion=0; };
std::vector<Pending> pending;
size_t next_extra=0;
struct BucketContext {
    uint32_t group, bucket, mesh, node_record;
    std::unique_ptr<gpu::State> base;
    std::vector<Pending> pending;
    size_t next_extra;
};
std::vector<BucketContext> buckets;
void EmitBefore(float priority,bool end,uint32_t node=0);
void RefreshBase() {
    auto saved=g_state; SyncDeferred(); base=std::make_unique<gpu::State>(g_state); g_state=std::move(saved);
}
void Node(uint32_t arg,uint32_t callback,uint32_t priority,uint32_t address) {
    if (!Enabled()) return;
    GuestCheck check("node");
    CpuScope timing;
    if (base) RefreshBase();
    float depth; std::memcpy(&depth,&priority,4);
    if (Widen() && base) EmitBefore(bucket==1 || bucket==3 ? depth : float(int32_t(priority)),false,address);
    node_record=0;
    switch (callback) {
    case 0x1CB3B0: case 0x1CB420:
        if (Range(arg,16)) node_record=R32(arg+4);
        break;
    case 0x1CB510: case 0x1CB550: case 0x1CB590: case 0x1CB5D0:
    case 0x1CB670: case 0x1CB6B0: case 0x1CB6F0: node_record=arg; break;
    }
}

void Observe(uint32_t rec, uint32_t piece, uint32_t render_group, uint32_t visible, uint32_t depth) {
    if (!Enabled() || rec<0xD28680 || rec>=0xD52680 || (rec-0xD28680)%0x54 ||
        !Range(piece,0x90) || !Range(R32(rec+0x1c),64)) return;
    GuestCheck check("observe");
    CpuScope timing;
    Candidate c;
    c.record=rec; c.piece=piece; c.group=render_group; c.native_visible=visible!=0;
    c.insertion=R32(0x954724);
    c.scale=Float(rec+0x28);
    std::memcpy(&c.depth,&depth,4);
    std::memcpy(c.world.data(),HostPtr(R32(rec+0x1c)),64);
    std::memcpy(c.view.data(),HostPtr(0x977CE0),64);
    std::memcpy(c.projection.data(),HostPtr(0x977D20),64);
    for (auto& old:candidates) if (old.record==rec && old.group==render_group && old.piece==piece &&
        old.world==c.world && old.view==c.view && old.projection==c.projection && old.scale==c.scale) {
        old.native_visible|=c.native_visible;
        return;
    }
    if (R32(piece+8)<=4096) {
        c.children.resize(R32(piece+8)); c.child_insertion.resize(R32(piece+8));
    }
    candidates.push_back(c);
}
void Child(uint32_t record,uint32_t render_group,uint32_t part,uint32_t visible) {
    if (!Enabled()) return;
    GuestCheck check("child");
    for (auto i=candidates.rbegin();i!=candidates.rend();++i) if (i->record==record && i->group==render_group) {
        if (part<i->children.size()) {
            i->children[part]=std::max<uint8_t>(i->children[part],visible?2:1);
            i->child_insertion[part]=R32(0x954724);
        }
        return;
    }
}

// The light conversion in 317DC0/318000, into our own D3DLIGHT8 records.
bool Lights(const Candidate& c, gpu::State& s) {
    const uint32_t n=R32(c.record+0x2c), lights=R32(c.record+0x30);
    if (n>8 || (n && !Range(lights,n*0x50))) return false;
    s.light_enable=0;
    for (uint32_t i=0;i<n;++i) {
        uint32_t p=lights+i*0x50, type=R32(p);
        if (type>3) return false;
        if (!i) {
            auto channel=[&](uint32_t o) { return uint32_t(int32_t(double(Float(p+o))*Float(0x414920)))&255u; };
            s.rs[gpu::kRsAmbient]=0xff000000u | channel(4)<<16 | channel(8)<<8 | channel(12);
        }
        if (!type) continue;
        s.light_enable|=1u<<i;
        auto& l=s.lights[i];
        // Unspecified alpha components are ignored by the fixed-function shader.
        l={}; l[0]=R32(0x44D3A0+4*type);
        for (uint32_t j=0;j<3;++j) {
            l[1+j]=R32(p+0x10+j*4);
            l[5+j]=Bits(Float(p+0x10+j*4)*Float(0x414ABC));
            l[13+j]=R32(p+0x30+j*4);
        }
        const double scale=Float(0x41495C);
        const double a=int32_t(R32(p+0x1c))*scale, b=int32_t(R32(p+0x20)-0x8000)*scale;
        l[16]=Bits(float(std::sin(b)*std::cos(a))); l[17]=Bits(float(-std::sin(a)));
        l[18]=Bits(float(std::cos(b)*std::cos(a))); l[19]=R32(p+0x40);
        // Falloff and cone values persist for non-spot lights and are unused there.
        l[20]=type==3 ? R32(0x4148C8) : 0;
        l[21]=R32(p+0x24); l[22]=R32(p+0x28); l[23]=R32(p+0x2c);
        l[24]=type==3 ? R32(p+0x44) : 0; l[25]=type==3 ? R32(p+0x48) : 0;
    }
    return true;
}

struct Geometry { uint32_t prim=6; std::vector<uint16_t> indices; };
const char* Decode(const Candidate& c, uint32_t m, gpu::State& s, Geometry& g, uint32_t part_index=~0u) {
    if (!Range(m,0xb0)) return "invalid-mesh";
    if (c.piece!=R32(c.record+0x14) || !Range(R32(c.record+0x1c),64) ||
        std::memcmp(c.world.data(),HostPtr(R32(c.record+0x1c)),64)) return "changed-map-input";
    uint32_t parts=R32(c.piece+8);
    if (parts>4096 || !Range(c.piece,0x90+parts*0x20)) return "part-table";
    if (part_index==~0u) {
        for (uint32_t i=0;i<parts;++i) if (R32(c.piece+0x94+i*0x20)==m) {
            if (part_index!=~0u) return "ambiguous-native-part";
            part_index=i;
        }
    }
    if (part_index>=parts || R32(c.piece+0x94+part_index*0x20)!=m) return "unknown-part";
    uint32_t override=R32(c.record+0x18), links=0;
    while (override) {
        if (++links>1024 || !Range(override,0x14)) return "invalid-override-list";
        const uint32_t index=R32(override);
        if (index==~0u || index==part_index) return "applicable-override";
        override=R32(override+0x10);
    }
    if (Float(c.record+0x24)!=1.f) return "fade";
    if (R32(m+0x50)) return "material-script";
    if (R32(m+0x34)) return "vertex-blend-material";
    if (!R32(m+0x1c)) return "disabled-geometry";
    const uint32_t vb=R32(m+4), stages=R32(m+8), lit=R32(m+0x20), type=R32(m+0x10);
    if (!Range(vb,0x1c) || stages>4 || !Range(m,(lit?0xb0:0x60)+stages*0x40)) return "invalid-material";
    if (R32(vb)&1) return "programmable-material";
    s.vs_handle=R32(vb); s.vs.reset();
    s.streams[0]={R32(vb+8),R32(vb+0x10)};
    bool dynamic=false;
    uint32_t item=R32(c.record+0x3c); links=0;
    while (item) {
        if (++links>1024 || !Range(item,0x2c)) return "invalid-dynamic-list";
        if (R32(item+4)==vb+8) {
            s.streams[0].vb=item+12*(1+(R32(0xD21734)&1)); dynamic=true;
            if (!Range(R32(s.streams[0].vb+4)|0x80000000u,R32(item+0x24))) return "invalid-dynamic-data";
            break;
        }
        item=R32(item+0x28);
    }
    if (!dynamic && R32(vb+4)) return "unowned-dynamic-buffer";
    if (!Range(s.streams[0].vb,12) || !s.streams[0].stride || s.streams[0].stride>256) return "invalid-stream";
    s.base_vertex=0;
    s.transforms[256]=c.world; s.transforms[2]=c.view; s.transforms[3]=c.projection;
    s.rs[gpu::kRsLighting]=lit;
    s.rs[gpu::kRsFogEnable]=R32(m+0x24) && R32(0x44B3C0);
    s.rs[gpu::kRsCullMode]=R32(m+0x30); s.rs[gpu::kRsVertexBlend]=R32(m+0x34);
    s.rs[gpu::kRsStencilEnable]=R32(m+0x40); s.rs[gpu::kRsZEnable]=1;
    s.simple[gpu::kMBlendEnable/4]=R32(m+0x28); s.simple[gpu::kMZWriteEnable/4]=R32(m+0x2c);
    s.simple[gpu::kMSrcBlend/4]=R32(m+0x38); s.simple[gpu::kMDestBlend/4]=R32(m+0x3c);
    s.simple[gpu::kMStencilRef/4]=R32(m+0x44); s.simple[gpu::kMAlphaRef/4]=0;
    if (lit) {
        std::memcpy(s.material.data(),HostPtr(m+0x60),68);
        s.rs[gpu::kRsSpecularEnable]=R32(m+0xa4);
        s.rs[gpu::kRsDiffuseMaterialSource]=R32(m+0xa8); s.rs[gpu::kRsAmbientMaterialSource]=R32(m+0xac);
        if (!Lights(c,s)) return "unsupported-lights";
    }
    for (uint32_t i=0;i<stages;++i) {
        const uint32_t t=m+(lit?0xb0:0x60)+i*0x40;
        if (R32(t+0x38) || R32(t+0x3c)) return "texture-transform";
        s.textures[i]=R32(t+4);
        for (uint32_t j=0;j<8;++j) s.tss[i][gpu::kTssColorOp+j]=R32(t+0x10+j*4);
        s.tss[i][gpu::kTssMipLodBias]=R32(t+0x30);
        s.tss[i][gpu::kTssTextureTransformFlags]=R32(t+0x38); s.tss[i][gpu::kTssTexCoordIndex]=R32(t+0x3c);
        s.tss[i][gpu::kTssMinFilter]=2; s.tss[i][gpu::kTssMagFilter]=2; s.tss[i][gpu::kTssMipFilter]=1;
    }
    for (uint32_t i=stages;i<4;++i) s.textures[i]=0;
    if (stages<4) s.tss[stages][gpu::kTssColorOp]=s.tss[stages][gpu::kTssAlphaOp]=1;
    if (type==1 || type==2) {
        uint32_t data=0, n=R32(m+0x18)>>1;
        if (type==1) { uint32_t p=R32(m+0x14); if (!Range(p,8)) return "invalid-index-buffer"; data=R32(p+4)+12; }
        else {
            uint32_t p=R32(vb+0x18); if (!Range(p,8)) return "invalid-index-buffer";
            data=R32(p+4)+R32(m+0x14);
        }
        if (!n || n>1048576 || !Range(data,n*2)) return "invalid-indices";
        g.indices.resize(n); std::memcpy(g.indices.data(),HostPtr(data),n*2);
    } else if (type==0) {
        const uint32_t pb=R32(m+0x14);
        if (!Range(pb,16)) return "invalid-push-buffer";
        const uint32_t data=R32(pb+4)|0x80000000u, bytes=R32(pb+12);
        if (bytes<4 || bytes>8*1024*1024 || !Range(data,bytes)) return "invalid-push-data";
        bool begun=false, ended=false;
        for (uint32_t off=0;off<bytes-4;) {
            const uint32_t header=R32(data+off), method=header&0x1ffc, n=(header>>18)&0x7ff;
            if (!n || (header&0xa0030003u) || uint64_t(off)+4+4*n>bytes-4) return "push-control";
            if (method==0x17fc && n==1) {
                uint32_t value=R32(data+off+4);
                if (value==6 && !begun && !ended) begun=true;
                else if (!value && begun) { begun=false; ended=true; }
                else return "push-primitive";
            } else if ((method==0x1800 || method==0x1808) && begun) {
                for (uint32_t i=0;i<n;++i) {
                    const uint32_t value=R32(data+off+4+4*i);
                    if (method==0x1808 && value>65535) return "push-index-width";
                    g.indices.push_back(uint16_t(value));
                    if (method==0x1800) g.indices.push_back(uint16_t(value>>16));
                }
            } else return "push-method";
            off+=4+4*n;
        }
        if (begun || !ended || g.indices.empty()) return "push-incomplete";
    } else return "geometry-type";
    return nullptr;
}

void Native(const gpu::State& s, uint32_t prim, uint32_t count, const uint8_t* indices) {
    if (!Compare() || group==~0u || !base || !mesh || !indices) return;
    for (const auto& c:candidates) {
        if (c.group!=group || c.record!=node_record) continue;
        gpu::State decoded=*base; Geometry geometry;
        if (Decode(c,mesh,decoded,geometry)) return;
        // Compare only state read by fixed-function draws; inactive light slots
        // and unused texture-stage values deliberately retain their native bytes.
        bool same=prim==geometry.prim && count==geometry.indices.size() &&
            !std::memcmp(indices,geometry.indices.data(),count*2) && s.vs_handle==decoded.vs_handle &&
            s.streams[0].vb==decoded.streams[0].vb && s.streams[0].stride==decoded.streams[0].stride &&
            s.transforms[2]==decoded.transforms[2] && s.transforms[3]==decoded.transforms[3] &&
            s.transforms[256]==decoded.transforms[256] && s.textures==decoded.textures;
        std::string why;
        auto diff=[&](bool ok,const char* field) { if (!ok) { same=false; why+=field; why+=' '; } };
        diff(s.ps==decoded.ps,"ps");
        for (uint32_t mth: {gpu::kMBlendEnable,gpu::kMZWriteEnable,gpu::kMSrcBlend,gpu::kMDestBlend,
             gpu::kMStencilRef,gpu::kMAlphaRef,gpu::kMAlphaTestEnable,gpu::kMAlphaFunc,gpu::kMZFunc,
             gpu::kMColorWriteEnable,gpu::kMStencilWriteMask,gpu::kMStencilFunc,gpu::kMStencilMask,
             gpu::kMStencilZFail,gpu::kMStencilPass,gpu::kMBlendOp}) if (s.simple[mth/4]!=decoded.simple[mth/4]) {
                 char field[80]; std::snprintf(field,sizeof field,"simple-%x:%x/%x",mth,s.simple[mth/4],decoded.simple[mth/4]); diff(false,field);
             }
        for (auto r:{gpu::kRsLighting,gpu::kRsFogEnable,gpu::kRsCullMode,gpu::kRsVertexBlend,gpu::kRsStencilEnable,
             gpu::kRsZEnable,gpu::kRsFrontFace,gpu::kRsFillMode,gpu::kRsStencilFail}) diff(s.rs[r]==decoded.rs[r],"rs");
        for (uint32_t i=0;i<R32(mesh+8);++i) diff(s.tss[i]==decoded.tss[i],"tss");
        if (s.rs[gpu::kRsLighting]) {
            diff(s.material==decoded.material,"material"); diff(s.light_enable==decoded.light_enable,"light-enable");
            diff(s.rs[gpu::kRsAmbient]==decoded.rs[gpu::kRsAmbient],"ambient");
            for (uint32_t i=0;i<8;++i) if (s.light_enable&(1u<<i)) {
                for (uint32_t j=0;j<26;++j) if (j!=4 && j!=8 && j!=12 && (s.lights[i][0]==2 || (j!=20 && j<24))) {
                    float a,b; std::memcpy(&a,&s.lights[i][j],4); std::memcpy(&b,&decoded.lights[i][j],4);
                    diff(s.lights[i][j]==decoded.lights[i][j] || (std::isfinite(a)&&std::isfinite(b)&&std::abs(a-b)<0.000001f),"light");
                }
            }
        }
        if (same) ++validated;
        else {
            ++mismatches;
            static unsigned logged=0;
            if (logged++<16) std::fprintf(stderr,"[vr-vis-compare] frame=%u group=%u bucket=%u record=%08x mesh=%08x mismatch=%s geometry=%u/%u\n",
                frame,group,bucket,c.record,mesh,why.c_str(),count,unsigned(geometry.indices.size()));
        }
        return;
    }
}

void PreparePending() {
    pending.clear(); next_extra=0;
    if (bucket>=5 || group>=32 || !base || !g_backend) return;
    for (size_t ci=0;ci<candidates.size();++ci) {
        const auto& c=candidates[ci];
        if (c.group!=group) continue;
        const uint32_t n=R32(c.piece+8);
        if (n>4096 || !Range(c.piece,0x90+n*0x20)) { ++omitted["part-table"]; continue; }
        const uint32_t mask=kernel::R8(c.piece+0x11);
        const bool split=kernel::R8(c.piece+0x12)!=0 && mask!=2;
        for (uint32_t i=0;i<n;++i) {
            const uint32_t p=c.piece+0x90+i*0x20;
            const uint32_t cls=kernel::R8(p+1);
            uint32_t pass;
            if (mask==2) pass=1;
            else if (!split || (cls&2)) {
                if (!(mask&cls) || (cls!=1 && cls!=2 && cls!=4 && cls!=8 && cls!=16)) continue;
                if (split && cls!=2) continue;
                pass=cls==2?1:cls==8?3:cls==4?2:cls==16?4:0;
            } else pass=(cls&8)?3:cls==4?2:cls==16?4:0;
            if (pass!=bucket) continue;
            // An absent queue node can also mean a native capacity limit.
            // Only replace an actual frustum rejection, never that limit.
            if (c.native_visible && (!split || (cls&2) || i>=c.children.size() || c.children[i]!=1)) continue;
            if (pass==3 && kernel::R8(c.piece+0x13)) { ++omitted["special-depth-companion"]; continue; }
            float priority=pass==1 || pass==3 ? c.depth : float(kernel::R8(p+2));
            if (split && pass==3) {
                float world[3];
                const float scale=c.scale;
                for (int j=0;j<3;++j) world[j]=c.world[12+j]+scale*(Float(p+0x10)*c.world[j]+
                    Float(p+0x14)*c.world[4+j]+Float(p+0x18)*c.world[8+j]);
                priority=world[0]*c.view[2]+world[1]*c.view[6]+world[2]*c.view[10]+c.view[14];
            } else if (!split && pass!=1 && pass!=3) {
                for (uint32_t j=0;j<i;++j) if (kernel::R8(c.piece+0x91+j*0x20)==cls) {
                    priority=float(kernel::R8(c.piece+0x92+j*0x20)); break;
                }
            }
            if (!std::isfinite(priority)) { ++omitted["nonfinite-priority"]; continue; }
            pending.push_back({ci,i,priority,c.native_visible?c.child_insertion[i]:c.insertion});
        }
    }
    std::stable_sort(pending.begin(),pending.end(),[](const auto& a,const auto& b) {
        if (a.priority==b.priority) return a.insertion<b.insertion;
        return bucket==3 ? a.priority>b.priority : a.priority<b.priority;
    });
}
void EmitBefore(float priority,bool end,uint32_t node) {
    static FILE* native=AuditPath()?std::fopen((std::string(AuditPath())+".native").c_str(),"w"):nullptr;
    static FILE* widened=AuditPath()?std::fopen((std::string(AuditPath())+".wide").c_str(),"w"):nullptr;
    const bool audit=audit_on;
    auto audit_start=std::chrono::steady_clock::now();
    const Snapshot before=audit?Take():Snapshot{};
    if (audit) audit_ms+=std::chrono::duration<double,std::milli>(std::chrono::steady_clock::now()-audit_start).count();
    const uint32_t old_extras=extras;
    while (next_extra<pending.size()) {
        const auto& next=pending[next_extra];
        if (!end) {
            if (next.priority==priority) {
                // The native pool is monotonic. Its next free address at the
                // rejected test preserves FIFO order without taking a slot.
                if (next.insertion<0x950A78 || next.insertion>=0x954678) {
                    ++omitted["overflow-priority-tie"]; ++next_extra; continue;
                }
                if (node>=0x950A78 && node<0x954678 && next.insertion>node) break;
            } else if (!(bucket==3 ? next.priority>priority : next.priority<priority)) break;
        }
        ++next_extra;
        const auto& c=candidates[next.candidate];
        if (c.view!=base->transforms[2] || c.projection!=base->transforms[3]) {
            ++omitted["callback-camera"]; continue;
        }
        const uint32_t p=c.piece+0x90+next.part*0x20, m=R32(p+4);
        gpu::State state=*base; Geometry geometry;
        if (const auto* why=Decode(c,m,state,geometry,next.part)) { ++omitted[why]; continue; }
        gpu::VrBounds bounds;
        float norm=0;
        for (int r=0;r<3;++r) for (int j=0;j<3;++j) norm+=c.world[r*4+j]*c.world[r*4+j];
        auto sphere=[&](uint32_t address,std::array<float,4>& out) {
            const float scale=c.scale;
            for (int j=0;j<3;++j) out[j]=c.world[12+j]+scale*(Float(address)*c.world[j]+
                Float(address+4)*c.world[4+j]+Float(address+8)*c.world[8+j]);
            const float radius=Float(address+12)*scale;
            out[3]=radius<0?-1.f:radius*std::sqrt(norm);
        };
        sphere(p+0x10,bounds.sphere); sphere(c.piece+0x80,bounds.parent);
        const auto node=gpu::g_draw_node;
        gpu::g_draw_node=c.record;
        g_backend->RetainExtra(state,geometry.prim,uint32_t(geometry.indices.size()),
            reinterpret_cast<const uint8_t*>(geometry.indices.data()),bounds);
        gpu::g_draw_node=node;
        ++extras;
    }
    if (audit && extras!=old_extras) {
        audit_start=std::chrono::steady_clock::now();
        const Snapshot after=Take();
        auto write=[&](FILE* f,const Snapshot& s) {
            if (!f) return;
            std::fprintf(f,"%u %u %u %u",R32(0xD21734),group,bucket,extras);
            for (auto v:s.counts) std::fprintf(f," %08x",v);
            std::fprintf(f," %016llx %016llx\n",(unsigned long long)s.effects,(unsigned long long)s.lists);
        };
        write(native,before); write(widened,after);
        audit_ms+=std::chrono::duration<double,std::milli>(std::chrono::steady_clock::now()-audit_start).count();
    }
}
void Bucket(uint32_t render_group,uint32_t render_bucket,bool end) {
    if (!Enabled()) return;
    GuestCheck check(end ? "bucket-end" : "bucket-begin");
    CpuScope timing;
    if (!end) {
        // C6D00 dispatches group 4 from a group 0 bucket callback. Its buckets
        // must not discard the outer bucket's remaining VR-only packets.
        if (group!=~0u) buckets.push_back({group,bucket,mesh,node_record,std::move(base),std::move(pending),next_extra});
        group=render_group; bucket=render_bucket; frame=R32(0xD21734); mesh=node_record=0;
        pending.clear(); next_extra=0;
        RefreshBase();
        if (Widen()) PreparePending();
        return;
    }
    if (Widen() && base && g_backend) { RefreshBase(); EmitBefore(0,true); }
    group=bucket=~0u; node_record=0; base.reset();
    if (!buckets.empty()) {
        auto old=std::move(buckets.back()); buckets.pop_back();
        group=old.group; bucket=old.bucket; mesh=old.mesh; node_record=old.node_record;
        base=std::move(old.base); pending=std::move(old.pending); next_extra=old.next_extra;
    }
}
void FrameEnd() {
    AuditFrame(uint32_t(candidates.size()),extras);
    if (!Configured()) return;
    if (Enabled() && frame%120==0) {
        std::fprintf(stderr,"[vr-vis] frame=%u candidates=%zu decoded=%u mismatches=%u extra=%u cpu_ms=%.3f audit_checks=%u audit_changes=%u\n",
            frame,candidates.size(),validated,mismatches,extras,cpu_ms,checks_total,changes_total);
        for (const auto& [why,n]:omitted) std::fprintf(stderr,"[vr-vis-omitted] frame=%u reason=%s count=%u\n",frame,why.c_str(),n);
    }
    candidates.clear(); validated=mismatches=extras=0; omitted.clear(); cpu_ms=0;
    static const char* off=std::getenv("NGB_VR_VISIBILITY_OFF_FILE");
    if (off && Configured()) {
        FILE* f=std::fopen(off,"r");
        const bool now=f!=nullptr;
        if (f) std::fclose(f);
        if (now!=paused) {
            std::fprintf(stderr,"[vr-vis] frame=%u set %s\n",R32(0xD21734),now?"paused":"resumed");
            group=bucket=~0u; node_record=0; mesh=0; base.reset(); pending.clear(); next_extra=0; buckets.clear();
        }
        paused=now;
    }
}
}
