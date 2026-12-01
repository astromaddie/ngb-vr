// Included beside retained.inc. Only the eye context sees these state changes.
void VulkanBackend::CaptureEyeDraw(const State& s, Target* rt, Target* ds) {
    auto& draw = *retained_draw_;
    draw.native = {s.transforms[2], s.transforms[3]};
    draw.primary = rt && rt->gw >= 640 && rt->gh >= 448;
    draw.target = rt ? uint64_t(s.rt.data) << 1 : (uint64_t(s.zs.data) << 1 | 1);
    draw.depth_target = ds ? uint64_t(s.zs.data) << 1 | 1 : 0;
    draw.width = rt ? rt->gw : ds->gw; draw.height = rt ? rt->gh : ds->gh;
    draw.programmable = (s.vs_handle & 1) && s.vs && !s.vs->program.empty();
    draw.fixed_camera = !draw.programmable && !asm_.pretransformed &&
        std::abs(s.transforms[3][11]) > 0.5f && std::abs(s.transforms[3][15]) < 0.001f;
    draw.untextured = std::all_of(s.textures.begin(), s.textures.end(), [](auto t) { return t == 0; });
    if (draw.programmable) {
        draw.program_hash = Hash(s.vs->program.data(), s.vs->program.size() * 4) | 1;
        static std::map<uint64_t, VertexPositionCapture> analyzed;
        auto [it, added] = analyzed.try_emplace(draw.program_hash);
        if (added) it->second = AnalyzeVertexPosition(s.vs->program);
        draw.position = it->second;
        if (draw.position.screenOutputs && draw.position.screenOffsetConstant>=0 && draw.position.screenOffsetConstant<192 &&
            draw.position.screenScaleConstant>=0 && draw.position.screenScaleConstant<192) {
            draw.screen_offset=s.vsc[size_t(draw.position.screenOffsetConstant)];
            draw.screen_scale=s.vsc[size_t(draw.position.screenScaleConstant)];
        }
        const int base = draw.position.matrixConstant;
        if (base >= 0 && base + 3 < 192) {
            auto multiply = [](const auto& a, const auto& b) {
                std::array<float,16> out{};
                for (int r=0;r<4;++r) for (int c=0;c<4;++c) for (int k=0;k<4;++k)
                    out[r*4+c] += a[r*4+k]*b[k*4+c];
                return out;
            };
            const auto vp = multiply(draw.native.view, draw.native.projection);
            const auto wvp = multiply(s.transforms[256], vp);
            float error[2]{};
            bool finite = true;
            for (int r=0;r<4;++r) for (int c=0;c<4;++c) {
                const auto value = s.vsc[size_t(base+c)][r];
                finite &= std::isfinite(value) && std::isfinite(vp[r*4+c]) && std::isfinite(wvp[r*4+c]);
                error[0] = std::max(error[0], std::abs(value-vp[r*4+c]) / std::max(1.f,std::abs(value)));
                error[1] = std::max(error[1], std::abs(value-wvp[r*4+c]) / std::max(1.f,std::abs(value)));
            }
            draw.camera_error = std::min(error[0],error[1]);
            draw.program_camera = finite && draw.camera_error < 0.00002f && std::abs(draw.native.projection[11]) > 0.5f;
        }
    }
    if (asm_.pretransformed && !draw.programmable && !s.rs[kRsZEnable] &&
        asm_.vertex_count <= 6 && asm_.vertex_count >= 4) {
        const auto& e = asm_.elements[0];
        if (e.format == 2 && e.buffer < asm_.buffer_count) {
            const auto& b = asm_.buffers[e.buffer];
            float lo[2] = {1e30f,1e30f}, hi[2] = {-1e30f,-1e30f};
            if (b.stride && b.src && size_t(e.offset) + size_t(asm_.vertex_count-1)*b.stride+8 <= b.bytes) {
                for (uint32_t i=0;i<asm_.vertex_count;++i) {
                    float xy[2]; std::memcpy(xy,b.src+size_t(i)*b.stride+e.offset,8);
                    for (int axis=0;axis<2;++axis) { lo[axis]=std::min(lo[axis],xy[axis]); hi[axis]=std::max(hi[axis],xy[axis]); }
                }
                draw.full_screen = lo[0] <= 0.5f && lo[1] <= 0.5f && hi[0] >= draw.width-2.f && hi[1] >= draw.height-2.f;
            }
        }
    }
}

