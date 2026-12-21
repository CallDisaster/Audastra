#include "VulkanModels.h"
#include "VulkanPointLights.h"
#include "VulkanResult.h"
#include "VulkanSunShadows.h"
#include "../ModelSurfaceShading.h"
#include <DirectXMath.h>
#include <algorithm>
#include <array>
#include <cstring>
#include <new>

// 一帧的绘制、呈现与读回（同步与推迟），以及 GPU 计时的回收。
namespace War3Map::Render {
using Vk::FromVk;
using Vk::ImageBarrier;
using Vk::kDepthReadLayout;
using Vk::kFenceWait;
using Vk::Nanoseconds;

HRESULT VulkanScene::Draw(const War3RenderCameraV2& camera, std::vector<std::uint8_t>* capture,
    const std::atomic<bool>& closing, float (&viewProjection)[16], DrawTimings* timings, bool deferCapture) try {
    using Clock = std::chrono::steady_clock;
    if (!device_ || !target_.image) return E_FAIL;
    const auto drawStart = Clock::now();
    DrawTimings measured;
    const auto waitFence = [&](Frame& waited) -> HRESULT {
        const auto deadline = Clock::now() + kFenceWait;
        for (;;) {
            if (closing.load()) return HRESULT_FROM_WIN32(ERROR_CANCELLED);
            const auto result = vk_.vkWaitForFences(device_, 1, &waited.fence, VK_TRUE, 1000000);
            if (result == VK_SUCCESS) return S_OK;
            if (result != VK_TIMEOUT) return FromVk(result);
            if (Clock::now() >= deadline) return HRESULT_FROM_WIN32(WAIT_TIMEOUT);
        }
    };
    const auto frameNumber = frameIndex_;
    auto& frame = frames_[frameNumber];
    if (frame.submitted) {
        const auto waited = waitFence(frame);
        if (FAILED(waited)) return waited;
        WAR3_VK_TRY(vk_.vkResetFences(device_, 1, &frame.fence));
        frame.submitted = false;
    }
    // 推迟读回的缓冲还在被尚未完成的帧写入时，先等那一帧（最多落后一帧），再给新的读回用。
    if (capture && deferCapture && deferred_.pending) {
        auto& previous = frames_[deferred_.frame];
        if (previous.submitted && previous.serial == deferred_.serial) {
            const auto waited = waitFence(previous);
            if (FAILED(waited)) return waited;
        }
        deferred_.pending = false;
    }
    // 相机矩阵与 D3D11 后端逐位相同（同一份 ComputeSceneCamera）。
    const auto cameraMatrices = ComputeSceneCamera(camera, width_, height_, &projection_);
    // 太阳阴影的阴影图与颜色副本、点光的排序与立方阴影图：尺寸变了要先等在途的帧，所以放在录命令之前。
    const bool shadowsReady = sunShadows_->Active() && SUCCEEDED(PrepareSunShadowResources());
    const bool pointLights = PreparePointLights(cameraMatrices, measured.pointLights);

    // 窗口输出：先拿到一张交换链图像。窗口最小化或交换链过期时本帧只画离屏目标，照常截图。
    bool present = false;
    std::uint32_t imageIndex = 0;
    if (swap_.window) {
        // 交换链按建链那一刻的窗口大小建。改尺寸时编辑器先提交新尺寸、窗口随后才变，有的驱动之后也不报过期，
        // 交换链就停在旧尺寸：离屏画面按旧尺寸缩放后再被呈现，看起来比 D3D11 扁或宽。每帧核对窗口客户区，对不上就重建。
        if (swap_.swapchain && !swap_.dirty) {
            RECT client{};
            if (GetClientRect(swap_.window, &client)) {
                const auto clientWidth = client.right - client.left, clientHeight = client.bottom - client.top;
                if (clientWidth > 0 && clientHeight > 0
                    && (static_cast<std::uint32_t>(clientWidth) != swap_.clientWidth
                        || static_cast<std::uint32_t>(clientHeight) != swap_.clientHeight)) {
                    Trace("window client %ux%u -> %ldx%ld, target %ux%u: rebuilding swapchain",
                        swap_.clientWidth, swap_.clientHeight, static_cast<long>(clientWidth), static_cast<long>(clientHeight), width_, height_);
                    swap_.dirty = true;
                }
            }
        }
        if (swap_.dirty || !swap_.swapchain) {
            const auto hr = RecreateSwapchain();
            if (FAILED(hr)) return hr;
        }
        // 交换链跟上窗口以后，剩下的变形只可能是提交尺寸和窗口比例不同（呈现时按交换链尺寸拉伸离屏图）。
        if (swap_.swapchain && (swap_.extent.width != width_ || swap_.extent.height != height_)) {
            if (++extentMismatchFrames_ == 60 && !extentMismatchReported_) {
                extentMismatchReported_ = true;
                Trace("target %ux%u differs from swapchain %ux%u for 60 frames (presented stretched)",
                    width_, height_, swap_.extent.width, swap_.extent.height);
            }
        } else {
            extentMismatchFrames_ = 0;
        }
        if (swap_.swapchain && !frame.acquired) {
            // 上次出错时换掉的信号量没能重建：这里补建，失败就如实报错。
            VkSemaphoreCreateInfo create{VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO};
            WAR3_VK_TRY(vk_.vkCreateSemaphore(device_, &create, nullptr, &frame.acquired));
        }
        if (swap_.swapchain) {
            const auto deadline = Clock::now() + kFenceWait;
            for (;;) {
                if (closing.load()) return HRESULT_FROM_WIN32(ERROR_CANCELLED);
                const auto result = vk_.vkAcquireNextImageKHR(device_, swap_.swapchain, 16000000ull, frame.acquired,
                    VK_NULL_HANDLE, &imageIndex);
                if (result == VK_SUCCESS || result == VK_SUBOPTIMAL_KHR) {
                    present = true;
                    if (result == VK_SUBOPTIMAL_KHR) swap_.dirty = true;
                    break;
                }
                if (result == VK_ERROR_OUT_OF_DATE_KHR) { swap_.dirty = true; break; }
                if (result == VK_ERROR_SURFACE_LOST_KHR) {
                    const auto window = swap_.window;
                    DestroySurface();
                    swap_.window = window; swap_.dirty = true;
                    break;
                }
                if (result != VK_TIMEOUT && result != VK_NOT_READY) return FromVk(result);
                if (Clock::now() >= deadline) return HRESULT_FROM_WIN32(WAIT_TIMEOUT);
            }
        }
    }
    // 拿到图像后到提交前出错：展示引擎对 acquired 的信号还挂着。用一次只等待它的空提交把信号消费掉，
    // 之后信号量可照常复用（设备空闲不覆盖展示引擎的信号，直接销毁不合规）；空提交失败时才换新的。
    struct AcquiredGuard {
        VulkanScene& scene; Frame& frame; bool armed;
        ~AcquiredGuard() {
            if (!armed) return;
            const VkPipelineStageFlags stage = VK_PIPELINE_STAGE_ALL_COMMANDS_BIT;
            VkSubmitInfo consume{VK_STRUCTURE_TYPE_SUBMIT_INFO};
            consume.waitSemaphoreCount = 1;
            consume.pWaitSemaphores = &frame.acquired;
            consume.pWaitDstStageMask = &stage;
            const bool consumed = scene.vk_.vkQueueSubmit(scene.queue_, 1, &consume, VK_NULL_HANDLE) == VK_SUCCESS;
            scene.vk_.vkDeviceWaitIdle(scene.device_);
            if (!consumed) {
                scene.vk_.vkDestroySemaphore(scene.device_, frame.acquired, nullptr);
                frame.acquired = VK_NULL_HANDLE;
                VkSemaphoreCreateInfo create{VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO};
                if (scene.vk_.vkCreateSemaphore(scene.device_, &create, nullptr, &frame.acquired) != VK_SUCCESS)
                    frame.acquired = VK_NULL_HANDLE;
            }
            scene.swap_.dirty = true;
        }
    } acquiredGuard{*this, frame, present};

    WAR3_VK_TRY(vk_.vkResetCommandPool(device_, frame.pool, 0));
    VkCommandBufferBeginInfo begin{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
    begin.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    const auto commands = frame.commands;
    WAR3_VK_TRY(vk_.vkBeginCommandBuffer(commands, &begin));

    std::memcpy(viewProjection, &cameraMatrices.scene, sizeof(cameraMatrices.scene));
    std::copy(std::begin(cameraMatrices.eye), std::end(cameraMatrices.eye), cameraEye_);
    frame.uniformOffset = 0;
    frame.camera = Uniform(frame, &cameraMatrices.scene, sizeof(cameraMatrices.scene));
    frame.environment = Uniform(frame, &environment_, sizeof(environment_));

    GpuTimer* gpu = nullptr;
    std::uint32_t slot = 0;
    if (queries_ && !gpuTimers_[nextGpuTimer_].serial) {
        slot = static_cast<std::uint32_t>(nextGpuTimer_);
        gpu = &gpuTimers_[nextGpuTimer_];
        // Publish the query slot only after a successful submission.
        vk_.vkCmdResetQueryPool(commands, queries_, slot * kTimestampsPerTimer, kTimestampsPerTimer);
        vk_.vkCmdWriteTimestamp(commands, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, queries_, slot * kTimestampsPerTimer);
    }
    // 阴影投射物在主 pass 之前画：太阳每级一层阴影图，点光每盏投影灯六面。两种共用一次裁剪（一块紧凑实例缓冲）。
    // 时间戳槽 2、3 记太阳投射物，4、5 记接收端，6、7 记立方阴影投射物。
    const bool shadows = ComputeSunShadowCascades(cameraMatrices, measured.sunShadows, shadowsReady);
    const auto* pointPlan = pointLights && pointLights_->plan.lightCount && pointLights_->map ? &pointLights_->plan : nullptr;
    ShadowCullStats cull;
    if (shadows || pointPlan) CullShadowCasterBatches(frame, shadows ? &sunShadows_->data : nullptr, pointPlan, cull);
    if (shadows) DrawSunShadowCasters(frame, measured.sunShadows, cull, gpu ? slot * kTimestampsPerTimer + 2 : UINT32_MAX);
    DrawPointShadowCasters(frame, measured.pointLights, cull, gpu ? slot * kTimestampsPerTimer + 6 : UINT32_MAX);
    if (shadows || pointPlan) LogShadowCull(cull, shadows ? sunShadows_->data.cascadeCount : 0u);
    const bool pointShadows = pointLights_->readyMask != 0;
    // 全屏接收端：画了太阳阴影或本帧要加点光时跑（太阳没画时太阳强度为 0，只加点光）。
    const bool receiver = shadows || pointLights_->drawn;
    // 上一帧对两张目标的附件写入要先完成并可用，本帧的布局转换（也是一次写入）才不会与之冲突（同步验证的写后写）。
    // 深度上一帧末尾已转为 kDepthReadLayout，源阶段含片元着色器，接在那次转换和之后的采样读取后面。
    std::array<VkImageMemoryBarrier2, 2> toRender{
        ImageBarrier(target_.image, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
            VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT | VK_PIPELINE_STAGE_2_TRANSFER_BIT, VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT,
            VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT, VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT),
        ImageBarrier(depth_.image, VK_IMAGE_ASPECT_DEPTH_BIT, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_DEPTH_ATTACHMENT_OPTIMAL,
            VK_PIPELINE_STAGE_2_EARLY_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_2_LATE_FRAGMENT_TESTS_BIT
                | VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT,
            VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT,
            VK_PIPELINE_STAGE_2_EARLY_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_2_LATE_FRAGMENT_TESTS_BIT,
            VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT | VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_READ_BIT)};
    VkDependencyInfo dependency{VK_STRUCTURE_TYPE_DEPENDENCY_INFO};
    dependency.imageMemoryBarrierCount = 2;
    dependency.pImageMemoryBarriers = toRender.data();
    vk_.vkCmdPipelineBarrier2(commands, &dependency);

    VkRenderingAttachmentInfo color{VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO};
    color.imageView = target_.view;
    color.imageLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
    color.loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
    color.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
    color.clearValue.color = {{0.045f, 0.060f, 0.075f, 1.0f}};
    VkRenderingAttachmentInfo depth{VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO};
    depth.imageView = depth_.view;
    depth.imageLayout = VK_IMAGE_LAYOUT_DEPTH_ATTACHMENT_OPTIMAL;
    depth.loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
    depth.storeOp = VK_ATTACHMENT_STORE_OP_STORE; // 主 pass 后的全屏 pass 要从深度重建世界坐标
    depth.clearValue.depthStencil = {1.0f, 0};
    VkRenderingInfo rendering{VK_STRUCTURE_TYPE_RENDERING_INFO};
    rendering.renderArea = {{0, 0}, {width_, height_}};
    rendering.layerCount = 1;
    rendering.colorAttachmentCount = 1;
    rendering.pColorAttachments = &color;
    rendering.pDepthAttachment = &depth;
    vk_.vkCmdBeginRendering(commands, &rendering);
    const VkViewport viewport{0, 0, static_cast<float>(width_), static_cast<float>(height_), 0, 1};
    const VkRect2D scissor{{0, 0}, {width_, height_}};
    vk_.vkCmdSetViewport(commands, 0, 1, &viewport);
    vk_.vkCmdSetScissor(commands, 0, 1, &scissor);

    if (HasSkyLayer()) {
        // 天空最先画，用以镜头为原点的矩阵和自己的光；画完换回场景的并清深度，天空因此不遮挡场景里的任何东西。
        const auto sceneCamera = frame.camera, sceneEnvironment = frame.environment;
        frame.camera = Uniform(frame, &cameraMatrices.sky, sizeof(cameraMatrices.sky));
        if (skyLight_) {
            const auto lit = SkyEnvironmentConstants(environment_, *skyLight_);
            frame.environment = Uniform(frame, &lit, sizeof(lit));
        }
        DrawSkyLayers(frame);
        frame.camera = sceneCamera; frame.environment = sceneEnvironment;
        VkClearAttachment clearDepth{};
        clearDepth.aspectMask = VK_IMAGE_ASPECT_DEPTH_BIT;
        clearDepth.clearValue.depthStencil = {1.0f, 0};
        const VkClearRect whole{scissor, 0, 1};
        vk_.vkCmdClearAttachments(commands, 1, &clearDepth, 1, &whole);
    }
    // 顺序与 D3D11Scene::Draw 相同：base→transition→blight→贴花与不透明模型、粒子、附加层→水只读 depth→透明层→叠加线。
    const bool terrain = terrain_ && (indexCount_ != 0 || terrainGridGpu_.enabled);
    const VkDeviceSize zero = 0;
    if (terrainGridGpu_.enabled) {
        DrawTerrainGrid(frame, commands, false);
    } else if (indexCount_) {
        if (terrain) DrawTerrainBatches(frame, commands, false);
        else if (const auto pipeline = Pipeline({Vs::Main, Ps::Main, false, false, Depth::DefaultLess})) {
            vk_.vkCmdBindPipeline(commands, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline);
            PushBindings(frame, commands, Bindings{});
            vk_.vkCmdBindVertexBuffers(commands, 0, 1, &vertices_.buffer, &zero);
            vk_.vkCmdBindIndexBuffer(commands, indices_.buffer, 0, VK_INDEX_TYPE_UINT32);
            vk_.vkCmdDrawIndexed(commands, indexCount_, 1, 0, 0, 0);
        }
    } else if (const auto pipeline = Pipeline({Vs::Main, Ps::Main, true, false, Depth::DefaultLess})) {
        vk_.vkCmdBindPipeline(commands, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline);
        PushBindings(frame, commands, Bindings{});
        vk_.vkCmdBindVertexBuffers(commands, 0, 1, &grid_.buffer, &zero);
        vk_.vkCmdDraw(commands, gridCount_, 1, 0, 0);
    }
    DrawLayers(frame, true, true);
    models_->Draw(frame, false); models_->DrawParticles(frame, false); DrawLayers(frame, false, false);
    if (terrainGridGpu_.enabled) DrawTerrainGrid(frame, commands, true);
    else if (terrain) DrawTerrainBatches(frame, commands, true);
    models_->Draw(frame, true); models_->DrawParticles(frame, true); DrawLayers(frame, true, false);
    if (receiver) {
        // 世界（含半透明物体）画完：结束主 pass，接收端乘上太阳阴影、加上点光；叠加线随后在新 pass 里画，深度只读（叠加线不测深度）。
        vk_.vkCmdEndRendering(commands);
        DrawShadowReceiver(frame, cameraMatrices, shadows, gpu && shadows ? slot * kTimestampsPerTimer + 4 : UINT32_MAX);
        if (overlayCount_ != 0) {
            color.loadOp = VK_ATTACHMENT_LOAD_OP_LOAD;
            depth.imageLayout = Vk::kDepthReadLayout;
            depth.loadOp = VK_ATTACHMENT_LOAD_OP_LOAD;
            depth.storeOp = VK_ATTACHMENT_STORE_OP_NONE;
            vk_.vkCmdBeginRendering(commands, &rendering);
            vk_.vkCmdSetViewport(commands, 0, 1, &viewport);
            vk_.vkCmdSetScissor(commands, 0, 1, &scissor);
        }
    }
    if (overlayCount_ != 0) {
        // 编辑叠加线：顶点色、无雾、不测深度，始终可见。
        if (const auto pipeline = Pipeline({Vs::Main, Ps::Main, true, false, Depth::Off})) {
            vk_.vkCmdBindPipeline(commands, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline);
            PushBindings(frame, commands, Bindings{});
            vk_.vkCmdBindVertexBuffers(commands, 0, 1, &overlay_.buffer, &zero);
            vk_.vkCmdDraw(commands, overlayCount_, 1, 0, 0);
        }
    }
    if (!receiver || overlayCount_ != 0) vk_.vkCmdEndRendering(commands);
    if (gpu) vk_.vkCmdWriteTimestamp(commands, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, queries_, slot * kTimestampsPerTimer + 1);

    // 推迟读回写进单独的缓冲，下一帧不会覆盖它；同步截图照旧用 readback_。
    Buffer* readback = nullptr;
    if (capture) {
        if (deferCapture) {
            const auto bytes = VkDeviceSize(width_) * height_ * 4;
            if (deferred_.readback.size != bytes) {
                Destroy(deferred_.readback);
                const auto hr = CreateBuffer(bytes, VK_BUFFER_USAGE_TRANSFER_DST_BIT,
                    VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT, deferred_.readback);
                if (FAILED(hr)) return hr;
            }
            readback = &deferred_.readback;
        } else readback = &readback_;
    }
    {
        // 深度转为片元着色器可读的布局；要截图或呈现时颜色同时转为拷贝源。
        // 画了阴影时深度已在接收端前转为只读，这里只排在那之后的读取之后（同布局，不再转换）。
        std::array<VkImageMemoryBarrier2, 2> afterPass{
            ImageBarrier(depth_.image, VK_IMAGE_ASPECT_DEPTH_BIT, receiver ? kDepthReadLayout : VK_IMAGE_LAYOUT_DEPTH_ATTACHMENT_OPTIMAL,
                kDepthReadLayout,
                VK_PIPELINE_STAGE_2_EARLY_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_2_LATE_FRAGMENT_TESTS_BIT,
                VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT,
                VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT | VK_PIPELINE_STAGE_2_EARLY_FRAGMENT_TESTS_BIT
                    | VK_PIPELINE_STAGE_2_LATE_FRAGMENT_TESTS_BIT,
                VK_ACCESS_2_SHADER_SAMPLED_READ_BIT | VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_READ_BIT),
            ImageBarrier(target_.image, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
                VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT,
                VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT, VK_PIPELINE_STAGE_2_ALL_TRANSFER_BIT, VK_ACCESS_2_TRANSFER_READ_BIT)};
        dependency.imageMemoryBarrierCount = capture || present ? 2u : 1u;
        dependency.pImageMemoryBarriers = afterPass.data();
        vk_.vkCmdPipelineBarrier2(commands, &dependency);
    }
    if (present) {
        // 离屏目标拷进交换链图像（尺寸不同时缩放，只在窗口改尺寸的过渡帧出现），再转为可呈现。
        const auto image = swap_.images[imageIndex];
        auto toBlit = ImageBarrier(image, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
            VK_PIPELINE_STAGE_2_ALL_TRANSFER_BIT, 0, VK_PIPELINE_STAGE_2_ALL_TRANSFER_BIT, VK_ACCESS_2_TRANSFER_WRITE_BIT);
        dependency.imageMemoryBarrierCount = 1;
        dependency.pImageMemoryBarriers = &toBlit;
        vk_.vkCmdPipelineBarrier2(commands, &dependency);
        VkImageBlit blit{};
        blit.srcSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
        blit.srcOffsets[1] = {static_cast<std::int32_t>(width_), static_cast<std::int32_t>(height_), 1};
        blit.dstSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
        blit.dstOffsets[1] = {static_cast<std::int32_t>(swap_.extent.width), static_cast<std::int32_t>(swap_.extent.height), 1};
        const bool same = swap_.extent.width == width_ && swap_.extent.height == height_;
        vk_.vkCmdBlitImage(commands, target_.image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, image,
            VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &blit, same ? VK_FILTER_NEAREST : VK_FILTER_LINEAR);
        auto toPresent = ImageBarrier(image, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
            VK_IMAGE_LAYOUT_PRESENT_SRC_KHR, VK_PIPELINE_STAGE_2_ALL_TRANSFER_BIT, VK_ACCESS_2_TRANSFER_WRITE_BIT,
            VK_PIPELINE_STAGE_2_NONE, 0);
        dependency.pImageMemoryBarriers = &toPresent;
        vk_.vkCmdPipelineBarrier2(commands, &dependency);
    }
    if (readback) {
        VkBufferImageCopy region{};
        region.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
        region.imageExtent = {width_, height_, 1};
        vk_.vkCmdCopyImageToBuffer(commands, target_.image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, readback->buffer, 1, &region);
        VkBufferMemoryBarrier2 toHost{VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER_2};
        toHost.srcStageMask = VK_PIPELINE_STAGE_2_TRANSFER_BIT; toHost.srcAccessMask = VK_ACCESS_2_TRANSFER_WRITE_BIT;
        toHost.dstStageMask = VK_PIPELINE_STAGE_2_HOST_BIT; toHost.dstAccessMask = VK_ACCESS_2_HOST_READ_BIT;
        toHost.srcQueueFamilyIndex = toHost.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        toHost.buffer = readback->buffer; toHost.size = VK_WHOLE_SIZE;
        VkDependencyInfo hostDependency{VK_STRUCTURE_TYPE_DEPENDENCY_INFO};
        hostDependency.bufferMemoryBarrierCount = 1;
        hostDependency.pBufferMemoryBarriers = &toHost;
        vk_.vkCmdPipelineBarrier2(commands, &hostDependency);
    }
    WAR3_VK_TRY(vk_.vkEndCommandBuffer(commands));
    VkSubmitInfo submit{VK_STRUCTURE_TYPE_SUBMIT_INFO};
    submit.commandBufferCount = 1;
    submit.pCommandBuffers = &commands;
    const VkPipelineStageFlags waitStage = VK_PIPELINE_STAGE_TRANSFER_BIT;
    if (present) {
        submit.waitSemaphoreCount = 1;
        submit.pWaitSemaphores = &frame.acquired;
        submit.pWaitDstStageMask = &waitStage;
        submit.signalSemaphoreCount = 1;
        submit.pSignalSemaphores = &swap_.presentable[imageIndex];
    }
    WAR3_VK_TRY(vk_.vkQueueSubmit(queue_, 1, &submit, frame.fence));
    acquiredGuard.armed = false;
    if (gpu) {
        gpu->shadows = shadows;
        gpu->points = pointShadows;
        measured.gpuSerial = gpu->serial = ++gpuSerial_;
        nextGpuTimer_ = (nextGpuTimer_ + 1) % gpuTimers_.size();
    }
    frame.submitted = true;
    frame.serial = ++submitSerial_;
    frameIndex_ = (frameIndex_ + 1) % static_cast<std::uint32_t>(frames_.size());
    measured.drawCpuNs = Nanoseconds(Clock::now() - drawStart);

    // 离屏目标没有 Present：与 D3D11 离屏路径一样报告设备状态正常。挂窗口但窗口不可见时报告 DXGI_STATUS_OCCLUDED。
    measured.presentResult = swap_.window && !present ? DXGI_STATUS_OCCLUDED : S_OK;
    if (present) {
        const auto presentStart = Clock::now();
        VkPresentInfoKHR info{VK_STRUCTURE_TYPE_PRESENT_INFO_KHR};
        info.waitSemaphoreCount = 1;
        info.pWaitSemaphores = &swap_.presentable[imageIndex];
        info.swapchainCount = 1;
        info.pSwapchains = &swap_.swapchain;
        info.pImageIndices = &imageIndex;
        const auto result = vk_.vkQueuePresentKHR(queue_, &info);
        measured.presentCpuNs = Nanoseconds(Clock::now() - presentStart);
        if (result == VK_SUBOPTIMAL_KHR || result == VK_ERROR_OUT_OF_DATE_KHR) swap_.dirty = true;
        else if (result == VK_ERROR_SURFACE_LOST_KHR) {
            const auto window = swap_.window;
            DestroySurface();
            swap_.window = window; swap_.dirty = true;
        } else if (result != VK_SUCCESS) measured.presentResult = FromVk(result);
    }
    if (capture && deferCapture) {
        deferred_.width = width_; deferred_.height = height_;
        deferred_.frame = frameNumber; deferred_.serial = frame.serial;
        deferred_.deadline = Clock::now() + kFenceWait;
        deferred_.pending = true;
        capture->clear();
        measured.readbackCpuNs = 0;
    } else if (capture) {
        const auto readbackStart = Clock::now();
        const auto waited = waitFence(frame);
        if (FAILED(waited)) return waited;
        capture->resize(static_cast<std::size_t>(width_) * height_ * 4);
        std::memcpy(capture->data(), readback_.mapped, capture->size());
        measured.readbackCpuNs = Nanoseconds(Clock::now() - readbackStart);
    }
    measured.completedSteadyNs = Nanoseconds(Clock::now().time_since_epoch());
    if (timings) *timings = measured;
    return measured.presentResult;
} catch (HRESULT hr) { return hr; }
catch (const std::bad_alloc&) { return E_OUTOFMEMORY; }

HRESULT VulkanScene::TryCollectCapture(std::vector<std::uint8_t>& output) {
    if (!deferred_.pending) return E_UNEXPECTED;
    auto& frame = frames_[deferred_.frame];
    // 帧槽已被重新等待或再次提交（序号变了），说明这份拷贝早已完成。
    if (frame.submitted && frame.serial == deferred_.serial) {
        const auto result = vk_.vkGetFenceStatus(device_, frame.fence);
        if (result == VK_NOT_READY) {
            if (std::chrono::steady_clock::now() < deferred_.deadline) return S_FALSE;
            deferred_.pending = false;
            return HRESULT_FROM_WIN32(WAIT_TIMEOUT);
        }
        if (result != VK_SUCCESS) { deferred_.pending = false; return FromVk(result); }
    }
    deferred_.pending = false;
    try {
        output.resize(static_cast<std::size_t>(deferred_.width) * deferred_.height * 4);
        std::memcpy(output.data(), deferred_.readback.mapped, output.size());
    } catch (const std::bad_alloc&) { return E_OUTOFMEMORY; }
    return S_OK;
}

void VulkanScene::PollGpuTimings(std::vector<GpuTiming>& output) {
    if (!queries_) return;
    // 从最旧的在途查询开始，按提交顺序取；遇到未完成的即停，不等待 GPU。
    for (std::size_t k = 0; k < gpuTimers_.size(); ++k) {
        const auto index = (nextGpuTimer_ + k) % gpuTimers_.size();
        auto& timer = gpuTimers_[index];
        if (!timer.serial) continue;
        // 每个时间戳两个 64 位：值与可用标志。整帧两个总取；画了太阳阴影的帧再取投射物、接收端四个，画了立方阴影的帧再取两个。
        // 没写的时间戳永远不可用，所以按段分别取。
        std::array<std::uint64_t, kTimestampsPerTimer * 2> values{};
        auto result = VK_SUCCESS;
        bool pending = false;
        const auto read = [&](std::uint32_t first, std::uint32_t queries) {
            if (result != VK_SUCCESS) return;
            result = vk_.vkGetQueryPoolResults(device_, queries_, static_cast<std::uint32_t>(index * kTimestampsPerTimer) + first, queries,
                sizeof(std::uint64_t) * 2 * queries, values.data() + first * 2, sizeof(std::uint64_t) * 2,
                VK_QUERY_RESULT_64_BIT | VK_QUERY_RESULT_WITH_AVAILABILITY_BIT);
            pending |= result == VK_NOT_READY;
            for (std::uint32_t query = first; result == VK_SUCCESS && query < first + queries; ++query) pending |= !values[query * 2 + 1];
        };
        read(0, 2);
        if (timer.shadows) read(2, 4);
        if (timer.points) read(6, 2);
        if (pending) break;
        const auto elapsed = [&](std::uint32_t first, std::uint64_t& nanoseconds) {
            const auto begin = values[first * 2] & timestampMask_, end = values[first * 2 + 2] & timestampMask_;
            if (end < begin) return false;
            nanoseconds = static_cast<std::uint64_t>(static_cast<long double>(end - begin) * timestampPeriod_);
            return true;
        };
        GpuTiming timing;
        timing.serial = timer.serial;
        if (result == VK_SUCCESS) {
            timing.available = elapsed(0, timing.nanoseconds);
            timing.shadowTimes = timer.shadows && elapsed(2, timing.casterNs) && elapsed(4, timing.receiverNs);
            timing.pointTimes = timer.points && elapsed(6, timing.pointCasterNs);
        }
        output.push_back(timing);
        timer.serial = 0;
    }
}

bool VulkanScene::GpuTimingsPending() const noexcept {
    return std::any_of(gpuTimers_.begin(), gpuTimers_.end(), [](const auto& timer) { return timer.serial != 0; });
}

} // namespace War3Map::Render
