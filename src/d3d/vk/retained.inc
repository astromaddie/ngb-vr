// Included by backend.cpp only with NGB_VR. A retained draw owns the input
// assembler's consumed ranges and the exact texture versions it resolved.
struct VulkanBackend::RetainedDraw {
    Assembled assembly;
    std::array<std::vector<uint8_t>, 16> buffers;
    std::vector<uint8_t> indices;
    std::array<uint32_t, 16> guest_ranges{};
    bool assembled = false;
    bool extra = false;
    const char* omission = nullptr;
    VrBounds bounds;
    ngb::vr::NativeCamera native;
    bool primary = false, programmable = false, fixed_camera = false;
    bool program_camera = false, full_screen = false, untextured = false;
    uint64_t target = 0, depth_target = 0, program_hash = 0;
    uint32_t width = 0, height = 0;
    VertexPositionCapture position;
    float camera_error = 0;
    std::array<float,4> screen_offset{}, screen_scale{};
    uint32_t texture_modes = 0;
    bool pixel_programmable = false;
    // Round 7: a pretransformed draw's screen box, and which layer owns it.
    std::array<float,4> box{};   // x0, x1, y0, y1 in guest pixels
    bool has_box = false, stretched = false;
    uint8_t layer = 0;           // kLayerWorld, kLayerHud, kLayerScreenEffect, kLayerVeil, kLayerFade
    const char* layer_reason = "";
    // Round 8: a full-screen draw's blending, and its colour when every vertex has
    // the same one and nothing else colours it (untextured source-over).
    bool blended = false, uniform = false;
    uint32_t argb = 0;
    VkPipeline pipeline = VK_NULL_HANDLE;
    PipeKey pipeline_key{};
    // Where the left eye put this draw's vertices and indices in the eye ring,
    // so the right eye of the same display frame draws from them too.
    VkBuffer eye_ring = VK_NULL_HANDLE;
    uint32_t eye_epoch = 0;
    int eye_slot = -1;
    VkDeviceSize eye_voff[16] = {}, eye_ioff = 0;
    struct Binding {
        Image image;             // immutable resolved texture, including its palette and pack version
        TextureDesc desc{};
        TexInfo info{};
        uint64_t target = 0;      // target dependencies are evaluated in the replay's own namespace
        bool from_target = false;
        bool invalidated = false;
    } textures[4];
    int compact = 0, shaped = 0, quick_frozen = 0;
    int glow = 0;
    GlowFootprintValues footprint;
    double aspect = 4.0 / 3.0;

    void Capture(const Assembled& a) {
        assembly = a;
        for (size_t i = 0; i < a.buffer_count; ++i)
            if (a.buffers[i].src && a.buffers[i].bytes) {
                buffers[i].assign(a.buffers[i].src, a.buffers[i].src + a.buffers[i].bytes);
                uintptr_t guest = uintptr_t(a.buffers[i].src) - uintptr_t(g_xbox_mem_offset);
                if (guest >= 0x80000000ull && guest + a.buffers[i].bytes <= 0x88000000ull)
                    guest_ranges[i] = uint32_t(guest);
            }
        if (a.index_src && a.index_count) {
            const auto* p = static_cast<const uint8_t*>(a.index_src);
            indices.assign(p, p + size_t(a.index_count) * (a.index16 ? 2 : 4));
        }
        assembled = true;
    }
    void Restore(Assembled& a) const {
        a = assembly;
        for (size_t i = 0; i < a.buffer_count; ++i)
            a.buffers[i].src = buffers[i].empty() ? nullptr : buffers[i].data();
        a.index_src = indices.empty() ? nullptr : indices.data();
    }
};

enum : uint8_t { kLayerWorld = 0, kLayerHud = 1, kLayerScreenEffect = 2, kLayerVeil = 3, kLayerFade = 4 };

struct VulkanBackend::Retained : RetainedFrame {
    RetainedHistory baseline;
    std::deque<RetainedDraw> draws;
    Surface front;
    ngb::vr::NativeCamera camera;
    bool has_camera = false;
    std::set<uint64_t> scene_targets;
    std::vector<std::pair<uint64_t,uint64_t>> copies;
    uint64_t camera_hash = 0;
    Image reference;
    uint32_t present = 0;
    uint64_t baseline_hash = 0;
    unsigned replays = 0;
    uint64_t query_signature = 0;
    bool query_active = false;
    double query_pixels = 0;
    int glow = 0;
    GlowFootprintValues footprint;
    bool covered = false;        // an opaque full-screen picture after the last world draw
    // 2026-12-02: a cinema frame's depth read, pending until its submission is done.
    VkBuffer probe = VK_NULL_HANDLE;
    VmaAllocation probe_memory = nullptr;
    const uint8_t* probe_data = nullptr;
    VkFence probe_fence = VK_NULL_HANDLE;
    VkFormat probe_format = VK_FORMAT_UNDEFINED;
    bool probe_done = false;
    ngb::vr::CinemaDepth cinema_depth;
};

// The cinema's depth grid: 48 by 32 single texels of the game's own depth.
constexpr uint32_t kProbeColumns = 48, kProbeRows = 32;

