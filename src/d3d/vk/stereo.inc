// Included beside retained.inc. Only the eye context sees these state changes.
bool VulkanBackend::PrepareEyeDraw(const RetainedDraw& draw) {
    if (eye_frame_->diagnosticIdentity) return true;
    if (!draw.primary) return true;
    if (draw.programmable) { ++eye_program_; return false; }
    if (!draw.fixed_camera) { ++eye_screen_; return false; }
    if (!retained_replay_->has_camera || draw.native.view != retained_replay_->camera.view) {
        ++eye_other_; return false;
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
    if (!eye_camera_cached_ || draw.native.view != last_native_camera_.view ||
        draw.native.projection != last_native_camera_.projection) {
        if (!ngb::vr::makeNativeEye(draw.native, eye_origin_, eye_frame_->views.eyes[eye_target_->eye], scale, draw_eye_camera_))
            ngb_renderer_fatal("The native camera could not produce a finite eye view.");
        last_native_camera_ = draw.native;
        eye_camera_cached_ = true;
    }
    draw_eye_camera_valid_ = true;
    ++eye_stereo_;
    return true;
}

void VulkanBackend::ClearEyeTargets() {
    // A skipped HUD or movie must not expose the previous canonical picture.
    // Each eye starts with its retained depth/colour history, then clears just
    // the main buffers which will be redrawn with the new view.
    VkImageSubresourceRange colour{VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    VkImageSubresourceRange depth{VK_IMAGE_ASPECT_DEPTH_BIT | VK_IMAGE_ASPECT_STENCIL_BIT, 0, 1, 0, 1};
    VkClearColorValue black{};
    VkClearDepthStencilValue far{1.0f, 0};
    for (auto& [key, target] : targets_) if (target.gw >= 640 && target.gh >= 448) {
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
