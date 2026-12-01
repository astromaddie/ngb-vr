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
    draw.stretched = pk_.stretched != 0;
    draw.blended = SimpleState(s, kMBlendEnable) != 0;
    if (draw.blended && (SimpleState(s, kMSrcBlend) != 0x302 || SimpleState(s, kMDestBlend) != 0x303)) draw.uniform = false;
    if (asm_.pretransformed && !draw.programmable && asm_.vertex_count) {
        const auto& e = asm_.elements[0];
        if ((asm_.regs & 1) && e.format == 2 && e.buffer < asm_.buffer_count) {
            const auto& b = asm_.buffers[e.buffer];
            const uint32_t n = std::min<uint32_t>(asm_.vertex_count, 4096);
            if (b.stride && b.src && size_t(e.offset) + size_t(n-1)*b.stride+8 <= b.bytes) {
                draw.box = {1e30f, -1e30f, 1e30f, -1e30f};
                for (uint32_t i=0;i<n;++i) {
                    float xy[2]; std::memcpy(xy,b.src+size_t(i)*b.stride+e.offset,8);
                    draw.box[0]=std::min(draw.box[0],xy[0]); draw.box[1]=std::max(draw.box[1],xy[0]);
                    draw.box[2]=std::min(draw.box[2],xy[1]); draw.box[3]=std::max(draw.box[3],xy[1]);
                }
                draw.has_box = true;
            }
        }
    }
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
                // Round 8: an untextured source-over layer of one colour can
                // become the shared fade (ClassifyHud).
                const auto& d = asm_.elements[3];
                if (draw.full_screen && draw.untextured && ((asm_.regs >> 3) & 1) && d.buffer < asm_.buffer_count &&
                    (!draw.blended || (SimpleState(s, kMSrcBlend) == 0x302 && SimpleState(s, kMDestBlend) == 0x303))) {
                    const auto& db = asm_.buffers[d.buffer];
                    if (db.src && db.stride && size_t(d.offset) + size_t(asm_.vertex_count-1)*db.stride + 4 <= db.bytes) {
                        draw.uniform = true;
                        std::memcpy(&draw.argb, db.src + d.offset, 4);
                        for (uint32_t i=1;i<asm_.vertex_count;++i) {
                            uint32_t v; std::memcpy(&v, db.src + size_t(i)*db.stride + d.offset, 4);
                            draw.uniform &= v == draw.argb;
                        }
                    }
                }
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
    // Round 8. The panel and fade passes only take the frame's present.
    if (eye_target_->eye >= ngb::vr::kPanelEye) return false;
    if (draw.layer == kLayerFade) { LogEyeDraw(draw, "shared-fade", draw.layer_reason); return false; }
    const bool cinema = eye_frame_->presentation == kPresentCinema && hud_pass_ < 0;
    if (cinema && draw.layer == kLayerHud && !eye_frame_->diagnosticIdentity) {
        // The cutscene's 2D (bars, subtitles) on the cinema screen, as the game laid it out.
        ++eye_hud_;
        if (pk_.stretched) pk_.hud_shape = 0.75f;
        LogEyeDraw(draw, "cinema-2d", draw.layer_reason);
        return true;
    }
    // A 2D screen over no world: the eyes stay black round the panel.
    if (hud_pass_ < 0 && !retained_replay_->world && (eye_frame_->presentation == kPresentPanel ||
        eye_frame_->presentation == kPresentMovie) && !eye_frame_->diagnosticIdentity) return false;
    if (hud_pass_ >= 0) {
        // The HUD layer draws only its own pieces, in the game's order, at the
        // console's 16:9 layout: no flat-screen re-layout for the window's shape.
        if (draw.layer != kLayerHud) return false;
        ++eye_hud_;
        if (pk_.stretched) pk_.hud_shape = 0.75f;
        LogEyeDraw(draw, "hud-layer", draw.layer_reason);
        return true;
    }
    if (draw.layer == kLayerHud) {
        // Never in the world eyes; the identity diagnostic leaves it out too so
        // identity plus the layer can be recomposited against the flat frame.
        ++eye_hud_; LogEyeDraw(draw, "hud-layer", draw.layer_reason); return false;
    }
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
        // Screen-space pieces of the 3D (mist, spray, a target reader) were placed
        // for the native camera alone; they stay out of the eyes and are counted.
        ++eye_screen_;
        if (draw.layer == kLayerScreenEffect) ++eye_world_screen_;
        LogEyeDraw(draw,"skipped",draw.layer == kLayerScreenEffect ? draw.layer_reason : "unclassified-screen-draw"); return false;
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
    if (draw.extra && cinema) return false;   // the cinema is the game's own view; its culling is complete
    // Round 6: the main camera's draws are seen from the camera part of the way
    // between two retained frames. Each draw's own camera stays the source of
    // its programmable correction (makeClipCorrection).
    const auto& shown = show_camera_on_ && !cinema && draw.native.view == retained_replay_->camera.view &&
        draw.native.projection == retained_replay_->camera.projection ? show_camera_ : draw.native;
    if (draw.extra) {
        bool admitted=false, parent=false;
        for (const auto& view:eye_frame_->views.eyes) {
            ngb::vr::NativeCamera camera;
            if (!ngb::vr::makeNativeEye(shown,eye_origin_,view,scale,camera))
                ngb_renderer_fatal("The VR visibility camera is invalid.");
            admitted|=ngb::vr::visibleSphere(camera,draw.bounds.sphere);
            parent|=ngb::vr::visibleSphere(camera,draw.bounds.parent);
        }
        if (!admitted || !parent) return false;
    }
    if (!eye_camera_cached_ || draw.native.view != last_native_camera_.view ||
        draw.native.projection != last_native_camera_.projection) {
        if (cinema) {
            // Round 8: the stereo cinema. Each eye is the game's camera 32 mm to
            // its side, converged at the screen's 3 m; the layer places it.
            static const float separation = [] {
                const char* v = std::getenv("NGB_VR_CINEMA_SEPARATION");
                return v ? std::clamp(float(std::atof(v)), 0.0f, 0.2f) : 0.064f;
            }();
            static const float distance = [] {
                const char* v = std::getenv("NGB_VR_CINEMA_DISTANCE");
                return v ? std::clamp(float(std::atof(v)), 1.0f, 20.0f) : 3.0f;
            }();
            if (!ngb::vr::makeCinemaEye(draw.native, eye_target_->eye, 0.5f * separation * scale, distance * scale, draw_eye_camera_))
                ngb_renderer_fatal("The native camera could not produce a cinema eye.");
        } else if (!ngb::vr::makeNativeEye(shown, eye_origin_, eye_frame_->views.eyes[eye_target_->eye], scale, draw_eye_camera_))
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

void VulkanBackend::ClearEyeTargets(float value) {
    // A skipped HUD or movie must not expose the previous canonical picture.
    // Scene-dependent intermediates start empty too. Only light-space and data
    // targets may inherit their retained, camera-independent history.
    VkImageSubresourceRange colour{VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    VkImageSubresourceRange depth{VK_IMAGE_ASPECT_DEPTH_BIT | VK_IMAGE_ASPECT_STENCIL_BIT, 0, 1, 0, 1};
    // The HUD's second pass starts from white; everything else from black.
    VkClearColorValue black{{value, value, value, value}};
    VkClearDepthStencilValue far{1.0f, 0};
    for (auto& [key, target] : targets_) if (retained_replay_->scene_targets.count(key)) {
        for (auto* image : {&target.img, &target.ms, &target.fb}) if (image->image) {
            Barrier(*image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
            if (image->depth) d_.vkCmdClearDepthStencilImage(cmd_, image->image, image->layout, &far, 1, &depth);
            else d_.vkCmdClearColorImage(cmd_, image->image, image->layout, &black, 1, &colour);
        }
    }
}

// Blit a UNORM picture to the runtime's swapchain size and channel order, then
// copy its bytes into the swapchain image (no second transfer curve).
Image VulkanBackend::TransferToSwapchain(Image& src, const ngb::vr::EyeTarget& target) {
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
    const auto old = src.layout;
    Barrier(src, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
    Barrier(staging, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
    VkImageBlit blit{};
    blit.srcSubresource = blit.dstSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
    blit.srcOffsets[1] = {int32_t(src.w), int32_t(src.h), 1};
    blit.dstOffsets[1] = {int32_t(target.width), int32_t(target.height), 1};
    d_.vkCmdBlitImage(cmd_, src.image, src.layout, staging.image, staging.layout, 1, &blit, VK_FILTER_LINEAR);
    Barrier(src, old);
    Barrier(staging, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
    Barrier(output, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
    VkImageCopy copy{};
    copy.srcSubresource = copy.dstSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
    copy.extent = {target.width, target.height, 1};
    d_.vkCmdCopyImage(cmd_, staging.image, staging.layout, output.image, output.layout, 1, &copy);
    Barrier(output, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL);
    Retire(staging);
    return output;
}

void VulkanBackend::EyePresent(Target& front) {
    EndRendering();
    Begin();
    auto& target = *eye_target_;
    if (target.eye == 0 && eye_count_ % 120 == 0)
        std::fprintf(stderr, "[xr] eye_size render=%ux%u swapchain=%ux%u identity=%d\n",
            front.img.w, front.img.h, target.width, target.height, eye_frame_->diagnosticIdentity);
    Image output = TransferToSwapchain(front.img, target);
    const bool rgba = target.format == VK_FORMAT_R8G8B8A8_SRGB || target.format == VK_FORMAT_R8G8B8A8_UNORM;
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
            std::fprintf(file, "hud_layer %u screen_effects %u hud_frame_draws %u crosshair %u aspect %.6f\n",
                eye_hud_, eye_world_screen_, retained_replay_->hud_draws, unsigned(retained_replay_->crosshair), retained_replay_->hud_aspect);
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

// Round 7: the HUD layer. Pass 0 replayed only the HUD's draws over black and
// keeps that picture; pass 1 replayed them over white. Where the game blended
// source-over, black = a*C and white = a*C + (1-a), so a = 1 - (white - black)
// and black is already premultiplied. The game's alpha channel is never read.
// The output is premultiplied in linear light, then encoded, because the
// compositor decodes the sRGB swapchain before it blends the quad.
void VulkanBackend::HudPresent(Target& front) {
    EndRendering();
    Begin();
    Image& src = front.img;
    const uint32_t w = src.w, h = src.h;
    const uint32_t strip = ngb::vr::kHudCrosshair;
    auto ensure = [&](Image& image, uint32_t iw, uint32_t ih) {
        if (image.image && image.w == iw && image.h == ih) return;
        if (image.image) Retire(image);
        if (!CreateImage(image, kColorFormat, iw, ih, 1, 1, false, false,
                         VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT |
                         VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT))
            ngb_renderer_fatal("Could not allocate the HUD layer.");
    };
    const auto old = src.layout;
    if (hud_pass_ == 0) {
        ensure(hud_black_, w, h);
        Barrier(src, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
        Barrier(hud_black_, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
        VkImageCopy copy{};
        copy.srcSubresource = copy.dstSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
        copy.extent = {w, h, 1};
        d_.vkCmdCopyImage(cmd_, src.image, src.layout, hud_black_.image, hud_black_.layout, 1, &copy);
        Barrier(src, old);
        return;
    }
    if (!hud_black_.image || hud_black_.w != w || hud_black_.h != h)
        ngb_renderer_fatal("The HUD's white pass has no black pass.");
    ensure(hud_out_, w, h + strip);
    Barrier(hud_out_, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
    VkClearColorValue clear{};
    VkImageSubresourceRange range{VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    d_.vkCmdClearColorImage(cmd_, hud_out_.image, hud_out_.layout, &clear, 1, &range);
    static const uint64_t kVs = 0xF1110000F1110001ull, kPs = 0xF1110000F11A0007ull;
    Module(kVs, [] {
        return std::string("struct VO { float4 pos : SV_Position; float2 uv : TEXCOORD0; };\n"
                           "VO main(uint id : SV_VertexID) {\n"
                           "    VO o; float2 p = float2((id << 1) & 2, id & 2);\n"
                           "    o.uv = p; o.pos = float4(p * 2 - 1, 0, 1); return o;\n}\n");
    }, true);
    Module(kPs, [] {
        return std::string("Texture2D tex0 : register(t0);\nSamplerState smp0 : register(s0);\n"
                           "Texture2D tex1 : register(t1);\nSamplerState smp1 : register(s1);\n"
                           "struct VO { float4 pos : SV_Position; float2 uv : TEXCOORD0; };\n"
                           "float3 lin(float3 c) { return lerp(pow((c + 0.055) / 1.055, 2.4), c / 12.92, step(c, 0.04045)); }\n"
                           "float3 enc(float3 l) { return lerp(1.055 * pow(l, 1.0 / 2.4) - 0.055, l * 12.92, step(l, 0.0031308)); }\n"
                           "float4 main(VO i) : SV_Target {\n"
                           "    float3 b = tex0.Sample(smp0, i.uv).rgb;\n"
                           "    float3 w = tex1.Sample(smp1, i.uv).rgb;\n"
                           "    float a = saturate(1.0 - dot(w - b, float3(1.0, 1.0, 1.0) / 3.0));\n"
                           "    if (a < 0.5 / 255.0) return float4(0, 0, 0, 0);\n"
                           "    float3 c = saturate(b / a);\n"
                           "    return float4(saturate(enc(lin(c) * a)), a);\n}\n");
    }, false);
    PipeKey k;
    std::memset(&k, 0, sizeof(k));
    k.vs = kVs; k.ps = kPs; k.topo = 2; k.wmask = 0xF; k.has_rt = 1; k.samples = 1;
    VkPipeline pipe = Pipeline(k);
    if (!fill_sampler_) {
        VkSamplerCreateInfo ci{VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO};
        ci.magFilter = ci.minFilter = VK_FILTER_NEAREST;
        ci.addressModeU = ci.addressModeV = ci.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
        d_.vkCreateSampler(dev_, &ci, nullptr, &fill_sampler_);
    }
    static unsigned missing = 0;
    if (pipe && fill_sampler_) {
        Barrier(hud_black_, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
        Barrier(src, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
        Barrier(hud_out_, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL);
        VkRenderingAttachmentInfo ca{VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO};
        ca.imageView = hud_out_.view;
        ca.imageLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
        ca.loadOp = VK_ATTACHMENT_LOAD_OP_LOAD;
        ca.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
        VkRenderingInfo ri{VK_STRUCTURE_TYPE_RENDERING_INFO};
        ri.renderArea = {{0, 0}, {w, h}};
        ri.layerCount = 1;
        ri.colorAttachmentCount = 1;
        ri.pColorAttachments = &ca;
        d_.vkCmdBeginRendering(cmd_, &ri);
        VkViewport viewport{0, 0, float(w), float(h), 0, 1};
        VkRect2D scissor{{0, 0}, {w, h}};
        d_.vkCmdSetViewport(cmd_, 0, 1, &viewport);
        d_.vkCmdSetScissor(cmd_, 0, 1, &scissor);
        d_.vkCmdBindPipeline(cmd_, VK_PIPELINE_BIND_POINT_GRAPHICS, pipe);
        VkDescriptorImageInfo black{VK_NULL_HANDLE, hud_black_.view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
        VkDescriptorImageInfo white{VK_NULL_HANDLE, src.view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
        VkDescriptorImageInfo sampler{fill_sampler_, VK_NULL_HANDLE, VK_IMAGE_LAYOUT_UNDEFINED};
        VkWriteDescriptorSet writes[4] = {};
        for (auto& write : writes) { write.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET; write.descriptorCount = 1; }
        writes[0].dstBinding = 2; writes[0].descriptorType = VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE; writes[0].pImageInfo = &black;
        writes[1].dstBinding = 3; writes[1].descriptorType = VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE; writes[1].pImageInfo = &white;
        writes[2].dstBinding = 6; writes[2].descriptorType = VK_DESCRIPTOR_TYPE_SAMPLER; writes[2].pImageInfo = &sampler;
        writes[3].dstBinding = 7; writes[3].descriptorType = VK_DESCRIPTOR_TYPE_SAMPLER; writes[3].pImageInfo = &sampler;
        PushSet(4, writes);
        d_.vkCmdDraw(cmd_, 3, 1, 0, 0);
        d_.vkCmdEndRendering(cmd_);
        Barrier(src, old);
    } else if (missing++ % 120 == 0) std::fprintf(stderr, "[xr-hud] combine pipeline not ready; layer left clear\n");
    if (!hud_crosshair_px_.empty() && hud_crosshair_px_.size() == size_t(kCrosshairSize) * kCrosshairSize &&
        kCrosshairSize <= int(strip)) {
        // The picture is 0xAARRGGBB with straight alpha: B, G, R, A in memory.
        static std::vector<uint8_t> bytes;
        if (hud_crosshair_dirty_ || bytes.empty()) {
            bytes.resize(hud_crosshair_px_.size() * 4);
            auto lin = [](float c) { return c <= 0.04045f ? c / 12.92f : std::pow((c + 0.055f) / 1.055f, 2.4f); };
            auto enc = [](float l) { return l <= 0.0031308f ? l * 12.92f : 1.055f * std::pow(l, 1 / 2.4f) - 0.055f; };
            for (size_t i = 0; i < hud_crosshair_px_.size(); ++i) {
                const uint32_t p = hud_crosshair_px_[i];
                const float a = float(p >> 24) / 255.0f;
                for (int c = 0; c < 3; ++c)
                    bytes[i*4+size_t(c)] = uint8_t(std::lround(std::clamp(enc(lin(float((p >> (8*c)) & 255) / 255.0f) * a), 0.0f, 1.0f) * 255));
                bytes[i*4+3] = uint8_t(p >> 24);
            }
            hud_crosshair_dirty_ = false;
        }
        const VkDeviceSize at = Upload(bytes.data(), bytes.size(), 16);
        Barrier(hud_out_, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
        VkBufferImageCopy copy{};
        copy.bufferOffset = at;
        copy.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
        copy.imageOffset = {0, int32_t(h), 0};
        copy.imageExtent = {uint32_t(kCrosshairSize), uint32_t(kCrosshairSize), 1};
        d_.vkCmdCopyBufferToImage(cmd_, ring_, hud_out_.image, hud_out_.layout, 1, &copy);
    }
    ngb::vr::EyeTarget target = *eye_target_;
    target.height = h + strip;
    target.width = w;
    Image output = TransferToSwapchain(hud_out_, target);
    (void)output;
    if (!eye_frame_->diagnosticCapture) return;
    const char* directory = std::getenv("NGB_VR_CAPTURE_DIR");
    if (!directory) return;
    const long long time = (long long)eye_frame_->timing.predictedDisplayTimeNs;
    auto dump = [&](Image& image, const char* name, bool alpha) {
        auto bytes = ReadRetainedImage(image, VK_IMAGE_ASPECT_COLOR_BIT);
        char path[1024];
        std::snprintf(path, sizeof path, "%s/xr-%lld-%s.ppm", directory, time, name);
        if (FILE* file = std::fopen(path, "wb")) {
            std::fprintf(file, "P6\n%u %u\n255\n", image.w, image.h);
            for (size_t i = 0; i + 3 < bytes.size(); i += 4) {
                uint8_t rgb[] = {bytes[i + 2], bytes[i + 1], bytes[i]};
                std::fwrite(rgb, 1, 3, file);
            }
            std::fclose(file);
        }
        if (!alpha) return;
        std::snprintf(path, sizeof path, "%s/xr-%lld-%s-alpha.pgm", directory, time, name);
        if (FILE* file = std::fopen(path, "wb")) {
            std::fprintf(file, "P5\n%u %u\n255\n", image.w, image.h);
            for (size_t i = 3; i < bytes.size(); i += 4) std::fputc(bytes[i], file);
            std::fclose(file);
        }
    };
    dump(hud_black_, "hud-black", false);
    dump(src, "hud-white", false);
    dump(hud_out_, "hud", true);
    std::fprintf(stderr, "[xr-hud] captured layer retained=%u time=%lld draws=%u\n",
                 retained_replay_->present, time, eye_hud_);
}

// Round 8: the panel. The game's own picture of this frame (kept at seal), as
// the flat game shows it, menus, blur and fades included, on a world-locked quad.
void VulkanBackend::PanelPresent() {
    EndRendering();
    Begin();
    auto& reference = retained_replay_->reference;
    if (!reference.image) ngb_renderer_fatal("A panel frame kept no picture.");
    Image output = TransferToSwapchain(reference, *eye_target_);
    if (!eye_frame_->diagnosticCapture) return;
    const char* directory = std::getenv("NGB_VR_CAPTURE_DIR");
    if (!directory) return;
    auto bytes = ReadRetainedImage(output, VK_IMAGE_ASPECT_COLOR_BIT);
    const bool rgba = eye_target_->format == VK_FORMAT_R8G8B8A8_SRGB || eye_target_->format == VK_FORMAT_R8G8B8A8_UNORM;
    char path[1024];
    std::snprintf(path, sizeof path, "%s/xr-%lld-panel.ppm", directory, (long long)eye_frame_->timing.predictedDisplayTimeNs);
    if (FILE* file = std::fopen(path, "wb")) {
        std::fprintf(file, "P6\n%u %u\n255\n", eye_target_->width, eye_target_->height);
        for (size_t i = 0; i + 3 < bytes.size(); i += 4) {
            uint8_t rgb[] = {bytes[i + (rgba ? 0 : 2)], bytes[i + 1], bytes[i + (rgba ? 2 : 0)]};
            std::fwrite(rgb, 1, 3, file);
        }
        std::fclose(file);
    }
    std::fprintf(stderr, "[xr-panel] captured retained=%u present=%u path=%s\n", retained_replay_->present,
                 unsigned(retained_replay_->present_as), path);
}

// The fade cells, written once into a static swapchain: row 0 black, row 1
// white, cell k covering k/64, premultiplied. Every fade and the black round
// the panel and the cinema are one of these cells on a layer.
void VulkanBackend::FadePresent() {
    EndRendering();
    Begin();
    const auto& target = *eye_target_;
    std::vector<uint8_t> bytes(size_t(target.width) * target.height * 4);
    auto enc = [](float l) { return l <= 0.0031308f ? l * 12.92f : 1.055f * std::pow(l, 1 / 2.4f) - 0.055f; };
    for (uint32_t y = 0; y < target.height; ++y) for (uint32_t x = 0; x < target.width; ++x) {
        const float a = std::min(1.0f, float(x / ngb::vr::kFadeCell) / float(ngb::vr::kFadeLevels));
        const bool white = y >= ngb::vr::kFadeCell;
        const uint8_t c = white ? uint8_t(std::lround(enc(a) * 255)) : 0;
        uint8_t* p = &bytes[(size_t(y) * target.width + x) * 4];
        p[0] = p[1] = p[2] = c;
        p[3] = uint8_t(std::lround(a * 255));
    }
    const VkDeviceSize at = Upload(bytes.data(), bytes.size(), 16);
    Image output;
    output.image = target.image;
    output.format = target.format;
    output.w = target.width;
    output.h = target.height;
    output.layers = output.levels = 1;
    if (!eye_images_seen_.insert(target.image).second) output.layout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
    Barrier(output, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
    VkBufferImageCopy copy{};
    copy.bufferOffset = at;
    copy.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
    copy.imageExtent = {target.width, target.height, 1};
    d_.vkCmdCopyBufferToImage(cmd_, ring_, output.image, output.layout, 1, &copy);
    Barrier(output, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL);
    std::fprintf(stderr, "[xr] fade cells written %ux%u\n", target.width, target.height);
}