void VulkanBackend::CinemaProbe(Retained& frame) {
    uint64_t key = 0;
    for (const auto& draw : frame.draws)
        if (!draw.extra && draw.primary && draw.fixed_camera && draw.depth_target && draw.native.view == frame.camera.view) {
            key = draw.depth_target; break;
        }
    auto it = key ? targets_.find(key) : targets_.end();
    if (it == targets_.end()) return;
    Image& depth = it->second.img;
    static bool told = false;
    if (!depth.image || !depth.depth || depth.samples != 1 || depth.layout == VK_IMAGE_LAYOUT_UNDEFINED) {
        if (!told) std::fprintf(stderr, "[xr-cinema] no depth read: samples=%u layout=%d\n", depth.samples, int(depth.layout));
        told = true;
        return;
    }
    VkBufferCreateInfo bci{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
    bci.size = VkDeviceSize(kProbeColumns) * kProbeRows * 4;
    bci.usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT;
    VmaAllocationCreateInfo aci{};
    aci.usage = VMA_MEMORY_USAGE_AUTO;
    aci.flags = VMA_ALLOCATION_CREATE_HOST_ACCESS_RANDOM_BIT | VMA_ALLOCATION_CREATE_MAPPED_BIT;
    VmaAllocationInfo info;
    if (vmaCreateBuffer(vma_, &bci, &aci, &frame.probe, &frame.probe_memory, &info) != VK_SUCCESS) {
        frame.probe = VK_NULL_HANDLE;
        return;
    }
    frame.probe_data = static_cast<const uint8_t*>(info.pMappedData);
    Begin();
    EndRendering();
    const auto layout = depth.layout;
    Barrier(depth, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
    VkBufferImageCopy regions[kProbeColumns * kProbeRows]{};
    for (uint32_t r = 0; r < kProbeRows; ++r) for (uint32_t c = 0; c < kProbeColumns; ++c) {
        auto& region = regions[r * kProbeColumns + c];
        region.bufferOffset = VkDeviceSize(r * kProbeColumns + c) * 4;
        region.imageSubresource = {VK_IMAGE_ASPECT_DEPTH_BIT, 0, 0, 1};
        region.imageOffset = {int32_t((c * 2 + 1) * depth.w / (kProbeColumns * 2)), int32_t((r * 2 + 1) * depth.h / (kProbeRows * 2)), 0};
        region.imageExtent = {1, 1, 1};
    }
    d_.vkCmdCopyImageToBuffer(cmd_, depth.image, depth.layout, frame.probe, kProbeColumns * kProbeRows, regions);
    Barrier(depth, layout);
    // This frame's own submission (Present's EndFrame) signals this fence.
    frame.probe_fence = fence_;
    frame.probe_format = depth.format;
}

void VulkanBackend::CinemaProbeFree(Retained& frame) {
    if (!frame.probe) return;
    if (!frame.probe_done && frame.probe_fence) d_.vkWaitForFences(dev_, 1, &frame.probe_fence, VK_TRUE, 1000000000ull);
    vmaDestroyBuffer(vma_, frame.probe, frame.probe_memory);
    frame.probe = VK_NULL_HANDLE;
    frame.probe_memory = nullptr;
    frame.probe_data = nullptr;
}

bool VulkanBackend::RetainCinemaDepth(RetainedFrame& handle, ngb::vr::CinemaDepth& out) {
    auto& frame = static_cast<Retained&>(handle);
    if (!frame.probe_done) {
        if (!frame.probe || d_.vkGetFenceStatus(dev_, frame.probe_fence) != VK_SUCCESS) return false;
        frame.probe_done = true;
        vmaInvalidateAllocation(vma_, frame.probe_memory, 0, VK_WHOLE_SIZE);
        // D3D's row-vector projection: d = (z P10 + P14) / (z P11 + P15).
        const auto& p = frame.camera.projection;
        float depths[kProbeColumns * kProbeRows];
        uint8_t central[kProbeColumns * kProbeRows];
        for (uint32_t i = 0; i < kProbeColumns * kProbeRows; ++i) {
            float d;
            if (frame.probe_format == VK_FORMAT_D24_UNORM_S8_UINT) {
                uint32_t v; std::memcpy(&v, frame.probe_data + size_t(i) * 4, 4);
                d = float(v & 0xFFFFFFu) / 16777215.0f;
            } else std::memcpy(&d, frame.probe_data + size_t(i) * 4, 4);
            const float below = d * p[11] - p[10];
            depths[i] = d >= 1.0f - 2.0f / 16777215.0f ? std::numeric_limits<float>::infinity() :
                std::abs(below) > 1e-12f ? (p[14] - d * p[15]) / below : -1.0f;
            const uint32_t c = i % kProbeColumns, r = i / kProbeColumns;
            central[i] = c >= kProbeColumns / 5 && c < kProbeColumns * 4 / 5 && r >= kProbeRows / 6 && r < kProbeRows * 5 / 6;
        }
        frame.cinema_depth = ngb::vr::cinemaDepthFrom(depths, central, kProbeColumns * kProbeRows);
        static unsigned told = 0;
        if (told++ % 60 == 0)
            std::fprintf(stderr, "[xr-cinema] depth frame=%u shot=%u near=%.3f subject=%.3f far=%.3f sky=%d samples=%u planes=%.3f..%.3f\n",
                frame.present, frame.shot, frame.cinema_depth.nearUnits, frame.cinema_depth.subjectUnits,
                frame.cinema_depth.farUnits, int(frame.cinema_depth.farIsSky), frame.cinema_depth.samples,
                -p[14] / p[10], (p[14] - p[15]) / (p[11] - p[10]));
        CinemaProbeFree(frame);
    }
    out = frame.cinema_depth;
    return out.valid;
}

void VulkanBackend::RetainExtra(const State& s, uint32_t prim, uint32_t count,
                                const uint8_t* indices, const VrBounds& bounds) {
    if (retained_replay_) { Draw(s,prim,0,count,indices); return; }
    if (!retaining_) return;
    retaining_->draws.emplace_back();
    auto& draw=retaining_->draws.back();
    draw.extra=true; draw.bounds=bounds;
    // Preparation never draws, updates a visibility query, classifies a target,
    // or changes its history. Target textures need an explicit pass decoder.
    auto rt=targets_.find(uint64_t(s.rt.data)<<1);
    auto ds=targets_.find(uint64_t(s.zs.data)<<1|1);
    if (rt==targets_.end() || rt->second.gw<640 || rt->second.gh<448) { draw.omission="non-primary-target"; return; }
    for (auto header:s.textures) if (header) {
        TextureDesc desc{};
        if (!Describe(header,desc) || targets_.count(uint64_t(desc.data&0x7fffffffu)<<1) ||
            targets_.count(uint64_t(desc.data&0x7fffffffu)<<1|1)) { draw.omission="target-texture-or-invalid-header"; return; }
    }
    Assembled a;
    if (!Assemble(s,prim,0,count,indices,a)) { draw.omission="input-assembly"; return; }
    draw.Capture(a); draw.Restore(asm_);
    draw.compact=ngb_pc_setting(41); draw.shaped=ngb_pc_setting(42);
    draw.quick_frozen=ngb_quick_frozen(); draw.glow=gpu::GlowMode();
    draw.footprint=gpu::GlowFootprint(); draw.aspect=draw.footprint.aspect;
    retained_draw_=&draw;
    CaptureEyeDraw(s,&rt->second,ds==targets_.end()?nullptr:&ds->second);
    TexInfo info[4]{};
    for (int i=0;i<4;++i) {
        bool from_target=false;
        BindRetainedTexture(s,i,info[i],from_target);
        if (from_target) ngb_renderer_fatal("A VR-only map draw unexpectedly sampled a target.");
    }
    const auto key=MakePixelKey(s,info);
    draw.texture_modes=key.tex_modes; draw.pixel_programmable=key.programmable;
    retained_draw_=nullptr;
}

int VulkanBackend::GlowMode() const {
    if (retained_draw_) return retained_draw_->glow;
    return retained_replay_ ? retained_replay_->glow : gpu::GlowMode();
}
GlowFootprintValues VulkanBackend::GlowFootprint() const {
    if (retained_draw_) return retained_draw_->footprint;
    return retained_replay_ ? retained_replay_->footprint : gpu::GlowFootprint();
}
double VulkanBackend::SparkAspect() const {
    // A retained draw always supplies this; the free helper is declared later.
    return retained_draw_ ? retained_draw_->aspect : gpu::GlowFootprint().aspect;
}

bool VulkanBackend::InitRetainedSubmission() {
    VkCommandPoolCreateInfo pci{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
    pci.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
    pci.queueFamilyIndex = qfam_;
    VKCHECK(d_.vkCreateCommandPool(dev_, &pci, nullptr, &pool_));
    VkCommandBufferAllocateInfo cai{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
    cai.commandPool = pool_;
    cai.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
    cai.commandBufferCount = 2;
    VKCHECK(d_.vkAllocateCommandBuffers(dev_, &cai, cmds_));
    VkFenceCreateInfo fci{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
    for (auto& f : fences_) VKCHECK(d_.vkCreateFence(dev_, &fci, nullptr, &f));
    cmd_ = cmds_[0];
    fence_ = fences_[0];
    VkBufferCreateInfo bci{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
    bci.size = kRingSize;
    bci.usage = VK_BUFFER_USAGE_VERTEX_BUFFER_BIT | VK_BUFFER_USAGE_INDEX_BUFFER_BIT |
                VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_SRC_BIT;
    VmaAllocationCreateInfo aci{};
    aci.usage = VMA_MEMORY_USAGE_AUTO;
    aci.flags = VMA_ALLOCATION_CREATE_HOST_ACCESS_SEQUENTIAL_WRITE_BIT | VMA_ALLOCATION_CREATE_MAPPED_BIT;
    VmaAllocationInfo info;
    VKCHECK(vmaCreateBuffer(vma_, &bci, &aci, &ring_, &ring_mem_, &info));
    ring_cpu_ = static_cast<uint8_t*>(info.pMappedData);
    // This context has no visibility pools and can never write a guest report.
    VkPhysicalDeviceProperties properties;
    vkGetPhysicalDeviceProperties(phys_, &properties);
    ts_period_ns_ = properties.limits.timestampPeriod;
    VkQueryPoolCreateInfo qci{VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO};
    qci.queryType = VK_QUERY_TYPE_TIMESTAMP;
    qci.queryCount = 2;
    uint32_t count = 0;
    vkGetPhysicalDeviceQueueFamilyProperties(phys_, &count, nullptr);
    std::vector<VkQueueFamilyProperties> families(count);
    vkGetPhysicalDeviceQueueFamilyProperties(phys_, &count, families.data());
    if (qfam_ < count && families[qfam_].timestampValidBits)
        for (auto& p : ts_pool_) VKCHECK(d_.vkCreateQueryPool(dev_, &qci, nullptr, &p));
    return true;
}

void VulkanBackend::DestroyRetainedSubmission() {
    Submit();
    for (auto& pins : eye_pins_) pins.clear();
    eye_pinned_[0] = eye_pinned_[1] = nullptr;
    for (auto& r : graveyard_) {
        if (r.view) d_.vkDestroyImageView(dev_, r.view, nullptr);
        DestroyImage(r.img);
    }
    graveyard_.clear();
    for (auto& pools : set_pools_)
        for (auto p : pools) d_.vkDestroyDescriptorPool(dev_, p, nullptr);
    for (auto p : ts_pool_) if (p) d_.vkDestroyQueryPool(dev_, p, nullptr);
    for (auto f : fences_) if (f) d_.vkDestroyFence(dev_, f, nullptr);
    if (pool_) d_.vkDestroyCommandPool(dev_, pool_, nullptr);
    if (ring_) vmaDestroyBuffer(vma_, ring_, ring_mem_);
    static_cast<RetainedSubmission&>(*this) = {};
}

void VulkanBackend::CopyRetainedImage(Image& dst, Image& src) {
    dst = {};
    if (!src.image) return;
    const auto layout = src.layout;
    VkImageUsageFlags usage = (src.samples == 1 ? VK_IMAGE_USAGE_SAMPLED_BIT : 0) | VK_IMAGE_USAGE_TRANSFER_SRC_BIT |
        VK_IMAGE_USAGE_TRANSFER_DST_BIT | (src.depth ? VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT :
                                          VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT);
    if (!CreateImage(dst, src.format, src.w, src.h, src.layers, src.levels, src.depth,
                     src.layers == 6, usage, src.samples))
        ngb_renderer_fatal("Could not retain a render target.");
    if (layout == VK_IMAGE_LAYOUT_UNDEFINED) return;
    Barrier(src, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
    Barrier(dst, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
    for (uint32_t level = 0; level < src.levels; ++level) {
        VkImageCopy copies[2]{};
        copies[0].srcSubresource = copies[0].dstSubresource = {
            src.depth ? VK_IMAGE_ASPECT_DEPTH_BIT : VK_IMAGE_ASPECT_COLOR_BIT, level, 0, src.layers};
        copies[0].extent = {std::max(src.w >> level, 1u), std::max(src.h >> level, 1u), 1};
        copies[1] = copies[0];
        copies[1].srcSubresource.aspectMask = copies[1].dstSubresource.aspectMask = VK_IMAGE_ASPECT_STENCIL_BIT;
        d_.vkCmdCopyImage(cmd_, src.image, src.layout, dst.image, dst.layout, src.depth ? 2 : 1, copies);
    }
    Barrier(src, layout);   // canonical recording still sees exactly its previous layout
    Barrier(dst, layout);
}

void VulkanBackend::CloneRetainedHistory(RetainedHistory& dst, RetainedHistory& src) {
    Begin();
    EndRendering();
    dst = src;
    dst.targets_.clear();
    for (auto& [key, target] : src.targets_) {
        if (key & kReplayBits) continue;
        auto& copy = dst.targets_[key];
        copy = target;
        if (eye_frame_) {
            copy.eye_owner = eye_target_->eye + 1;
            copy.retained_generation = retained_replay_->present;
        }
        if (eye_frame_ && !eye_frame_->diagnosticIdentity && retained_replay_->scene_targets.count(key)) {
            // No canonical camera pixels enter an eye-dependent baseline.
            // Partial writes and attachment LOADs start from this cleared eye.
            copy.img = {}; copy.ms = {}; copy.fb = {};
            copy.drawn = copy.ms_stale = copy.split_due = false;
            copy.eye_dependent = true;
            const bool primary = target.gw >= 640 && target.gh >= 448;
            const auto width = primary ? eye_target_->width : target.img.w;
            const auto height = primary ? eye_target_->height : target.img.h;
            const auto usage = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT |
                (target.img.depth ? VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT : VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT);
            if (!CreateImage(copy.img, target.img.format, width, height, 1, 1, target.img.depth, false, usage) ||
                (target.samples > 1 && !CreateImage(copy.ms, target.img.format, width, height, 1, 1, target.img.depth,
                    false, usage, target.samples))) ngb_renderer_fatal("Could not allocate an eye target baseline.");
            continue;
        }
        CopyRetainedImage(copy.img, target.img);
        // An undefined image still needs its allocation and shape when first used.
        if (!copy.img.image) {
            const auto& img = target.img;
            if (!CreateImage(copy.img, img.format, img.w, img.h, 1, 1, img.depth, false,
                VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT |
                (img.depth ? VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT : VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT)))
                ngb_renderer_fatal("Could not retain an empty render target.");
        }
        CopyRetainedImage(copy.ms, target.ms);
        if (eye_frame_ && !eye_frame_->diagnosticIdentity) copy.fb = {};
        else CopyRetainedImage(copy.fb, target.fb);
    }
    if (eye_frame_ && !eye_frame_->diagnosticIdentity) {
        for (auto& image : dst.continuous_glow_) image = {};
        for (auto& image : dst.glow_soft_) image = {};
        dst.glow_avg_ = dst.quick_background_ = dst.quick_blur_ = dst.quick_full_ = {};
        for (auto& record : dst.continuous_record_) record = {};
        dst.glow_final_ = {}; dst.glow_stage_ = -1; dst.quick_blurred_ = false;
        return;
    }
    for (int i = 0; i < 3; ++i) CopyRetainedImage(dst.continuous_glow_[i], src.continuous_glow_[i]);
    for (int i = 0; i < 2; ++i) CopyRetainedImage(dst.glow_soft_[i], src.glow_soft_[i]);
    CopyRetainedImage(dst.glow_avg_, src.glow_avg_);
    CopyRetainedImage(dst.quick_background_, src.quick_background_);
    CopyRetainedImage(dst.quick_blur_, src.quick_blur_);
    CopyRetainedImage(dst.quick_full_, src.quick_full_);
}

void VulkanBackend::RetireRetainedHistory(RetainedHistory& h) {
    for (auto& [key, target] : h.targets_) {
        Retire(target.img);
        if (target.ms.image) Retire(target.ms);
        if (target.fb.image) Retire(target.fb);
    }
    h.targets_.clear();
    for (auto& image : h.continuous_glow_) if (image.image) Retire(image);
    for (auto& image : h.glow_soft_) if (image.image) Retire(image);
    for (auto* image : {&h.glow_avg_, &h.quick_background_, &h.quick_blur_, &h.quick_full_})
        if (image->image) Retire(*image);
}

std::unique_ptr<RetainedFrame> VulkanBackend::RetainBegin() {
    auto frame = std::make_unique<Retained>();
    frame->glow = gpu::GlowMode();
    frame->footprint = gpu::GlowFootprint();
    frame->present = presents_ + 1;
    static uint32_t from = std::getenv("NGB_VR_RETAIN_FROM") ?
        uint32_t(std::atoi(std::getenv("NGB_VR_RETAIN_FROM"))) : ~0u;
    if (const char* trigger = std::getenv("NGB_VR_RETAIN_TRIGGER")) {
        if (access(trigger, F_OK) == 0) {
            std::remove(trigger);
            from = frame->present;
        }
    }
    frame->check = std::getenv("NGB_VR_RETAIN_CHECK") && frame->present >= from && frame->present < from + 3;
    CloneRetainedHistory(frame->baseline, *this);
    if (frame->check) frame->baseline_hash = RetainedBaselineHash(*frame);
    retaining_ = frame.get();
    return frame;
}

// Round 7. The game draws its HUD in screen space on the primary target after
// the frame's last main-camera draw. Screen-space pieces before that are the
// 3D's (mist, spray), unless they repeat a HUD quad of the frame before, as the
// Karma figures do. Pieces that read a target or cover most of the screen are
// scene effects; full-screen layers stay eye veils. With no world camera the
// whole 2D screen goes to the layer, its fades included.
void VulkanBackend::ClassifyHud(Retained& frame) {
    ptrdiff_t last_world = -1;
    int fade_colour = -1;          // 0 black, 1 white
    float fade_clear = 1;          // what the shared fades leave of the picture
    auto fadeColour = [](uint32_t argb) {
        const int r = int(argb >> 16 & 255), g = int(argb >> 8 & 255), b = int(argb & 255);
        return std::max({r, g, b}) <= 8 ? 0 : std::min({r, g, b}) >= 247 ? 1 : -1;
    };
    for (size_t i = 0; i < frame.draws.size(); ++i) {
        const auto& draw = frame.draws[i];
        if (!draw.extra && draw.primary && (draw.fixed_camera || draw.program_camera) && frame.has_camera &&
            draw.native.view == frame.camera.view) last_world = ptrdiff_t(i);
    }
    std::vector<std::array<float,4>> boxes;
    bool stretched = false;
    std::map<const char*, unsigned> reasons;
    for (size_t i = 0; i < frame.draws.size(); ++i) {
        auto& draw = frame.draws[i];
        if (draw.extra || !draw.primary || draw.programmable || draw.fixed_camera) continue;
        bool reads = false;
        for (const auto& binding : draw.textures) reads |= binding.from_target;
        const float w = float(draw.width), h = float(draw.height);
        auto set = [&](uint8_t layer, const char* reason) { draw.layer = layer; draw.layer_reason = reason; ++reasons[reason]; };
        auto previous = [&] {
            for (const auto& b : hud_prev_boxes_)
                if (std::fabs(b[0]-draw.box[0]) <= 2 && std::fabs(b[1]-draw.box[1]) <= 2 &&
                    std::fabs(b[2]-draw.box[2]) <= 2 && std::fabs(b[3]-draw.box[3]) <= 2) return true;
            return false;
        };
        if (reads) set(draw.full_screen ? kLayerVeil : kLayerScreenEffect, draw.full_screen ? "full-eye-veil" : "reads-a-target");
        else if (!frame.has_camera) set(kLayerHud, "2d-screen-no-world");   // its fades and veils too: one flat screen
        else if (draw.full_screen && draw.untextured && draw.uniform && draw.blended && ptrdiff_t(i) > last_world &&
                 (fade_colour < 0 || fade_colour == fadeColour(draw.argb)) && fadeColour(draw.argb) >= 0) {
            // Round 8: the game's own fade over the world. One fade for every
            // layer: it leaves the eyes and darkens eyes, HUD and panels together.
            set(kLayerFade, "shared-fade");
            fade_colour = fadeColour(draw.argb);
            fade_clear *= 1.0f - float(draw.argb >> 24) / 255.0f;
        }
        else if (draw.full_screen && !draw.blended && ptrdiff_t(i) > last_world) {
            set(kLayerHud, "covers-the-world");   // a chapter card or an item's screen: the frame is a 2D screen
            frame.covered = true;
        }
        else if (draw.full_screen) set(kLayerVeil, "full-eye-veil");
        else if (draw.has_box && draw.box[1]-draw.box[0] >= w*0.85f && draw.box[3]-draw.box[2] >= h*0.75f)
            set(kLayerScreenEffect, "covers-the-screen");
        else if (ptrdiff_t(i) > last_world) set(kLayerHud, "after-last-world-draw");
        else if (draw.has_box && previous()) set(kLayerHud, "repeats-a-hud-quad");
        else set(kLayerScreenEffect, "before-last-world-draw");
        if (draw.layer == kLayerHud) {
            ++frame.hud_draws;
            stretched |= draw.stretched;
            if (draw.has_box && boxes.size() < 4096) boxes.push_back(draw.box);
        }
    }
    hud_prev_boxes_ = std::move(boxes);
    frame.fade_alpha = 1.0f - fade_clear;
    frame.fade_white = fade_colour == 1;
    frame.hud_generation = ++hud_generation_;
    frame.hud_aspect = stretched ? 16.0f / 9.0f : 4.0f / 3.0f;
    // Bow Crosshair (#228): the port's dot where arrows land, 1.2% of the height
    // right of and below the centre (the Strongbow's at the centre), 2.75% of
    // the height across. As angles through the native projection.
    // The picture arrives once, in a frame's QuickPeek; the flat presenter may
    // already have taken it into its pending copy.
    if (!qk_.crosshair_px.empty()) { hud_crosshair_px_ = qk_.crosshair_px; hud_crosshair_dirty_ = true; }
    else if (hud_crosshair_px_.empty() && !crosshair_pending_.empty()) { hud_crosshair_px_ = crosshair_pending_; hud_crosshair_dirty_ = true; }
    frame.crosshair = frame.has_camera && !hud_crosshair_px_.empty() ? qk_.crosshair : 0;
    const float y_scale = std::abs(frame.camera.projection[5]);
    if (frame.crosshair && y_scale > 0.01f) {
        const float offset = frame.crosshair == 2 ? 0.0f : 0.024f / y_scale;
        frame.aim_right_tan = offset;
        frame.aim_down_tan = offset;
        frame.crosshair_tan = 0.0275f / y_scale;
    } else frame.crosshair = 0;
    if (frame.present % 120 == 0) {
        std::fprintf(stderr, "[xr-hud] frame=%u hud=%u last_world=%td crosshair=%u aspect=%.4f", frame.present,
                     frame.hud_draws, last_world, unsigned(frame.crosshair), frame.hud_aspect);
        for (const auto& [reason, n] : reasons) std::fprintf(stderr, " %s=%u", reason, n);
        std::fprintf(stderr, "\n");
    }
}

void VulkanBackend::RetainSeal(RetainedFrame& handle, const Surface& front) {
    auto& frame = static_cast<Retained&>(handle);
    frame.front = front;
    // Shadow and reflection cameras keep their own passes. The main camera is
    // the fixed-function view responsible for most geometry on the front target.
    std::map<std::array<float, 16>, uint64_t> cameras;
    if (frame.present%120==0) {
        std::map<const char*,unsigned> omitted;
        for (const auto& draw:frame.draws) if (draw.extra && draw.omission) ++omitted[draw.omission];
        for (const auto& [reason,n]:omitted)
            std::fprintf(stderr,"[vr-vis-backend-omitted] frame=%u reason=%s count=%u\n",frame.present,reason,n);
    }
    for (const auto& draw : frame.draws) if (!draw.extra && draw.primary && draw.fixed_camera)
        cameras[draw.native.view] += std::max(draw.assembly.vertex_count, draw.assembly.index_count);
    uint64_t most = 0;
    for (const auto& draw : frame.draws) if (!draw.extra && draw.primary && draw.fixed_camera && cameras[draw.native.view] > most) {
        most = cameras[draw.native.view]; frame.camera = draw.native; frame.has_camera = true;
    }
    for (const auto& draw : frame.draws)
        frame.camera_hash = Hash(&draw.native, sizeof draw.native, frame.camera_hash);
    ClassifyHud(frame);
    frame.camera_view = frame.camera.view;
    frame.camera_projection = frame.camera.projection;
    // Round 8: how the headset presents this frame, from the producer's own
    // state as the frame was drawn (QuickPeek) and what the frame holds.
    frame.producer = qk_.vr_scene;
    frame.camera_record = qk_.vr_camera;
    frame.world = frame.has_camera && !frame.covered;
    if (frame.producer & kVrSceneMovie) frame.present_as = kPresentMovie;
    else if ((frame.producer & kVrSceneMenu) || (pk_.screen & 1)) frame.present_as = kPresentPanel;
    else if (!frame.world) frame.present_as = kPresentPanel;
    else if ((frame.producer & kVrSceneEvent) && !(frame.producer & kVrScenePlay)) frame.present_as = kPresentCinema;
    else frame.present_as = kPresentWorld;
    {
        // A camera cut: the main camera jumps or turns more than a 60 Hz step
        // allows, or the frame changes how it's presented. Nothing in the eye
        // context carries history across frames; the mark is for the log and
        // for any later interpolation, which must never blend across it.
        bool cut = !frame.world || !seal_world_ || frame.present_as != seal_present_;
        if (!cut) {
            const auto& a = frame.camera.view; const auto& b = seal_camera_.view;
            float turn = 0, move = 0;
            for (int r = 0; r < 3; ++r) for (int c = 0; c < 3; ++c) turn = std::max(turn, std::abs(a[r*4+c] - b[r*4+c]));
            for (int c = 0; c < 3; ++c) move = std::max(move, std::abs(a[12+c] - b[12+c]));
            cut = turn > 0.35f || move > 1.5f;
        }
        frame.cut = cut;
        if (cut && frame.world) ++seal_cuts_;
        if (cut) ++seal_shot_;
        frame.shot = seal_shot_;
        seal_world_ = frame.world; seal_present_ = frame.present_as; seal_camera_ = frame.camera;
        static uint8_t told = 255;
        if (ngb_vr_enabled() && (frame.present_as != told || frame.present % 120 == 0))
            std::fprintf(stderr, "[xr-scene] frame=%u present=%u producer=%x camera_record=%d world=%d covered=%d menu_peek=%u cuts=%llu fade=%.3f/%u\n",
                frame.present, frame.present_as, frame.producer, frame.camera_record, int(frame.world), int(frame.covered),
                unsigned(pk_.screen), (unsigned long long)seal_cuts_, frame.fade_alpha, unsigned(frame.fade_white));
        told = frame.present_as;
    }
    // Dependence follows actual resolved inputs, including copies. Light-space
    // shadow and data producers don't become eye-dependent just because a world
    // draw samples them; only the consumer inherits a scene input's camera.
    for (const auto& [key, target] : frame.baseline.targets_)
        if (target.eye_dependent || (target.gw >= 640 && target.gh >= 448)) frame.scene_targets.insert(key);
    for (const auto& draw : frame.draws)
        if (draw.primary || ((draw.fixed_camera || draw.program_camera) && frame.has_camera && draw.native.view == frame.camera.view)) {
            frame.scene_targets.insert(draw.target);
            if (draw.depth_target) frame.scene_targets.insert(draw.depth_target);
        }
    bool changed = true;
    while (changed) {
        changed = false;
        for (const auto& draw : frame.draws) for (const auto& binding : draw.textures)
            if (binding.from_target && frame.scene_targets.count(binding.target))
                changed |= frame.scene_targets.insert(draw.target).second;
        for (const auto& [src, dst] : frame.copies)
            if (frame.scene_targets.count(src)) changed |= frame.scene_targets.insert(dst).second;
    }
    for (auto& [key, target] : targets_) if (!(key & kReplayBits))
        target.eye_dependent = frame.scene_targets.count(key) != 0;
    if (frame.present_as == kPresentCinema && frame.has_camera) CinemaProbe(frame);
    if (ngb_vr_enabled() && frame.present % 120 == 0)
        std::fprintf(stderr, "[xr] native camera frame=%u available=%d groups=%zu vertices=%llu projection=%g,%g,%g,%g\n",
            frame.present, frame.has_camera, cameras.size(), (unsigned long long)most,
            frame.camera.projection[0], frame.camera.projection[5], frame.camera.projection[10], frame.camera.projection[14]);
    const char* freeze = std::getenv("NGB_VR_FREEZE_FILE");
    static const bool keep_reference = std::getenv("NGB_VR_CAPTURE_DIR") != nullptr;
    // A panel shows the game's own picture, exactly as the flat game does.
    if (frame.check || (freeze && access(freeze, F_OK) == 0) || keep_reference ||
        frame.present_as == kPresentPanel || frame.present_as == kPresentMovie) {
        auto* target = EnsureTarget(front, false);
        if (target) CopyRetainedImage(frame.reference, target->img);
    }
    if (frame.check) {
        if (std::getenv("NGB_VR_RETAIN_EVICT")) {
            // Exercise the real cache replacement/retirement path. Later
            // canonical draws upload fresh images at these same guest keys;
            // this frame must continue reading the versions it consumed.
            unsigned evicted = 0;
            for (const auto& draw : frame.draws) for (const auto& binding : draw.textures) {
                if (!binding.image.image) continue;
                auto texture = textures_.find(uint64_t(binding.desc.data) << 8 | binding.desc.format);
                if (texture != textures_.end() && texture->second.img.image == binding.image.image) {
                    Retire(texture->second.img);
                    textures_.erase(texture);
                    ++evicted;
                }
            }
            std::fprintf(stderr, "[retain] retirement stress frame=%u evicted=%u\n", frame.present, evicted);
        }
    }
    retaining_ = nullptr;
    retained_draw_ = nullptr;
}

// Round 6. The panel copies the frame at seal, before Present draws the Quick
// Menu's cards over it; they're drawn onto the copy here, once the frame's own
// quick menu state is in use (UseQuick), so the panel shows what the flat game does.
void VulkanBackend::RetainPanelQuick(RetainedFrame& handle) {
    auto& frame = static_cast<Retained&>(handle);
    if (frame.present_as != kPresentPanel || !frame.reference.image) return;
    if (!qk_.percent || qk_.layer.size() != size_t(NGB_QUICK_WIDTH) * NGB_QUICK_HEIGHT) return;
    EndRendering();
    QuickMenu(frame.reference);
    static unsigned told = 0;
    if (told++ % 120 == 0) std::fprintf(stderr, "[xr-scene] quick menu cards on the panel frame=%u\n", frame.present);
}

void VulkanBackend::RetainReplayBegin(RetainedFrame& handle) {
    auto& frame = static_cast<Retained&>(handle);
    // This completed frame's uploads and baseline were submitted by Present.
    // Suspend the next canonical command buffer without rotating its slot or
    // ending its render pass. Replay only reads immutable images on this queue.
    if (frame.check && vis_on_) Submit();   // finish the canonical query prefix for its numeric A/B check
    frame.query_active = vis_on_;
    frame.query_pixels = vis_sum_.count(vis_test_) ? vis_sum_.at(vis_test_) : 0;
    if (frame.check && frame.query_active) {
        retained_query_expected_[vis_test_] = uint32_t(std::lround(frame.query_pixels));
    }
    frame.query_signature = Hash(&vis_test_, sizeof vis_test_, vis_on_);
    for (int i = 0; i < 2; ++i) {
        for (const auto& query : vis_q_[i]) {
            frame.query_signature = Hash(&query.test, sizeof query.test, frame.query_signature);
            frame.query_signature = Hash(&query.div, sizeof query.div, frame.query_signature);
        }
        for (const auto& report : vis_end_[i]) {
            frame.query_signature = Hash(&report.first, sizeof report.first, frame.query_signature);
            frame.query_signature = Hash(&report.second, sizeof report.second, frame.query_signature);
        }
    }
    canonical_history_ = std::move(static_cast<RetainedHistory&>(*this));
    static_cast<RetainedHistory&>(*this) = {};
    std::swap(static_cast<RetainedSubmission&>(*this), other_submission_);
    if (!retained_submission_ready_) {
        if (!InitRetainedSubmission()) ngb_renderer_fatal("Could not create the replay submission context.");
        retained_submission_ready_ = true;
    }
    retained_replay_ = &frame;
    replay_ = true;
    retained_at_ = 0;
    Begin();
    // The pair's GPU time starts at its first replay: the HUD passes when the
    // layer is redrawn, else the left eye.
    if (!eye_frame_ || !xr_pair_open_) eye_gpu_before_ = gpu_ns_;
    if (eye_frame_) xr_pair_open_ = true;
    eye_camera_cached_ = false;
    // A display frame's passes all replay one frame: its images are pinned
    // once for the slot, not for each pass.
    if (eye_frame_ && (eye_pinned_[slot_] != &frame || eye_pinned_present_[slot_] != frame.present)) {
        eye_pinned_[slot_] = &frame;
        eye_pinned_present_[slot_] = frame.present;
        auto& pins = eye_pins_[slot_];
        auto pin = [&](const Image& image) { if (image.lifetime) pins.push_back(image.lifetime); };
        for (const auto& draw : frame.draws) for (const auto& binding : draw.textures) pin(binding.image);
        for (const auto& [key, target] : frame.baseline.targets_) {
            pin(target.img); pin(target.ms); pin(target.fb);
        }
        for (const auto& image : frame.baseline.continuous_glow_) pin(image);
        for (const auto& image : frame.baseline.glow_soft_) pin(image);
        for (const auto* image : {&frame.baseline.glow_avg_, &frame.baseline.quick_background_,
             &frame.baseline.quick_blur_, &frame.baseline.quick_full_}) pin(*image);
    }
    eye_stereo_ = eye_program_ = eye_screen_ = eye_other_ = 0;
    eye_program_drawn_ = eye_effects_ = eye_shared_ = eye_temporal_ = 0;
    eye_hud_ = eye_world_screen_ = 0;
    eye_written_.clear();
    CloneRetainedHistory(*this, frame.baseline);
    if (eye_frame_ && !eye_frame_->diagnosticIdentity) ClearEyeTargets(hud_pass_ == 1 ? 1.0f : 0.0f);
    // Layout transitions on baseline images belong to this queue, but their
    // contents never do. Every replay starts from a new colour/depth working set.
    bound_rt_ = bound_ds_ = draw_rt_ = nullptr;
    retained_draw_ = nullptr;
    if (frame.check) {
        uint64_t ranges = 0, changed_ranges = 0, textures = 0, changed_textures = 0, rebound = 0;
        for (const auto& draw : frame.draws) {
            for (size_t i = 0; i < draw.assembly.buffer_count; ++i) {
                if (!draw.guest_ranges[i]) continue;
                ++ranges;
                changed_ranges += std::memcmp(HostPtr(draw.guest_ranges[i]), draw.buffers[i].data(), draw.buffers[i].size()) != 0;
            }
            for (const auto& binding : draw.textures) {
                if (!binding.image.image) continue;
                ++textures;
                auto texture = textures_.find(uint64_t(binding.desc.data) << 8 | binding.desc.format);
                changed_textures += texture == textures_.end() || texture->second.img.image != binding.image.image;
                rebound += texture != textures_.end() && texture->second.img.image != binding.image.image;
            }
        }
        std::fprintf(stderr, "[retain] reuse frame=%u guest_ranges=%llu overwritten=%llu texture_bindings=%llu replaced=%llu rebound=%llu canonical_query=%d\n",
            frame.present, (unsigned long long)ranges, (unsigned long long)changed_ranges,
            (unsigned long long)textures, (unsigned long long)changed_textures, (unsigned long long)rebound, frame.query_active);
    }
}

void VulkanBackend::RetainReplayEnd() {
    const auto ending = std::chrono::steady_clock::now();
    auto& frame = *retained_replay_;
    // (checked once a display frame, after its last pass: hashing every
    // draw's camera after each of three passes added up in heavy views)
    if (!eye_frame_ || eye_target_->last) {
        uint64_t camera_hash = 0;
        for (const auto& draw : frame.draws) camera_hash = Hash(&draw.native, sizeof draw.native, camera_hash);
        if (camera_hash != frame.camera_hash) ngb_renderer_fatal("Replay changed its retained native camera snapshot.");
    }
    EndRendering();
    RetireRetainedHistory(*this);
    if (!eye_frame_ || eye_target_->last) EndFrame();
    // The frame's logical clock is immutable; retirement uses the eye context's
    // own completed submissions. Flat ownership checks drain synchronously.
    if (!eye_frame_) Submit();
    const auto submitted = std::chrono::steady_clock::now();
    if (!eye_frame_) {
        for (auto& retired : graveyard_) {
            if (retired.view) d_.vkDestroyImageView(dev_, retired.view, nullptr);
            DestroyImage(retired.img);
        }
        graveyard_.clear();
    } else if (eye_target_->last) {
        // Both eyes were submitted together. EndFrame waited the slot which is
        // about to be reused, so only that slot's immutable input leases end.
        eye_pins_[slot_].clear();
        eye_pinned_[slot_] = nullptr;
        xr_pair_open_ = false;
        ++eye_submission_serial_;
        const uint64_t gpu = gpu_ns_ - eye_gpu_before_;
        if (gpu) {
            eye_gpu_sum_ += gpu;
            eye_gpu_peak_ = std::max(eye_gpu_peak_, gpu);
            ++eye_gpu_samples_;
        }
        if (eye_submission_serial_ % 120 == 0 && eye_gpu_samples_) {
            std::fprintf(stderr, "[xr] gpu_pair samples=%llu mean_ms=%.3f max_ms=%.3f\n",
                (unsigned long long)eye_gpu_samples_, eye_gpu_sum_ / 1e6 / eye_gpu_samples_, eye_gpu_peak_ / 1e6);
            eye_gpu_sum_ = eye_gpu_peak_ = eye_gpu_samples_ = 0;
            std::fprintf(stderr, "[xr-interp] cpu_moved_meshes lerped=%llu not_found=%llu\n",
                (unsigned long long)vertex_swapped_, (unsigned long long)vertex_missed_);
            vertex_swapped_ = vertex_missed_ = 0;
        }
    }
    if (eye_frame_ && ++eye_count_ % 120 < 2) {
        std::fprintf(stderr, "[xr] eye=%u retained=%u stereo=%u skipped_program=%u skipped_2d=%u skipped_camera=%u identity=%d\n",
            eye_target_->eye, frame.present, eye_stereo_, eye_program_, eye_screen_, eye_other_,
            eye_frame_->diagnosticIdentity);
        std::fprintf(stderr, "[xr] coverage program=%u effects=%u shared=%u temporal_skipped=%u scene_targets=%zu hud=%u screen_effects=%u hud_pass=%d\n",
            eye_program_drawn_, eye_effects_, eye_shared_, eye_temporal_, frame.scene_targets.size(), eye_hud_, eye_world_screen_, hud_pass_);
        std::fprintf(stderr, "[xr] finish_ms submit=%.3f retire=%.3f\n",
            std::chrono::duration<double,std::milli>(submitted-ending).count(),
            std::chrono::duration<double,std::milli>(std::chrono::steady_clock::now()-submitted).count());
    }
    std::swap(static_cast<RetainedSubmission&>(*this), other_submission_);
    static_cast<RetainedHistory&>(*this) = std::move(canonical_history_);
    replay_ = false;
    retained_replay_ = nullptr;
    retained_draw_ = nullptr;
    uint64_t signature = Hash(&vis_test_, sizeof vis_test_, vis_on_);
    for (int i = 0; i < 2; ++i) {
        for (const auto& query : vis_q_[i]) {
            signature = Hash(&query.test, sizeof query.test, signature);
            signature = Hash(&query.div, sizeof query.div, signature);
        }
        for (const auto& report : vis_end_[i]) {
            signature = Hash(&report.first, sizeof report.first, signature);
            signature = Hash(&report.second, sizeof report.second, signature);
        }
    }
    const double pixels = vis_sum_.count(vis_test_) ? vis_sum_.at(vis_test_) : 0;
    if (frame.check) std::fprintf(stderr, "[retain] query active=%d state_unchanged=%d test=%u prefix_before=%.3f prefix_after=%.3f\n",
                                 frame.query_active, signature == frame.query_signature, vis_test_, frame.query_pixels, pixels);
    if (signature != frame.query_signature) ngb_renderer_fatal("Replay changed a canonical visibility test.");
    if (pixels != frame.query_pixels) ngb_renderer_fatal("Replay changed the canonical query prefix.");
}

void VulkanBackend::RetainDiscard(std::unique_ptr<RetainedFrame> handle) {
    if (!handle) return;
    auto& frame = static_cast<Retained&>(*handle);
    if (retaining_ == &frame) retaining_ = nullptr;
    RetireRetainedHistory(frame.baseline);
    if (frame.reference.image) Retire(frame.reference);
    CinemaProbeFree(frame);
}

VkImageView VulkanBackend::BindRetainedTexture(const State& s, int stage, TexInfo& info, bool& from_target) {
    auto& binding = retained_draw_->textures[stage];
    if (retained_replay_) {
        info = binding.info;
        from_target = binding.from_target;
        if (binding.invalidated) {
            auto it = targets_.find(binding.target);
            if (it != targets_.end()) {
                Retire(it->second.img);
                if (it->second.ms.image) Retire(it->second.ms);
                if (it->second.fb.image) Retire(it->second.fb);
                targets_.erase(it);
            }
        }
        if (!from_target) return binding.image.view;
        auto it = targets_.find(binding.target);
        if (it == targets_.end()) ngb_renderer_fatal("A retained draw lost its render target input.");
        if (eye_frame_ && (it->second.eye_owner != eye_target_->eye + 1 ||
            it->second.retained_generation != retained_replay_->present))
            ngb_renderer_fatal("An eye sampled a target from another replay context.");
        return BindTargetTexture(it->second, binding.desc, info, from_target);
    }
    const uint32_t header = s.textures[size_t(stage)];
    if (header && Describe(header, binding.desc)) {
        binding.target = uint64_t(binding.desc.data & 0x7fffffffu) << 1 |
                         (Format(binding.desc.format).depth ? 1 : 0);
    }
    const bool had_target = targets_.count(binding.target) != 0;
    VkImageView view = BindTexture(s, stage, info, from_target);
    binding.info = info;
    binding.from_target = from_target;
    binding.invalidated = had_target && !targets_.count(binding.target);
    if (view && !from_target) {
        auto it = textures_.find(uint64_t(binding.desc.data) << 8 | binding.desc.format);
        if (it == textures_.end() || it->second.img.view != view)
            ngb_renderer_fatal("A retained draw lost its resolved texture version.");
        binding.image = it->second.img;
    }
    return view;
}

std::vector<uint8_t> VulkanBackend::ReadRetainedImage(Image& src, VkImageAspectFlagBits aspect) {
    if (!src.image || src.samples != 1 || src.layout == VK_IMAGE_LAYOUT_UNDEFINED) return {};
    const size_t bytes = size_t(src.w) * src.h * (aspect == VK_IMAGE_ASPECT_STENCIL_BIT ? 1 : 4);
    VkBufferCreateInfo bci{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
    bci.size = bytes;
    bci.usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT;
    VmaAllocationCreateInfo aci{};
    aci.usage = VMA_MEMORY_USAGE_AUTO;
    aci.flags = VMA_ALLOCATION_CREATE_HOST_ACCESS_RANDOM_BIT | VMA_ALLOCATION_CREATE_MAPPED_BIT;
    VkBuffer buffer;
    VmaAllocation memory;
    VmaAllocationInfo info;
    if (vmaCreateBuffer(vma_, &bci, &aci, &buffer, &memory, &info) != VK_SUCCESS)
        ngb_renderer_fatal("Could not read the retained-frame check.");
    Begin();
    const auto layout = src.layout;
    Barrier(src, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
    VkBufferImageCopy copy{};
    copy.imageSubresource = {aspect, 0, 0, 1};
    copy.imageExtent = {src.w, src.h, 1};
    d_.vkCmdCopyImageToBuffer(cmd_, src.image, src.layout, buffer, 1, &copy);
    Barrier(src, layout);
    Submit();   // diagnostic only; never used by normal eye rendering
    vmaInvalidateAllocation(vma_, memory, 0, bytes);
    auto* data = static_cast<uint8_t*>(info.pMappedData);
    std::vector<uint8_t> result(data, data + bytes);
    if (aspect == VK_IMAGE_ASPECT_DEPTH_BIT && src.format == VK_FORMAT_D24_UNORM_S8_UINT)
        for (size_t i = 3; i < result.size(); i += 4) result[i] = 0;   // X8 is not depth data
    vmaDestroyBuffer(vma_, buffer, memory);
    return result;
}

uint64_t VulkanBackend::RetainedBaselineHash(Retained& frame) {
    uint64_t hash = 0;
    auto image = [&](Image& img) {
        if (img.image && img.samples != 1)
            ngb_renderer_fatal("The retained baseline readback check needs MSAA 1.");
        auto bytes = ReadRetainedImage(img, img.depth ? VK_IMAGE_ASPECT_DEPTH_BIT : VK_IMAGE_ASPECT_COLOR_BIT);
        hash = Hash(bytes.data(), bytes.size(), hash);
        if (img.depth) {
            bytes = ReadRetainedImage(img, VK_IMAGE_ASPECT_STENCIL_BIT);
            hash = Hash(bytes.data(), bytes.size(), hash);
        }
    };
    std::map<uint64_t, Target*> ordered;
    for (auto& [key, target] : frame.baseline.targets_) ordered[key] = &target;
    for (auto [key, target] : ordered) {
        hash ^= key;
        image(target->img);
        image(target->fb);
        image(target->ms);
    }
    for (auto& img : frame.baseline.continuous_glow_) image(img);
    for (auto& img : frame.baseline.glow_soft_) image(img);
    image(frame.baseline.glow_avg_);
    image(frame.baseline.quick_background_);
    image(frame.baseline.quick_blur_);
    image(frame.baseline.quick_full_);
    return hash;
}

void VulkanBackend::RetainedPresent(const Surface& front) {
    auto& frame = *retained_replay_;
    frame.replays++;
    if (eye_frame_) {
        auto* target = EnsureTarget(front, false);
        if (!target) ngb_renderer_fatal("The retained eye has no front target.");
        if (hud_pass_ >= 0) HudPresent(*target);
        else if (eye_target_->eye == ngb::vr::kPanelEye) PanelPresent();
        else if (eye_target_->eye == ngb::vr::kFadeEye) FadePresent();
        else EyePresent(*target);
    }
    if (!frame.check) return;
    auto* target = EnsureTarget(front, false);
    if (!target || !frame.reference.image) ngb_renderer_fatal("No front image for the retained-frame check.");
    auto reference = ReadRetainedImage(frame.reference, VK_IMAGE_ASPECT_COLOR_BIT);
    auto replay = ReadRetainedImage(target->img, VK_IMAGE_ASPECT_COLOR_BIT);
    uint64_t changed = 0, absolute = 0;
    unsigned max_error = 0;
    if (reference.size() != replay.size()) ngb_renderer_fatal("Retained front size changed.");
    for (size_t i = 0; i < reference.size(); ++i) {
        unsigned difference = unsigned(std::abs(int(reference[i]) - int(replay[i])));
        changed += difference != 0;
        absolute += difference;
        max_error = std::max(max_error, difference);
    }
    uint64_t baseline = RetainedBaselineHash(frame);
    std::fprintf(stderr, "[retain] frame=%u replay=%u draws=%zu bytes=%zu changed=%llu mae=%.9f max=%u baseline=%016llx unchanged=%d\n",
        frame.present, frame.replays, frame.draws.size(), reference.size(), (unsigned long long)changed,
        reference.empty() ? 0 : double(absolute) / reference.size(), max_error,
        (unsigned long long)baseline, baseline == frame.baseline_hash);
    if (const char* dir = std::getenv("NGB_VR_RETAIN_DUMP")) {
        for (int i = 0; i < 2; ++i) {
            char path[1024];
            std::snprintf(path, sizeof path, "%s/retain-%u-%u-%s.ppm", dir, frame.present, frame.replays,
                          i ? "replay" : "canonical");
            if (FILE* file = std::fopen(path, "wb")) {
                std::fprintf(file, "P6\n%u %u\n255\n", target->img.w, target->img.h);
                const auto& pixels = i ? replay : reference;
                for (size_t p = 0; p < pixels.size(); p += 4) {
                    uint8_t rgb[] = {pixels[p + 2], pixels[p + 1], pixels[p]};
                    std::fwrite(rgb, 1, 3, file);
                }
                std::fclose(file);
            }
        }
    }
    if (changed) ngb_renderer_fatal("Retained identity replay differs from its canonical picture.");
    if (baseline != frame.baseline_hash) ngb_renderer_fatal("Replay changed its retained target baseline.");
}
