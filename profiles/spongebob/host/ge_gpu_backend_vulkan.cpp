#include "ge_gpu_backend.hpp"
#include "ge_diag.hpp"
#include "ge_vulkan_ui.hpp"

#if defined(SPONGEBOB_VULKAN_GE_BACKEND)

#include "spongebob_photo.hpp"
#include "spongebob_post_process.hpp"
#include "spongebob_accessibility.hpp"
#include "spongebob_texture_pack.hpp"
#include "spongebob_user_shader.hpp"
#include "spongebob_render_config.hpp"
#include "spongebob_runtime_log.hpp"
#include "vulkan/ge_spv.hpp"

#include <SDL.h>
#include <SDL_vulkan.h>
#include <vulkan/vulkan.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdlib>
#include <cstring>
#include <iostream>
#include <limits>
#include <mutex>
#include <string>
#include <string_view>
#include <tuple>
#include <unordered_map>
#include <vector>

namespace spongebob {
namespace {

constexpr std::uint32_t kReferenceWidth = 480u;
constexpr std::uint32_t kReferenceHeight = 272u;
constexpr std::size_t kGeometryUploadCapacity = 64u * 1024u * 1024u;
constexpr std::uint32_t kMaxDescriptorSets = 4096u;
constexpr std::uint32_t kUniformAlign = 256u;
constexpr std::uint32_t kMaxDraws = 32768u;

struct UploadVertex {
    float x{};
    float y{};
    float z{};
    float w{1.0f};
    std::uint32_t rgba{0xFFFFFFFFu};
    float u{};
    float v{};
    float fog_factor{1.0f};
    float q{1.0f};
};
static_assert(sizeof(UploadVertex) == 36u);

struct DrawUniforms {
    float row0[4]{};
    float row1[4]{};
    float row2[4]{};
    float row3[4]{};
    float view_z[4]{};
    float uv[4]{1.0f, 1.0f, 0.0f, 0.0f};
    float fog[4]{};
    std::uint32_t control[4]{};
    float color_mul[4]{1.0f, 1.0f, 1.0f, 1.0f};
    float color_add[4]{};
    std::uint32_t pixel0[4]{};
    std::uint32_t pixel1[4]{};
};
static_assert(sizeof(DrawUniforms) == 192u);
static_assert(offsetof(DrawUniforms, control) == 112u);
static_assert(offsetof(DrawUniforms, pixel0) == 160u);

#pragma pack(push, 1)
struct Packed0115 {
    std::uint8_t u{};
    std::uint8_t v{};
    std::uint16_t color{};
    std::int16_t x{};
    std::int16_t y{};
    std::int16_t z{};
};
#pragma pack(pop)
static_assert(sizeof(Packed0115) == 10u);

struct Batch {
    GeGpuDrawDescriptor draw{};
    std::uint32_t first_vertex{};
    std::uint32_t vertex_count{};
    std::uint32_t first_index{};
    std::uint32_t index_count{};
    bool indexed{};
    std::uint32_t logical_draw_count{1u};
    bool hardware_transform{};
    GeGpuHardwareTransform transform{};
    bool framebuffer_feedback{};
    std::uint32_t feedback_address{};
};

struct GpuImage {
    VkImage image{};
    VkDeviceMemory memory{};
    VkImageView view{};
    VkDescriptorSet set{};
    VkSampler sampler{};
    VkImageLayout layout{VK_IMAGE_LAYOUT_UNDEFINED};
    std::uint32_t width{};
    std::uint32_t height{};
    std::uint32_t mips{1u};
    std::unordered_map<std::uint64_t, VkDescriptorSet> draw_sets{};
};

struct Target {
    std::uint32_t address{};
    std::uint32_t logical_width{kReferenceWidth};
    std::uint32_t logical_height{kReferenceHeight};
    GpuImage color{};      // single-sample: what textures, copies and the window read
    GpuImage msaa_color{};  // with MSAA: drawn into, resolved to color at the end of each pass
    GpuImage snapshot{};
    VkImage depth{};
    VkDeviceMemory depth_memory{};
    VkImageView depth_view{};
    VkFramebuffer framebuffer{};
    VkImageLayout depth_layout{VK_IMAGE_LAYOUT_UNDEFINED};
    std::uint64_t last_render_epoch{};
    bool created{};
};

struct Texture {
    GeGpuDrawDescriptor descriptor{};
    GpuImage gpu{};
    std::vector<std::byte> rgba8;
    std::uint32_t mip_levels{1u};
    bool dirty{};
    std::uint64_t signature_epoch{};
    std::uint64_t last_used_epoch{};
    std::uint32_t pack_generation{};  // spongebob_texture_pack.hpp: decoded again when it changes
};

struct Staging {
    VkBuffer buffer{};
    VkDeviceMemory memory{};
};

// Direct presentation: with a Vulkan window the displayed target is blitted to
// the swapchain on the GPU and the menu drawn over it, instead of reading the
// frame back for SDL to upload again (that cost a slow laptop several ms).
struct Presenter {
    VkSurfaceKHR surface{};
    bool active{};
    VkSwapchainKHR swapchain{};
    VkFormat format{VK_FORMAT_UNDEFINED};
    VkColorSpaceKHR color_space{VK_COLOR_SPACE_SRGB_NONLINEAR_KHR};
    VkExtent2D extent{};
    bool readable{};  // images allow TRANSFER_SRC: window shots
    bool rebuild{};
    std::uint32_t image_count{};
    std::vector<VkImage> images;
    std::vector<VkImageView> views;
    std::vector<VkFramebuffer> framebuffers;
    std::vector<VkSemaphore> rendered;  // per image
    VkRenderPass render_pass{};         // the menu, over the blitted frame
    // The PSP screen's pixel grid ([Display] LcdGrid), multiplied over the blitted frame in render_pass.
    VkShaderModule lcd_vertex{};
    VkShaderModule lcd_fragment{};
    VkPipelineLayout lcd_layout{};
    VkPipeline lcd_pipeline{};
    bool lcd_failed{};
    static constexpr std::uint32_t kInFlight = 2u;
    std::array<VkCommandBuffer, kInFlight> commands{};
    std::array<VkFence, kInFlight> fences{};
    std::array<VkSemaphore, kInFlight> acquired{};
    std::array<bool, kInFlight> submitted{};
    std::uint32_t frame{};
    std::uint32_t shown_target{0xFFFFFFFFu};  // the display target on screen
    bool show_split{};  // the split-screen image instead (VulkanState::split)
    // A frame the CPU made (guest VRAM before the GE drew anything).
    bool show_cpu{};
    bool cpu_dirty{};
    GpuImage cpu_image{};
    VkBuffer cpu_staging{};
    VkDeviceMemory cpu_staging_memory{};
    void *cpu_mapped{};
    VkDeviceSize cpu_capacity{};
};

// Post-processing (spongebob_post_process.hpp, host/vulkan/post.frag): two passes
// over the shown frame at the internal resolution, before it is scaled to the
// window. Stage 0 draws accum[current] (FXAA, sharpening, then a blend with
// accum[previous]: the motion blur) and builds its mip chain (the bloom reads
// it); stage 1 draws `final` from it, which is what the window then shows.
struct PostImage {
    GpuImage image{};
    VkImageView attachment{};  // mip 0, to draw into
    VkFramebuffer framebuffer{};
};

struct PostConstants {
    float texel[2];
    float motion_blur, bloom, bloom_threshold, vignette, saturation, contrast, brightness, gamma;
    float sharpen, grain, scanlines, chromatic, time, bloom_lod;
    std::int32_t stage, fxaa, history_valid;
    float warmth;
    float tint[3], tint_amount, warp, pulse;
    std::int32_t color_filter;  // spongebob_accessibility.hpp
    float color_filter_strength, high_contrast;
};

struct PostProcessor {
    bool failed{};  // could not be set up: present without it
    VkRenderPass render_pass{};
    VkDescriptorSetLayout set_layout{};
    VkDescriptorPool pool{};
    std::array<VkDescriptorSet, Presenter::kInFlight * 2u> sets{};  // per frame in flight: stage 0, stage 1
    VkPipelineLayout layout{};
    VkPipeline pipeline{};
    VkShaderModule vertex{};
    VkShaderModule fragment{};
    VkSampler sampler{};
    std::array<PostImage, 2> accum{};
    PostImage final{};
    std::uint32_t width{};
    std::uint32_t height{};
    std::uint32_t mips{1u};
    std::uint32_t current{};
    bool history_valid{};
};

// The player's own shader (spongebob_user_shader.hpp): one more pass after the
// built-in effects, sharing their render pass, sampler and descriptor layout.
// Two outputs, swapped every frame: the other one is the shader's u_previous.
struct UserConstants {
    float resolution[2];
    float time;
    std::int32_t frame;
    float params[4];
};

struct UserPass {
    std::uint64_t generation{};  // of the program the pipeline was made from
    VkPipelineLayout layout{};
    VkPipeline pipeline{};
    VkShaderModule fragment{};
    VkDescriptorPool pool{};
    std::array<VkDescriptorSet, Presenter::kInFlight> sets{};
    std::array<PostImage, 2> out{};
    std::uint32_t width{};
    std::uint32_t height{};
    std::uint32_t current{};
    bool history_valid{};
    std::int32_t frame{};
};

// Ambient occlusion and light rays (PostProcess.AmbientOcclusion / LightRays):
// drawn inside the frame, when the 3D world is done and before the HUD. A pass
// at half resolution reads the frame's depth (ao into red, rays into green);
// another blends that over the target: color = color * ao + rays * light.
struct DepthConstants {
    float size[2];
    float focal[2];
    float p10, p14;
    float zscale, zcenter;
    float radius, occlusion, rays, sky;
    float sun[2];
    float sun_facing, pad;
};

struct ApplyConstants {
    float texel[2];
    float pad[2];
    float light[4];
};

struct DepthEffects {
    bool failed{};
    VkRenderPass render_pass{};
    VkRenderPass distance_pass{};
    VkDescriptorSetLayout set_layout{};
    VkDescriptorPool pool{};
    std::array<VkDescriptorSet, 6> sets{};  // per frame slot: distance, effects and apply passes
    VkPipelineLayout depth_layout{};
    VkPipelineLayout apply_layout{};
    VkPipeline distance_pipeline{};
    VkPipeline depth_pipeline{};
    VkPipeline apply_pipeline{};
    VkShaderModule vertex{};
    VkShaderModule distance_fragment{};
    VkShaderModule depth_fragment{};
    VkShaderModule apply_fragment{};
    VkSampler nearest{};
    VkSampler linear{};
    GpuImage image{};
    VkFramebuffer framebuffer{};
    GpuImage distance{};  // half size: how far each pixel is (read from the depth once)
    VkFramebuffer distance_framebuffer{};
    std::uint32_t width{};
    std::uint32_t height{};
};

struct VulkanState {
    std::recursive_mutex mutex;
    // Rendering.MSAA, clamped to what the device supports for color and depth.
    VkSampleCountFlagBits samples{VK_SAMPLE_COUNT_1_BIT};
    Presenter present{};
    PostProcessor post{};
    UserPass user{};
    DepthEffects depth_fx{};
    bool depth_sampleable{};  // the depth images can be read by shaders (at this MSAA)
    // The first 3D camera of the frame (ge_gpu_backend_observe_camera): where the light comes from.
    std::array<float, 12> camera_view{};
    std::array<float, 16> camera_projection{};
    std::uint64_t camera_epoch{~std::uint64_t{0}};
    // Split screen (ge_gpu_backend_set_split_view): each finished frame of a
    // player's view puts its middle half into that player's half of `split`,
    // and `split` is what is shown or read back.
    GpuImage split{};
    std::uint32_t split_view{};    // the view of the frame being finished: 0 none, 1 left, 2 right
    bool split_fresh{};            // `split` holds nothing yet: clear it first
    std::uint32_t split_only{};    // 1 or 2: whole frames of that view only (online)
    GeGpuBackendReport report{};
    bool enabled{};
    VkInstance instance{};
    VkDebugUtilsMessengerEXT debug_messenger{};
    VkPhysicalDevice physical{};
    VkDevice device{};
    VkQueue queue{};
    std::uint32_t queue_family{0u};
    VkCommandPool pool{};
    VkCommandBuffer command{};
    VkRenderPass render_pass{};
    VkPipelineLayout pipeline_layout{};
    VkDescriptorSetLayout set_layout{};
    VkDescriptorPool descriptor_pool{};
    std::uint32_t descriptor_sets_live{};
    VkShaderModule vertex_shader{};
    VkShaderModule fragment_shader{};
    VkBuffer geometry{};
    VkDeviceMemory geometry_memory{};
    void *geometry_mapped{};
    VkBuffer uniforms{};
    VkDeviceMemory uniform_memory{};
    void *uniform_mapped{};
    VkBuffer readback{};
    VkDeviceMemory readback_memory{};
    void *readback_mapped{};
    bool readback_coherent{true};  // false: invalidate before each CPU read
    // Frame pipelining: two slots. Frame N records into slot k and is submitted
    // without waiting; the CPU then waits for frame N-1 (slot k^1), which the GPU
    // finished while the game ran, and presents it. Geometry, uniform and readback
    // buffers are one allocation with a region per slot (descriptor sets reference
    // the uniform buffer, so it cannot be swapped per slot).
    static constexpr std::uint32_t kFrameSlots = 2u;
    std::array<VkCommandBuffer, kFrameSlots> commands{};
    std::array<VkFence, kFrameSlots> fences{};
    std::array<bool, kFrameSlots> slot_pending{};
    std::array<bool, kFrameSlots> slot_display_ready{};
    std::array<std::vector<Staging>, kFrameSlots> slot_staging{};
    std::uint32_t frame_slot{};
    VkDeviceSize geometry_slot_bytes{};
    VkDeviceSize uniform_slot_bytes{};
    VkDeviceSize readback_slot_bytes{};
    Texture white{};
    std::unordered_map<std::uint64_t, VkPipeline> pipelines{};
    std::unordered_map<std::uint64_t, VkSampler> sampler_cache{};
    bool sampler_anisotropy{};
    float max_sampler_anisotropy{1.0f};
    std::unordered_map<std::uint64_t, Texture> textures{};
    std::unordered_map<std::uint32_t, Target> targets{};
    std::vector<Staging> staging;
    std::vector<UploadVertex> vertices;
    std::vector<std::uint32_t> indices;
    std::vector<Batch> batches;
    // The last finished frame: a view of the mapped readback slot the GPU
    // copied it to, so the window uploads it without another CPU copy. Valid
    // until the next finish reuses that slot; had_frame stays once one came.
    std::span<const std::byte> frame_view;
    bool had_frame{false};
    // GPU time of each frame: two timestamps per slot, read when it retires.
    VkQueryPool timestamps{};
    double timestamp_ns{};  // ns per tick; 0 = the queue has no timestamps
    std::array<bool, kFrameSlots> slot_timed{};
    std::uint64_t gpu_ns_total{};
    std::uint64_t gpu_frames{};
    std::vector<std::byte> last_texture_rgba;
    std::uint32_t uniform_align{kUniformAlign};
    std::uint32_t target_width{kReferenceWidth};
    std::uint32_t target_height{kReferenceHeight};
    std::uint32_t display_framebuffer{};
    std::uint32_t display_logical_width{kReferenceWidth};
    std::uint32_t display_logical_height{kReferenceHeight};
    std::uint32_t last_registered_framebuffer_target{0xFFFFFFFFu};
    std::uint64_t frame_epoch{1u};
    bool pass_open{};
    Target *current_target{};
};

VulkanState &state() {
    static VulkanState s;
    return s;
}

std::uint64_t hash_mix(std::uint64_t hash, std::uint64_t value) noexcept {
    hash ^= value + 0x9E3779B97F4A7C15ull + (hash << 6u) + (hash >> 2u);
    return hash;
}

std::uint64_t texture_key(const GeGpuDrawDescriptor &draw) noexcept {
    if (draw.texture_cache_key_hint != 0u) return draw.texture_cache_key_hint;
    std::uint64_t key = 0xCBF29CE484222325ull;
    const std::uint32_t levels = draw.texture_level_addresses[0] != 0u && draw.texture_mipmap_enabled
        ? std::min<std::uint32_t>(8u, draw.texture_max_level + 1u) : 1u;
    key = hash_mix(key, levels);
    for (std::uint32_t level = 0u; level < levels; ++level) {
        key = hash_mix(key, draw.texture_level_addresses[level] != 0u
            ? draw.texture_level_addresses[level] : draw.texture_address);
        key = hash_mix(key, draw.texture_level_buffer_widths[level] != 0u
            ? draw.texture_level_buffer_widths[level] : draw.texture_buffer_width);
        key = hash_mix(key, draw.texture_level_widths[level] != 0u
            ? draw.texture_level_widths[level] : draw.texture_width);
        key = hash_mix(key, draw.texture_level_heights[level] != 0u
            ? draw.texture_level_heights[level] : draw.texture_height);
    }
    key = hash_mix(key, draw.texture_format);
    key = hash_mix(key, draw.clut_address);
    key = hash_mix(key, draw.clut_format);
    key = hash_mix(key, draw.clut_shift);
    key = hash_mix(key, draw.clut_mask);
    key = hash_mix(key, draw.clut_start);
    key = hash_mix(key, draw.clut_checksum);
    if (draw.recolor != 0u) key = hash_mix(key, draw.recolor);
    key = hash_mix(key, static_cast<std::uint64_t>(draw.texture_swizzled));
    key = hash_mix(key, static_cast<std::uint64_t>(draw.texture_min_linear));
    key = hash_mix(key, static_cast<std::uint64_t>(draw.texture_mag_linear));
    key = hash_mix(key, static_cast<std::uint64_t>(draw.texture_mipmap_enabled));
    key = hash_mix(key, static_cast<std::uint64_t>(draw.texture_mipmap_linear));
    key = hash_mix(key, draw.texture_max_level);
    key = hash_mix(key, draw.texture_level_mode);
    key = hash_mix(key, static_cast<std::uint32_t>(draw.texture_level_offset16));
    key = hash_mix(key, draw.texture_selected_level);
    key = hash_mix(key, static_cast<std::uint64_t>(draw.texture_clamp_u));
    key = hash_mix(key, static_cast<std::uint64_t>(draw.texture_clamp_v));
    return key;
}

std::uint32_t find_memory_type(VulkanState &s, std::uint32_t bits, VkMemoryPropertyFlags flags) {
    VkPhysicalDeviceMemoryProperties properties{};
    vkGetPhysicalDeviceMemoryProperties(s.physical, &properties);
    for (std::uint32_t index = 0u; index < properties.memoryTypeCount; ++index) {
        if ((bits & (1u << index)) != 0u &&
            (properties.memoryTypes[index].propertyFlags & flags) == flags)
            return index;
    }
    return 0xFFFFFFFFu;
}

bool create_buffer(VulkanState &s, VkDeviceSize size, VkBufferUsageFlags usage,
                   VkMemoryPropertyFlags properties, VkBuffer &buffer, VkDeviceMemory &memory,
                   void **mapped, std::string &error) {
    VkBufferCreateInfo info{};
    info.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
    info.size = size;
    info.usage = usage;
    info.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
    if (vkCreateBuffer(s.device, &info, nullptr, &buffer) != VK_SUCCESS) {
        error = "vkCreateBuffer failed";
        return false;
    }
    VkMemoryRequirements requirements{};
    vkGetBufferMemoryRequirements(s.device, buffer, &requirements);
    VkMemoryAllocateInfo alloc{};
    alloc.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
    alloc.allocationSize = requirements.size;
    alloc.memoryTypeIndex = find_memory_type(s, requirements.memoryTypeBits, properties);
    if (alloc.memoryTypeIndex == 0xFFFFFFFFu ||
        vkAllocateMemory(s.device, &alloc, nullptr, &memory) != VK_SUCCESS ||
        vkBindBufferMemory(s.device, buffer, memory, 0) != VK_SUCCESS) {
        error = "Vulkan buffer memory allocation failed";
        return false;
    }
    if (mapped != nullptr &&
        vkMapMemory(s.device, memory, 0, size, 0, mapped) != VK_SUCCESS) {
        error = "vkMapMemory failed";
        return false;
    }
    return true;
}

void transition_image(VkCommandBuffer command, VkImage image, VkImageLayout &current,
                      VkImageLayout next, VkImageAspectFlags aspect, std::uint32_t levels) {
    if (image == VK_NULL_HANDLE || current == next) return;
    VkImageMemoryBarrier barrier{};
    barrier.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
    barrier.oldLayout = current;
    barrier.newLayout = next;
    barrier.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    barrier.image = image;
    barrier.subresourceRange.aspectMask = aspect;
    barrier.subresourceRange.levelCount = levels;
    barrier.subresourceRange.layerCount = 1u;
    barrier.srcAccessMask = current == VK_IMAGE_LAYOUT_UNDEFINED ? 0u
        : static_cast<VkAccessFlags>(VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT);
    barrier.dstAccessMask = VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT;
    vkCmdPipelineBarrier(command, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,
                         VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 0, nullptr, 0, nullptr, 1, &barrier);
    current = next;
}

bool create_image(VulkanState &s, GpuImage &image, std::uint32_t width, std::uint32_t height,
                  std::uint32_t mips, VkFormat format, VkImageUsageFlags usage,
                  VkImageAspectFlags aspect, std::string &error,
                  VkSampleCountFlagBits samples = VK_SAMPLE_COUNT_1_BIT) {
    image.width = width;
    image.height = height;
    image.mips = mips;
    VkImageCreateInfo info{};
    info.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO;
    info.imageType = VK_IMAGE_TYPE_2D;
    info.format = format;
    info.extent = {width, height, 1u};
    info.mipLevels = mips;
    info.arrayLayers = 1u;
    info.samples = samples;
    info.tiling = VK_IMAGE_TILING_OPTIMAL;
    info.usage = usage;
    info.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    if (vkCreateImage(s.device, &info, nullptr, &image.image) != VK_SUCCESS) {
        error = "vkCreateImage failed";
        return false;
    }
    VkMemoryRequirements requirements{};
    vkGetImageMemoryRequirements(s.device, image.image, &requirements);
    VkMemoryAllocateInfo alloc{};
    alloc.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
    alloc.allocationSize = requirements.size;
    alloc.memoryTypeIndex = find_memory_type(s, requirements.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
    if (alloc.memoryTypeIndex == 0xFFFFFFFFu)
        alloc.memoryTypeIndex = find_memory_type(s, requirements.memoryTypeBits, 0);
    if (alloc.memoryTypeIndex == 0xFFFFFFFFu ||
        vkAllocateMemory(s.device, &alloc, nullptr, &image.memory) != VK_SUCCESS ||
        vkBindImageMemory(s.device, image.image, image.memory, 0) != VK_SUCCESS) {
        error = "Vulkan image memory allocation failed";
        return false;
    }
    VkImageViewCreateInfo view{};
    view.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
    view.image = image.image;
    view.viewType = VK_IMAGE_VIEW_TYPE_2D;
    view.format = format;
    view.subresourceRange.aspectMask = aspect;
    view.subresourceRange.levelCount = mips;
    view.subresourceRange.layerCount = 1u;
    if (vkCreateImageView(s.device, &view, nullptr, &image.view) != VK_SUCCESS) {
        error = "vkCreateImageView failed";
        return false;
    }
    image.layout = VK_IMAGE_LAYOUT_UNDEFINED;
    return true;
}

void destroy_image(VulkanState &s, GpuImage &image) noexcept {
    if (s.device != VK_NULL_HANDLE) {
        if (s.descriptor_pool != VK_NULL_HANDLE) {
            if (image.set != VK_NULL_HANDLE) {
                vkFreeDescriptorSets(s.device, s.descriptor_pool, 1u, &image.set);
                if (s.descriptor_sets_live > 0u) --s.descriptor_sets_live;
            }
            for (auto &entry : image.draw_sets) {
                if (entry.second == VK_NULL_HANDLE) continue;
                vkFreeDescriptorSets(s.device, s.descriptor_pool, 1u, &entry.second);
                if (s.descriptor_sets_live > 0u) --s.descriptor_sets_live;
            }
        }
        if (image.view) vkDestroyImageView(s.device, image.view, nullptr);
        if (image.image) vkDestroyImage(s.device, image.image, nullptr);
        if (image.memory) vkFreeMemory(s.device, image.memory, nullptr);
        if (image.sampler) vkDestroySampler(s.device, image.sampler, nullptr);
    }
    image = {};
}

VkSampler make_sampler(VulkanState &s, const GeGpuDrawDescriptor &draw) {
    VkSamplerCreateInfo info{};
    info.sType = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO;
    info.magFilter = draw.texture_mag_linear ? VK_FILTER_LINEAR : VK_FILTER_NEAREST;
    info.minFilter = draw.texture_min_linear ? VK_FILTER_LINEAR : VK_FILTER_NEAREST;
    info.mipmapMode = draw.texture_mipmap_enabled && draw.texture_mipmap_linear
        ? VK_SAMPLER_MIPMAP_MODE_LINEAR : VK_SAMPLER_MIPMAP_MODE_NEAREST;
    info.addressModeU = draw.texture_clamp_u ? VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE
                                             : VK_SAMPLER_ADDRESS_MODE_REPEAT;
    info.addressModeV = draw.texture_clamp_v ? VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE
                                             : VK_SAMPLER_ADDRESS_MODE_REPEAT;
    info.addressModeW = VK_SAMPLER_ADDRESS_MODE_REPEAT;
    info.maxLod = 16.0f;
    VkSampler sampler{};
    if (vkCreateSampler(s.device, &info, nullptr, &sampler) != VK_SUCCESS) return VK_NULL_HANDLE;
    ++s.report.texture_samplers_created;
    return sampler;
}

void evict_stale_textures(VulkanState &s, std::uint32_t slots_needed) {
    if (s.descriptor_sets_live + slots_needed <= kMaxDescriptorSets) return;
    std::vector<std::pair<std::uint64_t, std::uint64_t>> stale;
    stale.reserve(s.textures.size());
    for (const auto &entry : s.textures) {
        const Texture &texture = entry.second;
        if (texture.dirty || texture.gpu.set == VK_NULL_HANDLE ||
            texture.last_used_epoch >= s.frame_epoch)
            continue;
        stale.emplace_back(texture.last_used_epoch, entry.first);
    }
    std::sort(stale.begin(), stale.end());
    for (const auto &item : stale) {
        if (s.descriptor_sets_live + slots_needed <= kMaxDescriptorSets) break;
        const auto found = s.textures.find(item.second);
        if (found == s.textures.end()) continue;
        destroy_image(s, found->second.gpu);
        s.textures.erase(found);
    }
}

VkDescriptorSet allocate_combined_set(VulkanState &s, VkImageView view, VkSampler sampler,
                                      std::string &error) {
    if (view == VK_NULL_HANDLE || sampler == VK_NULL_HANDLE) return VK_NULL_HANDLE;
    evict_stale_textures(s, 1u);
    VkDescriptorSet set = VK_NULL_HANDLE;
    VkDescriptorSetAllocateInfo alloc{};
    alloc.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO;
    alloc.descriptorPool = s.descriptor_pool;
    alloc.descriptorSetCount = 1u;
    alloc.pSetLayouts = &s.set_layout;
    if (vkAllocateDescriptorSets(s.device, &alloc, &set) != VK_SUCCESS) {
        error = "vkAllocateDescriptorSets failed";
        return VK_NULL_HANDLE;
    }
    VkDescriptorBufferInfo uniform{};
    uniform.buffer = s.uniforms;
    uniform.range = sizeof(DrawUniforms);
    VkDescriptorImageInfo sampled{};
    sampled.sampler = sampler;
    sampled.imageView = view;
    sampled.imageLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
    VkWriteDescriptorSet writes[2]{};
    writes[0].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
    writes[0].dstSet = set;
    writes[0].dstBinding = 0u;
    writes[0].descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC;
    writes[0].descriptorCount = 1u;
    writes[0].pBufferInfo = &uniform;
    writes[1].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
    writes[1].dstSet = set;
    writes[1].dstBinding = 1u;
    writes[1].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
    writes[1].descriptorCount = 1u;
    writes[1].pImageInfo = &sampled;
    vkUpdateDescriptorSets(s.device, 2u, writes, 0u, nullptr);
    ++s.descriptor_sets_live;
    ++s.report.texture_descriptor_sets_allocated;
    return set;
}

bool write_descriptor(VulkanState &s, GpuImage &image, std::string &error) {
    if (image.set != VK_NULL_HANDLE) return true;
    image.set = allocate_combined_set(
        s, image.view, image.sampler != VK_NULL_HANDLE ? image.sampler : s.white.gpu.sampler, error);
    return image.set != VK_NULL_HANDLE;
}

std::uint64_t draw_sampler_key(const GeGpuDrawDescriptor &draw) noexcept {
    const std::uint32_t anisotropy =
        std::clamp(spongebob_render_configuration().rendering.anisotropic_filtering, 1u, 16u);
    std::uint64_t key = draw.texture_min_linear ? 1u : 0u;
    key = hash_mix(key, draw.texture_mag_linear ? 1u : 0u);
    key = hash_mix(key, (draw.texture_mipmap_enabled && draw.texture_mipmap_linear) ? 1u : 0u);
    key = hash_mix(key, draw.texture_clamp_u ? 1u : 0u);
    key = hash_mix(key, draw.texture_clamp_v ? 1u : 0u);
    key = hash_mix(key, draw.texture_level_mode);
    key = hash_mix(key, static_cast<std::uint32_t>(draw.texture_level_offset16));
    key = hash_mix(key, draw.texture_selected_level);
    key = hash_mix(key, draw.texture_max_level);
    key = hash_mix(key, anisotropy);
    return key;
}

VkSampler sampler_for(VulkanState &s, const GeGpuDrawDescriptor &draw) {
    const std::uint64_t key = draw_sampler_key(draw);
    if (const auto found = s.sampler_cache.find(key); found != s.sampler_cache.end())
        return found->second;
    const std::uint32_t anisotropy =
        std::clamp(spongebob_render_configuration().rendering.anisotropic_filtering, 1u, 16u);
    const bool mip_linear = draw.texture_mipmap_enabled && draw.texture_mipmap_linear;
    VkSamplerCreateInfo info{};
    info.sType = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO;
    info.magFilter = draw.texture_mag_linear ? VK_FILTER_LINEAR : VK_FILTER_NEAREST;
    info.minFilter = draw.texture_min_linear ? VK_FILTER_LINEAR : VK_FILTER_NEAREST;
    info.mipmapMode = mip_linear ? VK_SAMPLER_MIPMAP_MODE_LINEAR : VK_SAMPLER_MIPMAP_MODE_NEAREST;
    info.addressModeU = draw.texture_clamp_u ? VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE
                                             : VK_SAMPLER_ADDRESS_MODE_REPEAT;
    info.addressModeV = draw.texture_clamp_v ? VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE
                                             : VK_SAMPLER_ADDRESS_MODE_REPEAT;
    info.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    info.mipLodBias = static_cast<float>(draw.texture_level_offset16) / 16.0f;
    info.minLod = 0.0f;
    info.maxLod = static_cast<float>(std::max<std::uint32_t>(1u, draw.texture_max_level + 1u));
    if (draw.texture_level_mode == 1u) {
        const float level = static_cast<float>(draw.texture_selected_level);
        info.minLod = level;
        info.maxLod = level;
    }
    if (s.sampler_anisotropy && anisotropy > 1u && draw.texture_mipmap_enabled) {
        info.anisotropyEnable = VK_TRUE;
        info.maxAnisotropy = std::min(static_cast<float>(anisotropy), s.max_sampler_anisotropy);
    }
    VkSampler sampler = VK_NULL_HANDLE;
    if (vkCreateSampler(s.device, &info, nullptr, &sampler) != VK_SUCCESS) return VK_NULL_HANDLE;
    s.sampler_cache.emplace(key, sampler);
    ++s.report.texture_samplers_created;
    return sampler;
}

VkDescriptorSet descriptor_for_draw(VulkanState &s, GpuImage &image, const GeGpuDrawDescriptor &draw,
                                    std::string &error) {
    if (image.view == VK_NULL_HANDLE) return VK_NULL_HANDLE;
    const std::uint64_t key = draw_sampler_key(draw);
    if (const auto found = image.draw_sets.find(key); found != image.draw_sets.end())
        return found->second;
    const VkSampler sampler = sampler_for(s, draw);
    const VkDescriptorSet set = allocate_combined_set(s, image.view, sampler, error);
    if (set == VK_NULL_HANDLE) return VK_NULL_HANDLE;
    image.draw_sets.emplace(key, set);
    return set;
}

Target *find_target(VulkanState &s, std::uint32_t address) {
    address &= 0x001FFFF0u;
    const auto found = s.targets.find(address);
    return found == s.targets.end() ? nullptr : &found->second;
}

bool ensure_target(VulkanState &s, std::uint32_t address, std::string &error) {
    address &= 0x001FFFF0u;
    if (find_target(s, address) != nullptr) return true;
    Target target{};
    target.address = address;
    target.logical_width = kReferenceWidth;
    target.logical_height = kReferenceHeight;
    if (!create_image(s, target.color, s.target_width, s.target_height, 1u,
                      VK_FORMAT_R8G8B8A8_UNORM,
                      VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT |
                          VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT,
                      VK_IMAGE_ASPECT_COLOR_BIT, error))
        return false;
    if (s.samples != VK_SAMPLE_COUNT_1_BIT &&
        !create_image(s, target.msaa_color, s.target_width, s.target_height, 1u, VK_FORMAT_R8G8B8A8_UNORM,
                      VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT,
                      VK_IMAGE_ASPECT_COLOR_BIT, error, s.samples))
        return false;
    VkImageCreateInfo depth_info{};
    depth_info.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO;
    depth_info.imageType = VK_IMAGE_TYPE_2D;
    depth_info.format = VK_FORMAT_D32_SFLOAT;
    depth_info.extent = {s.target_width, s.target_height, 1u};
    depth_info.mipLevels = 1u;
    depth_info.arrayLayers = 1u;
    depth_info.samples = s.samples;
    depth_info.tiling = VK_IMAGE_TILING_OPTIMAL;
    depth_info.usage = VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT |
                       (s.depth_sampleable ? VK_IMAGE_USAGE_SAMPLED_BIT : 0u);
    if (vkCreateImage(s.device, &depth_info, nullptr, &target.depth) != VK_SUCCESS) {
        error = "vkCreateImage(depth) failed";
        return false;
    }
    VkMemoryRequirements requirements{};
    vkGetImageMemoryRequirements(s.device, target.depth, &requirements);
    VkMemoryAllocateInfo alloc{};
    alloc.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
    alloc.allocationSize = requirements.size;
    alloc.memoryTypeIndex = find_memory_type(s, requirements.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
    if (alloc.memoryTypeIndex == 0xFFFFFFFFu ||
        vkAllocateMemory(s.device, &alloc, nullptr, &target.depth_memory) != VK_SUCCESS ||
        vkBindImageMemory(s.device, target.depth, target.depth_memory, 0) != VK_SUCCESS) {
        error = "Vulkan depth allocation failed";
        return false;
    }
    VkImageViewCreateInfo view{};
    view.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
    view.image = target.depth;
    view.viewType = VK_IMAGE_VIEW_TYPE_2D;
    view.format = VK_FORMAT_D32_SFLOAT;
    view.subresourceRange.aspectMask = VK_IMAGE_ASPECT_DEPTH_BIT;
    view.subresourceRange.levelCount = 1u;
    view.subresourceRange.layerCount = 1u;
    if (vkCreateImageView(s.device, &view, nullptr, &target.depth_view) != VK_SUCCESS) {
        error = "vkCreateImageView(depth) failed";
        return false;
    }
    // With MSAA: draw into the multisampled pair, resolve into color.
    const bool msaa = s.samples != VK_SAMPLE_COUNT_1_BIT;
    VkImageView attachments[]{msaa ? target.msaa_color.view : target.color.view, target.depth_view,
                              target.color.view};
    VkFramebufferCreateInfo framebuffer{};
    framebuffer.sType = VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO;
    framebuffer.renderPass = s.render_pass;
    framebuffer.attachmentCount = msaa ? 3u : 2u;
    framebuffer.pAttachments = attachments;
    framebuffer.width = s.target_width;
    framebuffer.height = s.target_height;
    framebuffer.layers = 1u;
    if (vkCreateFramebuffer(s.device, &framebuffer, nullptr, &target.framebuffer) != VK_SUCCESS) {
        error = "vkCreateFramebuffer failed";
        return false;
    }
    target.created = true;
    s.targets.emplace(address, std::move(target));
    ++s.report.framebuffer_targets_observed;
    ++s.report.native_framebuffer_targets;
    s.report.depth_image_created = true;
    s.report.depth_image_memory_bound = true;
    s.report.depth_image_view_created = true;
    s.report.depth_attachment_active = true;
    s.report.offscreen_image_created = true;
    s.report.offscreen_image_memory_bound = true;
    s.report.offscreen_image_view_created = true;
    s.report.framebuffer_created = true;
    return true;
}

void note_logical_size(VulkanState &s, std::uint32_t address, std::uint32_t width, std::uint32_t height) {
    Target *target = find_target(s, address);
    if (target == nullptr) return;
    if (width != 0u) target->logical_width = width;
    if (height != 0u) target->logical_height = height;
}

UploadVertex make_upload_vertex(const GeGpuVertex &source) noexcept {
    return {source.x, source.y, source.z, source.w, source.rgba, source.u, source.v,
            source.fog_factor, source.q};
}

float expand5(std::uint32_t value) noexcept {
    value &= 31u;
    const std::uint32_t expanded = (value << 3u) | (value >> 2u);
    return static_cast<float>(expanded) * (1.0f / 255.0f);
}

UploadVertex decode_packed(const Packed0115 &packed) noexcept {
    UploadVertex vertex{};
    vertex.x = static_cast<float>(packed.x) * (1.0f / 32768.0f);
    vertex.y = static_cast<float>(packed.y) * (1.0f / 32768.0f);
    vertex.z = static_cast<float>(packed.z) * (1.0f / 32768.0f);
    vertex.w = 1.0f;
    vertex.u = static_cast<float>(packed.u) * (1.0f / 128.0f);
    vertex.v = static_cast<float>(packed.v) * (1.0f / 128.0f);
    vertex.q = 1.0f;
    const std::uint32_t r = static_cast<std::uint32_t>(std::lround(expand5(packed.color) * 255.0f));
    const std::uint32_t g = static_cast<std::uint32_t>(std::lround(expand5(packed.color >> 5u) * 255.0f));
    const std::uint32_t b = static_cast<std::uint32_t>(std::lround(expand5(packed.color >> 10u) * 255.0f));
    const std::uint32_t a = (packed.color & 0x8000u) != 0u ? 255u : 0u;
    vertex.rgba = r | (g << 8u) | (b << 16u) | (a << 24u);
    return vertex;
}

std::array<float, 4> scaled(const std::array<float, 4> &a, float sa,
                            const std::array<float, 4> &b, float sb) noexcept {
    return {a[0] * sa + b[0] * sb, a[1] * sa + b[1] * sb, a[2] * sa + b[2] * sb, a[3] * sa + b[3] * sb};
}

DrawUniforms make_uniforms(const Batch &batch, std::uint32_t logical_width, std::uint32_t logical_height,
                           bool sampled) noexcept {
    DrawUniforms constants{};
    logical_width = std::max<std::uint32_t>(1u, logical_width);
    logical_height = std::max<std::uint32_t>(1u, logical_height);
    if (!batch.hardware_transform) {
        constants.uv[0] = 2.0f / static_cast<float>(logical_width);
        constants.uv[1] = 2.0f / static_cast<float>(logical_height);
        constants.uv[2] = 1.0f / 65535.0f;
        constants.control[0] = 2u;
    } else {
        const GeGpuHardwareTransform &hw = batch.transform;
        const auto row = [&](std::size_t r) {
            return std::array<float, 4>{hw.model_to_clip[r], hw.model_to_clip[4u + r],
                                        hw.model_to_clip[8u + r], hw.model_to_clip[12u + r]};
        };
        const auto clip_x = row(0u);
        const auto clip_y = row(1u);
        const auto clip_z = row(2u);
        const auto clip_w = row(3u);
        const float x_a = hw.viewport_scale_x * (2.0f / static_cast<float>(logical_width));
        const float x_b = (hw.viewport_center_x - hw.viewport_offset_x) *
                          (2.0f / static_cast<float>(logical_width)) - 1.0f;
        const float y_a = hw.viewport_scale_y * (2.0f / static_cast<float>(logical_height));
        const float y_b = (hw.viewport_center_y - hw.viewport_offset_y) *
                          (2.0f / static_cast<float>(logical_height)) - 1.0f;
        constexpr float inv_depth = 1.0f / 65535.0f;
        const auto row_x = scaled(clip_x, x_a, clip_w, x_b);
        const auto row_y = scaled(clip_y, -y_a, clip_w, -y_b);
        const auto row_z = scaled(clip_z, hw.viewport_scale_z * inv_depth, clip_w,
                                  hw.viewport_center_z * inv_depth);
        std::copy(row_x.begin(), row_x.end(), constants.row0);
        std::copy(row_y.begin(), row_y.end(), constants.row1);
        std::copy(row_z.begin(), row_z.end(), constants.row2);
        std::copy(clip_w.begin(), clip_w.end(), constants.row3);
        std::copy(hw.model_to_view_z.begin(), hw.model_to_view_z.end(), constants.view_z);
        constants.uv[0] = hw.uv_scale_u;
        constants.uv[1] = hw.uv_scale_v;
        constants.uv[2] = hw.uv_offset_u;
        constants.uv[3] = hw.uv_offset_v;
        constants.fog[0] = hw.fog_end;
        constants.fog[1] = hw.fog_slope;
        constants.control[0] = 1u;
        constants.control[1] = hw.depth_clip_enabled ? 1u : 0u;
        constants.control[2] = hw.vertex_color_affine ? 1u : 0u;
        std::copy(hw.vertex_color_mul.begin(), hw.vertex_color_mul.end(), constants.color_mul);
        std::copy(hw.vertex_color_add.begin(), hw.vertex_color_add.end(), constants.color_add);
    }
    const GeGpuDrawDescriptor &draw = batch.draw;
    constants.pixel0[0] = static_cast<std::uint32_t>(draw.alpha_test_enabled ? 1u : 0u) |
                          ((draw.alpha_function & 7u) << 8u) |
                          ((draw.alpha_reference & 0xFFu) << 16u) |
                          ((draw.alpha_mask & 0xFFu) << 24u);
    constants.pixel0[1] = (draw.texture_function & 0xFFu) |
                          (static_cast<std::uint32_t>(draw.texture_use_alpha ? 1u : 0u) << 8u) |
                          (static_cast<std::uint32_t>(draw.texture_double_color ? 1u : 0u) << 16u) |
                          (static_cast<std::uint32_t>(sampled ? 1u : 0u) << 24u);
    constants.pixel0[2] = draw.texture_env & 0x00FFFFFFu;
    constants.pixel0[3] = (draw.fog_color & 0x00FFFFFFu) |
                          (static_cast<std::uint32_t>(draw.fog_enabled ? 0xFFu : 0u) << 24u);
    constants.pixel1[0] = draw.framebuffer_format & 3u;
    // Blending reads the fragment's full alpha (SRC_ALPHA); only the stored
    // value is reduced to the framebuffer format. Tells the shader to skip
    // the alpha quantization so 5551 targets don't blend with a 0/1 alpha.
    constants.pixel1[1] = (draw.blend_enabled && !draw.clear_mode) ? 1u : 0u;
    return constants;
}

std::size_t blend_variant(const GeGpuDrawDescriptor &draw) noexcept {
    if (!draw.blend_enabled || draw.clear_mode) return 0u;
    const std::uint32_t eq = draw.blend_equation & 7u;
    const std::uint32_t src = draw.blend_source_factor & 0xFu;
    const std::uint32_t dst = draw.blend_dest_factor & 0xFu;
    if (eq == 0u && src == 2u && dst == 3u) return 1u;
    if (eq == 0u && src == 10u && dst == 10u) {
        const std::uint32_t fs = draw.blend_fix_source & 0x00FFFFFFu;
        const std::uint32_t fd = draw.blend_fix_dest & 0x00FFFFFFu;
        if (fs == 0x00FFFFFFu && fd == 0u) return 2u;
        if (fs == 0x00FFFFFFu && fd == 0x00FFFFFFu) return 3u;
        bool complements = true;
        for (std::uint32_t shift = 0u; shift < 24u; shift += 8u)
            complements &= (((fs >> shift) & 0xFFu) + ((fd >> shift) & 0xFFu)) == 0xFFu;
        if (complements) return 4u;
    }
    if (eq == 0u && src == 2u && dst == 10u &&
        (draw.blend_fix_dest & 0x00FFFFFFu) == 0x00FFFFFFu) return 5u;
    return 0u;
}

// General PSP blend -> Vulkan mapping for every enabled blend state that
// blend_variant() does not special-case (those keep their tuned pipelines).
// Bink's YUV->RGB, for one, adds chroma with FIX/FIX + ADD and removes it with
// FIX/FIX + REVERSE_SUBTRACT; without this the subtract pass replaced the frame.
struct GenericBlend {
    bool active{};
    VkBlendOp op{VK_BLEND_OP_ADD};
    VkBlendFactor src{VK_BLEND_FACTOR_ONE};
    VkBlendFactor dst{VK_BLEND_FACTOR_ZERO};
    std::uint32_t constant{};  // 0x00BBGGRR when a factor uses CONSTANT_COLOR.
    std::uint32_t key{};       // compact state for the pipeline key.
};

// Fixed-color factor: white/black map to ONE/ZERO exactly; anything else needs
// the single Vulkan blend constant.
enum class FixClass : std::uint32_t { One = 0u, Zero = 1u, Constant = 2u };
FixClass fix_class(std::uint32_t color) noexcept {
    color &= 0x00FFFFFFu;
    if (color == 0x00FFFFFFu) return FixClass::One;
    if (color == 0u) return FixClass::Zero;
    return FixClass::Constant;
}

GenericBlend generic_blend(const GeGpuDrawDescriptor &draw) noexcept {
    GenericBlend out{};
    if (!draw.blend_enabled || draw.clear_mode || blend_variant(draw) != 0u) return out;
    const std::uint32_t eq = draw.blend_equation & 7u;
    const std::uint32_t src = draw.blend_source_factor & 0xFu;
    const std::uint32_t dst = draw.blend_dest_factor & 0xFu;
    const std::uint32_t fs = draw.blend_fix_source & 0x00FFFFFFu;
    const std::uint32_t fd = draw.blend_fix_dest & 0x00FFFFFFu;
    out.active = true;
    switch (eq) {
    case 1u: out.op = VK_BLEND_OP_SUBTRACT; break;          // src - dst
    case 2u: out.op = VK_BLEND_OP_REVERSE_SUBTRACT; break;  // dst - src
    case 3u: out.op = VK_BLEND_OP_MIN; break;               // factors ignored, as on PSP
    case 4u: out.op = VK_BLEND_OP_MAX; break;
    default: out.op = VK_BLEND_OP_ADD; break;               // 0 add; 5 abs-diff not expressible
    }
    bool constant_used = false;
    const auto factor = [&](std::uint32_t code, bool source, std::uint32_t fix) -> VkBlendFactor {
        switch (code) {
        case 0u: return source ? VK_BLEND_FACTOR_DST_COLOR : VK_BLEND_FACTOR_SRC_COLOR;
        case 1u: return source ? VK_BLEND_FACTOR_ONE_MINUS_DST_COLOR : VK_BLEND_FACTOR_ONE_MINUS_SRC_COLOR;
        case 2u: case 6u: return VK_BLEND_FACTOR_SRC_ALPHA;            // 6: 2*srcA, approximated
        case 3u: case 7u: return VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;  // 7: 1-2*srcA, approximated
        case 4u: case 8u: return VK_BLEND_FACTOR_DST_ALPHA;
        case 5u: case 9u: return VK_BLEND_FACTOR_ONE_MINUS_DST_ALPHA;
        default:  // 10 = fixed color (FIXA for source, FIXB for destination)
            switch (fix_class(fix)) {
            case FixClass::One: return VK_BLEND_FACTOR_ONE;
            case FixClass::Zero: return VK_BLEND_FACTOR_ZERO;
            case FixClass::Constant: break;
            }
            if (!constant_used) {
                constant_used = true;
                out.constant = fix;
                return VK_BLEND_FACTOR_CONSTANT_COLOR;
            }
            // Second distinct fixed color: Vulkan has one constant.
            if (((out.constant ^ fix) & 0x00FFFFFFu) == 0x00FFFFFFu) return VK_BLEND_FACTOR_ONE_MINUS_CONSTANT_COLOR;
            return VK_BLEND_FACTOR_CONSTANT_COLOR;  // approximation
        }
    };
    out.src = factor(src, true, fs);
    out.dst = factor(dst, false, fd);
    out.key = 1u | (eq << 1u) | (src << 4u) | (dst << 8u) |
              (static_cast<std::uint32_t>(fix_class(fs)) << 12u) |
              (static_cast<std::uint32_t>(fix_class(fd)) << 14u);
    return out;
}

VkColorComponentFlags color_write_mask(const GeGpuDrawDescriptor &draw) noexcept {
    VkColorComponentFlags mask = 0;
    for (std::uint32_t channel = 0u; channel < 4u; ++channel) {
        const std::uint32_t byte = (draw.color_write_mask >> (channel * 8u)) & 0xFFu;
        if (byte != 0xFFu) mask |= static_cast<VkColorComponentFlags>(1u << channel);
    }
    return mask;
}

VkCompareOp depth_compare(std::uint32_t function) noexcept {
    switch (function & 7u) {
    case 0u: return VK_COMPARE_OP_NEVER;
    case 1u: return VK_COMPARE_OP_ALWAYS;
    case 2u: return VK_COMPARE_OP_EQUAL;
    case 3u: return VK_COMPARE_OP_NOT_EQUAL;
    case 4u: return VK_COMPARE_OP_LESS;
    case 5u: return VK_COMPARE_OP_LESS_OR_EQUAL;
    case 6u: return VK_COMPARE_OP_GREATER;
    case 7u: return VK_COMPARE_OP_GREATER_OR_EQUAL;
    }
    return VK_COMPARE_OP_ALWAYS;
}

std::uint64_t pipeline_key(const GeGpuDrawDescriptor &draw, bool strip, bool cull, bool ccw) noexcept {
    std::uint64_t key = static_cast<std::uint64_t>(draw.depth_test_enabled ? 1u : 0u);
    key |= static_cast<std::uint64_t>(draw.depth_write_enabled ? 1u : 0u) << 1u;
    key |= static_cast<std::uint64_t>(draw.depth_function & 7u) << 2u;
    key |= static_cast<std::uint64_t>(blend_variant(draw) & 7u) << 5u;
    key |= static_cast<std::uint64_t>(color_write_mask(draw) & 0xFu) << 8u;
    key |= static_cast<std::uint64_t>(strip ? 1u : 0u) << 16u;
    key |= static_cast<std::uint64_t>(cull ? 1u : 0u) << 17u;
    key |= static_cast<std::uint64_t>(ccw ? 1u : 0u) << 18u;
    key |= static_cast<std::uint64_t>(generic_blend(draw).key) << 20u;
    return key;
}

VkPipeline pipeline_for(VulkanState &s, const GeGpuDrawDescriptor &draw, bool strip, bool cull,
                        bool ccw, std::string &error) {
    const std::uint64_t key = pipeline_key(draw, strip, cull, ccw);
    if (const auto found = s.pipelines.find(key); found != s.pipelines.end()) return found->second;
    VkPipelineShaderStageCreateInfo stages[2]{};
    stages[0].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
    stages[0].stage = VK_SHADER_STAGE_VERTEX_BIT;
    stages[0].module = s.vertex_shader;
    stages[0].pName = "main";
    stages[1].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
    stages[1].stage = VK_SHADER_STAGE_FRAGMENT_BIT;
    stages[1].module = s.fragment_shader;
    stages[1].pName = "main";
    VkVertexInputBindingDescription binding{};
    binding.binding = 0u;
    binding.stride = sizeof(UploadVertex);
    binding.inputRate = VK_VERTEX_INPUT_RATE_VERTEX;
    VkVertexInputAttributeDescription attributes[5]{};
    attributes[0] = {0u, 0u, VK_FORMAT_R32G32B32A32_SFLOAT, 0u};
    attributes[1] = {1u, 0u, VK_FORMAT_R8G8B8A8_UNORM, 16u};
    attributes[2] = {2u, 0u, VK_FORMAT_R32G32_SFLOAT, 20u};
    attributes[3] = {3u, 0u, VK_FORMAT_R32_SFLOAT, offsetof(UploadVertex, q)};
    attributes[4] = {4u, 0u, VK_FORMAT_R32_SFLOAT, offsetof(UploadVertex, fog_factor)};
    VkPipelineVertexInputStateCreateInfo vertex{};
    vertex.sType = VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO;
    vertex.vertexBindingDescriptionCount = 1u;
    vertex.pVertexBindingDescriptions = &binding;
    vertex.vertexAttributeDescriptionCount = 5u;
    vertex.pVertexAttributeDescriptions = attributes;
    VkPipelineInputAssemblyStateCreateInfo assembly{};
    assembly.sType = VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO;
    assembly.topology = strip ? VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP : VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
    VkPipelineViewportStateCreateInfo viewport{};
    viewport.sType = VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO;
    viewport.viewportCount = 1u;
    viewport.scissorCount = 1u;
    VkPipelineRasterizationStateCreateInfo raster{};
    raster.sType = VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO;
    raster.polygonMode = VK_POLYGON_MODE_FILL;
    raster.cullMode = cull ? VK_CULL_MODE_BACK_BIT : VK_CULL_MODE_NONE;
    // Y is negated in the vertex shader, which reverses D3D winding.
    raster.frontFace = ccw ? VK_FRONT_FACE_COUNTER_CLOCKWISE : VK_FRONT_FACE_CLOCKWISE;
    raster.lineWidth = 1.0f;
    VkPipelineMultisampleStateCreateInfo multisample{};
    multisample.sType = VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO;
    multisample.rasterizationSamples = s.samples;
    VkPipelineDepthStencilStateCreateInfo depth{};
    depth.sType = VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO;
    depth.depthTestEnable = draw.depth_test_enabled ? VK_TRUE : VK_FALSE;
    depth.depthWriteEnable = draw.depth_write_enabled ? VK_TRUE : VK_FALSE;
    depth.depthCompareOp = draw.depth_test_enabled ? depth_compare(draw.depth_function) : VK_COMPARE_OP_ALWAYS;
    VkPipelineColorBlendAttachmentState blend{};
    blend.colorWriteMask = color_write_mask(draw);
    const std::size_t variant = blend_variant(draw);
    blend.blendEnable = (variant != 0u && variant != 2u) ? VK_TRUE : VK_FALSE;
    blend.srcColorBlendFactor = VK_BLEND_FACTOR_ONE;
    blend.dstColorBlendFactor = VK_BLEND_FACTOR_ZERO;
    blend.colorBlendOp = VK_BLEND_OP_ADD;
    blend.srcAlphaBlendFactor = VK_BLEND_FACTOR_ONE;
    blend.dstAlphaBlendFactor = VK_BLEND_FACTOR_ZERO;
    blend.alphaBlendOp = VK_BLEND_OP_ADD;
    if (variant == 1u) {
        blend.srcColorBlendFactor = VK_BLEND_FACTOR_SRC_ALPHA;
        blend.dstColorBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
        blend.dstAlphaBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
    } else if (variant == 3u || variant == 5u) {
        blend.dstColorBlendFactor = VK_BLEND_FACTOR_ONE;
        blend.dstAlphaBlendFactor = VK_BLEND_FACTOR_ONE;
        if (variant == 5u) blend.srcColorBlendFactor = VK_BLEND_FACTOR_SRC_ALPHA;
    } else if (variant == 4u) {
        blend.srcColorBlendFactor = VK_BLEND_FACTOR_CONSTANT_COLOR;
        blend.dstColorBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_CONSTANT_COLOR;
    }
    if (const GenericBlend generic = generic_blend(draw); generic.active) {
        // PSP alpha holds stencil, not a blended value: keep the source alpha.
        blend.blendEnable = VK_TRUE;
        blend.srcColorBlendFactor = generic.src;
        blend.dstColorBlendFactor = generic.dst;
        blend.colorBlendOp = generic.op;
        blend.srcAlphaBlendFactor = VK_BLEND_FACTOR_ONE;
        blend.dstAlphaBlendFactor = VK_BLEND_FACTOR_ZERO;
        blend.alphaBlendOp = VK_BLEND_OP_ADD;
    }
    VkPipelineColorBlendStateCreateInfo blending{};
    blending.sType = VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO;
    blending.attachmentCount = 1u;
    blending.pAttachments = &blend;
    VkDynamicState dynamics[]{VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR,
                              VK_DYNAMIC_STATE_BLEND_CONSTANTS};
    VkPipelineDynamicStateCreateInfo dynamic{};
    dynamic.sType = VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO;
    dynamic.dynamicStateCount = 3u;
    dynamic.pDynamicStates = dynamics;
    VkGraphicsPipelineCreateInfo info{};
    info.sType = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO;
    info.stageCount = 2u;
    info.pStages = stages;
    info.pVertexInputState = &vertex;
    info.pInputAssemblyState = &assembly;
    info.pViewportState = &viewport;
    info.pRasterizationState = &raster;
    info.pMultisampleState = &multisample;
    info.pDepthStencilState = &depth;
    info.pColorBlendState = &blending;
    info.pDynamicState = &dynamic;
    info.layout = s.pipeline_layout;
    info.renderPass = s.render_pass;
    VkPipeline pipeline{};
    if (vkCreateGraphicsPipelines(s.device, VK_NULL_HANDLE, 1u, &info, nullptr, &pipeline) != VK_SUCCESS) {
        error = "vkCreateGraphicsPipelines failed";
        return VK_NULL_HANDLE;
    }
    s.pipelines.emplace(key, pipeline);
    s.report.unique_pipeline_keys = s.pipelines.size();
    s.report.graphics_pipeline_created = true;
    if (draw.depth_test_enabled) ++s.report.depth_pipeline_variants_created;
    if (variant != 0u) ++s.report.blend_pipeline_variants_created;
    return pipeline;
}

void clear_image(VkCommandBuffer command, VkImage image, VkImageLayout &layout, bool depth) {
    transition_image(command, image, layout, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                     depth ? VK_IMAGE_ASPECT_DEPTH_BIT : VK_IMAGE_ASPECT_COLOR_BIT, 1u);
    VkImageSubresourceRange range{};
    range.aspectMask = depth ? VK_IMAGE_ASPECT_DEPTH_BIT : VK_IMAGE_ASPECT_COLOR_BIT;
    range.levelCount = 1u;
    range.layerCount = 1u;
    if (depth) {
        VkClearDepthStencilValue value{};
        value.depth = 0.0f;
        vkCmdClearDepthStencilImage(command, image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, &value, 1u, &range);
    } else {
        VkClearColorValue value{};
        value.float32[3] = 1.0f;
        vkCmdClearColorImage(command, image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, &value, 1u, &range);
    }
}

void end_pass(VulkanState &s) {
    if (!s.pass_open || s.command == VK_NULL_HANDLE) return;
    vkCmdEndRenderPass(s.command);
    s.pass_open = false;
    if (s.current_target != nullptr) {
        transition_image(s.command, s.current_target->color.image, s.current_target->color.layout,
                         VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, VK_IMAGE_ASPECT_COLOR_BIT, 1u);
    }
}

bool begin_target(VulkanState &s, Target &target) {
    if (s.current_target == &target && s.pass_open) return true;
    end_pass(s);
    const bool first_ever = target.last_render_epoch == 0u;
    const bool first_this_frame = target.last_render_epoch != s.frame_epoch;
    if (first_ever || (first_this_frame && target.address == s.display_framebuffer)) {
        clear_image(s.command, target.color.image, target.color.layout, false);
        if (target.msaa_color.image != VK_NULL_HANDLE)
            clear_image(s.command, target.msaa_color.image, target.msaa_color.layout, false);
    }
    if (first_this_frame)
        clear_image(s.command, target.depth, target.depth_layout, true);
    transition_image(s.command, target.color.image, target.color.layout,
                     VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, VK_IMAGE_ASPECT_COLOR_BIT, 1u);
    transition_image(s.command, target.msaa_color.image, target.msaa_color.layout,
                     VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, VK_IMAGE_ASPECT_COLOR_BIT, 1u);
    transition_image(s.command, target.depth, target.depth_layout,
                     VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL, VK_IMAGE_ASPECT_DEPTH_BIT, 1u);
    VkClearValue clears[3]{};
    clears[0].color.float32[3] = 1.0f;
    VkRenderPassBeginInfo begin{};
    begin.sType = VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO;
    begin.renderPass = s.render_pass;
    begin.framebuffer = target.framebuffer;
    begin.renderArea.extent = {s.target_width, s.target_height};
    begin.clearValueCount = s.samples != VK_SAMPLE_COUNT_1_BIT ? 3u : 2u;
    begin.pClearValues = clears;
    vkCmdBeginRenderPass(s.command, &begin, VK_SUBPASS_CONTENTS_INLINE);
    VkViewport viewport{};
    viewport.width = static_cast<float>(s.target_width);
    viewport.height = static_cast<float>(s.target_height);
    viewport.maxDepth = 1.0f;
    vkCmdSetViewport(s.command, 0u, 1u, &viewport);
    s.pass_open = true;
    s.current_target = &target;
    target.last_render_epoch = s.frame_epoch;
    return true;
}

bool snapshot_target(VulkanState &s, Target &target, std::string &error) {
    if (target.color.image == VK_NULL_HANDLE) return false;
    if (target.snapshot.image == VK_NULL_HANDLE &&
        !create_image(s, target.snapshot, s.target_width, s.target_height, 1u,
                      VK_FORMAT_R8G8B8A8_UNORM,
                      VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT,
                      VK_IMAGE_ASPECT_COLOR_BIT, error))
        return false;
    const bool resume = s.pass_open && s.current_target == &target;
    if (resume) end_pass(s);
    transition_image(s.command, target.color.image, target.color.layout,
                     VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, VK_IMAGE_ASPECT_COLOR_BIT, 1u);
    transition_image(s.command, target.snapshot.image, target.snapshot.layout,
                     VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_ASPECT_COLOR_BIT, 1u);
    VkImageCopy region{};
    region.srcSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
    region.srcSubresource.layerCount = 1u;
    region.dstSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
    region.dstSubresource.layerCount = 1u;
    region.extent = {s.target_width, s.target_height, 1u};
    vkCmdCopyImage(s.command, target.color.image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                   target.snapshot.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1u, &region);
    transition_image(s.command, target.snapshot.image, target.snapshot.layout,
                     VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, VK_IMAGE_ASPECT_COLOR_BIT, 1u);
    if (resume && !begin_target(s, target)) return false;
    return target.snapshot.view != VK_NULL_HANDLE;
}

bool upload_texture(VulkanState &s, Texture &texture, std::string &error) {
    if (!texture.dirty) return true;
    const std::uint32_t width = texture.gpu.width;
    const std::uint32_t height = texture.gpu.height;
    if (width == 0u || height == 0u || texture.rgba8.empty()) return false;
    if (texture.gpu.image == VK_NULL_HANDLE) {
        texture.gpu.sampler = make_sampler(s, texture.descriptor);
        if (!create_image(s, texture.gpu, width, height, texture.mip_levels, VK_FORMAT_R8G8B8A8_UNORM,
                          VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT,
                          VK_IMAGE_ASPECT_COLOR_BIT, error))
            return false;
        ++s.report.texture_images_created;
    }
    VkDeviceSize bytes = texture.rgba8.size();
    Staging staging{};
    void *mapped = nullptr;
    if (!create_buffer(s, bytes, VK_BUFFER_USAGE_TRANSFER_SRC_BIT,
                       VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT,
                       staging.buffer, staging.memory, &mapped, error))
        return false;
    std::memcpy(mapped, texture.rgba8.data(), texture.rgba8.size());
    VkMemoryBarrier host{};
    host.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER;
    host.srcAccessMask = VK_ACCESS_HOST_WRITE_BIT;
    host.dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
    vkCmdPipelineBarrier(s.command, VK_PIPELINE_STAGE_HOST_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
                         0, 1u, &host, 0, nullptr, 0, nullptr);
    transition_image(s.command, texture.gpu.image, texture.gpu.layout, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                     VK_IMAGE_ASPECT_COLOR_BIT, texture.mip_levels);
    std::uint32_t mip_width = width;
    std::uint32_t mip_height = height;
    std::size_t offset = 0u;
    std::vector<VkBufferImageCopy> regions;
    for (std::uint32_t level = 0u; level < texture.mip_levels; ++level) {
        const std::size_t level_bytes = static_cast<std::size_t>(mip_width) * mip_height * 4u;
        if (offset + level_bytes > texture.rgba8.size()) break;
        VkBufferImageCopy region{};
        region.bufferOffset = offset;
        region.imageSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
        region.imageSubresource.mipLevel = level;
        region.imageSubresource.layerCount = 1u;
        region.imageExtent = {mip_width, mip_height, 1u};
        regions.push_back(region);
        offset += level_bytes;
        mip_width = std::max(1u, mip_width >> 1u);
        mip_height = std::max(1u, mip_height >> 1u);
    }
    vkCmdCopyBufferToImage(s.command, staging.buffer, texture.gpu.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                           static_cast<std::uint32_t>(regions.size()), regions.data());
    transition_image(s.command, texture.gpu.image, texture.gpu.layout,
                     VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, VK_IMAGE_ASPECT_COLOR_BIT, texture.mip_levels);
    if (!write_descriptor(s, texture.gpu, error)) return false;
    s.staging.push_back(staging);
    texture.dirty = false;
    ++s.report.texture_image_uploads;
    s.report.texture_image_upload_bytes += texture.rgba8.size();
    s.report.uploaded_mip_levels += texture.mip_levels;
    return true;
}

bool prepare_texture(VulkanState &s, const GeGpuDrawDescriptor &draw, std::uint32_t width,
                     std::uint32_t height, std::uint32_t mips, std::vector<std::byte> rgba) {
    if (width == 0u) width = draw.texture_width;
    if (height == 0u) height = draw.texture_height;
    if (width == 0u || height == 0u || rgba.empty() || mips == 0u) return false;
    texture_pack_apply(width, height, mips, rgba);  // the player's own picture, if any (any size)
    const std::uint64_t key = texture_key(draw);
    Texture &texture = s.textures[key];
    texture.pack_generation = texture_pack_generation();
    if (texture.gpu.image != VK_NULL_HANDLE && (texture.gpu.width != width || texture.gpu.height != height ||
                                               texture.mip_levels != mips)) {
        destroy_image(s, texture.gpu);  // a picture of another size: a new image
        texture.gpu = GpuImage{};
    }
    texture.descriptor = draw;
    texture.rgba8 = std::move(rgba);
    texture.mip_levels = mips;
    texture.gpu.width = width;
    texture.gpu.height = height;
    texture.dirty = true;
    texture.signature_epoch = s.frame_epoch;
    texture.last_used_epoch = s.frame_epoch;
    s.last_texture_rgba = texture.rgba8;
    if (draw.texture_format <= 10u) s.report.base_texture_formats_active = true;
    ++s.report.decoded_texture_uploads;
    s.report.decoded_texture_bytes += s.last_texture_rgba.size();
    s.report.unique_texture_keys = s.textures.size();
    return true;
}

void destroy_target(VulkanState &s, Target &target) noexcept {
    if (target.framebuffer) vkDestroyFramebuffer(s.device, target.framebuffer, nullptr);
    if (target.depth_view) vkDestroyImageView(s.device, target.depth_view, nullptr);
    if (target.depth) vkDestroyImage(s.device, target.depth, nullptr);
    if (target.depth_memory) vkFreeMemory(s.device, target.depth_memory, nullptr);
    destroy_image(s, target.color);
    destroy_image(s, target.msaa_color);
    destroy_image(s, target.snapshot);
    target.framebuffer = VK_NULL_HANDLE;
    target.depth_view = VK_NULL_HANDLE;
    target.depth = VK_NULL_HANDLE;
    target.depth_memory = VK_NULL_HANDLE;
}

void destroy_presenter(VulkanState &s) noexcept;

void destroy_depth_effects(VulkanState &s) noexcept;

void destroy_backend(VulkanState &s) noexcept {
    if (s.device != VK_NULL_HANDLE) vkDeviceWaitIdle(s.device);
    destroy_presenter(s);
    destroy_depth_effects(s);
    for (Staging &staging : s.staging) {
        if (staging.buffer) vkDestroyBuffer(s.device, staging.buffer, nullptr);
        if (staging.memory) vkFreeMemory(s.device, staging.memory, nullptr);
    }
    s.staging.clear();
    for (auto &entry : s.targets) destroy_target(s, entry.second);
    s.targets.clear();
    for (auto &entry : s.textures) destroy_image(s, entry.second.gpu);
    s.textures.clear();
    destroy_image(s, s.white.gpu);
    destroy_image(s, s.split), s.split = GpuImage{};
    for (auto &entry : s.sampler_cache) {
        if (entry.second != VK_NULL_HANDLE) vkDestroySampler(s.device, entry.second, nullptr);
    }
    s.sampler_cache.clear();
    for (auto &entry : s.pipelines) vkDestroyPipeline(s.device, entry.second, nullptr);
    s.pipelines.clear();
    if (s.geometry_mapped) vkUnmapMemory(s.device, s.geometry_memory);
    if (s.uniform_mapped) vkUnmapMemory(s.device, s.uniform_memory);
    if (s.readback_mapped) vkUnmapMemory(s.device, s.readback_memory);
    s.geometry_mapped = s.uniform_mapped = s.readback_mapped = nullptr;
    if (s.geometry) vkDestroyBuffer(s.device, s.geometry, nullptr);
    if (s.geometry_memory) vkFreeMemory(s.device, s.geometry_memory, nullptr);
    if (s.uniforms) vkDestroyBuffer(s.device, s.uniforms, nullptr);
    if (s.uniform_memory) vkFreeMemory(s.device, s.uniform_memory, nullptr);
    if (s.readback) vkDestroyBuffer(s.device, s.readback, nullptr);
    if (s.readback_memory) vkFreeMemory(s.device, s.readback_memory, nullptr);
    if (s.descriptor_pool) vkDestroyDescriptorPool(s.device, s.descriptor_pool, nullptr);
    if (s.set_layout) vkDestroyDescriptorSetLayout(s.device, s.set_layout, nullptr);
    if (s.pipeline_layout) vkDestroyPipelineLayout(s.device, s.pipeline_layout, nullptr);
    if (s.vertex_shader) vkDestroyShaderModule(s.device, s.vertex_shader, nullptr);
    if (s.fragment_shader) vkDestroyShaderModule(s.device, s.fragment_shader, nullptr);
    if (s.render_pass) vkDestroyRenderPass(s.device, s.render_pass, nullptr);
    for (std::uint32_t slot = 0u; slot < VulkanState::kFrameSlots; ++slot) {
        for (Staging &staging : s.slot_staging[slot]) {
            vkDestroyBuffer(s.device, staging.buffer, nullptr);
            vkFreeMemory(s.device, staging.memory, nullptr);
        }
        s.slot_staging[slot].clear();
        s.slot_pending[slot] = false;
        if (s.fences[slot]) vkDestroyFence(s.device, s.fences[slot], nullptr);
        s.fences[slot] = VK_NULL_HANDLE;
        s.slot_timed[slot] = false;
    }
    if (s.timestamps) vkDestroyQueryPool(s.device, s.timestamps, nullptr);
    s.timestamps = VK_NULL_HANDLE;
    if (s.commands[0]) vkFreeCommandBuffers(s.device, s.pool, VulkanState::kFrameSlots, s.commands.data());
    s.commands = {};
    if (s.pool) vkDestroyCommandPool(s.device, s.pool, nullptr);
    if (s.device) vkDestroyDevice(s.device, nullptr);
    if (s.debug_messenger != VK_NULL_HANDLE && s.instance != VK_NULL_HANDLE) {
        const auto destroy_messenger = reinterpret_cast<PFN_vkDestroyDebugUtilsMessengerEXT>(
            vkGetInstanceProcAddr(s.instance, "vkDestroyDebugUtilsMessengerEXT"));
        if (destroy_messenger != nullptr)
            destroy_messenger(s.instance, s.debug_messenger, nullptr);
    }
    s.debug_messenger = VK_NULL_HANDLE;
    if (s.instance) vkDestroyInstance(s.instance, nullptr);
    s.geometry = s.uniforms = s.readback = VK_NULL_HANDLE;
    s.geometry_memory = s.uniform_memory = s.readback_memory = VK_NULL_HANDLE;
    s.descriptor_pool = VK_NULL_HANDLE;
    s.set_layout = VK_NULL_HANDLE;
    s.pipeline_layout = VK_NULL_HANDLE;
    s.vertex_shader = s.fragment_shader = VK_NULL_HANDLE;
    s.render_pass = VK_NULL_HANDLE;
    s.command = VK_NULL_HANDLE;
    s.pool = VK_NULL_HANDLE;
    s.device = VK_NULL_HANDLE;
    s.debug_messenger = VK_NULL_HANDLE;
    s.instance = VK_NULL_HANDLE;
    s.enabled = false;
    s.pass_open = false;
    s.current_target = nullptr;
}

VKAPI_ATTR VkBool32 VKAPI_CALL vulkan_validation_message(
    VkDebugUtilsMessageSeverityFlagBitsEXT, VkDebugUtilsMessageTypeFlagsEXT,
    const VkDebugUtilsMessengerCallbackDataEXT *data, void *) {
    if (data != nullptr && data->pMessage != nullptr)
        std::cerr << "[vulkan] " << data->pMessage << '\n';
    return VK_FALSE;
}

bool run_offscreen_self_test(VulkanState &s, std::string &error) {
    struct Probe {
        VulkanState &state;
        GpuImage color{};
        GpuImage msaa_color{};
        GpuImage depth{};
        VkFramebuffer framebuffer{VK_NULL_HANDLE};
        VkBuffer buffer{VK_NULL_HANDLE};
        VkDeviceMemory memory{VK_NULL_HANDLE};
        ~Probe() { release(); }
        void release() noexcept {
            if (state.device == VK_NULL_HANDLE) return;
            if (framebuffer != VK_NULL_HANDLE) vkDestroyFramebuffer(state.device, framebuffer, nullptr);
            if (buffer != VK_NULL_HANDLE) vkDestroyBuffer(state.device, buffer, nullptr);
            if (memory != VK_NULL_HANDLE) vkFreeMemory(state.device, memory, nullptr);
            framebuffer = VK_NULL_HANDLE;
            buffer = VK_NULL_HANDLE;
            memory = VK_NULL_HANDLE;
            destroy_image(state, color);
            destroy_image(state, msaa_color);
            destroy_image(state, depth);
        }
    } probe{s};

    if (!create_image(s, probe.color, 1u, 1u, 1u, VK_FORMAT_R8G8B8A8_UNORM,
                      VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT |
                          VK_IMAGE_USAGE_TRANSFER_DST_BIT,
                      VK_IMAGE_ASPECT_COLOR_BIT, error) ||
        !create_image(s, probe.depth, 1u, 1u, 1u, VK_FORMAT_D32_SFLOAT,
                      VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT,
                      VK_IMAGE_ASPECT_DEPTH_BIT, error, s.samples))
        return false;
    const bool msaa = s.samples != VK_SAMPLE_COUNT_1_BIT;
    if (msaa && !create_image(s, probe.msaa_color, 1u, 1u, 1u, VK_FORMAT_R8G8B8A8_UNORM,
                              VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT,
                              VK_IMAGE_ASPECT_COLOR_BIT, error, s.samples))
        return false;
    VkImageView attachments[]{msaa ? probe.msaa_color.view : probe.color.view, probe.depth.view, probe.color.view};
    VkFramebufferCreateInfo framebuffer{};
    framebuffer.sType = VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO;
    framebuffer.renderPass = s.render_pass;
    framebuffer.attachmentCount = msaa ? 3u : 2u;
    framebuffer.pAttachments = attachments;
    framebuffer.width = 1u;
    framebuffer.height = 1u;
    framebuffer.layers = 1u;
    if (vkCreateFramebuffer(s.device, &framebuffer, nullptr, &probe.framebuffer) != VK_SUCCESS) {
        error = "Vulkan offscreen self-test framebuffer failed";
        return false;
    }
    void *mapped = nullptr;
    const VkMemoryPropertyFlags host =
        VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
    if (!create_buffer(s, 4u, VK_BUFFER_USAGE_TRANSFER_DST_BIT, host, probe.buffer, probe.memory,
                       &mapped, error))
        return false;

    if (vkResetCommandBuffer(s.command, 0) != VK_SUCCESS) {
        error = "vkResetCommandBuffer failed before the offscreen self-test";
        return false;
    }
    VkCommandBufferBeginInfo begin_info{};
    begin_info.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
    begin_info.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    if (vkBeginCommandBuffer(s.command, &begin_info) != VK_SUCCESS) {
        error = "Vulkan offscreen self-test could not begin a command buffer";
        return false;
    }
    transition_image(s.command, probe.color.image, probe.color.layout, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                     VK_IMAGE_ASPECT_COLOR_BIT, 1u);
    VkClearColorValue blank{};
    VkImageSubresourceRange color_range{};
    color_range.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
    color_range.levelCount = 1u;
    color_range.layerCount = 1u;
    vkCmdClearColorImage(s.command, probe.color.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, &blank, 1u,
                         &color_range);
    clear_image(s.command, probe.depth.image, probe.depth.layout, true);
    transition_image(s.command, probe.color.image, probe.color.layout,
                     VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, VK_IMAGE_ASPECT_COLOR_BIT, 1u);
    transition_image(s.command, probe.msaa_color.image, probe.msaa_color.layout,
                     VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, VK_IMAGE_ASPECT_COLOR_BIT, 1u);
    transition_image(s.command, probe.depth.image, probe.depth.layout,
                     VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL, VK_IMAGE_ASPECT_DEPTH_BIT, 1u);
    VkRenderPassBeginInfo pass{};
    pass.sType = VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO;
    pass.renderPass = s.render_pass;
    pass.framebuffer = probe.framebuffer;
    pass.renderArea.extent = {1u, 1u};
    vkCmdBeginRenderPass(s.command, &pass, VK_SUBPASS_CONTENTS_INLINE);
    VkClearAttachment clear{};
    clear.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
    clear.clearValue.color.float32[0] = 32.0f / 255.0f;
    clear.clearValue.color.float32[1] = 64.0f / 255.0f;
    clear.clearValue.color.float32[2] = 96.0f / 255.0f;
    clear.clearValue.color.float32[3] = 1.0f;
    VkClearRect rect{};
    rect.rect.extent = {1u, 1u};
    rect.layerCount = 1u;
    vkCmdClearAttachments(s.command, 1u, &clear, 1u, &rect);
    vkCmdEndRenderPass(s.command);
    transition_image(s.command, probe.color.image, probe.color.layout, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                     VK_IMAGE_ASPECT_COLOR_BIT, 1u);
    VkBufferImageCopy copy{};
    copy.imageSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
    copy.imageSubresource.layerCount = 1u;
    copy.imageExtent = {1u, 1u, 1u};
    vkCmdCopyImageToBuffer(s.command, probe.color.image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, probe.buffer, 1u,
                           &copy);
    if (vkEndCommandBuffer(s.command) != VK_SUCCESS) {
        error = "Vulkan offscreen self-test command buffer failed";
        return false;
    }
    VkSubmitInfo submit{};
    submit.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
    submit.commandBufferCount = 1u;
    submit.pCommandBuffers = &s.command;
    if (vkQueueSubmit(s.queue, 1u, &submit, VK_NULL_HANDLE) != VK_SUCCESS ||
        vkQueueWaitIdle(s.queue) != VK_SUCCESS) {
        error = "Vulkan offscreen self-test submit failed";
        return false;
    }
    vkResetCommandBuffer(s.command, 0);
    const auto *bytes = static_cast<const std::uint8_t *>(mapped);
    if (bytes[0] != 32u || bytes[1] != 64u || bytes[2] != 96u || bytes[3] != 255u) {
        error = "Vulkan offscreen self-test read " + std::to_string(bytes[0]) + "," +
                std::to_string(bytes[1]) + "," + std::to_string(bytes[2]) + "," +
                std::to_string(bytes[3]) + " instead of 32,64,96,255";
        return false;
    }
    s.report.offscreen_self_test_passed = true;
    s.report.offscreen_readback_bytes = 4u;
    s.report.offscreen_center_rgba = 32u | (64u << 8u) | (96u << 16u) | (255u << 24u);
    return true;
}

std::string g_device_name;  // chosen Vulkan device, shown in the F1 menu

// The per-frame readback is read by the CPU. Plain HOST_VISIBLE|HOST_COHERENT
// memory is usually uncached (write-combined), and reading 4.7 MB of it per
// frame at 3x took ~30 ms. Prefer HOST_CACHED memory (coherent if possible,
// else invalidate before reading); fall back to the old flags.
bool create_readback_buffer(VulkanState &s, VkDeviceSize size, std::string &error) {
    const VkMemoryPropertyFlags visible = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT;
    const VkMemoryPropertyFlags candidates[] = {
        visible | VK_MEMORY_PROPERTY_HOST_CACHED_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT,
        visible | VK_MEMORY_PROPERTY_HOST_CACHED_BIT,
        visible | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT,
    };
    for (const VkMemoryPropertyFlags flags : candidates) {
        std::string attempt_error;
        if (create_buffer(s, size, VK_BUFFER_USAGE_TRANSFER_DST_BIT, flags, s.readback, s.readback_memory,
                          &s.readback_mapped, attempt_error)) {
            s.readback_coherent = (flags & VK_MEMORY_PROPERTY_HOST_COHERENT_BIT) != 0u;
            std::cerr << "[vulkan] frame readback memory: "
                      << ((flags & VK_MEMORY_PROPERTY_HOST_CACHED_BIT) != 0u ? "cached" : "uncached")
                      << (s.readback_coherent ? ", coherent" : ", non-coherent") << "\n";
            return true;
        }
        error = attempt_error;
    }
    return false;
}

// --- Direct presentation -----------------------------------------------------

SDL_Window *g_native_window = nullptr;

// The window was made for Vulkan (display_window decides; offscreen tests and
// PSPRECOMP_PRESENT=sdl keep the SDL renderer).
bool presenter_wanted() {
    return g_native_window != nullptr && (SDL_GetWindowFlags(g_native_window) & SDL_WINDOW_VULKAN) != 0u;
}

void drop_swapchain_images(VulkanState &s) noexcept {
    Presenter &p = s.present;
    for (VkFramebuffer framebuffer : p.framebuffers) vkDestroyFramebuffer(s.device, framebuffer, nullptr);
    for (VkImageView view : p.views) vkDestroyImageView(s.device, view, nullptr);
    for (VkSemaphore semaphore : p.rendered) vkDestroySemaphore(s.device, semaphore, nullptr);
    p.framebuffers.clear();
    p.views.clear();
    p.rendered.clear();
    p.images.clear();
}

void destroy_post(VulkanState &s) noexcept;
void destroy_user(VulkanState &s) noexcept;

void destroy_presenter(VulkanState &s) noexcept {
    Presenter &p = s.present;
    if (s.device != VK_NULL_HANDLE) {
        vkDeviceWaitIdle(s.device);
        drop_swapchain_images(s);
        if (p.swapchain) vkDestroySwapchainKHR(s.device, p.swapchain, nullptr);
        if (p.render_pass) vkDestroyRenderPass(s.device, p.render_pass, nullptr);
        if (p.lcd_pipeline) vkDestroyPipeline(s.device, p.lcd_pipeline, nullptr);
        if (p.lcd_layout) vkDestroyPipelineLayout(s.device, p.lcd_layout, nullptr);
        if (p.lcd_vertex) vkDestroyShaderModule(s.device, p.lcd_vertex, nullptr);
        if (p.lcd_fragment) vkDestroyShaderModule(s.device, p.lcd_fragment, nullptr);
        for (std::uint32_t i = 0u; i < Presenter::kInFlight; ++i) {
            if (p.fences[i]) vkDestroyFence(s.device, p.fences[i], nullptr);
            if (p.acquired[i]) vkDestroySemaphore(s.device, p.acquired[i], nullptr);
        }
        if (p.commands[0] && s.pool) vkFreeCommandBuffers(s.device, s.pool, Presenter::kInFlight, p.commands.data());
        if (p.cpu_image.image) destroy_image(s, p.cpu_image);
        if (p.cpu_staging) vkDestroyBuffer(s.device, p.cpu_staging, nullptr);
        if (p.cpu_staging_memory) vkFreeMemory(s.device, p.cpu_staging_memory, nullptr);
        destroy_user(s);
        destroy_post(s);
    }
    if (p.surface && s.instance) vkDestroySurfaceKHR(s.instance, p.surface, nullptr);
    p = Presenter{};
}

bool create_present_pass(VulkanState &s) {
    Presenter &p = s.present;
    VkAttachmentDescription color{};
    color.format = p.format;
    color.samples = VK_SAMPLE_COUNT_1_BIT;
    color.loadOp = VK_ATTACHMENT_LOAD_OP_LOAD;  // keep the blitted frame
    color.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
    color.stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
    color.stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
    color.initialLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
    color.finalLayout = VK_IMAGE_LAYOUT_PRESENT_SRC_KHR;
    VkAttachmentReference reference{0u, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL};
    VkSubpassDescription subpass{};
    subpass.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS;
    subpass.colorAttachmentCount = 1u;
    subpass.pColorAttachments = &reference;
    VkSubpassDependency dependencies[2]{};
    dependencies[0].srcSubpass = VK_SUBPASS_EXTERNAL;
    dependencies[0].dstSubpass = 0u;
    dependencies[0].srcStageMask = VK_PIPELINE_STAGE_TRANSFER_BIT;
    dependencies[0].dstStageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
    dependencies[0].srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
    dependencies[0].dstAccessMask = VK_ACCESS_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
    dependencies[1].srcSubpass = 0u;
    dependencies[1].dstSubpass = VK_SUBPASS_EXTERNAL;
    dependencies[1].srcStageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
    dependencies[1].dstStageMask = VK_PIPELINE_STAGE_TRANSFER_BIT;
    dependencies[1].srcAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
    dependencies[1].dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
    VkRenderPassCreateInfo info{};
    info.sType = VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO;
    info.attachmentCount = 1u;
    info.pAttachments = &color;
    info.subpassCount = 1u;
    info.pSubpasses = &subpass;
    info.dependencyCount = 2u;
    info.pDependencies = dependencies;
    return vkCreateRenderPass(s.device, &info, nullptr, &p.render_pass) == VK_SUCCESS;
}

// (Re)create the swapchain for the window's current size. False while the
// window has no area (minimized) or the surface refuses.
bool create_swapchain(VulkanState &s) {
    Presenter &p = s.present;
    VkSurfaceCapabilitiesKHR caps{};
    if (vkGetPhysicalDeviceSurfaceCapabilitiesKHR(s.physical, p.surface, &caps) != VK_SUCCESS) return false;
    VkExtent2D extent = caps.currentExtent;
    if (extent.width == 0xFFFFFFFFu) {
        int width = 0, height = 0;
        SDL_Vulkan_GetDrawableSize(g_native_window, &width, &height);
        extent.width = std::clamp(static_cast<std::uint32_t>(std::max(width, 0)), caps.minImageExtent.width,
                                  caps.maxImageExtent.width);
        extent.height = std::clamp(static_cast<std::uint32_t>(std::max(height, 0)), caps.minImageExtent.height,
                                   caps.maxImageExtent.height);
    }
    if (extent.width == 0u || extent.height == 0u) return false;
    if ((caps.supportedUsageFlags & VK_IMAGE_USAGE_TRANSFER_DST_BIT) == 0u) return false;
    if (p.format == VK_FORMAT_UNDEFINED) {
        std::uint32_t count = 0u;
        vkGetPhysicalDeviceSurfaceFormatsKHR(s.physical, p.surface, &count, nullptr);
        std::vector<VkSurfaceFormatKHR> formats(count);
        vkGetPhysicalDeviceSurfaceFormatsKHR(s.physical, p.surface, &count, formats.data());
        if (formats.empty()) return false;
        // UNORM, as the SDL path showed it: an sRGB swapchain would brighten it.
        VkSurfaceFormatKHR chosen = formats.front();
        if (chosen.format == VK_FORMAT_UNDEFINED) chosen.format = VK_FORMAT_B8G8R8A8_UNORM;
        for (const VkSurfaceFormatKHR &format : formats)
            if (format.format == VK_FORMAT_B8G8R8A8_UNORM || format.format == VK_FORMAT_R8G8B8A8_UNORM) {
                chosen = format;
                break;
            }
        p.format = chosen.format;
        p.color_space = chosen.colorSpace;
    }
    if (p.render_pass == VK_NULL_HANDLE && !create_present_pass(s)) return false;
    // Display.VSync waits for the screen; otherwise the engine's pacer sets the
    // rate and presenting must not block.
    std::uint32_t mode_count = 0u;
    vkGetPhysicalDeviceSurfacePresentModesKHR(s.physical, p.surface, &mode_count, nullptr);
    std::vector<VkPresentModeKHR> modes(mode_count);
    vkGetPhysicalDeviceSurfacePresentModesKHR(s.physical, p.surface, &mode_count, modes.data());
    const auto has = [&](VkPresentModeKHR mode) { return std::find(modes.begin(), modes.end(), mode) != modes.end(); };
    VkPresentModeKHR mode = VK_PRESENT_MODE_FIFO_KHR;
    if (!spongebob_render_configuration().display.vsync) {
        if (has(VK_PRESENT_MODE_MAILBOX_KHR)) mode = VK_PRESENT_MODE_MAILBOX_KHR;
        else if (has(VK_PRESENT_MODE_IMMEDIATE_KHR)) mode = VK_PRESENT_MODE_IMMEDIATE_KHR;
    }
    std::uint32_t images = std::max(caps.minImageCount + 1u, 3u);
    if (caps.maxImageCount != 0u) images = std::min(images, caps.maxImageCount);
    VkImageUsageFlags usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
    p.readable = (caps.supportedUsageFlags & VK_IMAGE_USAGE_TRANSFER_SRC_BIT) != 0u;
    if (p.readable) usage |= VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
    VkCompositeAlphaFlagBitsKHR alpha = VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR;
    if ((caps.supportedCompositeAlpha & alpha) == 0u)
        for (std::uint32_t bit = 1u; bit != 0u && bit <= caps.supportedCompositeAlpha; bit <<= 1u)
            if ((caps.supportedCompositeAlpha & bit) != 0u) {
                alpha = static_cast<VkCompositeAlphaFlagBitsKHR>(bit);
                break;
            }
    VkSwapchainCreateInfoKHR info{};
    info.sType = VK_STRUCTURE_TYPE_SWAPCHAIN_CREATE_INFO_KHR;
    info.surface = p.surface;
    info.minImageCount = images;
    info.imageFormat = p.format;
    info.imageColorSpace = p.color_space;
    info.imageExtent = extent;
    info.imageArrayLayers = 1u;
    info.imageUsage = usage;
    info.imageSharingMode = VK_SHARING_MODE_EXCLUSIVE;
    info.preTransform = caps.currentTransform;
    info.compositeAlpha = alpha;
    info.presentMode = mode;
    info.clipped = VK_TRUE;
    info.oldSwapchain = p.swapchain;
    VkSwapchainKHR created = VK_NULL_HANDLE;
    vkDeviceWaitIdle(s.device);
    const VkResult result = vkCreateSwapchainKHR(s.device, &info, nullptr, &created);
    drop_swapchain_images(s);
    if (p.swapchain) vkDestroySwapchainKHR(s.device, p.swapchain, nullptr);
    p.swapchain = VK_NULL_HANDLE;
    if (result != VK_SUCCESS) return false;
    p.swapchain = created;
    p.extent = extent;
    const auto fail = [&]() {  // never leave a swapchain without all its views
        drop_swapchain_images(s);
        vkDestroySwapchainKHR(s.device, p.swapchain, nullptr);
        p.swapchain = VK_NULL_HANDLE;
        return false;
    };
    std::uint32_t count = 0u;
    vkGetSwapchainImagesKHR(s.device, p.swapchain, &count, nullptr);
    p.images.resize(count);
    vkGetSwapchainImagesKHR(s.device, p.swapchain, &count, p.images.data());
    for (VkImage image : p.images) {
        VkImageViewCreateInfo view{};
        view.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
        view.image = image;
        view.viewType = VK_IMAGE_VIEW_TYPE_2D;
        view.format = p.format;
        view.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
        view.subresourceRange.levelCount = 1u;
        view.subresourceRange.layerCount = 1u;
        VkImageView image_view = VK_NULL_HANDLE;
        if (vkCreateImageView(s.device, &view, nullptr, &image_view) != VK_SUCCESS) return fail();
        p.views.push_back(image_view);
        VkFramebufferCreateInfo framebuffer{};
        framebuffer.sType = VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO;
        framebuffer.renderPass = p.render_pass;
        framebuffer.attachmentCount = 1u;
        framebuffer.pAttachments = &image_view;
        framebuffer.width = extent.width;
        framebuffer.height = extent.height;
        framebuffer.layers = 1u;
        VkFramebuffer created_framebuffer = VK_NULL_HANDLE;
        if (vkCreateFramebuffer(s.device, &framebuffer, nullptr, &created_framebuffer) != VK_SUCCESS) return fail();
        p.framebuffers.push_back(created_framebuffer);
        VkSemaphoreCreateInfo semaphore{};
        semaphore.sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO;
        VkSemaphore created_semaphore = VK_NULL_HANDLE;
        if (vkCreateSemaphore(s.device, &semaphore, nullptr, &created_semaphore) != VK_SUCCESS) return fail();
        p.rendered.push_back(created_semaphore);
    }
    p.image_count = count;
    p.rebuild = false;
    return true;
}

bool start_presenter(VulkanState &s) {
    Presenter &p = s.present;
    VkCommandBufferAllocateInfo command_info{};
    command_info.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
    command_info.commandPool = s.pool;
    command_info.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
    command_info.commandBufferCount = Presenter::kInFlight;
    if (vkAllocateCommandBuffers(s.device, &command_info, p.commands.data()) != VK_SUCCESS) return false;
    for (std::uint32_t i = 0u; i < Presenter::kInFlight; ++i) {
        VkFenceCreateInfo fence{};
        fence.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO;
        VkSemaphoreCreateInfo semaphore{};
        semaphore.sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO;
        if (vkCreateFence(s.device, &fence, nullptr, &p.fences[i]) != VK_SUCCESS ||
            vkCreateSemaphore(s.device, &semaphore, nullptr, &p.acquired[i]) != VK_SUCCESS)
            return false;
    }
    if (!create_swapchain(s)) return false;
    p.active = true;
    return true;
}

// Wait for the present work still on the GPU (before touching what it reads).
void wait_presents(VulkanState &s) {
    Presenter &p = s.present;
    for (std::uint32_t i = 0u; i < Presenter::kInFlight; ++i)
        if (p.submitted[i]) {
            vkWaitForFences(s.device, 1u, &p.fences[i], VK_TRUE, UINT64_MAX);
            vkResetFences(s.device, 1u, &p.fences[i]);
            p.submitted[i] = false;
        }
}

void destroy_post_images(VulkanState &s) noexcept {
    PostProcessor &post = s.post;
    for (PostImage *image : {&post.accum[0], &post.accum[1], &post.final}) {
        if (image->framebuffer) vkDestroyFramebuffer(s.device, image->framebuffer, nullptr);
        if (image->attachment) vkDestroyImageView(s.device, image->attachment, nullptr);
        destroy_image(s, image->image);
        *image = PostImage{};
    }
    post.width = post.height = 0u;
    post.history_valid = false;
}

void destroy_post(VulkanState &s) noexcept {
    PostProcessor &post = s.post;
    destroy_post_images(s);
    if (post.pipeline) vkDestroyPipeline(s.device, post.pipeline, nullptr);
    if (post.layout) vkDestroyPipelineLayout(s.device, post.layout, nullptr);
    if (post.pool) vkDestroyDescriptorPool(s.device, post.pool, nullptr);
    if (post.set_layout) vkDestroyDescriptorSetLayout(s.device, post.set_layout, nullptr);
    if (post.render_pass) vkDestroyRenderPass(s.device, post.render_pass, nullptr);
    if (post.vertex) vkDestroyShaderModule(s.device, post.vertex, nullptr);
    if (post.fragment) vkDestroyShaderModule(s.device, post.fragment, nullptr);
    if (post.sampler) vkDestroySampler(s.device, post.sampler, nullptr);
    post = PostProcessor{};
}

// A pipeline that draws one full-screen triangle with post.vert and `fragment`
// into an image of the post-processing render pass.
struct FullscreenOptions {
    VkShaderModule vertex{};
    VkRenderPass render_pass{};
    VkSampleCountFlagBits samples{VK_SAMPLE_COUNT_1_BIT};
    bool depth_attachment{};  // the pass has one: leave it untested and unwritten
    bool blend_over{};        // color = src + dst * src.alpha, alpha kept (the depth effects)
    bool blend_multiply{};    // color = dst * src, alpha kept (the LCD grid)
};

bool create_fullscreen_pipeline(VulkanState &s, VkShaderModule fragment, VkPipelineLayout layout, VkPipeline &out,
                                const FullscreenOptions &options);

bool create_fullscreen_pipeline(VulkanState &s, VkShaderModule fragment, VkPipelineLayout layout, VkPipeline &out) {
    FullscreenOptions options{};
    options.vertex = s.post.vertex;
    options.render_pass = s.post.render_pass;
    return create_fullscreen_pipeline(s, fragment, layout, out, options);
}

bool create_fullscreen_pipeline(VulkanState &s, VkShaderModule fragment, VkPipelineLayout layout, VkPipeline &out,
                                const FullscreenOptions &options) {
    VkPipelineShaderStageCreateInfo stages[2]{};
    stages[0].sType = stages[1].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
    stages[0].stage = VK_SHADER_STAGE_VERTEX_BIT;
    stages[0].module = options.vertex;
    stages[0].pName = "main";
    stages[1].stage = VK_SHADER_STAGE_FRAGMENT_BIT;
    stages[1].module = fragment;
    stages[1].pName = "main";
    VkPipelineVertexInputStateCreateInfo vertex_input{};
    vertex_input.sType = VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO;
    VkPipelineInputAssemblyStateCreateInfo assembly{};
    assembly.sType = VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO;
    assembly.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
    VkPipelineViewportStateCreateInfo viewport{};
    viewport.sType = VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO;
    viewport.viewportCount = 1u;
    viewport.scissorCount = 1u;
    VkPipelineRasterizationStateCreateInfo raster{};
    raster.sType = VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO;
    raster.polygonMode = VK_POLYGON_MODE_FILL;
    raster.cullMode = VK_CULL_MODE_NONE;
    raster.lineWidth = 1.0f;
    VkPipelineMultisampleStateCreateInfo multisample{};
    multisample.sType = VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO;
    multisample.rasterizationSamples = options.samples;
    VkPipelineColorBlendAttachmentState blend{};
    blend.colorWriteMask = VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_G_BIT | VK_COLOR_COMPONENT_B_BIT |
                           VK_COLOR_COMPONENT_A_BIT;
    if (options.blend_over) {
        blend.blendEnable = VK_TRUE;
        blend.srcColorBlendFactor = VK_BLEND_FACTOR_ONE;
        blend.dstColorBlendFactor = VK_BLEND_FACTOR_SRC_ALPHA;
        blend.colorBlendOp = VK_BLEND_OP_ADD;
        blend.srcAlphaBlendFactor = VK_BLEND_FACTOR_ZERO;
        blend.dstAlphaBlendFactor = VK_BLEND_FACTOR_ONE;
        blend.alphaBlendOp = VK_BLEND_OP_ADD;
        blend.colorWriteMask = VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_G_BIT | VK_COLOR_COMPONENT_B_BIT;
    }
    if (options.blend_multiply) {
        blend.blendEnable = VK_TRUE;
        blend.srcColorBlendFactor = VK_BLEND_FACTOR_ZERO;
        blend.dstColorBlendFactor = VK_BLEND_FACTOR_SRC_COLOR;
        blend.colorBlendOp = VK_BLEND_OP_ADD;
        blend.srcAlphaBlendFactor = VK_BLEND_FACTOR_ZERO;
        blend.dstAlphaBlendFactor = VK_BLEND_FACTOR_ONE;
        blend.alphaBlendOp = VK_BLEND_OP_ADD;
        blend.colorWriteMask = VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_G_BIT | VK_COLOR_COMPONENT_B_BIT;
    }
    VkPipelineDepthStencilStateCreateInfo depth{};
    depth.sType = VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO;
    VkPipelineColorBlendStateCreateInfo blending{};
    blending.sType = VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO;
    blending.attachmentCount = 1u;
    blending.pAttachments = &blend;
    const VkDynamicState dynamic_states[2] = {VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR};
    VkPipelineDynamicStateCreateInfo dynamic{};
    dynamic.sType = VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO;
    dynamic.dynamicStateCount = 2u;
    dynamic.pDynamicStates = dynamic_states;
    VkGraphicsPipelineCreateInfo info{};
    info.sType = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO;
    info.stageCount = 2u;
    info.pStages = stages;
    info.pVertexInputState = &vertex_input;
    info.pInputAssemblyState = &assembly;
    info.pViewportState = &viewport;
    info.pRasterizationState = &raster;
    info.pMultisampleState = &multisample;
    info.pColorBlendState = &blending;
    info.pDepthStencilState = options.depth_attachment ? &depth : nullptr;
    info.pDynamicState = &dynamic;
    info.layout = layout;
    info.renderPass = options.render_pass;
    return vkCreateGraphicsPipelines(s.device, VK_NULL_HANDLE, 1u, &info, nullptr, &out) == VK_SUCCESS;
}

bool create_post_pipeline(VulkanState &s) {
    PostProcessor &post = s.post;
    VkAttachmentDescription color{};
    color.format = VK_FORMAT_R8G8B8A8_UNORM;
    color.samples = VK_SAMPLE_COUNT_1_BIT;
    color.loadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;  // every pixel is drawn
    color.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
    color.stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
    color.stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
    color.initialLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
    color.finalLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
    VkAttachmentReference reference{0u, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL};
    VkSubpassDescription subpass{};
    subpass.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS;
    subpass.colorAttachmentCount = 1u;
    subpass.pColorAttachments = &reference;
    VkRenderPassCreateInfo pass_info{};
    pass_info.sType = VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO;
    pass_info.attachmentCount = 1u;
    pass_info.pAttachments = &color;
    pass_info.subpassCount = 1u;
    pass_info.pSubpasses = &subpass;
    if (vkCreateRenderPass(s.device, &pass_info, nullptr, &post.render_pass) != VK_SUCCESS) return false;

    VkDescriptorSetLayoutBinding bindings[2]{};
    for (std::uint32_t i = 0u; i < 2u; ++i) {
        bindings[i].binding = i;
        bindings[i].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
        bindings[i].descriptorCount = 1u;
        bindings[i].stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT;
    }
    VkDescriptorSetLayoutCreateInfo set_info{};
    set_info.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO;
    set_info.bindingCount = 2u;
    set_info.pBindings = bindings;
    if (vkCreateDescriptorSetLayout(s.device, &set_info, nullptr, &post.set_layout) != VK_SUCCESS) return false;
    VkDescriptorPoolSize pool_size{VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 2u * static_cast<std::uint32_t>(post.sets.size())};
    VkDescriptorPoolCreateInfo pool_info{};
    pool_info.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO;
    pool_info.maxSets = static_cast<std::uint32_t>(post.sets.size());
    pool_info.poolSizeCount = 1u;
    pool_info.pPoolSizes = &pool_size;
    if (vkCreateDescriptorPool(s.device, &pool_info, nullptr, &post.pool) != VK_SUCCESS) return false;
    std::array<VkDescriptorSetLayout, std::tuple_size_v<decltype(post.sets)>> layouts{};
    layouts.fill(post.set_layout);
    VkDescriptorSetAllocateInfo alloc{};
    alloc.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO;
    alloc.descriptorPool = post.pool;
    alloc.descriptorSetCount = static_cast<std::uint32_t>(layouts.size());
    alloc.pSetLayouts = layouts.data();
    if (vkAllocateDescriptorSets(s.device, &alloc, post.sets.data()) != VK_SUCCESS) return false;

    VkPushConstantRange constants{VK_SHADER_STAGE_FRAGMENT_BIT, 0u, sizeof(PostConstants)};
    VkPipelineLayoutCreateInfo layout_info{};
    layout_info.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO;
    layout_info.setLayoutCount = 1u;
    layout_info.pSetLayouts = &post.set_layout;
    layout_info.pushConstantRangeCount = 1u;
    layout_info.pPushConstantRanges = &constants;
    if (vkCreatePipelineLayout(s.device, &layout_info, nullptr, &post.layout) != VK_SUCCESS) return false;

    VkSamplerCreateInfo sampler{};
    sampler.sType = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO;
    sampler.magFilter = VK_FILTER_LINEAR;
    sampler.minFilter = VK_FILTER_LINEAR;
    sampler.mipmapMode = VK_SAMPLER_MIPMAP_MODE_LINEAR;
    sampler.addressModeU = sampler.addressModeV = sampler.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    sampler.maxLod = 16.0f;
    if (vkCreateSampler(s.device, &sampler, nullptr, &post.sampler) != VK_SUCCESS) return false;

    const auto module = [&](const std::uint32_t *code, std::size_t words, VkShaderModule &out) {
        VkShaderModuleCreateInfo info{};
        info.sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO;
        info.codeSize = words * sizeof(std::uint32_t);
        info.pCode = code;
        return vkCreateShaderModule(s.device, &info, nullptr, &out) == VK_SUCCESS;
    };
    if (!module(kVulkanPostVertexSpirv, std::size(kVulkanPostVertexSpirv), post.vertex) ||
        !module(kVulkanPostFragmentSpirv, std::size(kVulkanPostFragmentSpirv), post.fragment))
        return false;
    return create_fullscreen_pipeline(s, post.fragment, post.layout, post.pipeline);
}

bool create_post_image(VulkanState &s, PostImage &out, std::uint32_t mips) {
    PostProcessor &post = s.post;
    std::string error;
    if (!create_image(s, out.image, post.width, post.height, mips, VK_FORMAT_R8G8B8A8_UNORM,
                      VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT |
                          VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT,
                      VK_IMAGE_ASPECT_COLOR_BIT, error)) {
        std::cerr << "[vulkan] post-processing: " << error << "\n";
        return false;
    }
    VkImageViewCreateInfo view{};
    view.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
    view.image = out.image.image;
    view.viewType = VK_IMAGE_VIEW_TYPE_2D;
    view.format = VK_FORMAT_R8G8B8A8_UNORM;
    view.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
    view.subresourceRange.levelCount = 1u;
    view.subresourceRange.layerCount = 1u;
    if (vkCreateImageView(s.device, &view, nullptr, &out.attachment) != VK_SUCCESS) return false;
    VkFramebufferCreateInfo framebuffer{};
    framebuffer.sType = VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO;
    framebuffer.renderPass = post.render_pass;
    framebuffer.attachmentCount = 1u;
    framebuffer.pAttachments = &out.attachment;
    framebuffer.width = post.width;
    framebuffer.height = post.height;
    framebuffer.layers = 1u;
    return vkCreateFramebuffer(s.device, &framebuffer, nullptr, &out.framebuffer) == VK_SUCCESS;
}

bool ensure_post(VulkanState &s, std::uint32_t width, std::uint32_t height) {
    PostProcessor &post = s.post;
    if (post.failed) return false;
    if (post.pipeline == VK_NULL_HANDLE && !create_post_pipeline(s)) {
        std::cerr << "[vulkan] post-processing could not be set up; presenting without it\n";
        destroy_post(s);
        s.post.failed = true;
        return false;
    }
    if (post.width == width && post.height == height) return true;
    wait_presents(s);  // the old images may still be read
    destroy_post_images(s);
    post.width = width;
    post.height = height;
    post.mips = 1u;
    while ((std::min(width, height) >> post.mips) >= 4u && post.mips < 8u) ++post.mips;
    if (!create_post_image(s, post.accum[0], post.mips) || !create_post_image(s, post.accum[1], post.mips) ||
        !create_post_image(s, post.final, 1u)) {
        destroy_post_images(s);
        return false;
    }
    return true;
}

void mip_barrier(VkCommandBuffer command, VkImage image, std::uint32_t first, std::uint32_t count, VkImageLayout from,
                 VkImageLayout to) {
    VkImageMemoryBarrier barrier{};
    barrier.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
    barrier.oldLayout = from;
    barrier.newLayout = to;
    barrier.srcQueueFamilyIndex = barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    barrier.image = image;
    barrier.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
    barrier.subresourceRange.baseMipLevel = first;
    barrier.subresourceRange.levelCount = count;
    barrier.subresourceRange.layerCount = 1u;
    barrier.srcAccessMask = VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT;
    barrier.dstAccessMask = VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT;
    vkCmdPipelineBarrier(command, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 0,
                         nullptr, 0, nullptr, 1, &barrier);
}

void post_draw(VulkanState &s, VkCommandBuffer command, PostImage &target, VkDescriptorSet set,
               const PostConstants &constants) {
    PostProcessor &post = s.post;
    transition_image(command, target.image.image, target.image.layout, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
                     VK_IMAGE_ASPECT_COLOR_BIT, target.image.mips);
    VkRenderPassBeginInfo pass{};
    pass.sType = VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO;
    pass.renderPass = post.render_pass;
    pass.framebuffer = target.framebuffer;
    pass.renderArea.extent = {post.width, post.height};
    vkCmdBeginRenderPass(command, &pass, VK_SUBPASS_CONTENTS_INLINE);
    vkCmdBindPipeline(command, VK_PIPELINE_BIND_POINT_GRAPHICS, post.pipeline);
    const VkViewport viewport{0.0f, 0.0f, static_cast<float>(post.width), static_cast<float>(post.height), 0.0f, 1.0f};
    const VkRect2D scissor{{0, 0}, {post.width, post.height}};
    vkCmdSetViewport(command, 0u, 1u, &viewport);
    vkCmdSetScissor(command, 0u, 1u, &scissor);
    vkCmdBindDescriptorSets(command, VK_PIPELINE_BIND_POINT_GRAPHICS, post.layout, 0u, 1u, &set, 0u, nullptr);
    vkCmdPushConstants(command, post.layout, VK_SHADER_STAGE_FRAGMENT_BIT, 0u, sizeof(PostConstants), &constants);
    vkCmdDraw(command, 3u, 1u, 0u, 0u);
    vkCmdEndRenderPass(command);
}

// Run both stages on `source` (in SHADER_READ_ONLY_OPTIMAL). Returns the result,
// left in TRANSFER_SRC_OPTIMAL, or null if post-processing is unavailable.
GpuImage *record_post(VulkanState &s, VkCommandBuffer command, std::uint32_t frame, GpuImage &source,
                      std::uint32_t width, std::uint32_t height, const PostProcessConfiguration &effects) {
    // With the effects off only the accessibility filters run.
    static const PostProcessConfiguration kNeutral{};
    const PostProcessConfiguration &settings = effects.enabled ? effects : kNeutral;
    const AccessibilityConfiguration &access = spongebob_render_configuration().accessibility;
    if (!ensure_post(s, width, height)) return nullptr;
    PostProcessor &post = s.post;
    PostImage &history = post.accum[post.current];
    post.current ^= 1u;
    PostImage &accum = post.accum[post.current];
    const auto bind = [&](VkDescriptorSet set, VkImageView frame_view, VkImageView history_view) {
        VkDescriptorImageInfo images[2]{};
        images[0] = {post.sampler, frame_view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
        images[1] = {post.sampler, history_view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
        VkWriteDescriptorSet writes[2]{};
        for (std::uint32_t i = 0u; i < 2u; ++i) {
            writes[i].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
            writes[i].dstSet = set;
            writes[i].dstBinding = i;
            writes[i].descriptorCount = 1u;
            writes[i].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
            writes[i].pImageInfo = &images[i];
        }
        vkUpdateDescriptorSets(s.device, 2u, writes, 0u, nullptr);
    };
    const bool history_valid = post.history_valid && history.image.layout == VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
    const VkDescriptorSet stage0 = post.sets[frame * 2u];
    const VkDescriptorSet stage1 = post.sets[frame * 2u + 1u];
    bind(stage0, source.view, history_valid ? history.image.view : source.view);
    bind(stage1, accum.image.view, accum.image.view);

    PostConstants constants{};
    constants.texel[0] = 1.0f / static_cast<float>(width);
    constants.texel[1] = 1.0f / static_cast<float>(height);
    const auto percent = [](std::int32_t value) { return static_cast<float>(value) / 100.0f; };
    constants.motion_blur = std::clamp(percent(settings.motion_blur), 0.0f, 0.95f);
    constants.bloom = percent(settings.bloom);
    constants.bloom_threshold = percent(settings.bloom_threshold);
    constants.vignette = percent(settings.vignette);
    constants.saturation = percent(settings.saturation);
    constants.contrast = percent(settings.contrast);
    constants.brightness = percent(settings.brightness);
    constants.gamma = std::max(0.1f, percent(settings.gamma));
    constants.sharpen = percent(settings.sharpen);
    constants.grain = percent(settings.grain);
    constants.scanlines = percent(settings.scanlines);
    constants.chromatic = percent(settings.chromatic);
    constants.warmth = percent(settings.warmth);
    for (int i = 0; i < 3; ++i)
        constants.tint[i] = static_cast<float>((settings.tint_color >> (16 - 8 * i)) & 0xFFu) / 255.0f;
    constants.tint_amount = percent(settings.tint);
    constants.warp = percent(settings.warp);
    constants.pulse = percent(settings.pulse);
    constants.color_filter = access.color_filter;
    constants.color_filter_strength = percent(access.color_filter_strength);
    constants.high_contrast = percent(access.high_contrast);
    constants.time = static_cast<float>(SDL_GetTicks() % 100000u) / 1000.0f;
    // The glow spans about the same share of the screen at any resolution.
    const float lod = std::log2(std::max(1.0f, static_cast<float>(height) / 68.0f));
    constants.bloom_lod = std::clamp(lod, 0.0f, std::max(0.0f, static_cast<float>(post.mips) - 3.0f));
    constants.fxaa = settings.fxaa ? 1 : 0;
    constants.history_valid = history_valid ? 1 : 0;

    constants.stage = 0;
    post_draw(s, command, accum, stage0, constants);
    // The mip chain of the result, for the bloom (and stage 1 reads all of it).
    VkImage image = accum.image.image;
    mip_barrier(command, image, 0u, 1u, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
    if (post.mips > 1u)
        mip_barrier(command, image, 1u, post.mips - 1u, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
                    VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
    for (std::uint32_t level = 1u; level < post.mips; ++level) {
        VkImageBlit blit{};
        blit.srcSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, level - 1u, 0u, 1u};
        blit.dstSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, level, 0u, 1u};
        blit.srcOffsets[1] = {static_cast<std::int32_t>(std::max(1u, width >> (level - 1u))),
                              static_cast<std::int32_t>(std::max(1u, height >> (level - 1u))), 1};
        blit.dstOffsets[1] = {static_cast<std::int32_t>(std::max(1u, width >> level)),
                              static_cast<std::int32_t>(std::max(1u, height >> level)), 1};
        vkCmdBlitImage(command, image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                       1u, &blit, VK_FILTER_LINEAR);
        mip_barrier(command, image, level, 1u, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
    }
    mip_barrier(command, image, 0u, post.mips, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
    accum.image.layout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
    post.history_valid = true;

    constants.stage = 1;
    post_draw(s, command, post.final, stage1, constants);
    transition_image(command, post.final.image.image, post.final.image.layout, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                     VK_IMAGE_ASPECT_COLOR_BIT, 1u);
    return &post.final.image;
}

void destroy_user_images(VulkanState &s) noexcept {
    UserPass &user = s.user;
    for (PostImage &image : user.out) {
        if (image.framebuffer) vkDestroyFramebuffer(s.device, image.framebuffer, nullptr);
        if (image.attachment) vkDestroyImageView(s.device, image.attachment, nullptr);
        destroy_image(s, image.image);
        image = PostImage{};
    }
    user.width = user.height = 0u;
    user.history_valid = false;
}

void destroy_user_pipeline(VulkanState &s) noexcept {
    UserPass &user = s.user;
    if (user.pipeline) vkDestroyPipeline(s.device, user.pipeline, nullptr);
    if (user.fragment) vkDestroyShaderModule(s.device, user.fragment, nullptr);
    user.pipeline = VK_NULL_HANDLE;
    user.fragment = VK_NULL_HANDLE;
    user.generation = 0u;
}

void destroy_user(VulkanState &s) noexcept {
    UserPass &user = s.user;
    destroy_user_images(s);
    destroy_user_pipeline(s);
    if (user.layout) vkDestroyPipelineLayout(s.device, user.layout, nullptr);
    if (user.pool) vkDestroyDescriptorPool(s.device, user.pool, nullptr);
    user = UserPass{};
}

// Ready to draw `program` at width x height (the post-processing objects exist).
bool ensure_user(VulkanState &s, const UserShaderProgram &program, std::uint32_t width, std::uint32_t height) {
    UserPass &user = s.user;
    if (user.layout == VK_NULL_HANDLE) {
        VkPushConstantRange constants{VK_SHADER_STAGE_FRAGMENT_BIT, 0u, sizeof(UserConstants)};
        VkPipelineLayoutCreateInfo layout_info{};
        layout_info.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO;
        layout_info.setLayoutCount = 1u;
        layout_info.pSetLayouts = &s.post.set_layout;
        layout_info.pushConstantRangeCount = 1u;
        layout_info.pPushConstantRanges = &constants;
        if (vkCreatePipelineLayout(s.device, &layout_info, nullptr, &user.layout) != VK_SUCCESS) return false;
        VkDescriptorPoolSize pool_size{VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 2u * static_cast<std::uint32_t>(user.sets.size())};
        VkDescriptorPoolCreateInfo pool_info{};
        pool_info.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO;
        pool_info.maxSets = static_cast<std::uint32_t>(user.sets.size());
        pool_info.poolSizeCount = 1u;
        pool_info.pPoolSizes = &pool_size;
        if (vkCreateDescriptorPool(s.device, &pool_info, nullptr, &user.pool) != VK_SUCCESS) return false;
        std::array<VkDescriptorSetLayout, std::tuple_size_v<decltype(user.sets)>> layouts{};
        layouts.fill(s.post.set_layout);
        VkDescriptorSetAllocateInfo alloc{};
        alloc.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO;
        alloc.descriptorPool = user.pool;
        alloc.descriptorSetCount = static_cast<std::uint32_t>(layouts.size());
        alloc.pSetLayouts = layouts.data();
        if (vkAllocateDescriptorSets(s.device, &alloc, user.sets.data()) != VK_SUCCESS) return false;
    }
    if (user.generation != program.generation) {
        // A new compile (the file was saved): swap the pipeline once nothing uses the old one.
        wait_presents(s);
        destroy_user_pipeline(s);
        VkShaderModuleCreateInfo info{};
        info.sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO;
        info.codeSize = program.spirv.size() * sizeof(std::uint32_t);
        info.pCode = program.spirv.data();
        if (vkCreateShaderModule(s.device, &info, nullptr, &user.fragment) != VK_SUCCESS ||
            !create_fullscreen_pipeline(s, user.fragment, user.layout, user.pipeline)) {
            destroy_user_pipeline(s);
            user_shader_report(program.name + ": the graphics driver refused it");
            return false;
        }
        user.generation = program.generation;
        user.history_valid = false;
        user.frame = 0;
    }
    if (user.width != width || user.height != height) {
        wait_presents(s);
        destroy_user_images(s);
        user.width = width;
        user.height = height;
        // create_post_image draws at the post-processing size, which ensure_post set to this.
        if (!create_post_image(s, user.out[0], 1u) || !create_post_image(s, user.out[1], 1u)) {
            destroy_user_images(s);
            return false;
        }
    }
    return true;
}

// Draw the player's shader over `input` (in SHADER_READ_ONLY_OPTIMAL). Returns the
// result, left in TRANSFER_SRC_OPTIMAL, or null when it cannot be drawn.
GpuImage *record_user(VulkanState &s, VkCommandBuffer command, std::uint32_t frame, GpuImage &input,
                      std::uint32_t width, std::uint32_t height, const UserShaderProgram &program) {
    if (!ensure_post(s, width, height) || !ensure_user(s, program, width, height)) return nullptr;
    UserPass &user = s.user;
    PostImage &previous = user.out[user.current];
    user.current ^= 1u;
    PostImage &target = user.out[user.current];
    const bool history = user.history_valid;
    if (history)
        transition_image(command, previous.image.image, previous.image.layout, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
                         VK_IMAGE_ASPECT_COLOR_BIT, 1u);
    const VkDescriptorSet set = user.sets[frame];
    VkDescriptorImageInfo images[2]{};
    images[0] = {s.post.sampler, input.view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
    images[1] = {s.post.sampler, history ? previous.image.view : input.view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
    VkWriteDescriptorSet writes[2]{};
    for (std::uint32_t i = 0u; i < 2u; ++i) {
        writes[i].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
        writes[i].dstSet = set;
        writes[i].dstBinding = i;
        writes[i].descriptorCount = 1u;
        writes[i].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
        writes[i].pImageInfo = &images[i];
    }
    vkUpdateDescriptorSets(s.device, 2u, writes, 0u, nullptr);

    UserConstants constants{};
    constants.resolution[0] = static_cast<float>(width);
    constants.resolution[1] = static_cast<float>(height);
    constants.time = static_cast<float>(SDL_GetTicks() % 3600000u) / 1000.0f;
    constants.frame = user.frame++;
    const auto &params = spongebob_render_configuration().post.shader_params;
    for (std::size_t i = 0u; i < 4u; ++i) constants.params[i] = static_cast<float>(params[i]) / 100.0f;

    transition_image(command, target.image.image, target.image.layout, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
                     VK_IMAGE_ASPECT_COLOR_BIT, 1u);
    VkRenderPassBeginInfo pass{};
    pass.sType = VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO;
    pass.renderPass = s.post.render_pass;
    pass.framebuffer = target.framebuffer;
    pass.renderArea.extent = {width, height};
    vkCmdBeginRenderPass(command, &pass, VK_SUBPASS_CONTENTS_INLINE);
    vkCmdBindPipeline(command, VK_PIPELINE_BIND_POINT_GRAPHICS, user.pipeline);
    const VkViewport viewport{0.0f, 0.0f, static_cast<float>(width), static_cast<float>(height), 0.0f, 1.0f};
    const VkRect2D scissor{{0, 0}, {width, height}};
    vkCmdSetViewport(command, 0u, 1u, &viewport);
    vkCmdSetScissor(command, 0u, 1u, &scissor);
    vkCmdBindDescriptorSets(command, VK_PIPELINE_BIND_POINT_GRAPHICS, user.layout, 0u, 1u, &set, 0u, nullptr);
    vkCmdPushConstants(command, user.layout, VK_SHADER_STAGE_FRAGMENT_BIT, 0u, sizeof(UserConstants), &constants);
    vkCmdDraw(command, 3u, 1u, 0u, 0u);
    vkCmdEndRenderPass(command);
    transition_image(command, target.image.image, target.image.layout, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                     VK_IMAGE_ASPECT_COLOR_BIT, 1u);
    user.history_valid = true;
    return &target.image;
}

// ---- The PSP's LCD (LcdGrid) ----

// In window pixels: each of the PSP's 480x272 pixels becomes a cell with a dark
// rim and its red, green and blue stripes. The result multiplies the picture.
// It fades in as the cells grow, so a small window shows no moire.
constexpr const char *kLcdGridShader = R"(#version 450
layout(location = 0) out vec4 o_color;
layout(push_constant) uniform Lcd {
    vec4 rect;       // the picture in the window: x, y, width, height (pixels)
    vec2 cells;      // 480, 272
    float strength;  // 0..1
} pc;
void main() {
    vec2 size = pc.rect.zw / pc.cells;  // window pixels per cell
    vec2 at = (gl_FragCoord.xy - pc.rect.xy) / size;
    vec2 f = fract(at);
    // The gap after each pixel (right and below): a sixth of a cell, at least one window pixel,
    // as the share of this window pixel it covers.
    vec2 gap = max(size / 6.0, vec2(1.0));
    vec2 open = clamp((1.0 - f) * size - gap + 0.5, 0.0, 1.0);
    float grid = 1.0 - 0.55 * (1.0 - open.x * open.y);
    // The stripes, where a cell is wide enough for three.
    float third = f.x * 3.0;
    vec3 stripe = third < 1.0 ? vec3(1.0, 0.72, 0.72) : third < 2.0 ? vec3(0.72, 1.0, 0.72) : vec3(0.72, 0.72, 1.0);
    vec3 shade = grid * mix(vec3(1.0), stripe, smoothstep(3.0, 6.0, size.x) * 0.6);
    float amount = pc.strength * smoothstep(1.6, 3.0, min(size.x, size.y));
    o_color = vec4(mix(vec3(1.0), shade, amount), 1.0);
}
)";

struct LcdConstants {
    float rect[4];
    float cells[2];
    float strength;
};

bool create_lcd_pipeline(VulkanState &s) {
    Presenter &p = s.present;
    VkShaderModuleCreateInfo vertex{};
    vertex.sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO;
    vertex.codeSize = sizeof(kVulkanPostVertexSpirv);
    vertex.pCode = kVulkanPostVertexSpirv;
    if (vkCreateShaderModule(s.device, &vertex, nullptr, &p.lcd_vertex) != VK_SUCCESS) return false;
    std::vector<std::uint32_t> spirv;
    std::string log;
    if (!compile_glsl_fragment(kLcdGridShader, spirv, log)) {
        std::cerr << "[vulkan] LCD grid shader: " << log << "\n";
        return false;
    }
    VkShaderModuleCreateInfo fragment{};
    fragment.sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO;
    fragment.codeSize = spirv.size() * sizeof(std::uint32_t);
    fragment.pCode = spirv.data();
    if (vkCreateShaderModule(s.device, &fragment, nullptr, &p.lcd_fragment) != VK_SUCCESS) return false;
    VkPushConstantRange range{VK_SHADER_STAGE_FRAGMENT_BIT, 0u, sizeof(LcdConstants)};
    VkPipelineLayoutCreateInfo layout{};
    layout.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO;
    layout.pushConstantRangeCount = 1u;
    layout.pPushConstantRanges = &range;
    if (vkCreatePipelineLayout(s.device, &layout, nullptr, &p.lcd_layout) != VK_SUCCESS) return false;
    FullscreenOptions options{};
    options.vertex = p.lcd_vertex;
    options.render_pass = p.render_pass;
    options.blend_multiply = true;
    return create_fullscreen_pipeline(s, p.lcd_fragment, p.lcd_layout, p.lcd_pipeline, options);
}

// Inside the presenter's render pass, over the picture at x, y, width, height.
void record_lcd_grid(VulkanState &s, VkCommandBuffer command, std::int32_t x, std::int32_t y, std::int32_t width,
                     std::int32_t height, std::uint32_t strength) {
    Presenter &p = s.present;
    if (strength == 0u || width <= 0 || height <= 0 || p.lcd_failed) return;
    if (p.lcd_pipeline == VK_NULL_HANDLE && !create_lcd_pipeline(s)) {
        p.lcd_failed = true;  // said once; the picture stays as it is
        return;
    }
    LcdConstants constants{};
    constants.rect[0] = static_cast<float>(x);
    constants.rect[1] = static_cast<float>(y);
    constants.rect[2] = static_cast<float>(width);
    constants.rect[3] = static_cast<float>(height);
    constants.cells[0] = 480.0f;
    constants.cells[1] = 272.0f;
    constants.strength = static_cast<float>(std::min(strength, 100u)) / 100.0f;
    const VkViewport viewport{0.0f, 0.0f, static_cast<float>(p.extent.width), static_cast<float>(p.extent.height),
                              0.0f, 1.0f};
    const VkRect2D scissor{{std::max(x, 0), std::max(y, 0)},
                           {static_cast<std::uint32_t>(std::min<std::int64_t>(width, p.extent.width - std::max(x, 0))),
                            static_cast<std::uint32_t>(std::min<std::int64_t>(height, p.extent.height - std::max(y, 0)))}};
    vkCmdBindPipeline(command, VK_PIPELINE_BIND_POINT_GRAPHICS, p.lcd_pipeline);
    vkCmdSetViewport(command, 0u, 1u, &viewport);
    vkCmdSetScissor(command, 0u, 1u, &scissor);
    vkCmdPushConstants(command, p.lcd_layout, VK_SHADER_STAGE_FRAGMENT_BIT, 0u, sizeof(LcdConstants), &constants);
    vkCmdDraw(command, 3u, 1u, 0u, 0u);
}

// ---- Ambient occlusion and light rays (DepthEffects) ----

constexpr const char *kDistanceShader = R"(#version 450
layout(set = 0, binding = 0) uniform DEPTH_SAMPLER u_depth;
layout(location = 0) out float o_distance;
layout(push_constant) uniform Depth {
    vec2 size;
    vec2 focal;
    float p10, p14;
    float zscale, zcenter;
} pc;
void main() {
    ivec2 full = textureSize(u_depth DEPTH_LOD);
    ivec2 p = min(ivec2(gl_FragCoord.xy) * 2, full - 1);
    float d = texelFetch(u_depth, p, 0).r;
    float dist = d > 0.0 ? pc.p14 / ((d - pc.zcenter) / pc.zscale + pc.p10) : 1.0e6;
    o_distance = dist > 0.0 ? dist : 1.0e6;
}
)";

constexpr const char *kDepthEffectsShader = R"(#version 450
layout(set = 0, binding = 0) uniform sampler2D u_distance;
layout(location = 0) in vec2 v_uv;
layout(location = 0) out vec4 o_color;
layout(push_constant) uniform Depth {
    vec2 size;              // the distance image, in pixels
    vec2 focal;             // projection: x and y scale
    float p10, p14;         // projection: distance = p14 / (z_ndc + p10)
    float zscale, zcenter;  // GE viewport: depth = z_ndc * zscale + zcenter
    float radius;           // of the occlusion, in world units
    float occlusion;        // 0..1
    float rays;             // 0..1
    float sky;              // farther than this is open water: the light comes through
    vec2 sun;               // where the light comes from, in uv
    float sun_facing;       // 0..1: how much the light is ahead of the camera
    float pad;
} pc;

float distance_at(vec2 uv) {
    ivec2 p = clamp(ivec2(uv * pc.size), ivec2(0), ivec2(pc.size) - 1);
    return texelFetch(u_distance, p, 0).r;
}

vec3 position_at(vec2 uv, float dist) {
    vec2 ndc = vec2(uv.x * 2.0 - 1.0, 1.0 - uv.y * 2.0);
    return vec3(ndc * dist / pc.focal, -dist);
}

float hash(vec2 p) { return fract(sin(dot(p, vec2(12.9898, 78.233))) * 43758.5453); }

void main() {
    float dist = distance_at(v_uv);
    float ao = 1.0;
    if (pc.occlusion > 0.0 && dist < pc.sky) {
        vec3 p = position_at(v_uv, dist);
        vec2 px = 1.5 / pc.size;
        vec2 ux = vec2(px.x, 0.0), uy = vec2(0.0, px.y);
        float dr = distance_at(v_uv + ux), dl = distance_at(v_uv - ux);
        float dd = distance_at(v_uv + uy), du = distance_at(v_uv - uy);
        vec3 dx = abs(dr - dist) < abs(dl - dist) ? position_at(v_uv + ux, dr) - p : p - position_at(v_uv - ux, dl);
        vec3 dy = abs(dd - dist) < abs(du - dist) ? position_at(v_uv + uy, dd) - p : p - position_at(v_uv - uy, du);
        vec3 n = normalize(cross(dx, dy));
        if (dot(n, p) > 0.0) n = -n;  // toward the camera
        vec2 r = pc.radius * pc.focal / dist * 0.5;
        r = min(r, vec2(0.12));  // close up, keep the samples near
        float spin = hash(gl_FragCoord.xy) * 6.2831853;
        float sum = 0.0;
        const int N = 12;
        for (int i = 0; i < N; ++i) {
            float t = (float(i) + 0.5) / float(N);
            float a = spin + float(i) * 2.3999632;
            vec2 uv = v_uv + vec2(cos(a), sin(a)) * r * sqrt(t);
            float sd = distance_at(uv);
            if (sd >= pc.sky) continue;
            vec3 v = position_at(uv, sd) - p;
            float vv = dot(v, v);
            float range = 1.0 - smoothstep(pc.radius * pc.radius, 4.0 * pc.radius * pc.radius, vv);
            sum += max(dot(v, n) - 0.002 * dist, 0.0) / (vv + 0.0005 * pc.radius) * range;
        }
        float shade = sum * pc.radius * 2.0 / float(N);
        ao = clamp(1.0 - pc.occlusion * 1.4 * shade, 0.15, 1.0);
        ao = mix(ao, 1.0, smoothstep(30.0, 70.0, dist));  // the fog hides it anyway
    }
    float rays = 0.0;
    if (pc.rays > 0.0 && pc.sun_facing > 0.0) {
        const int M = 32;
        vec2 delta = (pc.sun - v_uv) / float(M) * 0.8;
        vec2 uv = v_uv + delta * hash(gl_FragCoord.yx);
        float decay = 1.0, sum = 0.0, weight = 0.0;
        for (int i = 0; i < M; ++i) {
            uv += delta;
            float open = distance_at(uv) >= pc.sky ? 1.0 : 0.0;
            sum += open * decay;
            weight += decay;
            decay *= 0.95;
        }
        vec2 to_sun = (v_uv - pc.sun) * vec2(pc.size.x / pc.size.y, 1.0);
        float shaft = sum / weight;
        rays = shaft * shaft * pc.rays * pc.sun_facing * (1.0 - smoothstep(0.3, 1.5, length(to_sun)));
    }
    o_color = vec4(ao, rays, 0.0, 1.0);
}
)";

constexpr const char *kApplyEffectsShader = R"(#version 450
layout(set = 0, binding = 0) uniform sampler2D u_effects;
layout(location = 0) in vec2 v_uv;
layout(location = 0) out vec4 o_color;
layout(push_constant) uniform Apply {
    vec2 texel;
    vec2 pad;
    vec4 light;
} pc;

void main() {
    // A small blur: the effects were worked out at half size, with noise.
    vec2 t = pc.texel;
    vec2 e = texture(u_effects, v_uv).rg * 0.36 +
             (texture(u_effects, v_uv + vec2(t.x, t.y)).rg + texture(u_effects, v_uv + vec2(-t.x, t.y)).rg +
              texture(u_effects, v_uv + vec2(t.x, -t.y)).rg + texture(u_effects, v_uv + vec2(-t.x, -t.y)).rg) * 0.16;
    o_color = vec4(pc.light.rgb * e.g, e.r);  // blended as src + dst * src.alpha
}
)";

void destroy_depth_effects_image(VulkanState &s) noexcept {
    DepthEffects &fx = s.depth_fx;
    if (fx.framebuffer) vkDestroyFramebuffer(s.device, fx.framebuffer, nullptr);
    if (fx.distance_framebuffer) vkDestroyFramebuffer(s.device, fx.distance_framebuffer, nullptr);
    destroy_image(s, fx.image);
    destroy_image(s, fx.distance);
    fx.framebuffer = fx.distance_framebuffer = VK_NULL_HANDLE;
    fx.image = fx.distance = GpuImage{};
    fx.width = fx.height = 0u;
}

void destroy_depth_effects(VulkanState &s) noexcept {
    DepthEffects &fx = s.depth_fx;
    destroy_depth_effects_image(s);
    for (VkPipeline pipeline : {fx.distance_pipeline, fx.depth_pipeline, fx.apply_pipeline})
        if (pipeline) vkDestroyPipeline(s.device, pipeline, nullptr);
    for (VkPipelineLayout layout : {fx.depth_layout, fx.apply_layout})
        if (layout) vkDestroyPipelineLayout(s.device, layout, nullptr);
    for (VkShaderModule module : {fx.vertex, fx.distance_fragment, fx.depth_fragment, fx.apply_fragment})
        if (module) vkDestroyShaderModule(s.device, module, nullptr);
    for (VkSampler sampler : {fx.nearest, fx.linear})
        if (sampler) vkDestroySampler(s.device, sampler, nullptr);
    if (fx.pool) vkDestroyDescriptorPool(s.device, fx.pool, nullptr);
    if (fx.set_layout) vkDestroyDescriptorSetLayout(s.device, fx.set_layout, nullptr);
    for (VkRenderPass pass : {fx.render_pass, fx.distance_pass})
        if (pass) vkDestroyRenderPass(s.device, pass, nullptr);
    fx = DepthEffects{};
}

bool create_effects_pass(VulkanState &s, VkFormat format, VkRenderPass &out) {
    VkAttachmentDescription color{};
    color.format = format;
    color.samples = VK_SAMPLE_COUNT_1_BIT;
    color.loadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
    color.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
    color.stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
    color.stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
    color.initialLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
    color.finalLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
    VkAttachmentReference reference{0u, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL};
    VkSubpassDescription subpass{};
    subpass.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS;
    subpass.colorAttachmentCount = 1u;
    subpass.pColorAttachments = &reference;
    VkRenderPassCreateInfo pass_info{};
    pass_info.sType = VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO;
    pass_info.attachmentCount = 1u;
    pass_info.pAttachments = &color;
    pass_info.subpassCount = 1u;
    pass_info.pSubpasses = &subpass;
    return vkCreateRenderPass(s.device, &pass_info, nullptr, &out) == VK_SUCCESS;
}

bool create_depth_effects(VulkanState &s) {
    DepthEffects &fx = s.depth_fx;
    if (!create_effects_pass(s, VK_FORMAT_R8G8B8A8_UNORM, fx.render_pass) ||
        !create_effects_pass(s, VK_FORMAT_R32_SFLOAT, fx.distance_pass))
        return false;

    VkDescriptorSetLayoutBinding binding{};
    binding.binding = 0u;
    binding.descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
    binding.descriptorCount = 1u;
    binding.stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT;
    VkDescriptorSetLayoutCreateInfo set_info{};
    set_info.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO;
    set_info.bindingCount = 1u;
    set_info.pBindings = &binding;
    if (vkCreateDescriptorSetLayout(s.device, &set_info, nullptr, &fx.set_layout) != VK_SUCCESS) return false;
    VkDescriptorPoolSize pool_size{VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, static_cast<std::uint32_t>(fx.sets.size())};
    VkDescriptorPoolCreateInfo pool_info{};
    pool_info.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO;
    pool_info.maxSets = static_cast<std::uint32_t>(fx.sets.size());
    pool_info.poolSizeCount = 1u;
    pool_info.pPoolSizes = &pool_size;
    if (vkCreateDescriptorPool(s.device, &pool_info, nullptr, &fx.pool) != VK_SUCCESS) return false;
    std::array<VkDescriptorSetLayout, std::tuple_size_v<decltype(fx.sets)>> layouts{};
    layouts.fill(fx.set_layout);
    VkDescriptorSetAllocateInfo alloc{};
    alloc.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO;
    alloc.descriptorPool = fx.pool;
    alloc.descriptorSetCount = static_cast<std::uint32_t>(layouts.size());
    alloc.pSetLayouts = layouts.data();
    if (vkAllocateDescriptorSets(s.device, &alloc, fx.sets.data()) != VK_SUCCESS) return false;

    const auto make_layout = [&](std::uint32_t bytes, VkPipelineLayout &out) {
        VkPushConstantRange range{VK_SHADER_STAGE_FRAGMENT_BIT, 0u, bytes};
        VkPipelineLayoutCreateInfo info{};
        info.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO;
        info.setLayoutCount = 1u;
        info.pSetLayouts = &fx.set_layout;
        info.pushConstantRangeCount = 1u;
        info.pPushConstantRanges = &range;
        return vkCreatePipelineLayout(s.device, &info, nullptr, &out) == VK_SUCCESS;
    };
    if (!make_layout(sizeof(DepthConstants), fx.depth_layout) || !make_layout(sizeof(ApplyConstants), fx.apply_layout))
        return false;

    for (const bool linear : {false, true}) {
        VkSamplerCreateInfo sampler{};
        sampler.sType = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO;
        sampler.magFilter = sampler.minFilter = linear ? VK_FILTER_LINEAR : VK_FILTER_NEAREST;
        sampler.mipmapMode = VK_SAMPLER_MIPMAP_MODE_NEAREST;
        sampler.addressModeU = sampler.addressModeV = sampler.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
        if (vkCreateSampler(s.device, &sampler, nullptr, linear ? &fx.linear : &fx.nearest) != VK_SUCCESS) return false;
    }

    const auto module = [&](const std::uint32_t *code, std::size_t words, VkShaderModule &out) {
        VkShaderModuleCreateInfo info{};
        info.sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO;
        info.codeSize = words * sizeof(std::uint32_t);
        info.pCode = code;
        return vkCreateShaderModule(s.device, &info, nullptr, &out) == VK_SUCCESS;
    };
    const auto compile = [&](std::string source, VkShaderModule &out) {
        std::vector<std::uint32_t> spirv;
        std::string log;
        if (!compile_glsl_fragment(source, spirv, log)) {
            std::cerr << "[vulkan] depth effects shader: " << log << "\n";
            return false;
        }
        return module(spirv.data(), spirv.size(), out);
    };
    const bool msaa = s.samples != VK_SAMPLE_COUNT_1_BIT;
    std::string distance_source = kDistanceShader;
    for (const auto &[token, value] : {std::pair<std::string, std::string>{"DEPTH_SAMPLER", msaa ? "sampler2DMS" : "sampler2D"},
                                       std::pair<std::string, std::string>{"DEPTH_LOD", msaa ? "" : ", 0"}})
        distance_source.replace(distance_source.find(token), token.size(), value);
    if (!module(kVulkanPostVertexSpirv, std::size(kVulkanPostVertexSpirv), fx.vertex) ||
        !compile(distance_source, fx.distance_fragment) || !compile(kDepthEffectsShader, fx.depth_fragment) ||
        !compile(kApplyEffectsShader, fx.apply_fragment))
        return false;

    FullscreenOptions distance_options{};
    distance_options.vertex = fx.vertex;
    distance_options.render_pass = fx.distance_pass;
    if (!create_fullscreen_pipeline(s, fx.distance_fragment, fx.depth_layout, fx.distance_pipeline, distance_options))
        return false;
    FullscreenOptions depth_options{};
    depth_options.vertex = fx.vertex;
    depth_options.render_pass = fx.render_pass;
    FullscreenOptions apply_options{};
    apply_options.vertex = fx.vertex;
    apply_options.render_pass = s.render_pass;
    apply_options.samples = s.samples;
    apply_options.depth_attachment = true;
    apply_options.blend_over = true;
    return create_fullscreen_pipeline(s, fx.depth_fragment, fx.depth_layout, fx.depth_pipeline, depth_options) &&
           create_fullscreen_pipeline(s, fx.apply_fragment, fx.apply_layout, fx.apply_pipeline, apply_options);
}

bool ensure_depth_effects(VulkanState &s) {
    DepthEffects &fx = s.depth_fx;
    if (fx.failed || !s.depth_sampleable) return false;
    if (fx.depth_pipeline == VK_NULL_HANDLE && !create_depth_effects(s)) {
        std::cerr << "[vulkan] ambient occlusion and light rays could not be set up\n";
        destroy_depth_effects(s);
        s.depth_fx.failed = true;
        return false;
    }
    const std::uint32_t width = std::max(1u, s.target_width / 2u), height = std::max(1u, s.target_height / 2u);
    if (fx.width == width && fx.height == height) return true;
    destroy_depth_effects_image(s);
    std::string error;
    const auto make = [&](GpuImage &image, VkFormat format, VkRenderPass pass, VkFramebuffer &out) {
        if (!create_image(s, image, width, height, 1u, format,
                          VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT, VK_IMAGE_ASPECT_COLOR_BIT,
                          error)) {
            std::cerr << "[vulkan] depth effects: " << error << "\n";
            return false;
        }
        VkFramebufferCreateInfo framebuffer{};
        framebuffer.sType = VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO;
        framebuffer.renderPass = pass;
        framebuffer.attachmentCount = 1u;
        framebuffer.pAttachments = &image.view;
        framebuffer.width = width;
        framebuffer.height = height;
        framebuffer.layers = 1u;
        return vkCreateFramebuffer(s.device, &framebuffer, nullptr, &out) == VK_SUCCESS;
    };
    if (!make(fx.image, VK_FORMAT_R8G8B8A8_UNORM, fx.render_pass, fx.framebuffer) ||
        !make(fx.distance, VK_FORMAT_R32_SFLOAT, fx.distance_pass, fx.distance_framebuffer)) {
        destroy_depth_effects_image(s);
        return false;
    }
    fx.width = width;
    fx.height = height;
    return true;
}

// What the depth pass needs from the last 3D draw: its projection's z terms
// (taken from the draw's own matrices, so a longer draw distance or photo
// mode's camera are followed) and the GE viewport's depth mapping.
struct DepthCamera {
    bool valid{};
    float p10{}, p14{}, zscale{}, zcenter{};
};

bool perspective_draw(const Batch &batch) {
    if (!batch.hardware_transform) return false;
    const auto &m = batch.transform.model_to_clip;
    return std::abs(m[3]) + std::abs(m[7]) + std::abs(m[11]) > 1.0e-6f;
}

DepthCamera depth_camera_of(const Batch &batch) {
    DepthCamera camera{};
    const auto &m = batch.transform.model_to_clip;
    const auto &z = batch.transform.model_to_view_z;
    std::size_t k = 0u;
    for (std::size_t i = 1u; i < 3u; ++i)
        if (std::abs(z[i]) > std::abs(z[k])) k = i;
    if (std::abs(z[k]) < 1.0e-6f || batch.transform.viewport_scale_z == 0.0f) return camera;
    const float row2[4] = {m[2], m[6], m[10], m[14]};
    camera.p10 = row2[k] / z[k];
    camera.p14 = row2[3] - camera.p10 * z[3];
    camera.zscale = batch.transform.viewport_scale_z / 65535.0f;
    camera.zcenter = batch.transform.viewport_center_z / 65535.0f;
    camera.valid = std::isfinite(camera.p10) && std::isfinite(camera.p14) && camera.p14 != 0.0f;
    return camera;
}

// Between the 3D world and the HUD: work the effects out from the target's
// depth and blend them over its color. The target's pass is open on entry and
// again on return.
void apply_depth_effects(VulkanState &s, Target &target, std::uint32_t slot, const DepthCamera &camera,
                         const PostProcessConfiguration &settings) {
    if (!camera.valid || s.camera_projection[11] == 0.0f || !ensure_depth_effects(s)) return;
    DepthEffects &fx = s.depth_fx;
    const auto &P = s.camera_projection;
    const auto &V = s.camera_view;

    DepthConstants depth{};
    depth.size[0] = static_cast<float>(fx.width);
    depth.size[1] = static_cast<float>(fx.height);
    depth.focal[0] = P[0];
    depth.focal[1] = P[5];
    depth.p10 = camera.p10;
    depth.p14 = camera.p14;
    depth.zscale = camera.zscale;
    depth.zcenter = camera.zcenter;
    depth.radius = 0.9f;
    depth.occlusion = static_cast<float>(settings.ambient_occlusion) / 100.0f;
    depth.rays = static_cast<float>(settings.light_rays) / 100.0f;
    // Open water: beyond the PSP's own fog (full at ~72), whatever the draw distance.
    const float far_plane = camera.p14 / (1.0f + camera.p10);
    depth.sky = std::isfinite(far_plane) && far_plane > 0.0f ? std::min(far_plane * 0.97f, 160.0f) : 160.0f;
    // The light comes from above (the surface), a little to one side.
    const float light[3] = {0.25f, 1.0f, 0.15f};
    float v[3];
    for (int r = 0; r < 3; ++r) v[r] = V[static_cast<std::size_t>(r)] * light[0] + V[3u + r] * light[1] + V[6u + r] * light[2];
    const float length = std::sqrt(v[0] * v[0] + v[1] * v[1] + v[2] * v[2]);
    if (length > 0.0f)
        for (float &c : v) c /= length;
    const float forward = -v[2];  // toward where the camera looks
    const float sx = P[0] * v[0] + P[4] * v[1] + P[8] * v[2];
    const float sy = P[1] * v[0] + P[5] * v[1] + P[9] * v[2];
    const float sw = P[3] * v[0] + P[7] * v[1] + P[11] * v[2];
    float ndc_x, ndc_y;
    if (sw > 0.2f) {
        ndc_x = sx / sw;
        ndc_y = sy / sw;
    } else {  // to the side or behind: far off screen, in its direction
        const float d = std::max(1.0e-4f, std::sqrt(sx * sx + sy * sy));
        ndc_x = sx / d * 4.0f;
        ndc_y = sy / d * 4.0f;
    }
    // The surface is overhead and the game's camera looks down at the player,
    // so the light's own point is usually far above the picture: bring it in
    // (along its direction from the middle) to just past the edge, and let the
    // shafts come down from there.
    float ux = ndc_x * 0.5f, uy = -ndc_y * 0.5f;  // from the middle, in uv
    const float reach = std::max(std::abs(ux) / 0.75f, std::abs(uy) / 0.85f);
    if (reach > 1.0f) {
        ux /= reach;
        uy /= reach;
    }
    depth.sun[0] = 0.5f + ux;
    depth.sun[1] = 0.5f + uy;
    // Looking straight down there is nothing to see the light against.
    depth.sun_facing = std::clamp((forward + 0.95f) / 0.5f, 0.0f, 1.0f);
    static const bool log = std::getenv("PSPRECOMP_DEPTH_FX_LOG") != nullptr;
    static std::uint32_t logged = 0u;
    if (log && (logged++ % 120u) == 0u)
        std::cerr << "[depth fx] sun uv " << depth.sun[0] << "," << depth.sun[1] << " facing " << depth.sun_facing
                  << " forward " << forward << " sky " << depth.sky << " far " << far_plane << " p10 " << camera.p10
                  << " p14 " << camera.p14 << " zscale " << camera.zscale << " zcenter " << camera.zcenter << "\n";

    end_pass(s);
    transition_image(s.command, target.depth, target.depth_layout, VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL,
                     VK_IMAGE_ASPECT_DEPTH_BIT, 1u);
    const VkDescriptorSet distance_set = fx.sets[slot * 3u];
    const VkDescriptorSet depth_set = fx.sets[slot * 3u + 1u];
    const VkDescriptorSet apply_set = fx.sets[slot * 3u + 2u];
    const VkDescriptorImageInfo images[3] = {
        {fx.nearest, target.depth_view, VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL},
        {fx.nearest, fx.distance.view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL},
        {fx.linear, fx.image.view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL}};
    const VkDescriptorSet sets[3] = {distance_set, depth_set, apply_set};
    VkWriteDescriptorSet writes[3]{};
    for (int i = 0; i < 3; ++i) {
        writes[i].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
        writes[i].dstSet = sets[i];
        writes[i].dstBinding = 0u;
        writes[i].descriptorCount = 1u;
        writes[i].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
        writes[i].pImageInfo = &images[i];
    }
    vkUpdateDescriptorSets(s.device, 3u, writes, 0u, nullptr);

    const VkViewport half{0.0f, 0.0f, static_cast<float>(fx.width), static_cast<float>(fx.height), 0.0f, 1.0f};
    const VkRect2D half_scissor{{0, 0}, {fx.width, fx.height}};
    const auto half_pass = [&](GpuImage &image, VkRenderPass render_pass, VkFramebuffer framebuffer,
                               VkPipeline pipeline, VkDescriptorSet set) {
        transition_image(s.command, image.image, image.layout, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
                         VK_IMAGE_ASPECT_COLOR_BIT, 1u);
        VkRenderPassBeginInfo pass{};
        pass.sType = VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO;
        pass.renderPass = render_pass;
        pass.framebuffer = framebuffer;
        pass.renderArea.extent = {fx.width, fx.height};
        vkCmdBeginRenderPass(s.command, &pass, VK_SUBPASS_CONTENTS_INLINE);
        vkCmdBindPipeline(s.command, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline);
        vkCmdSetViewport(s.command, 0u, 1u, &half);
        vkCmdSetScissor(s.command, 0u, 1u, &half_scissor);
        vkCmdBindDescriptorSets(s.command, VK_PIPELINE_BIND_POINT_GRAPHICS, fx.depth_layout, 0u, 1u, &set, 0u, nullptr);
        vkCmdPushConstants(s.command, fx.depth_layout, VK_SHADER_STAGE_FRAGMENT_BIT, 0u, sizeof depth, &depth);
        vkCmdDraw(s.command, 3u, 1u, 0u, 0u);
        vkCmdEndRenderPass(s.command);
        transition_image(s.command, image.image, image.layout, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
                         VK_IMAGE_ASPECT_COLOR_BIT, 1u);
    };
    half_pass(fx.distance, fx.distance_pass, fx.distance_framebuffer, fx.distance_pipeline, distance_set);
    half_pass(fx.image, fx.render_pass, fx.framebuffer, fx.depth_pipeline, depth_set);

    if (!begin_target(s, target)) return;
    ApplyConstants apply{};
    apply.texel[0] = 1.0f / static_cast<float>(fx.width);
    apply.texel[1] = 1.0f / static_cast<float>(fx.height);
    apply.light[0] = 0.30f;  // pale, a little green: sunlight through sea water
    apply.light[1] = 0.34f;
    apply.light[2] = 0.27f;
    vkCmdBindPipeline(s.command, VK_PIPELINE_BIND_POINT_GRAPHICS, fx.apply_pipeline);
    const VkRect2D full{{0, 0}, {s.target_width, s.target_height}};
    vkCmdSetScissor(s.command, 0u, 1u, &full);
    vkCmdBindDescriptorSets(s.command, VK_PIPELINE_BIND_POINT_GRAPHICS, fx.apply_layout, 0u, 1u, &apply_set, 0u, nullptr);
    vkCmdPushConstants(s.command, fx.apply_layout, VK_SHADER_STAGE_FRAGMENT_BIT, 0u, sizeof apply, &apply);
    vkCmdDraw(s.command, 3u, 1u, 0u, 0u);
}

void save_window_shot(const Presenter &p, const void *pixels, const char *path) {
    const bool bgra = p.format == VK_FORMAT_B8G8R8A8_UNORM || p.format == VK_FORMAT_B8G8R8A8_SRGB;
    if (const std::string_view name = path; name.size() > 4u && name.substr(name.size() - 4u) == ".png") {
        if (write_png(path, static_cast<const std::uint8_t *>(pixels), p.extent.width, p.extent.height,
                      p.extent.width * 4u, bgra))
            std::cerr << "[window] photo -> " << path << "\n";
        return;
    }
    const std::uint32_t format = p.format == VK_FORMAT_B8G8R8A8_UNORM || p.format == VK_FORMAT_B8G8R8A8_SRGB
                                     ? SDL_PIXELFORMAT_ARGB8888 : SDL_PIXELFORMAT_ABGR8888;
    SDL_Surface *surface = SDL_CreateRGBSurfaceWithFormatFrom(
        const_cast<void *>(pixels), static_cast<int>(p.extent.width), static_cast<int>(p.extent.height), 32,
        static_cast<int>(p.extent.width * 4u), format);
    if (surface == nullptr) return;
    SDL_SaveBMP(surface, path);
    SDL_FreeSurface(surface);
    std::cerr << "[window] shot -> " << path << "\n";
}

// The MSAA sample count for the settings ([Rendering] MSAA), as far as the GPU
// supports it, and whether the depth images can then be read by shaders.
void choose_samples(VulkanState &s) {
    VkPhysicalDeviceProperties device_properties{};
    vkGetPhysicalDeviceProperties(s.physical, &device_properties);
    const VkSampleCountFlags supported = device_properties.limits.framebufferColorSampleCounts &
                                         device_properties.limits.framebufferDepthSampleCounts;
    const std::uint32_t requested = spongebob_render_configuration().rendering.msaa;
    s.samples = VK_SAMPLE_COUNT_1_BIT;
    for (std::uint32_t count = 16u; count > 1u; count >>= 1u)
        if (count <= requested && (supported & count) != 0u) {
            s.samples = static_cast<VkSampleCountFlagBits>(count);
            break;
        }
    if (requested > 1u)
        std::cerr << "[vulkan] MSAA " << static_cast<std::uint32_t>(s.samples) << "x (asked for " << requested
                  << "x)\n";
    VkFormatProperties depth_format{};
    vkGetPhysicalDeviceFormatProperties(s.physical, VK_FORMAT_D32_SFLOAT, &depth_format);
    s.depth_sampleable = (device_properties.limits.sampledImageDepthSampleCounts & s.samples) != 0u &&
                         (depth_format.optimalTilingFeatures & VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT) != 0u;
}

// The render pass every game draw uses (its MSAA comes from s.samples).
bool create_target_pass(VulkanState &s, std::string &error) {
    // With MSAA, attachments 0 and 1 are multisampled and 2 is the
    // single-sample color they resolve to (written whole at the end of each pass).
    const bool msaa = s.samples != VK_SAMPLE_COUNT_1_BIT;
    VkAttachmentDescription attachments[3]{};
    attachments[0].format = VK_FORMAT_R8G8B8A8_UNORM;
    attachments[0].samples = s.samples;
    attachments[0].loadOp = VK_ATTACHMENT_LOAD_OP_LOAD;
    attachments[0].storeOp = VK_ATTACHMENT_STORE_OP_STORE;
    attachments[0].stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
    attachments[0].stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
    attachments[0].initialLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
    attachments[0].finalLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
    attachments[1].format = VK_FORMAT_D32_SFLOAT;
    attachments[1].samples = s.samples;
    attachments[1].loadOp = VK_ATTACHMENT_LOAD_OP_LOAD;
    attachments[1].storeOp = VK_ATTACHMENT_STORE_OP_STORE;
    attachments[1].stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
    attachments[1].stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
    attachments[1].initialLayout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;
    attachments[1].finalLayout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;
    attachments[2].format = VK_FORMAT_R8G8B8A8_UNORM;
    attachments[2].samples = VK_SAMPLE_COUNT_1_BIT;
    attachments[2].loadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
    attachments[2].storeOp = VK_ATTACHMENT_STORE_OP_STORE;
    attachments[2].stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
    attachments[2].stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
    attachments[2].initialLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
    attachments[2].finalLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
    VkAttachmentReference color_ref{0u, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL};
    VkAttachmentReference depth_ref{1u, VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL};
    VkAttachmentReference resolve_ref{2u, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL};
    VkSubpassDescription subpass{};
    subpass.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS;
    subpass.colorAttachmentCount = 1u;
    subpass.pColorAttachments = &color_ref;
    subpass.pDepthStencilAttachment = &depth_ref;
    if (msaa) subpass.pResolveAttachments = &resolve_ref;
    VkSubpassDependency dependency{};
    dependency.srcSubpass = VK_SUBPASS_EXTERNAL;
    dependency.dstSubpass = 0u;
    dependency.srcStageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT |
                              VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT;
    dependency.dstStageMask = dependency.srcStageMask;
    dependency.dstAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT | VK_ACCESS_COLOR_ATTACHMENT_READ_BIT |
                               VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT |
                               VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_READ_BIT;
    VkRenderPassCreateInfo pass_info{};
    pass_info.sType = VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO;
    pass_info.attachmentCount = msaa ? 3u : 2u;
    pass_info.pAttachments = attachments;
    pass_info.subpassCount = 1u;
    pass_info.pSubpasses = &subpass;
    pass_info.dependencyCount = 1u;
    pass_info.pDependencies = &dependency;
    if (vkCreateRenderPass(s.device, &pass_info, nullptr, &s.render_pass) != VK_SUCCESS) {
        error = "vkCreateRenderPass failed";
        return false;
    }
    return true;
}

bool create_backend(VulkanState &s, std::string &error) {
    const InternalResolutionDimensions dims = resolve_internal_resolution(spongebob_render_configuration());
    s.target_width = std::max<std::uint32_t>(1u, dims.width);
    s.target_height = std::max<std::uint32_t>(1u, dims.height);
    VkApplicationInfo application{};
    application.sType = VK_STRUCTURE_TYPE_APPLICATION_INFO;
    application.pApplicationName = "SpongebobNative";
    application.apiVersion = VK_API_VERSION_1_0;
    VkInstanceCreateInfo instance_info{};
    instance_info.sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO;
    instance_info.pApplicationInfo = &application;
    const char *validation = std::getenv("SPONGEBOB_VULKAN_VALIDATION");
    const bool enable_validation = validation != nullptr && *validation != '\0' && *validation != '0';
    const char *layer = "VK_LAYER_KHRONOS_validation";
    const char *debug_extension = VK_EXT_DEBUG_UTILS_EXTENSION_NAME;
    VkDebugUtilsMessengerCreateInfoEXT messenger_info{};
    messenger_info.sType = VK_STRUCTURE_TYPE_DEBUG_UTILS_MESSENGER_CREATE_INFO_EXT;
    messenger_info.messageSeverity = VK_DEBUG_UTILS_MESSAGE_SEVERITY_WARNING_BIT_EXT |
                                     VK_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT;
    messenger_info.messageType = VK_DEBUG_UTILS_MESSAGE_TYPE_GENERAL_BIT_EXT |
                                 VK_DEBUG_UTILS_MESSAGE_TYPE_VALIDATION_BIT_EXT |
                                 VK_DEBUG_UTILS_MESSAGE_TYPE_PERFORMANCE_BIT_EXT;
    messenger_info.pfnUserCallback = vulkan_validation_message;
    std::vector<const char *> instance_extensions;
    if (enable_validation) {
        instance_info.enabledLayerCount = 1u;
        instance_info.ppEnabledLayerNames = &layer;
        instance_extensions.push_back(debug_extension);
        instance_info.pNext = &messenger_info;
    }
    // A Vulkan window: the surface extensions SDL needs for it.
    bool want_presenter = presenter_wanted();
    if (want_presenter) {
        unsigned int count = 0u;
        if (SDL_Vulkan_GetInstanceExtensions(g_native_window, &count, nullptr) == SDL_TRUE) {
            const std::size_t first = instance_extensions.size();
            instance_extensions.resize(first + count);
            if (SDL_Vulkan_GetInstanceExtensions(g_native_window, &count, instance_extensions.data() + first) != SDL_TRUE)
                instance_extensions.resize(first), want_presenter = false;
        } else {
            want_presenter = false;
        }
    }
    instance_info.enabledExtensionCount = static_cast<std::uint32_t>(instance_extensions.size());
    instance_info.ppEnabledExtensionNames = instance_extensions.data();
    if (vkCreateInstance(&instance_info, nullptr, &s.instance) != VK_SUCCESS) {
        error = "vkCreateInstance failed";
        return false;
    }
    s.report.instance_created = true;
    if (enable_validation) {
        const auto create_messenger = reinterpret_cast<PFN_vkCreateDebugUtilsMessengerEXT>(
            vkGetInstanceProcAddr(s.instance, "vkCreateDebugUtilsMessengerEXT"));
        if (create_messenger == nullptr ||
            create_messenger(s.instance, &messenger_info, nullptr, &s.debug_messenger) != VK_SUCCESS) {
            error = "Vulkan validation messenger failed";
            return false;
        }
        std::cerr << "[vulkan] validation layer enabled\n";
    }
    if (want_presenter && SDL_Vulkan_CreateSurface(g_native_window, s.instance, &s.present.surface) != SDL_TRUE) {
        std::cerr << "[vulkan] no window surface (" << SDL_GetError() << "); presenting through SDL\n";
        s.present.surface = VK_NULL_HANDLE;
    }
    // A queue family that draws and, with a surface, can also present to it.
    const auto pick_family = [&](VkPhysicalDevice device) -> std::uint32_t {
        std::uint32_t count = 0u;
        vkGetPhysicalDeviceQueueFamilyProperties(device, &count, nullptr);
        std::vector<VkQueueFamilyProperties> properties(count);
        vkGetPhysicalDeviceQueueFamilyProperties(device, &count, properties.data());
        std::uint32_t graphics = 0xFFFFFFFFu;
        for (std::uint32_t index = 0u; index < count; ++index) {
            if ((properties[index].queueFlags & VK_QUEUE_GRAPHICS_BIT) == 0u) continue;
            if (graphics == 0xFFFFFFFFu) graphics = index;
            VkBool32 supported = VK_FALSE;
            if (s.present.surface != VK_NULL_HANDLE &&
                vkGetPhysicalDeviceSurfaceSupportKHR(device, index, s.present.surface, &supported) == VK_SUCCESS &&
                supported == VK_TRUE)
                return index | 0x80000000u;  // high bit: presents
        }
        return graphics;
    };
    std::uint32_t device_count = 0u;
    vkEnumeratePhysicalDevices(s.instance, &device_count, nullptr);
    if (device_count == 0u) {
        error = "No Vulkan physical device";
        return false;
    }
    std::vector<VkPhysicalDevice> devices(device_count);
    vkEnumeratePhysicalDevices(s.instance, &device_count, devices.data());
    s.report.physical_device_count = device_count;
    s.physical = devices.front();
    // Prefer a device that can show the window, then a discrete one.
    int best_score = -1;
    for (VkPhysicalDevice candidate : devices) {
        VkPhysicalDeviceProperties properties{};
        vkGetPhysicalDeviceProperties(candidate, &properties);
        const std::uint32_t family = pick_family(candidate);
        if (family == 0xFFFFFFFFu) continue;
        const int score = ((family & 0x80000000u) != 0u ? 2 : 0) +
                          (properties.deviceType == VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU ? 1 : 0);
        if (score > best_score) {
            best_score = score;
            s.physical = candidate;
        }
    }
    {
        VkPhysicalDeviceProperties properties{};
        vkGetPhysicalDeviceProperties(s.physical, &properties);
        g_device_name = properties.deviceName;
        std::cerr << "[vulkan] using GPU: " << g_device_name << " (of " << device_count << ")\n";
    }
    std::uint32_t family_count = 0u;
    vkGetPhysicalDeviceQueueFamilyProperties(s.physical, &family_count, nullptr);
    std::vector<VkQueueFamilyProperties> families(family_count);
    vkGetPhysicalDeviceQueueFamilyProperties(s.physical, &family_count, families.data());
    s.queue_family = pick_family(s.physical);
    bool presents = s.queue_family != 0xFFFFFFFFu && (s.queue_family & 0x80000000u) != 0u;
    if (s.queue_family != 0xFFFFFFFFu) s.queue_family &= 0x7FFFFFFFu;
    if (presents) {  // the device also needs VK_KHR_swapchain
        std::uint32_t count = 0u;
        vkEnumerateDeviceExtensionProperties(s.physical, nullptr, &count, nullptr);
        std::vector<VkExtensionProperties> extensions(count);
        vkEnumerateDeviceExtensionProperties(s.physical, nullptr, &count, extensions.data());
        presents = std::any_of(extensions.begin(), extensions.end(), [](const VkExtensionProperties &e) {
            return std::strcmp(e.extensionName, VK_KHR_SWAPCHAIN_EXTENSION_NAME) == 0;
        });
    }
    if (!presents && s.present.surface != VK_NULL_HANDLE) {
        std::cerr << "[vulkan] this GPU cannot present to the window; presenting through SDL\n";
        vkDestroySurfaceKHR(s.instance, s.present.surface, nullptr);
        s.present.surface = VK_NULL_HANDLE;
    }
    if (s.queue_family == 0xFFFFFFFFu) {
        error = "No Vulkan graphics queue";
        return false;
    }
    s.report.graphics_queue_family = s.queue_family;
    VkPhysicalDeviceProperties device_properties{};
    vkGetPhysicalDeviceProperties(s.physical, &device_properties);
    s.uniform_align = std::max<std::uint32_t>(
        kUniformAlign, static_cast<std::uint32_t>(device_properties.limits.minUniformBufferOffsetAlignment));
    const float priority = 1.0f;
    VkDeviceQueueCreateInfo queue_info{};
    queue_info.sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO;
    queue_info.queueFamilyIndex = s.queue_family;
    queue_info.queueCount = 1u;
    queue_info.pQueuePriorities = &priority;
    VkPhysicalDeviceFeatures available_features{};
    vkGetPhysicalDeviceFeatures(s.physical, &available_features);
    VkPhysicalDeviceFeatures enabled_features{};
    if (available_features.samplerAnisotropy) {
        enabled_features.samplerAnisotropy = VK_TRUE;
        s.sampler_anisotropy = true;
        s.max_sampler_anisotropy = std::max(1.0f, device_properties.limits.maxSamplerAnisotropy);
    }
    choose_samples(s);
    VkDeviceCreateInfo device_info{};
    device_info.sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO;
    device_info.queueCreateInfoCount = 1u;
    device_info.pQueueCreateInfos = &queue_info;
    device_info.pEnabledFeatures = &enabled_features;
    const char *swapchain_extension = VK_KHR_SWAPCHAIN_EXTENSION_NAME;
    if (s.present.surface != VK_NULL_HANDLE) {
        device_info.enabledExtensionCount = 1u;
        device_info.ppEnabledExtensionNames = &swapchain_extension;
    }
    if (vkCreateDevice(s.physical, &device_info, nullptr, &s.device) != VK_SUCCESS) {
        error = "vkCreateDevice failed";
        return false;
    }
    vkGetDeviceQueue(s.device, s.queue_family, 0u, &s.queue);
    s.report.device_created = true;
    if (families[s.queue_family].timestampValidBits != 0u && device_properties.limits.timestampPeriod > 0.0f) {
        VkQueryPoolCreateInfo query_info{};
        query_info.sType = VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO;
        query_info.queryType = VK_QUERY_TYPE_TIMESTAMP;
        query_info.queryCount = 2u * VulkanState::kFrameSlots;
        if (vkCreateQueryPool(s.device, &query_info, nullptr, &s.timestamps) == VK_SUCCESS)
            s.timestamp_ns = device_properties.limits.timestampPeriod;
    }
    VkCommandPoolCreateInfo pool_info{};
    pool_info.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO;
    pool_info.queueFamilyIndex = s.queue_family;
    pool_info.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
    if (vkCreateCommandPool(s.device, &pool_info, nullptr, &s.pool) != VK_SUCCESS) {
        error = "vkCreateCommandPool failed";
        return false;
    }
    VkCommandBufferAllocateInfo command_info{};
    command_info.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
    command_info.commandPool = s.pool;
    command_info.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
    command_info.commandBufferCount = VulkanState::kFrameSlots;
    if (vkAllocateCommandBuffers(s.device, &command_info, s.commands.data()) != VK_SUCCESS) {
        error = "vkAllocateCommandBuffers failed";
        return false;
    }
    s.command = s.commands[0];
    for (VkFence &fence : s.fences) {
        VkFenceCreateInfo fence_info{};
        fence_info.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO;
        if (vkCreateFence(s.device, &fence_info, nullptr, &fence) != VK_SUCCESS) {
            error = "vkCreateFence failed";
            return false;
        }
    }
    s.report.command_pool_created = true;

    if (!create_target_pass(s, error)) return false;
    s.report.render_pass_created = true;

    VkDescriptorSetLayoutBinding bindings[2]{};
    bindings[0].binding = 0u;
    bindings[0].descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC;
    bindings[0].descriptorCount = 1u;
    bindings[0].stageFlags = VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT;
    bindings[1].binding = 1u;
    bindings[1].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
    bindings[1].descriptorCount = 1u;
    bindings[1].stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT;
    VkDescriptorSetLayoutCreateInfo set_info{};
    set_info.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO;
    set_info.bindingCount = 2u;
    set_info.pBindings = bindings;
    if (vkCreateDescriptorSetLayout(s.device, &set_info, nullptr, &s.set_layout) != VK_SUCCESS) {
        error = "vkCreateDescriptorSetLayout failed";
        return false;
    }
    s.report.texture_descriptor_layout_created = true;
    VkPipelineLayoutCreateInfo layout_info{};
    layout_info.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO;
    layout_info.setLayoutCount = 1u;
    layout_info.pSetLayouts = &s.set_layout;
    if (vkCreatePipelineLayout(s.device, &layout_info, nullptr, &s.pipeline_layout) != VK_SUCCESS) {
        error = "vkCreatePipelineLayout failed";
        return false;
    }
    VkDescriptorPoolSize pool_sizes[2]{};
    pool_sizes[0] = {VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC, kMaxDescriptorSets};
    pool_sizes[1] = {VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, kMaxDescriptorSets};
    VkDescriptorPoolCreateInfo descriptor_pool_info{};
    descriptor_pool_info.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO;
    descriptor_pool_info.flags = VK_DESCRIPTOR_POOL_CREATE_FREE_DESCRIPTOR_SET_BIT;
    descriptor_pool_info.maxSets = kMaxDescriptorSets;
    descriptor_pool_info.poolSizeCount = 2u;
    descriptor_pool_info.pPoolSizes = pool_sizes;
    if (vkCreateDescriptorPool(s.device, &descriptor_pool_info, nullptr, &s.descriptor_pool) != VK_SUCCESS) {
        error = "vkCreateDescriptorPool failed";
        return false;
    }
    s.report.texture_descriptor_pool_created = true;

    auto shader_module = [&](const std::uint32_t *code, std::size_t words, VkShaderModule &module) {
        VkShaderModuleCreateInfo shader{};
        shader.sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO;
        shader.codeSize = words * sizeof(std::uint32_t);
        shader.pCode = code;
        return vkCreateShaderModule(s.device, &shader, nullptr, &module) == VK_SUCCESS;
    };
    if (!shader_module(kVulkanGeVertexSpirv, std::size(kVulkanGeVertexSpirv), s.vertex_shader) ||
        !shader_module(kVulkanGeFragmentSpirv, std::size(kVulkanGeFragmentSpirv), s.fragment_shader)) {
        error = "vkCreateShaderModule failed";
        return false;
    }
    s.report.shader_modules_created = true;
    s.report.textured_shader_modules_created = true;

    const VkDeviceSize geometry_size = kGeometryUploadCapacity;
    const VkDeviceSize uniform_size = static_cast<VkDeviceSize>(kMaxDraws) * s.uniform_align;
    const VkDeviceSize readback_size = static_cast<VkDeviceSize>(s.target_width) * s.target_height * 4u;
    const VkMemoryPropertyFlags host = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
    s.geometry_slot_bytes = geometry_size;
    s.uniform_slot_bytes = uniform_size;
    s.readback_slot_bytes = readback_size;
    if (!create_buffer(s, geometry_size * VulkanState::kFrameSlots,
                       VK_BUFFER_USAGE_VERTEX_BUFFER_BIT | VK_BUFFER_USAGE_INDEX_BUFFER_BIT,
                       host, s.geometry, s.geometry_memory, &s.geometry_mapped, error) ||
        !create_buffer(s, uniform_size * VulkanState::kFrameSlots, VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT, host,
                       s.uniforms, s.uniform_memory, &s.uniform_mapped, error) ||
        !create_readback_buffer(s, readback_size * VulkanState::kFrameSlots, error))
        return false;
    s.report.transfer_buffer_created = true;
    s.report.transfer_memory_mapped = true;
    s.report.upload_capacity_bytes = geometry_size;
    s.report.offscreen_width = s.target_width;
    s.report.offscreen_height = s.target_height;
    s.report.memory_type_index = 0u;

    std::vector<std::byte> white(4u, std::byte{0xFF});
    GeGpuDrawDescriptor white_draw{};
    white_draw.texture_mag_linear = true;
    white_draw.texture_min_linear = true;
    s.white.gpu.sampler = make_sampler(s, white_draw);
    if (!create_image(s, s.white.gpu, 1u, 1u, 1u, VK_FORMAT_R8G8B8A8_UNORM,
                      VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT,
                      VK_IMAGE_ASPECT_COLOR_BIT, error))
        return false;
    VkCommandBufferBeginInfo begin{};
    begin.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
    begin.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    vkBeginCommandBuffer(s.command, &begin);
    Staging staging{};
    void *mapped = nullptr;
    if (!create_buffer(s, 4u, VK_BUFFER_USAGE_TRANSFER_SRC_BIT, host, staging.buffer, staging.memory,
                       &mapped, error))
        return false;
    std::memcpy(mapped, white.data(), 4u);
    transition_image(s.command, s.white.gpu.image, s.white.gpu.layout, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                     VK_IMAGE_ASPECT_COLOR_BIT, 1u);
    VkBufferImageCopy region{};
    region.imageSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
    region.imageSubresource.layerCount = 1u;
    region.imageExtent = {1u, 1u, 1u};
    vkCmdCopyBufferToImage(s.command, staging.buffer, s.white.gpu.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                           1u, &region);
    transition_image(s.command, s.white.gpu.image, s.white.gpu.layout,
                     VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, VK_IMAGE_ASPECT_COLOR_BIT, 1u);
    vkEndCommandBuffer(s.command);
    VkSubmitInfo submit{};
    submit.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
    submit.commandBufferCount = 1u;
    submit.pCommandBuffers = &s.command;
    if (vkQueueSubmit(s.queue, 1u, &submit, VK_NULL_HANDLE) != VK_SUCCESS ||
        vkQueueWaitIdle(s.queue) != VK_SUCCESS) {
        error = "Vulkan white-texture upload failed";
        return false;
    }
    vkDestroyBuffer(s.device, staging.buffer, nullptr);
    vkFreeMemory(s.device, staging.memory, nullptr);
    if (!write_descriptor(s, s.white.gpu, error)) return false;
    s.report.transfer_self_test_passed = true;
    if (!run_offscreen_self_test(s, error)) return false;
    s.report.frames_in_flight_capacity = 1u;
    // Never reallocate: reserved ranges are filled by other threads.
    s.vertices.reserve(kGeometryUploadCapacity / sizeof(UploadVertex) + 1u);
    if (s.present.surface != VK_NULL_HANDLE) {
        if (start_presenter(s)) {
            std::cerr << "[vulkan] presenting to the window directly (" << s.present.extent.width << "x"
                      << s.present.extent.height << ", " << s.present.image_count << " images)\n";
        } else {
            std::cerr << "[vulkan] swapchain failed; presenting through SDL\n";
            destroy_presenter(s);
        }
    }
    return true;
}

}  // namespace

bool initialize_ge_gpu_backend(std::string &error) {
    VulkanState &s = state();
    std::lock_guard<std::recursive_mutex> guard(s.mutex);
    destroy_backend(s);
    s.report = {};
    s.display_framebuffer = 0u;
    const RenderingConfiguration &rendering = spongebob_render_configuration().rendering;
    const bool requested_gpu = rendering.backend == RenderingBackend::DirectX12 ||
                               rendering.backend == RenderingBackend::Vulkan;
    s.report.requested = requested_gpu ? GeGpuBackendKind::Vulkan : GeGpuBackendKind::Software;
    s.report.active = GeGpuBackendKind::Software;
    if (!requested_gpu) {
        s.report.message = "Software GE backend active";
        error.clear();
        return true;
    }
    if (!rendering.dx12_ge_color) {
        s.report.message = "Vulkan GE is built, but NativeGE=false, so the software rasterizer stays active";
        error.clear();
        return true;
    }
    if (!create_backend(s, error)) {
        const std::string native_error = error;
        runtime_log_error("vulkan ge initialize", native_error);
        destroy_backend(s);
        s.report.requested = GeGpuBackendKind::Vulkan;
        s.report.active = GeGpuBackendKind::Software;
        s.report.message = "Vulkan GE failed; using the software GE: " + native_error;
        const char *strict_ge = std::getenv("PSPRECOMP_GE_STRICT");
        const char *strict = (strict_ge != nullptr && *strict_ge != '\0')
            ? strict_ge : std::getenv("PSPRECOMP_DX12_GE_STRICT");
        const bool strict_mode = strict != nullptr && *strict != '\0' && *strict != '0';
        error = native_error;
        return !strict_mode;
    }
    s.enabled = true;
    s.report.active = GeGpuBackendKind::Vulkan;
    s.report.loader_opened = true;
    s.report.message = rendering.backend == RenderingBackend::DirectX12
        ? "Vulkan GE backend active (Backend=DirectX12 selects Vulkan on Linux)"
        : "Vulkan GE backend active";
    s.report.offscreen_width = s.target_width;
    s.report.offscreen_height = s.target_height;
    error.clear();
    return true;
}

void shutdown_ge_gpu_backend() noexcept {
    VulkanState &s = state();
    std::lock_guard<std::recursive_mutex> guard(s.mutex);
    destroy_backend(s);
    s.report = {};
    s.vertices.clear();
    s.indices.clear();
    s.batches.clear();
    s.frame_view = {};
    s.had_frame = false;
}

bool ge_gpu_backend_active() noexcept { return state().enabled; }
bool ge_gpu_backend_transfer_ready() noexcept { return state().enabled; }
bool ge_gpu_backend_graphics_ready() noexcept { return state().enabled; }

void ge_gpu_backend_record_draw(const GeGpuDrawDescriptor &draw) noexcept {
    VulkanState &s = state();
    std::lock_guard<std::recursive_mutex> guard(s.mutex);
    if (!s.enabled) return;
    ++s.report.draw_calls;
    s.report.vertices += draw.vertex_count;
    if (draw.texture_enabled) ++s.report.textured_draw_calls;
    // PSPRECOMP_GE_TEXTURE_LOG: a texture that points INSIDE a render target but
    // not at its start is sampled from guest VRAM (480x272), not from the scaled
    // GPU target. Report each such case once (render-to-texture with an offset).
    static const bool feedback_log = std::getenv("PSPRECOMP_GE_TEXTURE_LOG") != nullptr;
    if (feedback_log && draw.texture_enabled && (draw.texture_address & 0x0F000000u) == 0x04000000u) {
        const std::uint32_t tex = draw.texture_address & 0x001FFFF0u;
        if (find_target(s, tex) == nullptr) {
            for (const auto &[address, t] : s.targets) {
                if (tex > address && tex < address + 512u * 512u * 4u) {
                    static std::unordered_map<std::uint64_t, bool> seen;
                    const std::uint64_t key = (static_cast<std::uint64_t>(tex) << 32u) | address;
                    if (seen.emplace(key, true).second)
                        std::cerr << "[ge-texture] INSIDE TARGET tex=0x" << std::hex << tex << " target=0x" << address
                                  << " offset=0x" << (tex - address) << std::dec << " fmt=" << draw.texture_format
                                  << " size=" << draw.texture_width << "x" << draw.texture_height
                                  << " bufw=" << draw.texture_buffer_width << " through=" << draw.through << "\n";
                    break;
                }
            }
        } else {
            static std::unordered_map<std::uint32_t, bool> seen_exact;
            if (seen_exact.emplace(tex, true).second)
                std::cerr << "[ge-texture] TARGET AS TEXTURE tex=0x" << std::hex << tex << std::dec
                          << " fmt=" << draw.texture_format << " size=" << draw.texture_width << "x"
                          << draw.texture_height << " through=" << draw.through << "\n";
        }
    }
    const std::uint32_t target = draw.framebuffer_address & 0x001FFFF0u;
    if (draw.framebuffer_stride != 0u || target == s.display_framebuffer) {
        std::string error;
        if (!ensure_target(s, target, error) && !error.empty())
            runtime_log_error("vulkan framebuffer target", error);
        const std::uint32_t logical_width = target == s.display_framebuffer
            ? s.display_logical_width
            : std::max<std::uint32_t>(1u, draw.framebuffer_stride != 0u
                  ? draw.framebuffer_stride
                  : static_cast<std::uint32_t>(std::max(1, draw.scissor_x1 + 1)));
        const std::uint32_t logical_height = target == s.display_framebuffer
            ? s.display_logical_height
            : static_cast<std::uint32_t>(std::max(1, draw.scissor_y1 + 1));
        note_logical_size(s, target, logical_width, logical_height);
        s.last_registered_framebuffer_target = target;
    }
}

void ge_gpu_backend_observe_camera(const std::array<float, 12> &view, const std::array<float, 16> &projection,
                                   const std::array<float, 6> &, const std::array<float, 3> &,
                                   const GeGpuDrawDescriptor &, std::uint32_t) noexcept {
    VulkanState &s = state();
    std::lock_guard<std::recursive_mutex> guard(s.mutex);
    if (s.camera_epoch == s.frame_epoch || projection[11] == 0.0f) return;
    s.camera_view = view;
    s.camera_projection = projection;
    s.camera_epoch = s.frame_epoch;
}

bool ge_gpu_backend_stage_vertices(const GeGpuDrawDescriptor &, std::span<const GeGpuVertex> vertices) noexcept {
    VulkanState &s = state();
    std::lock_guard<std::recursive_mutex> guard(s.mutex);
    if (!s.enabled) return false;
    ++s.report.staged_draw_calls;
    s.report.staged_vertices += vertices.size();
    s.report.staged_bytes += vertices.size_bytes();
    return true;
}

bool ge_gpu_backend_texture_needed(const GeGpuDrawDescriptor &draw) noexcept {
    VulkanState &s = state();
    std::lock_guard<std::recursive_mutex> guard(s.mutex);
    if (!s.enabled || !draw.texture_enabled || draw.texture_format > 10u ||
        draw.texture_width == 0u || draw.texture_height == 0u) return false;
    if (find_target(s, draw.texture_address) != nullptr) {
        ++s.report.texture_cache_hits;
        return false;
    }
    ++s.report.texture_decode_requests;
    const auto found = s.textures.find(texture_key(draw));
    if (found == s.textures.end()) return true;
    found->second.signature_epoch = s.frame_epoch;
    found->second.last_used_epoch = s.frame_epoch;
    if (draw.texture_content_signature != 0u &&
        found->second.descriptor.texture_content_signature != draw.texture_content_signature)
        return true;
    ++s.report.texture_cache_hits;
    return false;
}

void ge_gpu_backend_prepare_texture_keys(GeGpuDrawDescriptor &draw) noexcept {
    if (!draw.texture_enabled) {
        draw.texture_cache_key_hint = 0u;
        draw.texture_image_key_hint = 0u;
        return;
    }
    const std::uint64_t key = texture_key(draw);
    draw.texture_cache_key_hint = key;
    draw.texture_image_key_hint = key;
}

bool ge_gpu_backend_texture_signature_needed(const GeGpuDrawDescriptor &draw) noexcept {
    VulkanState &s = state();
    std::lock_guard<std::recursive_mutex> guard(s.mutex);
    if (!s.enabled || !draw.texture_enabled || draw.texture_width == 0u || draw.texture_height == 0u)
        return false;
    if (find_target(s, draw.texture_address) != nullptr) return false;
    const auto found = s.textures.find(texture_key(draw));
    return found == s.textures.end() || found->second.signature_epoch != s.frame_epoch;
}

bool ge_gpu_backend_is_framebuffer_feedback_texture(const GeGpuDrawDescriptor &draw) noexcept {
    VulkanState &s = state();
    std::lock_guard<std::recursive_mutex> guard(s.mutex);
    return s.enabled && draw.texture_enabled && find_target(s, draw.texture_address) != nullptr;
}

GeGpuWidescreenHud ge_gpu_backend_widescreen_hud(const GeGpuDrawDescriptor &draw) noexcept {
    GeGpuWidescreenHud hud{};
    VulkanState &s = state();
    std::lock_guard<std::recursive_mutex> guard(s.mutex);
    if (!s.enabled) return hud;
    const SpongebobConfiguration &config = spongebob_render_configuration();
    if (!config.initialized || !config.widescreen.enabled) return hud;
    const float shrink = widescreen_render_stretch();
    if (!std::isfinite(shrink) || shrink <= 0.0f || std::abs(shrink - 1.0f) < 1.0e-5f) return hud;
    std::uint32_t logical_width = kReferenceWidth;
    if (const Target *target = find_target(s, draw.framebuffer_address))
        logical_width = std::max<std::uint32_t>(1u, target->logical_width);
    hud.shrink = shrink;
    hud.display_scale_x = static_cast<float>(kReferenceWidth) / static_cast<float>(logical_width);
    hud.source_center = static_cast<float>(logical_width) * 0.5f;
    return hud;
}

void ge_gpu_backend_note_through_extent(const GeGpuDrawDescriptor &, float, float) noexcept {}
bool ge_gpu_backend_adopt_shared_texture(const GeGpuDrawDescriptor &) noexcept { return false; }

bool ge_gpu_backend_texture_available(const GeGpuDrawDescriptor &draw) noexcept {
    VulkanState &s = state();
    std::lock_guard<std::recursive_mutex> guard(s.mutex);
    if (!s.enabled || !draw.texture_enabled) return false;
    if (find_target(s, draw.texture_address) != nullptr) return true;
    const auto found = s.textures.find(texture_key(draw));
    if (found == s.textures.end() || found->second.gpu.image == VK_NULL_HANDLE) return false;
    if (found->second.pack_generation != texture_pack_generation()) return false;  // the pack changed
    found->second.last_used_epoch = s.frame_epoch;
    return !found->second.dirty || !found->second.rgba8.empty();
}

bool ge_gpu_backend_upload_decoded_texture(const GeGpuDrawDescriptor &draw, std::uint32_t width,
                                           std::uint32_t height, std::span<const std::byte> rgba) noexcept {
    if (rgba.empty()) return false;
    VulkanState &s = state();
    std::lock_guard<std::recursive_mutex> guard(s.mutex);
    return prepare_texture(s, draw, width, height, 1u, std::vector<std::byte>(rgba.begin(), rgba.end()));
}

bool ge_gpu_backend_upload_decoded_texture_chain(const GeGpuDrawDescriptor &draw,
                                                 std::span<const GeGpuDecodedMipLevel> levels) noexcept {
    if (levels.empty() || levels.size() > 8u || levels.front().width == 0u || levels.front().height == 0u)
        return false;
    std::vector<std::byte> packed;
    std::uint32_t width = levels.front().width;
    std::uint32_t height = levels.front().height;
    for (const GeGpuDecodedMipLevel &level : levels) {
        const std::size_t bytes = static_cast<std::size_t>(level.width) * level.height * 4u;
        if (level.rgba8.size() != bytes) return false;
        packed.insert(packed.end(), level.rgba8.begin(), level.rgba8.end());
    }
    VulkanState &s = state();
    std::lock_guard<std::recursive_mutex> guard(s.mutex);
    return prepare_texture(s, draw, width, height, static_cast<std::uint32_t>(levels.size()), std::move(packed));
}

bool ge_gpu_backend_upload_decoded_texture_chain_packed(const GeGpuDrawDescriptor &draw,
                                                        std::uint32_t width, std::uint32_t height,
                                                        std::uint32_t mip_levels,
                                                        std::vector<std::byte> packed) noexcept {
    VulkanState &s = state();
    std::lock_guard<std::recursive_mutex> guard(s.mutex);
    return prepare_texture(s, draw, width, height, mip_levels, std::move(packed));
}

bool ge_gpu_backend_copy_last_texture_rgba(std::span<std::byte> destination) noexcept {
    VulkanState &s = state();
    std::lock_guard<std::recursive_mutex> guard(s.mutex);
    if (s.last_texture_rgba.empty() || destination.size() < s.last_texture_rgba.size()) return false;
    std::memcpy(destination.data(), s.last_texture_rgba.data(), s.last_texture_rgba.size());
    return true;
}

void ge_gpu_backend_accumulate_color_triangles(const GeGpuDrawDescriptor &draw,
                                               std::span<const GeGpuVertex> triangle_vertices) noexcept {
    VulkanState &s = state();
    std::lock_guard<std::recursive_mutex> guard(s.mutex);
    if (!s.enabled || triangle_vertices.empty() || triangle_vertices.size() % 3u != 0u) return;
    const std::size_t used = s.vertices.size() * sizeof(UploadVertex) + s.indices.size() * sizeof(std::uint32_t);
    if (used + triangle_vertices.size() * sizeof(UploadVertex) > kGeometryUploadCapacity) {
        ++s.report.game_vertex_overflows;
        return;
    }
    const bool sampled = draw.texture_enabled && ge_gpu_backend_texture_available(draw);
    const std::uint32_t first = static_cast<std::uint32_t>(s.vertices.size());
    for (const GeGpuVertex &source : triangle_vertices) {
        UploadVertex vertex = make_upload_vertex(source);
        if (sampled && draw.texture_width != 0u && draw.texture_height != 0u) {
            vertex.u /= static_cast<float>(draw.texture_width);
            vertex.v /= static_cast<float>(draw.texture_height);
        }
        s.vertices.push_back(vertex);
    }
    Batch batch{};
    batch.draw = draw;
    batch.first_vertex = first;
    batch.vertex_count = static_cast<std::uint32_t>(triangle_vertices.size());
    batch.feedback_address = draw.texture_address & 0x001FFFF0u;
    batch.framebuffer_feedback = draw.texture_enabled && find_target(s, batch.feedback_address) != nullptr;
    s.batches.push_back(batch);
    ++s.report.game_draw_calls;
    s.report.game_triangles += triangle_vertices.size() / 3u;
    s.report.game_vertices += triangle_vertices.size();
    if (draw.texture_enabled && sampled) ++s.report.textured_game_draw_calls;
    else if (draw.texture_enabled) ++s.report.game_textured_draws_without_texture;
}

void *ge_gpu_backend_reserve_hardware_triangles(
    const GeGpuDrawDescriptor &draw, const GeGpuHardwareTransform &transform,
    std::uint32_t vertex_count, std::span<const std::uint32_t> triangle_indices) noexcept {
    VulkanState &s = state();
    std::lock_guard<std::recursive_mutex> guard(s.mutex);
    if (!s.enabled || vertex_count == 0u) return nullptr;
    const bool indexed = !triangle_indices.empty();
    const std::size_t emitted = indexed ? triangle_indices.size() : vertex_count;
    if (emitted == 0u || (transform.primitive == 4u ? emitted < 3u : (emitted % 3u) != 0u)) return nullptr;
    const std::size_t append = indexed ? vertex_count : emitted;
    const std::size_t extra_indices = indexed ? triangle_indices.size() : 0u;
    const std::size_t used = s.vertices.size() * sizeof(UploadVertex) + s.indices.size() * sizeof(std::uint32_t);
    if (used + append * sizeof(UploadVertex) + extra_indices * sizeof(std::uint32_t) > kGeometryUploadCapacity) {
        ++s.report.game_vertex_overflows;
        return nullptr;
    }
    const std::uint32_t first_vertex = static_cast<std::uint32_t>(s.vertices.size());
    const std::uint32_t first_index = static_cast<std::uint32_t>(s.indices.size());
    for (std::uint32_t index : triangle_indices) {
        if (index >= vertex_count) {
            ++s.report.game_vertex_overflows;
            return nullptr;
        }
    }
    // Capacity for kGeometryUploadCapacity was reserved up front, so this never
    // reallocates and earlier reservations stay valid.
    s.vertices.resize(first_vertex + append);
    s.indices.insert(s.indices.end(), triangle_indices.begin(), triangle_indices.end());
    const std::uint32_t logical = std::max<std::uint32_t>(1u, transform.logical_prim_batches);
    Batch batch{};
    batch.draw = draw;
    batch.first_vertex = first_vertex;
    batch.vertex_count = static_cast<std::uint32_t>(append);
    batch.first_index = first_index;
    batch.index_count = indexed ? static_cast<std::uint32_t>(triangle_indices.size()) : 0u;
    batch.indexed = indexed;
    batch.logical_draw_count = logical;
    batch.hardware_transform = true;
    batch.transform = transform;
    batch.feedback_address = draw.texture_address & 0x001FFFF0u;
    batch.framebuffer_feedback = draw.texture_enabled && find_target(s, batch.feedback_address) != nullptr;
    s.batches.push_back(batch);
    s.report.game_draw_calls += logical;
    s.report.game_triangles += transform.primitive == 4u
        ? (emitted > 2u ? emitted - 2u : 0u) : emitted / 3u;
    s.report.game_vertices += emitted;
    s.report.hw_transform_draw_calls += logical;
    s.report.hw_transform_vertices += vertex_count;
    const bool sampled = draw.texture_enabled && ge_gpu_backend_texture_available(draw);
    if (draw.texture_enabled && sampled) s.report.textured_game_draw_calls += logical;
    else if (draw.texture_enabled) s.report.game_textured_draws_without_texture += logical;
    return s.vertices.data() + first_vertex;
}

void ge_gpu_backend_store_vertices(void *reserved, std::size_t first,
                                   std::span<const GeGpuVertex> vertices) noexcept {
    UploadVertex *out = static_cast<UploadVertex *>(reserved) + first;
    for (const GeGpuVertex &source : vertices) *out++ = make_upload_vertex(source);
}

void ge_gpu_backend_accumulate_hardware_triangles(
    const GeGpuDrawDescriptor &draw, const GeGpuHardwareTransform &transform,
    std::span<const GeGpuVertex> vertices, std::span<const std::uint32_t> triangle_indices) noexcept {
    if (void *reserved = ge_gpu_backend_reserve_hardware_triangles(
            draw, transform, static_cast<std::uint32_t>(vertices.size()), triangle_indices))
        ge_gpu_backend_store_vertices(reserved, 0u, vertices);
}

bool ge_gpu_backend_accumulate_hardware_packed_0115(
    const GeGpuDrawDescriptor &draw, const GeGpuHardwareTransform &transform,
    std::span<const std::byte> packed_vertices, std::uint32_t vertex_count,
    std::span<const std::uint32_t> triangle_indices) noexcept {
    VulkanState &s = state();
    std::lock_guard<std::recursive_mutex> guard(s.mutex);
    if (!s.enabled || vertex_count == 0u ||
        packed_vertices.size() != static_cast<std::size_t>(vertex_count) * sizeof(Packed0115))
        return false;
    std::vector<GeGpuVertex> decoded(vertex_count);
    for (std::uint32_t index = 0u; index < vertex_count; ++index) {
        Packed0115 packed{};
        std::memcpy(&packed, packed_vertices.data() + static_cast<std::size_t>(index) * sizeof(Packed0115),
                    sizeof(Packed0115));
        const UploadVertex upload = decode_packed(packed);
        GeGpuVertex vertex{};
        vertex.x = upload.x;
        vertex.y = upload.y;
        vertex.z = upload.z;
        vertex.w = upload.w;
        vertex.rgba = upload.rgba;
        vertex.u = upload.u;
        vertex.v = upload.v;
        vertex.q = upload.q;
        vertex.fog_factor = upload.fog_factor;
        decoded[index] = vertex;
    }
    ge_gpu_backend_accumulate_hardware_triangles(draw, transform, decoded, triangle_indices);
    return true;
}

void ge_gpu_backend_set_native_window(void *native_window) noexcept {
    g_native_window = static_cast<SDL_Window *>(native_window);
}

void ge_gpu_backend_set_display_framebuffer(std::uint32_t address, std::uint32_t logical_width,
                                            std::uint32_t logical_height) noexcept {
    VulkanState &s = state();
    std::lock_guard<std::recursive_mutex> guard(s.mutex);
    s.display_framebuffer = address & 0x001FFFF0u;
    s.display_logical_width = logical_width != 0u ? logical_width : kReferenceWidth;
    s.display_logical_height = logical_height != 0u ? logical_height : kReferenceHeight;
    if (!s.enabled) return;
    std::string error;
    if (!ensure_target(s, s.display_framebuffer, error) && !error.empty())
        runtime_log_error("vulkan display framebuffer", error);
    note_logical_size(s, s.display_framebuffer, s.display_logical_width, s.display_logical_height);
}

void ge_gpu_backend_display_logical_size(std::uint32_t &width, std::uint32_t &height) noexcept {
    const VulkanState &s = state();
    width = s.display_logical_width;
    height = s.display_logical_height;
}

// Split screen: the middle half of this frame (one player's view, drawn full
// size) goes to that player's half of s.split, with a thin black gap between
// the halves. Same aspect as the full view, just narrower. False when the
// image could not be made: the frame is then shown whole.
bool compose_split(VulkanState &s, Target &display) {
    const std::uint32_t width = s.target_width, height = s.target_height;
    if (s.split.image != VK_NULL_HANDLE && (s.split.width != width || s.split.height != height))
        destroy_image(s, s.split), s.split = GpuImage{};
    if (s.split.image == VK_NULL_HANDLE) {
        std::string error;
        if (!create_image(s, s.split, width, height, 1u, VK_FORMAT_R8G8B8A8_UNORM,
                          VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_SAMPLED_BIT,
                          VK_IMAGE_ASPECT_COLOR_BIT,
                          error)) {
            std::cerr << "[vulkan] split screen: " << error << "\n";
            destroy_image(s, s.split), s.split = GpuImage{};
            return false;
        }
        s.split_fresh = true;
    }
    transition_image(s.command, s.split.image, s.split.layout, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                     VK_IMAGE_ASPECT_COLOR_BIT, 1u);
    if (s.split_fresh) {
        VkClearColorValue black{};
        black.float32[3] = 1.0f;
        VkImageSubresourceRange range{};
        range.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
        range.levelCount = 1u;
        range.layerCount = 1u;
        vkCmdClearColorImage(s.command, s.split.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, &black, 1u, &range);
        s.split_fresh = false;
    }
    if (s.split_only != 0u && s.split_view != s.split_only) {  // the other player's: keep ours
        transition_image(s.command, s.split.image, s.split.layout, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                         VK_IMAGE_ASPECT_COLOR_BIT, 1u);
        return true;
    }
    const VkImageLayout restore = display.color.layout == VK_IMAGE_LAYOUT_UNDEFINED
                                      ? VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL : display.color.layout;
    transition_image(s.command, display.color.image, display.color.layout, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                     VK_IMAGE_ASPECT_COLOR_BIT, 1u);
    const std::int32_t w = static_cast<std::int32_t>(width), h = static_cast<std::int32_t>(height);
    const std::int32_t half = w / 2, gap = std::max<std::int32_t>(1, w / 480);
    VkImageCopy region{};
    region.srcSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
    region.srcSubresource.layerCount = 1u;
    region.dstSubresource = region.srcSubresource;
    const std::int32_t part = half - gap;
    region.srcOffset = {(w - part) / 2, 0, 0};
    region.dstOffset = {s.split_view == 1u ? 0 : half + gap, 0, 0};
    region.extent = {static_cast<std::uint32_t>(part), static_cast<std::uint32_t>(h), 1u};
    if (s.split_only != 0u) {  // our own view, whole
        region.srcOffset = {0, 0, 0};
        region.dstOffset = {0, 0, 0};
        region.extent = {width, height, 1u};
    }
    vkCmdCopyImage(s.command, display.color.image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, s.split.image,
                   VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1u, &region);
    transition_image(s.command, display.color.image, display.color.layout, restore, VK_IMAGE_ASPECT_COLOR_BIT, 1u);
    transition_image(s.command, s.split.image, s.split.layout, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                     VK_IMAGE_ASPECT_COLOR_BIT, 1u);
    return true;
}

void ge_gpu_backend_apply_live_settings() noexcept {
    VulkanState &s = state();
    std::lock_guard<std::recursive_mutex> guard(s.mutex);
    if (!s.enabled || s.device == VK_NULL_HANDLE) return;
    const InternalResolutionDimensions dims = resolve_internal_resolution(spongebob_render_configuration());
    const std::uint32_t width = std::max<std::uint32_t>(1u, dims.width);
    const std::uint32_t height = std::max<std::uint32_t>(1u, dims.height);
    // MSAA: asked for again only when the setting moves.
    static std::uint32_t msaa_asked = spongebob_render_configuration().rendering.msaa;
    const VkSampleCountFlagBits old_samples = s.samples;
    if (spongebob_render_configuration().rendering.msaa != msaa_asked) {
        msaa_asked = spongebob_render_configuration().rendering.msaa;
        choose_samples(s);
    }
    const bool samples_changed = s.samples != old_samples;
    if (width == s.target_width && height == s.target_height && !samples_changed) return;

    // Nothing may still be using what is about to go.
    vkDeviceWaitIdle(s.device);
    for (std::uint32_t slot = 0u; slot < VulkanState::kFrameSlots; ++slot) {
        if (s.slot_pending[slot]) vkResetFences(s.device, 1u, &s.fences[slot]);
        for (Staging &staging : s.slot_staging[slot]) {
            vkDestroyBuffer(s.device, staging.buffer, nullptr);
            vkFreeMemory(s.device, staging.memory, nullptr);
        }
        s.slot_staging[slot].clear();
        s.slot_pending[slot] = false;
        s.slot_timed[slot] = false;
    }
    s.frame_view = {};
    s.vertices.clear();
    s.indices.clear();
    s.batches.clear();

    // The game's render targets are made again, at the new size, when next drawn to.
    for (auto &entry : s.targets) destroy_target(s, entry.second);
    s.targets.clear();
    s.current_target = nullptr;
    s.pass_open = false;
    destroy_image(s, s.split), s.split = GpuImage{};
    destroy_depth_effects(s);  // made again when next used (its shaders depend on MSAA)

    // The readback buffer holds one frame per slot at the target size.
    if (s.readback_mapped) vkUnmapMemory(s.device, s.readback_memory);
    if (s.readback) vkDestroyBuffer(s.device, s.readback, nullptr);
    if (s.readback_memory) vkFreeMemory(s.device, s.readback_memory, nullptr);
    s.readback_mapped = nullptr;
    s.readback = VK_NULL_HANDLE;
    s.readback_memory = VK_NULL_HANDLE;
    s.target_width = width;
    s.target_height = height;
    s.readback_slot_bytes = static_cast<VkDeviceSize>(width) * height * 4u;
    std::string error;
    if (!create_readback_buffer(s, s.readback_slot_bytes * VulkanState::kFrameSlots, error)) {
        std::cerr << "[vulkan] live settings: " << error << "\n";
        s.enabled = false;
        return;
    }
    if (samples_changed) {
        for (auto &entry : s.pipelines) vkDestroyPipeline(s.device, entry.second, nullptr);
        s.pipelines.clear();
        if (s.render_pass) vkDestroyRenderPass(s.device, s.render_pass, nullptr);
        s.render_pass = VK_NULL_HANDLE;
        if (!create_target_pass(s, error)) {
            std::cerr << "[vulkan] live settings: " << error << "\n";
            s.enabled = false;
            return;
        }
    }
    s.report.offscreen_width = width;
    s.report.offscreen_height = height;
    std::cerr << "[vulkan] now rendering at " << width << "x" << height << ", MSAA "
              << static_cast<std::uint32_t>(s.samples) << "x\n";
}

bool ge_gpu_backend_finish_color_frame(std::uint64_t vblank) noexcept {
    VulkanState &s = state();
    std::lock_guard<std::recursive_mutex> guard(s.mutex);
    if (!s.enabled || s.batches.empty()) {
        s.vertices.clear();
        s.indices.clear();
        s.batches.clear();
        ++s.frame_epoch;
        return false;
    }
    std::string error;
    const std::size_t vertex_bytes = s.vertices.size() * sizeof(UploadVertex);
    const std::size_t index_bytes = s.indices.size() * sizeof(std::uint32_t);
    if (vertex_bytes + index_bytes > kGeometryUploadCapacity) {
        ++s.report.game_vertex_overflows;
        s.vertices.clear();
        s.indices.clear();
        s.batches.clear();
        ++s.frame_epoch;
        return false;
    }
    // Pipelining: this frame uses slot k. Normally slot k was already waited
    // (it held frame N-2), but wait defensively before reusing its regions.
    const std::uint32_t slot = s.frame_slot;
    const auto retire_slot = [&s](std::uint32_t k) {
        if (!s.slot_pending[k]) return;
        vkWaitForFences(s.device, 1u, &s.fences[k], VK_TRUE, UINT64_MAX);
        vkResetFences(s.device, 1u, &s.fences[k]);
        if (s.slot_timed[k]) {
            std::uint64_t ticks[2]{};
            if (vkGetQueryPoolResults(s.device, s.timestamps, 2u * k, 2u, sizeof ticks, ticks, sizeof ticks[0],
                                      VK_QUERY_RESULT_64_BIT) == VK_SUCCESS && ticks[1] >= ticks[0]) {
                s.gpu_ns_total += static_cast<std::uint64_t>(static_cast<double>(ticks[1] - ticks[0]) * s.timestamp_ns);
                ++s.gpu_frames;
            }
            s.slot_timed[k] = false;
        }
        for (Staging &staging : s.slot_staging[k]) {
            vkDestroyBuffer(s.device, staging.buffer, nullptr);
            vkFreeMemory(s.device, staging.memory, nullptr);
        }
        s.slot_staging[k].clear();
        s.slot_pending[k] = false;
    };
    retire_slot(slot);
    // This frame's readback overwrites the slot of the frame on show; the
    // window already has that one.
    s.frame_view = {};
    s.command = s.commands[slot];
    const VkDeviceSize geometry_base = s.geometry_slot_bytes * slot;
    const VkDeviceSize uniform_base = s.uniform_slot_bytes * slot;
    const VkDeviceSize readback_base = s.readback_slot_bytes * slot;
    if (s.geometry_mapped != nullptr) {
        std::byte *geometry = static_cast<std::byte *>(s.geometry_mapped) + geometry_base;
        if (!s.vertices.empty())
            std::memcpy(geometry, s.vertices.data(), vertex_bytes);
        if (!s.indices.empty())
            std::memcpy(geometry + vertex_bytes, s.indices.data(), index_bytes);
    }
    VkCommandBufferBeginInfo begin{};
    begin.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
    begin.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    if (vkBeginCommandBuffer(s.command, &begin) != VK_SUCCESS) {
        s.vertices.clear();
        s.indices.clear();
        s.batches.clear();
        return false;
    }
    if (s.timestamps != VK_NULL_HANDLE) {
        vkCmdResetQueryPool(s.command, s.timestamps, 2u * slot, 2u);
        vkCmdWriteTimestamp(s.command, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, s.timestamps, 2u * slot);
    }
    VkMemoryBarrier host{};
    host.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER;
    host.srcAccessMask = VK_ACCESS_HOST_WRITE_BIT;
    host.dstAccessMask = VK_ACCESS_VERTEX_ATTRIBUTE_READ_BIT | VK_ACCESS_INDEX_READ_BIT |
                         VK_ACCESS_UNIFORM_READ_BIT | VK_ACCESS_TRANSFER_READ_BIT;
    vkCmdPipelineBarrier(s.command, VK_PIPELINE_STAGE_HOST_BIT,
                         VK_PIPELINE_STAGE_VERTEX_INPUT_BIT | VK_PIPELINE_STAGE_VERTEX_SHADER_BIT |
                             VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT | VK_PIPELINE_STAGE_TRANSFER_BIT,
                         0, 1u, &host, 0, nullptr, 0, nullptr);
    for (auto &entry : s.textures) {
        if (!upload_texture(s, entry.second, error) && !error.empty())
            runtime_log_error("vulkan texture upload", error);
    }

    bool touched_display = false;
    std::uint32_t executed = 0u;
    std::uint32_t uniform_slot = 0u;
    // Ambient occlusion and light rays: once, on the shown target, when its 3D
    // world is drawn and its HUD (flat, or orthographic) begins.
    const PostProcessConfiguration &depth_settings = post_process_effective();
    // Not in split screen yet: one pass per view would be needed (each with its own camera).
    const bool depth_effects = depth_settings.enabled && s.depth_sampleable && s.split_view == 0u &&
                               (depth_settings.ambient_occlusion > 0 || depth_settings.light_rays > 0);
    bool depth_effects_done = false;
    DepthCamera depth_camera{};
    for (const Batch &batch : s.batches) {
        if (uniform_slot >= kMaxDraws) break;
        Target *target = find_target(s, batch.draw.framebuffer_address);
        if (target == nullptr) {
            if (!ensure_target(s, batch.draw.framebuffer_address, error)) continue;
            target = find_target(s, batch.draw.framebuffer_address);
        }
        if (target == nullptr || !begin_target(s, *target)) continue;
        if (target->address == s.display_framebuffer) touched_display = true;
        if (depth_effects && !depth_effects_done && target->address == s.display_framebuffer) {
            if (perspective_draw(batch) && batch.draw.depth_write_enabled) {
                if (const DepthCamera camera = depth_camera_of(batch); camera.valid) depth_camera = camera;
            } else if (depth_camera.valid && (batch.draw.through || (batch.hardware_transform && !perspective_draw(batch)))) {
                apply_depth_effects(s, *target, slot, depth_camera, depth_settings);
                depth_effects_done = true;
            }
        }
        const bool strip = batch.hardware_transform && batch.transform.primitive == 4u;
        const bool cull = batch.hardware_transform && batch.transform.cull_enabled;
        const bool ccw = cull && batch.transform.accept_counter_clockwise;
        VkPipeline pipeline = pipeline_for(s, batch.draw, strip, cull, ccw, error);
        if (pipeline == VK_NULL_HANDLE) continue;
        vkCmdBindPipeline(s.command, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline);
        VkDeviceSize offset = geometry_base;
        vkCmdBindVertexBuffers(s.command, 0u, 1u, &s.geometry, &offset);
        if (batch.indexed) {
            vkCmdBindIndexBuffer(s.command, s.geometry, geometry_base + vertex_bytes, VK_INDEX_TYPE_UINT32);
        }
        const auto scale = [&](std::int32_t value, std::uint32_t logical, std::uint32_t target_size) {
            return static_cast<std::int32_t>(std::clamp<std::int64_t>(
                static_cast<std::int64_t>(value) * target_size / std::max<std::uint32_t>(1u, logical),
                0, target_size));
        };
        VkRect2D scissor{};
        scissor.offset.x = scale(batch.draw.scissor_x0, target->logical_width, s.target_width);
        scissor.offset.y = scale(batch.draw.scissor_y0, target->logical_height, s.target_height);
        const std::int32_t right = scale(batch.draw.scissor_x1 + 1, target->logical_width, s.target_width);
        const std::int32_t bottom = scale(batch.draw.scissor_y1 + 1, target->logical_height, s.target_height);
        if (right <= scissor.offset.x || bottom <= scissor.offset.y) continue;
        scissor.extent.width = static_cast<std::uint32_t>(right - scissor.offset.x);
        scissor.extent.height = static_cast<std::uint32_t>(bottom - scissor.offset.y);
        vkCmdSetScissor(s.command, 0u, 1u, &scissor);
        float blend_constants[4]{};
        const GenericBlend generic = generic_blend(batch.draw);
        if (blend_variant(batch.draw) == 4u || (generic.active && generic.constant != 0u)) {
            const std::uint32_t fix = generic.active ? generic.constant
                                                     : batch.draw.blend_fix_source & 0x00FFFFFFu;
            blend_constants[0] = static_cast<float>(fix & 0xFFu) / 255.0f;
            blend_constants[1] = static_cast<float>((fix >> 8u) & 0xFFu) / 255.0f;
            blend_constants[2] = static_cast<float>((fix >> 16u) & 0xFFu) / 255.0f;
            blend_constants[3] = 1.0f;
        }
        vkCmdSetBlendConstants(s.command, blend_constants);
        VkDescriptorSet sampled_set = s.white.gpu.set;
        bool textured = false;
        if (batch.draw.texture_enabled) {
            if (batch.framebuffer_feedback && batch.feedback_address == target->address) {
                if (snapshot_target(s, *target, error)) {
                    const VkDescriptorSet feedback_set =
                        descriptor_for_draw(s, target->snapshot, batch.draw, error);
                    if (feedback_set != VK_NULL_HANDLE) {
                        sampled_set = feedback_set;
                        textured = true;
                        ++s.report.vram_feedback_refreshes;
                        ++s.report.gpu_feedback_draws;
                        ++s.report.self_feedback_snapshots;
                    }
                }
                if (!textured && !error.empty()) runtime_log_error("vulkan self-feedback", error);
            } else if (batch.framebuffer_feedback) {
                if (Target *feedback = find_target(s, batch.feedback_address);
                    feedback != nullptr && feedback->color.view != VK_NULL_HANDLE) {
                    const VkDescriptorSet feedback_set =
                        descriptor_for_draw(s, feedback->color, batch.draw, error);
                    if (feedback_set != VK_NULL_HANDLE) {
                        sampled_set = feedback_set;
                        textured = true;
                        ++s.report.vram_feedback_refreshes;
                        ++s.report.gpu_feedback_draws;
                    }
                }
            } else {
                if (const auto found = s.textures.find(texture_key(batch.draw));
                    found != s.textures.end() && found->second.gpu.set != VK_NULL_HANDLE && !found->second.dirty) {
                    sampled_set = found->second.gpu.set;
                    textured = true;
                }
            }
        }
        // PSPRECOMP_GE_TEXTURE_LOG: report (once per texture) every textured
        // draw that silently falls back to the white texture, and why. Water,
        // stomach acid and lamp halos render as flat vertex color this way.
        if (batch.draw.texture_enabled && !textured) {
            static const bool fallback_log = std::getenv("PSPRECOMP_GE_TEXTURE_LOG") != nullptr;
            if (fallback_log) {
                static std::unordered_map<std::uint64_t, bool> reported;
                const std::uint64_t key = texture_key(batch.draw) ^
                    (static_cast<std::uint64_t>(batch.framebuffer_feedback) << 63u);
                if (reported.emplace(key, true).second) {
                    const char *reason = "not-cached";
                    if (batch.framebuffer_feedback) {
                        reason = batch.feedback_address == target->address ? "self-feedback-failed"
                                                                           : "feedback-target-missing";
                    } else if (const auto found = s.textures.find(texture_key(batch.draw));
                               found != s.textures.end()) {
                        reason = found->second.dirty ? "dirty" : "no-descriptor";
                    }
                    std::cerr << "[ge-texture] WHITE FALLBACK reason=" << reason
                              << " addr=" << std::hex << "0x" << batch.draw.texture_address
                              << std::dec << " fmt=" << batch.draw.texture_format
                              << " size=" << batch.draw.texture_width << "x" << batch.draw.texture_height
                              << " bufw=" << batch.draw.texture_buffer_width
                              << " mip=" << batch.draw.texture_mipmap_enabled
                              << " maxlvl=" << batch.draw.texture_max_level
                              << " swz=" << batch.draw.texture_swizzled
                              << " target=0x" << std::hex << target->address << std::dec << "\n";
                }
            }
        }
        DrawUniforms uniforms = make_uniforms(batch, target->logical_width, target->logical_height, textured);
        std::memcpy(static_cast<std::byte *>(s.uniform_mapped) + uniform_base +
                        static_cast<std::size_t>(uniform_slot) * s.uniform_align,
                    &uniforms, sizeof(uniforms));
        const std::uint32_t dynamic_offset =
            static_cast<std::uint32_t>(uniform_base) + uniform_slot * s.uniform_align;
        vkCmdBindDescriptorSets(s.command, VK_PIPELINE_BIND_POINT_GRAPHICS, s.pipeline_layout, 0u, 1u,
                                &sampled_set, 1u, &dynamic_offset);
        ++uniform_slot;
        if (batch.indexed)
            vkCmdDrawIndexed(s.command, batch.index_count, 1u, batch.first_index, static_cast<std::int32_t>(batch.first_vertex), 0u);
        else
            vkCmdDraw(s.command, batch.vertex_count, 1u, batch.first_vertex, 0u);
        ++executed;
        if (batch.draw.depth_test_enabled) s.report.depth_tested_game_draw_calls += batch.logical_draw_count;
        if (batch.draw.depth_write_enabled) s.report.depth_writing_game_draw_calls += batch.logical_draw_count;
        if (batch.draw.alpha_test_enabled) {
            s.report.alpha_tested_game_draw_calls += batch.logical_draw_count;
            s.report.alpha_test_shader_active = true;
        }
        const std::size_t blend = blend_variant(batch.draw);
        switch (blend) {
        case 1u:
            s.report.standard_alpha_blended_game_draw_calls += batch.logical_draw_count;
            s.report.standard_alpha_blend_pipeline_active = true;
            break;
        case 2u:
            s.report.fixed_replace_blended_game_draw_calls += batch.logical_draw_count;
            break;
        case 3u:
            s.report.additive_blended_game_draw_calls += batch.logical_draw_count;
            break;
        default:
            break;
        }
        if (blend != 0u) s.report.observed_blend_modes_pipeline_active = true;
        if (batch.draw.fog_enabled) {
            s.report.fogged_game_draw_calls += batch.logical_draw_count;
            s.report.fog_shader_active = true;
        }
        if (textured) {
            switch (batch.draw.texture_function & 7u) {
            case 0u:
                s.report.modulate_texture_game_draw_calls += batch.logical_draw_count;
                s.report.observed_texture_function_shader_active = true;
                break;
            case 1u:
                s.report.decal_texture_game_draw_calls += batch.logical_draw_count;
                s.report.observed_texture_function_shader_active = true;
                break;
            case 2u:
                s.report.blend_texture_game_draw_calls += batch.logical_draw_count;
                s.report.observed_texture_function_shader_active = true;
                break;
            case 3u:
                s.report.replace_texture_game_draw_calls += batch.logical_draw_count;
                s.report.observed_texture_function_shader_active = true;
                break;
            case 4u:
                s.report.add_texture_game_draw_calls += batch.logical_draw_count;
                s.report.observed_texture_function_shader_active = true;
                break;
            default:
                ++s.report.unsupported_texture_function_game_draw_calls;
                ge_diag_count_unsupported_texture_function(batch.draw.texture_function);
                break;
            }
        }
    }
    // A frame with no HUD: the effects go over the finished 3D picture.
    if (depth_effects && !depth_effects_done && depth_camera.valid) {
        if (Target *shown = find_target(s, s.display_framebuffer); shown != nullptr && begin_target(s, *shown))
            apply_depth_effects(s, *shown, slot, depth_camera, depth_settings);
    }
    end_pass(s);
    Target *display = find_target(s, s.display_framebuffer);
    const bool display_ready = touched_display && display != nullptr && display->color.image != VK_NULL_HANDLE;
    const bool split = display_ready && s.split_view != 0u && compose_split(s, *display);
    if (display_ready && s.present.active) {  // the window blits it on the GPU: no readback
        s.present.shown_target = display->address;
        s.present.show_split = split;
        s.present.show_cpu = false;
        s.had_frame = true;
    } else if (display_ready) {
        GpuImage &shown = split ? s.split : display->color;
        const VkImageLayout restore = split ? VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL : VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
        transition_image(s.command, shown.image, shown.layout,
                         VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, VK_IMAGE_ASPECT_COLOR_BIT, 1u);
        VkBufferImageCopy copy{};
        copy.bufferOffset = readback_base;
        copy.imageSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
        copy.imageSubresource.layerCount = 1u;
        copy.imageExtent = {s.target_width, s.target_height, 1u};
        vkCmdCopyImageToBuffer(s.command, shown.image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                               s.readback, 1u, &copy);
        transition_image(s.command, shown.image, shown.layout, restore, VK_IMAGE_ASPECT_COLOR_BIT, 1u);
    }
    if (s.timestamps != VK_NULL_HANDLE)
        vkCmdWriteTimestamp(s.command, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, s.timestamps, 2u * slot + 1u);
    const bool submitted = vkEndCommandBuffer(s.command) == VK_SUCCESS;
    bool readback = false;
    if (submitted) {
        VkSubmitInfo submit{};
        submit.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
        submit.commandBufferCount = 1u;
        submit.pCommandBuffers = &s.command;
        // Submit frame N without waiting for it.
        if (vkQueueSubmit(s.queue, 1u, &submit, s.fences[slot]) == VK_SUCCESS) {
            s.slot_pending[slot] = true;
            s.slot_timed[slot] = s.timestamps != VK_NULL_HANDLE;
            s.slot_display_ready[slot] = display_ready;
            s.slot_staging[slot] = std::move(s.staging);
        }
    }
    // Staging that was not handed to a submitted slot (submit failed) is freed now.
    for (Staging &staging : s.staging) {
        vkDestroyBuffer(s.device, staging.buffer, nullptr);
        vkFreeMemory(s.device, staging.memory, nullptr);
    }
    s.staging.clear();
    // Present frame N-1: the GPU finished it while the game ran frame N.
    const std::uint32_t previous = (slot + 1u) % VulkanState::kFrameSlots;
    const bool previous_ready = s.slot_pending[previous] && s.slot_display_ready[previous];
    retire_slot(previous);
    if (previous_ready && s.readback_mapped != nullptr) {
        const std::size_t row = static_cast<std::size_t>(s.target_width) * 4u;
        if (!s.readback_coherent) {
            VkMappedMemoryRange range{};
            range.sType = VK_STRUCTURE_TYPE_MAPPED_MEMORY_RANGE;
            range.memory = s.readback_memory;
            range.size = VK_WHOLE_SIZE;
            vkInvalidateMappedMemoryRanges(s.device, 1u, &range);
        }
        s.frame_view = std::span<const std::byte>(
            static_cast<const std::byte *>(s.readback_mapped) + s.readback_slot_bytes * previous,
            row * s.target_height);
        s.had_frame = true;
        readback = true;
    }
    s.frame_slot = previous;
    if (!display_ready) ++s.report.frames_without_displayed_target;
    ++s.report.game_frames;
    s.report.game_frame_vblank = vblank;
    s.report.offscreen_width = s.target_width;
    s.report.offscreen_height = s.target_height;
    s.report.game_frame_readback_bytes = readback ? s.frame_view.size() : 0u;
    s.report.presented_framebuffer_target = display_ready ? s.display_framebuffer : 0u;
    s.report.gpu_frame_presented_to_window = false;
    s.vertices.clear();
    s.indices.clear();
    s.batches.clear();
    s.current_target = nullptr;
    ++s.frame_epoch;
    return readback;
}

bool ge_gpu_backend_copy_game_frame_rgba(std::span<std::byte> destination) noexcept {
    VulkanState &s = state();
    std::lock_guard<std::recursive_mutex> guard(s.mutex);
    if (s.frame_view.empty() || destination.size() < s.frame_view.size()) return false;
    std::memcpy(destination.data(), s.frame_view.data(), s.frame_view.size());
    return true;
}
bool ge_gpu_backend_presents_directly() noexcept { return state().present.active; }

void ge_gpu_backend_set_split_view(std::uint32_t view, std::uint32_t only) noexcept {
    VulkanState &s = state();
    std::lock_guard<std::recursive_mutex> guard(s.mutex);
    if (view != 0u && s.split_view == 0u) s.split_fresh = true;  // a new split: no stale half
    s.split_view = view;
    s.split_only = only;
}

bool ge_gpu_backend_present_window(void (*overlay)(void *command_buffer), const char *shot_path) noexcept {
    VulkanState &s = state();
    std::lock_guard<std::recursive_mutex> guard(s.mutex);
    Presenter &p = s.present;
    if (!p.active) return false;
    int width = 0, height = 0;
    SDL_Vulkan_GetDrawableSize(g_native_window, &width, &height);
    if (width <= 0 || height <= 0) return true;  // minimized
    if (p.rebuild || p.swapchain == VK_NULL_HANDLE || static_cast<std::uint32_t>(width) != p.extent.width ||
        static_cast<std::uint32_t>(height) != p.extent.height) {
        if (!create_swapchain(s)) return true;
    }
    const std::uint32_t f = p.frame % Presenter::kInFlight;
    if (p.submitted[f]) {
        vkWaitForFences(s.device, 1u, &p.fences[f], VK_TRUE, UINT64_MAX);
        vkResetFences(s.device, 1u, &p.fences[f]);
        p.submitted[f] = false;
    }
    std::uint32_t index = 0u;
    const VkResult acquired =
        vkAcquireNextImageKHR(s.device, p.swapchain, UINT64_MAX, p.acquired[f], VK_NULL_HANDLE, &index);
    if (acquired == VK_ERROR_OUT_OF_DATE_KHR) {
        p.rebuild = true;
        return true;
    }
    if (acquired != VK_SUCCESS && acquired != VK_SUBOPTIMAL_KHR) return true;
    VkCommandBuffer command = p.commands[f];
    vkResetCommandBuffer(command, 0u);
    VkCommandBufferBeginInfo begin{};
    begin.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
    begin.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    vkBeginCommandBuffer(command, &begin);
    const VkImage image = p.images[index];
    VkImageLayout layout = VK_IMAGE_LAYOUT_UNDEFINED;
    transition_image(command, image, layout, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_ASPECT_COLOR_BIT, 1u);
    VkClearColorValue black{};
    black.float32[3] = 1.0f;
    VkImageSubresourceRange range{};
    range.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
    range.levelCount = 1u;
    range.layerCount = 1u;
    vkCmdClearColorImage(command, image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, &black, 1u, &range);
    // The frame: the display target, or the CPU's picture before the GE drew.
    GpuImage *source = nullptr;
    std::uint32_t source_width = 0u, source_height = 0u;
    if (p.show_cpu && p.cpu_image.image != VK_NULL_HANDLE) {
        if (p.cpu_dirty) {
            transition_image(command, p.cpu_image.image, p.cpu_image.layout, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                             VK_IMAGE_ASPECT_COLOR_BIT, 1u);
            VkBufferImageCopy region{};
            region.imageSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
            region.imageSubresource.layerCount = 1u;
            region.imageExtent = {p.cpu_image.width, p.cpu_image.height, 1u};
            vkCmdCopyBufferToImage(command, p.cpu_staging, p.cpu_image.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                                   1u, &region);
            p.cpu_dirty = false;
        }
        source = &p.cpu_image;
        source_width = p.cpu_image.width;
        source_height = p.cpu_image.height;
    } else if (p.show_split && s.split.image != VK_NULL_HANDLE) {
        source = &s.split;
        source_width = s.split.width;
        source_height = s.split.height;
    } else if (Target *target = find_target(s, p.shown_target); target != nullptr && target->color.image) {
        source = &target->color;
        source_width = s.target_width;
        source_height = s.target_height;
    }
    std::int32_t lcd_x = 0, lcd_y = 0, lcd_width = 0, lcd_height = 0;  // the picture, for the LCD grid
    if (source != nullptr) {
        const VkImageLayout restore = source == &s.split ? VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL
                                      : source == &p.cpu_image || source->layout == VK_IMAGE_LAYOUT_UNDEFINED
                                          ? VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL : source->layout;
        // Post-processing reads the frame in a shader; the window shows its result.
        GpuImage *shown = source;
        const PostProcessConfiguration &effects = post_process_effective();
        const bool built_in = post_process_active(effects) ||
                              accessibility_filters_active(spongebob_render_configuration().accessibility);
        // The player's own shader (it compiles here when its file changes).
        const std::shared_ptr<const UserShaderProgram> program = user_shader_poll();
        if (built_in || program) {
            transition_image(command, source->image, source->layout, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
                             VK_IMAGE_ASPECT_COLOR_BIT, 1u);
        }
        if (built_in) {
            if (GpuImage *processed = record_post(s, command, f, *source, source_width, source_height, effects))
                shown = processed;
        } else {
            s.post.history_valid = false;  // no stale motion blur when they come back on
        }
        if (program) {
            if (shown != source)
                transition_image(command, shown->image, shown->layout, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
                                 VK_IMAGE_ASPECT_COLOR_BIT, 1u);
            if (GpuImage *drawn = record_user(s, command, f, *shown, source_width, source_height, *program))
                shown = drawn;
            else if (shown != source)
                transition_image(command, shown->image, shown->layout, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                                 VK_IMAGE_ASPECT_COLOR_BIT, 1u);
        } else if (s.user.width != 0u) {
            s.user.history_valid = false;
        }
        transition_image(command, source->image, source->layout, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                         VK_IMAGE_ASPECT_COLOR_BIT, 1u);
        const DisplayConfiguration &display = spongebob_render_configuration().display;
        const PresentationRectangle rect = calculate_presentation_rectangle(
            p.extent.width, p.extent.height, source_width, source_height, display.aspect_mode, display.integer_scale);
        std::int32_t x0 = 0, y0 = 0;
        std::int32_t x1 = static_cast<std::int32_t>(p.extent.width), y1 = static_cast<std::int32_t>(p.extent.height);
        if (rect.width > 0 && rect.height > 0) {
            x0 = std::max(rect.x, 0);
            y0 = std::max(rect.y, 0);
            x1 = std::min(rect.x + rect.width, x1);
            y1 = std::min(rect.y + rect.height, y1);
        }
        VkImageBlit blit{};
        blit.srcSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
        blit.srcSubresource.layerCount = 1u;
        blit.srcOffsets[1] = {static_cast<std::int32_t>(source_width), static_cast<std::int32_t>(source_height), 1};
        blit.dstSubresource = blit.srcSubresource;
        blit.dstOffsets[0] = {x0, y0, 0};
        blit.dstOffsets[1] = {x1, y1, 1};
        const VkFilter filter =
            display.upscale_filter == DisplayUpscaleFilter::Nearest ? VK_FILTER_NEAREST : VK_FILTER_LINEAR;
        if (x1 > x0 && y1 > y0)
            vkCmdBlitImage(command, shown->image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, image,
                           VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1u, &blit, filter);
        if (x1 > x0 && y1 > y0) {  // the whole picture, even past the window's edge: the cells line up with it
            lcd_x = rect.width > 0 ? rect.x : x0;
            lcd_y = rect.height > 0 ? rect.y : y0;
            lcd_width = rect.width > 0 ? rect.width : x1 - x0;
            lcd_height = rect.height > 0 ? rect.height : y1 - y0;
        }
        transition_image(command, source->image, source->layout, restore, VK_IMAGE_ASPECT_COLOR_BIT, 1u);
    }
    VkRenderPassBeginInfo pass{};
    pass.sType = VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO;
    pass.renderPass = p.render_pass;
    pass.framebuffer = p.framebuffers[index];
    pass.renderArea.extent = p.extent;
    vkCmdBeginRenderPass(command, &pass, VK_SUBPASS_CONTENTS_INLINE);
    record_lcd_grid(s, command, lcd_x, lcd_y, lcd_width, lcd_height,
                    spongebob_render_configuration().display.lcd_grid);
    if (overlay != nullptr) overlay(command);
    vkCmdEndRenderPass(command);
    // PSPRECOMP_WINDOW_SHOT: read the composed image back once.
    Staging shot{};
    void *shot_pixels = nullptr;
    std::string shot_error;
    const bool take_shot = shot_path != nullptr && p.readable &&
        create_buffer(s, static_cast<VkDeviceSize>(p.extent.width) * p.extent.height * 4u,
                      VK_BUFFER_USAGE_TRANSFER_DST_BIT,
                      VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT, shot.buffer,
                      shot.memory, &shot_pixels, shot_error);
    if (take_shot) {
        layout = VK_IMAGE_LAYOUT_PRESENT_SRC_KHR;
        transition_image(command, image, layout, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, VK_IMAGE_ASPECT_COLOR_BIT, 1u);
        VkBufferImageCopy region{};
        region.imageSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
        region.imageSubresource.layerCount = 1u;
        region.imageExtent = {p.extent.width, p.extent.height, 1u};
        vkCmdCopyImageToBuffer(command, image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, shot.buffer, 1u, &region);
        transition_image(command, image, layout, VK_IMAGE_LAYOUT_PRESENT_SRC_KHR, VK_IMAGE_ASPECT_COLOR_BIT, 1u);
    }
    vkEndCommandBuffer(command);
    const VkPipelineStageFlags wait_stage = VK_PIPELINE_STAGE_ALL_COMMANDS_BIT;
    VkSubmitInfo submit{};
    submit.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
    submit.waitSemaphoreCount = 1u;
    submit.pWaitSemaphores = &p.acquired[f];
    submit.pWaitDstStageMask = &wait_stage;
    submit.commandBufferCount = 1u;
    submit.pCommandBuffers = &command;
    submit.signalSemaphoreCount = 1u;
    submit.pSignalSemaphores = &p.rendered[index];
    if (vkQueueSubmit(s.queue, 1u, &submit, p.fences[f]) != VK_SUCCESS) {
        p.rebuild = true;  // the acquire semaphore is spent: start over
        if (shot.buffer) vkDestroyBuffer(s.device, shot.buffer, nullptr);
        if (shot.memory) vkFreeMemory(s.device, shot.memory, nullptr);
        return true;
    }
    p.submitted[f] = true;
    if (take_shot) {
        vkWaitForFences(s.device, 1u, &p.fences[f], VK_TRUE, UINT64_MAX);
        save_window_shot(p, shot_pixels, shot_path);
    }
    if (shot.buffer) vkDestroyBuffer(s.device, shot.buffer, nullptr);
    if (shot.memory) vkFreeMemory(s.device, shot.memory, nullptr);
    VkPresentInfoKHR present{};
    present.sType = VK_STRUCTURE_TYPE_PRESENT_INFO_KHR;
    present.waitSemaphoreCount = 1u;
    present.pWaitSemaphores = &p.rendered[index];
    present.swapchainCount = 1u;
    present.pSwapchains = &p.swapchain;
    present.pImageIndices = &index;
    const VkResult presented = vkQueuePresentKHR(s.queue, &present);
    if (presented == VK_ERROR_OUT_OF_DATE_KHR || presented == VK_SUBOPTIMAL_KHR || acquired == VK_SUBOPTIMAL_KHR)
        p.rebuild = true;
    ++p.frame;
    return true;
}

void ge_gpu_backend_window_cpu_frame(const std::uint8_t *rgba, std::uint32_t width, std::uint32_t height,
                                     std::uint32_t pitch) noexcept {
    VulkanState &s = state();
    std::lock_guard<std::recursive_mutex> guard(s.mutex);
    Presenter &p = s.present;
    if (!p.active || rgba == nullptr || width == 0u || height == 0u) return;
    wait_presents(s);  // the staging buffer and image may still be read
    std::string error;
    if (p.cpu_image.image != VK_NULL_HANDLE && (p.cpu_image.width != width || p.cpu_image.height != height))
        destroy_image(s, p.cpu_image), p.cpu_image = GpuImage{};
    if (p.cpu_image.image == VK_NULL_HANDLE &&
        !create_image(s, p.cpu_image, width, height, 1u, VK_FORMAT_R8G8B8A8_UNORM,
                      VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_SAMPLED_BIT,
                      VK_IMAGE_ASPECT_COLOR_BIT,
                      error))
        return;
    const VkDeviceSize bytes = static_cast<VkDeviceSize>(width) * height * 4u;
    if (p.cpu_capacity < bytes) {
        if (p.cpu_staging) vkDestroyBuffer(s.device, p.cpu_staging, nullptr);
        if (p.cpu_staging_memory) vkFreeMemory(s.device, p.cpu_staging_memory, nullptr);
        p.cpu_staging = VK_NULL_HANDLE;
        p.cpu_staging_memory = VK_NULL_HANDLE;
        p.cpu_capacity = 0u;
        if (!create_buffer(s, bytes, VK_BUFFER_USAGE_TRANSFER_SRC_BIT,
                           VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT, p.cpu_staging,
                           p.cpu_staging_memory, &p.cpu_mapped, error))
            return;
        p.cpu_capacity = bytes;
    }
    for (std::uint32_t y = 0u; y < height; ++y)
        std::memcpy(static_cast<std::uint8_t *>(p.cpu_mapped) + static_cast<std::size_t>(y) * width * 4u,
                    rgba + static_cast<std::size_t>(y) * pitch, static_cast<std::size_t>(width) * 4u);
    p.cpu_dirty = true;
    p.show_cpu = true;
}

void ge_gpu_backend_stop_presenting() noexcept {
    VulkanState &s = state();
    std::lock_guard<std::recursive_mutex> guard(s.mutex);
    destroy_presenter(s);
}

void ge_gpu_backend_wait_idle() noexcept {
    VulkanState &s = state();
    std::lock_guard<std::recursive_mutex> guard(s.mutex);
    if (s.device != VK_NULL_HANDLE) vkDeviceWaitIdle(s.device);
}

bool ge_gpu_backend_vulkan_ui(GeVulkanUi &ui) noexcept {
    VulkanState &s = state();
    std::lock_guard<std::recursive_mutex> guard(s.mutex);
    if (!s.present.active) return false;
    ui.instance = s.instance;
    ui.physical_device = s.physical;
    ui.device = s.device;
    ui.queue_family = s.queue_family;
    ui.queue = s.queue;
    ui.render_pass = s.present.render_pass;
    ui.image_count = std::max<std::uint32_t>(s.present.image_count, 3u);
    return true;
}

bool ge_gpu_backend_create_ui_texture(const std::uint8_t *rgba, std::uint32_t width, std::uint32_t height,
                                      GeVulkanUiTexture &texture) noexcept {
    VulkanState &s = state();
    std::lock_guard<std::recursive_mutex> guard(s.mutex);
    if (s.device == VK_NULL_HANDLE || rgba == nullptr || width == 0u || height == 0u) return false;
    GpuImage image{};
    std::string error;
    if (!create_image(s, image, width, height, 1u, VK_FORMAT_R8G8B8A8_UNORM,
                      VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT, VK_IMAGE_ASPECT_COLOR_BIT, error))
        return false;
    const VkDeviceSize bytes = static_cast<VkDeviceSize>(width) * height * 4u;
    Staging staging{};
    void *mapped = nullptr;
    VkCommandBuffer command = VK_NULL_HANDLE;
    VkCommandBufferAllocateInfo command_info{};
    command_info.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
    command_info.commandPool = s.pool;
    command_info.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
    command_info.commandBufferCount = 1u;
    VkSamplerCreateInfo sampler{};
    sampler.sType = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO;
    sampler.magFilter = VK_FILTER_NEAREST;  // texture previews: see the texels
    sampler.minFilter = VK_FILTER_NEAREST;
    sampler.addressModeU = sampler.addressModeV = sampler.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    sampler.maxLod = 1.0f;
    bool ok = create_buffer(s, bytes, VK_BUFFER_USAGE_TRANSFER_SRC_BIT,
                            VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT, staging.buffer,
                            staging.memory, &mapped, error) &&
              vkAllocateCommandBuffers(s.device, &command_info, &command) == VK_SUCCESS &&
              vkCreateSampler(s.device, &sampler, nullptr, &texture.sampler) == VK_SUCCESS;
    if (ok) {
        std::memcpy(mapped, rgba, static_cast<std::size_t>(bytes));
        VkCommandBufferBeginInfo begin{};
        begin.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
        begin.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
        vkBeginCommandBuffer(command, &begin);
        transition_image(command, image.image, image.layout, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                         VK_IMAGE_ASPECT_COLOR_BIT, 1u);
        VkBufferImageCopy region{};
        region.imageSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
        region.imageSubresource.layerCount = 1u;
        region.imageExtent = {width, height, 1u};
        vkCmdCopyBufferToImage(command, staging.buffer, image.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1u, &region);
        transition_image(command, image.image, image.layout, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
                         VK_IMAGE_ASPECT_COLOR_BIT, 1u);
        vkEndCommandBuffer(command);
        VkSubmitInfo submit{};
        submit.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
        submit.commandBufferCount = 1u;
        submit.pCommandBuffers = &command;
        ok = vkQueueSubmit(s.queue, 1u, &submit, VK_NULL_HANDLE) == VK_SUCCESS && vkQueueWaitIdle(s.queue) == VK_SUCCESS;
    }
    if (command != VK_NULL_HANDLE) vkFreeCommandBuffers(s.device, s.pool, 1u, &command);
    if (staging.buffer) vkDestroyBuffer(s.device, staging.buffer, nullptr);
    if (staging.memory) vkFreeMemory(s.device, staging.memory, nullptr);
    texture.image = image.image;
    texture.memory = image.memory;
    texture.view = image.view;
    if (!ok) {
        ge_gpu_backend_destroy_ui_texture(texture);
        return false;
    }
    return true;
}

void ge_gpu_backend_destroy_ui_texture(GeVulkanUiTexture &texture) noexcept {
    VulkanState &s = state();
    std::lock_guard<std::recursive_mutex> guard(s.mutex);
    if (s.device != VK_NULL_HANDLE) {
        vkDeviceWaitIdle(s.device);
        if (texture.sampler) vkDestroySampler(s.device, texture.sampler, nullptr);
        if (texture.view) vkDestroyImageView(s.device, texture.view, nullptr);
        if (texture.image) vkDestroyImage(s.device, texture.image, nullptr);
        if (texture.memory) vkFreeMemory(s.device, texture.memory, nullptr);
    }
    texture = GeVulkanUiTexture{};
}
const std::string &ge_gpu_backend_device_name() noexcept { return g_device_name; }
std::uint32_t ge_gpu_backend_owned_framebuffer() noexcept {
    const VulkanState &s = state();
    return s.enabled ? s.display_framebuffer : 0u;
}
std::uint32_t ge_gpu_backend_display_framebuffer() noexcept { return state().display_framebuffer; }
std::span<const std::byte> ge_gpu_backend_game_frame_rgba() noexcept {
    return state().frame_view;
}
bool ge_gpu_backend_copy_offscreen_rgba(std::span<std::byte> destination) noexcept {
    return ge_gpu_backend_copy_game_frame_rgba(destination);
}
bool ge_gpu_backend_had_frame() noexcept { return state().had_frame; }
double ge_gpu_backend_take_gpu_ms() noexcept {
    VulkanState &s = state();
    std::lock_guard<std::recursive_mutex> guard(s.mutex);
    const double ms = s.gpu_frames == 0u ? 0.0 : static_cast<double>(s.gpu_ns_total) / 1e6 / static_cast<double>(s.gpu_frames);
    s.gpu_ns_total = 0u;
    s.gpu_frames = 0u;
    return ms;
}
void ge_gpu_backend_mark_window_presented() noexcept {
    state().report.gpu_frame_presented_to_window = true;
}
GeGpuBackendReport ge_gpu_backend_report() {
    VulkanState &s = state();
    std::lock_guard<std::recursive_mutex> guard(s.mutex);
    return s.report;
}

}  // namespace spongebob

#endif