void VulkanBackend::LogEyeDraw(const RetainedDraw& draw, const char* treatment, const char* reason) {
    static std::set<uint64_t> told;
    uint64_t key = Hash(reason, std::strlen(reason), draw.program_hash ^ draw.target);
    if (!eye_frame_->diagnosticCapture && !told.insert(key).second) return;
    std::fprintf(stderr, "[xr-draw] eye=%u retained=%u draw=%zu target=%08x size=%ux%u shader=%016llx treatment=%s reason=%s capture=%d camera_error=%.8g\n",
        eye_target_->eye, retained_replay_->present, retained_at_-1, unsigned(draw.target >> 1), draw.width, draw.height,
        (unsigned long long)draw.program_hash, treatment, reason, draw.position.instruction, draw.camera_error);
    for (int i=0;i<4;++i) if (draw.textures[i].from_target)
        std::fprintf(stderr,"[xr-input] draw=%zu stage=%d target=%08x eye_dependent=%d current_eye=%d shadow=%d kind=%d rect=%d mode=%u size=%ux%u\n",
            retained_at_-1,i,unsigned(draw.textures[i].target>>1),int(retained_replay_->scene_targets.count(draw.textures[i].target)),
            int(eye_written_.count(draw.textures[i].target)),draw.textures[i].info.shadow,draw.textures[i].info.kind,
            draw.textures[i].info.rect,(draw.texture_modes>>(i*5))&31,draw.textures[i].desc.width,draw.textures[i].desc.height);
}

bool VulkanBackend::PrepareEyeDraw(const RetainedDraw& draw) {
    if (eye_frame_->diagnosticIdentity) {
        if (draw.programmable && draw.position.instruction >= 0 && draw.program_camera) {
            draw_eye_camera_ = draw.native; draw_eye_camera_valid_ = true;
            ++eye_program_drawn_;
            LogEyeDraw(draw, "identity-corrected", draw.position.reason);
        }
        return true;
    }
    for (const auto& binding : draw.textures)
        if (binding.from_target && retained_replay_->scene_targets.count(binding.target) && !eye_written_.count(binding.target)) {
            ++eye_temporal_; LogEyeDraw(draw,"skipped","previous-camera-input"); return false;
        }
    if (!retained_replay_->scene_targets.count(draw.target)) {
        ++eye_shared_; LogEyeDraw(draw,"native","independent-light-or-data-target"); return true;
    }
    if (draw.full_screen && !draw.programmable) {
        bool scene_input = false;
        for (const auto& binding : draw.textures) scene_input |= binding.from_target && retained_replay_->scene_targets.count(binding.target);
        // A full-screen layer over a world frame is a veil, including textured
        // flashes. It must cover both complete eye views, not a HUD-sized box.
        if (scene_input || draw.untextured || (draw.primary && retained_replay_->has_camera)) {
            ++eye_effects_;
            LogEyeDraw(draw,"eye-screen",scene_input ? "current-eye-postprocess" : "full-eye-veil"); return true;
        }
    }
    if (draw.programmable && (draw.position.instruction < 0 || !draw.program_camera)) {
        ++eye_program_;
        LogEyeDraw(draw,"skipped",draw.position.instruction < 0 ? draw.position.reason : "unverified-program-camera"); return false;
    }
    if (draw.programmable) for (int stage=0;stage<4;++stage) {
        const auto& input=draw.textures[stage];
        if (!input.from_target || !retained_replay_->scene_targets.count(input.target)) continue;
        const auto mode=(draw.texture_modes>>(stage*5))&31;
        const float width=input.info.rect ? float(input.desc.width) : 1.f;
        const float height=input.info.rect ? float(input.desc.height) : 1.f;
        if (!(draw.position.screenOutputs & (1u<<stage)) || input.info.shadow || input.info.kind!=kTex2D ||
            (draw.pixel_programmable && mode!=1 && mode!=2 && mode!=6 && mode!=7) ||
            !(std::abs(draw.screen_offset[0]-1)<=0.00001f) || !(std::abs(draw.screen_offset[1]+1)<=0.00001f) ||
            !(std::abs(draw.screen_scale[0]-width*0.5f)<=0.00001f) || !(std::abs(draw.screen_scale[1]+height*0.5f)<=0.00001f)) {
            ++eye_program_; LogEyeDraw(draw,"skipped","unverified-scene-coordinate-map"); return false;
        }
        draw_eye_scene_coords_ |= 1u<<stage;
    }
    if (!draw.programmable && !draw.fixed_camera) {
        ++eye_screen_; LogEyeDraw(draw,"skipped","hud-or-unclassified-screen-draw-round-7"); return false;
    }
    if (!retained_replay_->has_camera || draw.native.view != retained_replay_->camera.view) {
        ++eye_other_; LogEyeDraw(draw,"skipped","different-camera-group"); return false;
    }
    if (!eye_origin_ready_) {
        eye_origin_ = eye_frame_->views.eyes[0].pose;
        for (size_t i = 0; i < 3; ++i)
            eye_origin_.positionMeters[i] = (eye_frame_->views.eyes[0].pose.positionMeters[i] +
                                            eye_frame_->views.eyes[1].pose.positionMeters[i]) * 0.5f;
        eye_origin_ready_ = true;
        ngb::vr::setHeadOrigin(eye_origin_);
        std::fprintf(stderr, "[xr] head origin set from the first native world frame\n");
    }
    static const float scale = [] {
        const char* value = std::getenv("NGB_VR_WORLD_SCALE");
        return value ? std::clamp(float(std::atof(value)), 0.01f, 10000.0f) : 1.0f;
    }();
    if (draw.extra) {
        bool admitted=false, parent=false;
        for (const auto& view:eye_frame_->views.eyes) {
            ngb::vr::NativeCamera camera;
            if (!ngb::vr::makeNativeEye(draw.native,eye_origin_,view,scale,camera))
                ngb_renderer_fatal("The VR visibility camera is invalid.");
            admitted|=ngb::vr::visibleSphere(camera,draw.bounds.sphere);
            parent|=ngb::vr::visibleSphere(camera,draw.bounds.parent);
        }
        if (!admitted || !parent) return false;
    }
    if (!eye_camera_cached_ || draw.native.view != last_native_camera_.view ||
        draw.native.projection != last_native_camera_.projection) {
        if (!ngb::vr::makeNativeEye(draw.native, eye_origin_, eye_frame_->views.eyes[eye_target_->eye], scale, draw_eye_camera_))
            ngb_renderer_fatal("The native camera could not produce a finite eye view.");
        last_native_camera_ = draw.native;
        eye_camera_cached_ = true;
    }
    draw_eye_camera_valid_ = true;
    ++eye_stereo_;
    if (draw.programmable) ++eye_program_drawn_;
    if (draw.programmable) LogEyeDraw(draw,"stereo",draw.position.reason);
    return true;
}

