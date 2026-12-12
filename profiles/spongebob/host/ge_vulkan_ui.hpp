#pragma once
// What the F1 menu needs to draw with Dear ImGui's Vulkan backend when the GE
// backend presents to the window itself (ge_gpu_backend_presents_directly()).

#include <vulkan/vulkan.h>

#include <cstdint>

namespace spongebob {

struct GeVulkanUi {
    VkInstance instance{};
    VkPhysicalDevice physical_device{};
    VkDevice device{};
    std::uint32_t queue_family{};
    VkQueue queue{};
    VkRenderPass render_pass{};  // the swapchain pass the menu draws in
    std::uint32_t image_count{};
};

// False when the backend does not present to the window.
[[nodiscard]] bool ge_gpu_backend_vulkan_ui(GeVulkanUi &ui) noexcept;

// A sampled RGBA8 image for the menu (texture previews), shader-read layout.
struct GeVulkanUiTexture {
    VkImage image{};
    VkDeviceMemory memory{};
    VkImageView view{};
    VkSampler sampler{};
};
[[nodiscard]] bool ge_gpu_backend_create_ui_texture(const std::uint8_t *rgba, std::uint32_t width,
                                                    std::uint32_t height, GeVulkanUiTexture &texture) noexcept;
void ge_gpu_backend_destroy_ui_texture(GeVulkanUiTexture &texture) noexcept;

}  // namespace spongebob