void VulkanBackend::ClearEyeTargets() {
    // A skipped HUD or movie must not expose the previous canonical picture.
    // Scene-dependent intermediates start empty too. Only light-space and data
    // targets may inherit their retained, camera-independent history.
    VkImageSubresourceRange colour{VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    VkImageSubresourceRange depth{VK_IMAGE_ASPECT_DEPTH_BIT | VK_IMAGE_ASPECT_STENCIL_BIT, 0, 1, 0, 1};
    VkClearColorValue black{};
    VkClearDepthStencilValue far{1.0f, 0};
    for (auto& [key, target] : targets_) if (retained_replay_->scene_targets.count(key)) {
        for (auto* image : {&target.img, &target.ms, &target.fb}) if (image->image) {
            Barrier(*image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
            if (image->depth) d_.vkCmdClearDepthStencilImage(cmd_, image->image, image->layout, &far, 1, &depth);
            else d_.vkCmdClearColorImage(cmd_, image->image, image->layout, &black, 1, &colour);
        }
    }
}

void VulkanBackend::EyePresent(Target& front) {
    EndRendering();
    Begin();
    auto& target = *eye_target_;
    if (target.eye == 0 && eye_count_ % 120 == 0)
        std::fprintf(stderr, "[xr] eye_size render=%ux%u swapchain=%ux%u identity=%d\n",
            front.img.w, front.img.h, target.width, target.height, eye_frame_->diagnosticIdentity);
    // The game stores display-encoded bytes in UNORM targets. Convert channel
    // order and size in UNORM, then copy bytes into the runtime's SRGB image;
    // a direct UNORM-to-SRGB blit would apply a second transfer curve.
    const bool rgba = target.format == VK_FORMAT_R8G8B8A8_SRGB || target.format == VK_FORMAT_R8G8B8A8_UNORM;
    Image staging;
    if (!CreateImage(staging, rgba ? VK_FORMAT_R8G8B8A8_UNORM : VK_FORMAT_B8G8R8A8_UNORM,
                     target.width, target.height, 1, 1, false, false,
                     VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_SAMPLED_BIT))
        ngb_renderer_fatal("Could not allocate the eye transfer image.");
    Image output;
    output.image = target.image;
    output.format = target.format;
    output.w = target.width;
    output.h = target.height;
    output.layers = output.levels = 1;
    if (!eye_images_seen_.insert(target.image).second) output.layout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
    const auto old = front.img.layout;
    Barrier(front.img, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
    Barrier(staging, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
    VkImageBlit blit{};
    blit.srcSubresource = blit.dstSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
    blit.srcOffsets[1] = {int32_t(front.img.w), int32_t(front.img.h), 1};
    blit.dstOffsets[1] = {int32_t(target.width), int32_t(target.height), 1};
    d_.vkCmdBlitImage(cmd_, front.img.image, front.img.layout, staging.image, staging.layout, 1, &blit, VK_FILTER_LINEAR);
    Barrier(front.img, old);
    Barrier(staging, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
    Barrier(output, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
    VkImageCopy copy{};
    copy.srcSubresource = copy.dstSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
    copy.extent = {target.width, target.height, 1};
    d_.vkCmdCopyImage(cmd_, staging.image, staging.layout, output.image, output.layout, 1, &copy);
    Barrier(output, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL);
    Retire(staging);
    if (eye_frame_->diagnosticCapture) {
        const int64_t capture_time = eye_frame_->timing.predictedDisplayTimeNs;
        const char* directory = std::getenv("NGB_VR_CAPTURE_DIR");
        if (!directory) return;
        auto bytes = ReadRetainedImage(output, VK_IMAGE_ASPECT_COLOR_BIT);
        char path[1024];
        std::snprintf(path, sizeof path, "%s/xr-%lld-%s.ppm", directory, (long long)capture_time, target.eye ? "right" : "left");
        if (FILE* file = std::fopen(path, "wb")) {
            std::fprintf(file, "P6\n%u %u\n255\n", target.width, target.height);
            for (size_t i = 0; i < bytes.size(); i += 4) {
                uint8_t rgb[] = {bytes[i + (rgba ? 0 : 2)], bytes[i + 1], bytes[i + (rgba ? 2 : 0)]};
                std::fwrite(rgb, 1, 3, file);
            }
            std::fclose(file);
        }
        std::fprintf(stderr, "[xr] captured swapchain eye=%u retained=%u time=%lld path=%s\n",
                     target.eye, retained_replay_->present, (long long)capture_time, path);
        if (target.eye == 0 && retained_replay_->reference.image) {
            auto& reference = retained_replay_->reference;
            auto raw = ReadRetainedImage(reference, VK_IMAGE_ASPECT_COLOR_BIT);
            std::snprintf(path, sizeof path, "%s/xr-%lld-canonical.ppm", directory, (long long)capture_time);
            if (FILE* file = std::fopen(path, "wb")) {
                std::fprintf(file, "P6\n%u %u\n255\n", reference.w, reference.h);
                for (size_t i = 0; i < raw.size(); i += 4) {
                    uint8_t rgb[] = {raw[i + 2], raw[i + 1], raw[i]};
                    std::fwrite(rgb, 1, 3, file);
                }
                std::fclose(file);
            }
        }
        std::snprintf(path, sizeof path, "%s/xr-%lld-%s.txt", directory, (long long)capture_time, target.eye ? "right" : "left");
        if (FILE* file = std::fopen(path, "w")) {
            std::fprintf(file, "render_size %u %u swapchain_size %u %u\n",
                front.img.w, front.img.h, target.width, target.height);
            const auto& view = eye_frame_->views.eyes[target.eye];
            std::fprintf(file, "retained %u identity %d stereo %u skipped_program %u skipped_2d %u skipped_camera %u\n",
                retained_replay_->present, eye_frame_->diagnosticIdentity, eye_stereo_, eye_program_, eye_screen_, eye_other_);
            std::fprintf(file, "coverage program %u effects %u shared %u temporal_skipped %u scene_targets %zu\n",
                eye_program_drawn_, eye_effects_, eye_shared_, eye_temporal_, retained_replay_->scene_targets.size());
            std::fprintf(file, "fov %.9g %.9g %.9g %.9g\n", view.fov.angleLeft, view.fov.angleRight, view.fov.angleUp, view.fov.angleDown);
            std::fprintf(file, "pose");
            for (float v : view.pose.orientation) std::fprintf(file, " %.9g", v);
            for (float v : view.pose.positionMeters) std::fprintf(file, " %.9g", v);
            for (const auto* matrix : {&retained_replay_->camera.view, &retained_replay_->camera.projection}) {
                std::fprintf(file, "\nnative");
                for (float v : *matrix) std::fprintf(file, " %.9g", v);
            }
            std::fprintf(file, "\n");
            std::fclose(file);
        }
    }
}
