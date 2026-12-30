// ----------------------------------------------------------------------------
// external/vma_impl.cpp
// c++ translation unit for vma, imgui and slang util

#define VMA_IMPLEMENTATION
#define VMA_STATIC_VULKAN_FUNCTIONS 0
#define VMA_DYNAMIC_VULKAN_FUNCTIONS 1

#include <Volk/volk.h>
#include <vma/vk_mem_alloc.h>

#include <SDL3/SDL.h>
#include <imgui.h>
#include <imgui_impl_sdl3.h>
#include <imgui_impl_vulkan.h>

extern "C" {

bool v2d_imgui_sdl3_init_for_vulkan(SDL_Window *window) {
  return ImGui_ImplSDL3_InitForVulkan(window);
}

void v2d_imgui_sdl3_shutdown(void) { ImGui_ImplSDL3_Shutdown(); }

void v2d_imgui_sdl3_new_frame(void) { ImGui_ImplSDL3_NewFrame(); }

bool v2d_imgui_sdl3_process_event(const SDL_Event *event) {
  return ImGui_ImplSDL3_ProcessEvent(event);
}

typedef struct V2DImGuiVulkanInitInfo {
  uint32_t api_version;
  VkInstance instance;
  VkPhysicalDevice physical_device;
  VkDevice device;
  uint32_t queue_family;
  VkQueue queue;
  VkDescriptorPool descriptor_pool;
  uint32_t min_image_count;
  uint32_t image_count;
  VkFormat color_format;
} V2DImGuiVulkanInitInfo;

bool v2d_imgui_vulkan_init(const V2DImGuiVulkanInitInfo *cfg) {
  ImGui_ImplVulkan_InitInfo info = {};
  info.ApiVersion = cfg->api_version;
  info.Instance = cfg->instance;
  info.PhysicalDevice = cfg->physical_device;
  info.Device = cfg->device;
  info.QueueFamily = cfg->queue_family;
  info.Queue = cfg->queue;
  info.DescriptorPool = cfg->descriptor_pool;
  info.MinImageCount = cfg->min_image_count;
  info.ImageCount = cfg->image_count;
  info.UseDynamicRendering = true;
  info.PipelineInfoMain.MSAASamples = VK_SAMPLE_COUNT_1_BIT;
  info.PipelineInfoMain.PipelineRenderingCreateInfo.sType =
      VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO_KHR;
  info.PipelineInfoMain.PipelineRenderingCreateInfo.colorAttachmentCount = 1;
  info.PipelineInfoMain.PipelineRenderingCreateInfo.pColorAttachmentFormats =
      &cfg->color_format;
  return ImGui_ImplVulkan_Init(&info);
}

void v2d_imgui_vulkan_shutdown(void) { ImGui_ImplVulkan_Shutdown(); }

void v2d_imgui_vulkan_new_frame(void) { ImGui_ImplVulkan_NewFrame(); }

void v2d_imgui_vulkan_render_draw_data(ImDrawData *draw_data,
                                       VkCommandBuffer command_buffer,
                                       VkPipeline pipeline) {
  ImGui_ImplVulkan_RenderDrawData(draw_data, command_buffer, pipeline);
}

void v2d_imgui_vulkan_set_min_image_count(uint32_t min_image_count) {
  ImGui_ImplVulkan_SetMinImageCount(min_image_count);
}

bool v2d_imgui_vulkan_load_functions(
    uint32_t api_version,
    PFN_vkVoidFunction (*loader_func)(const char *function_name,
                                      void *user_data),
    void *user_data) {
  return ImGui_ImplVulkan_LoadFunctions(api_version, loader_func, user_data);
}
}

#if defined(V2D_ENABLE_SLANG_API) && V2D_ENABLE_SLANG_API
#include "../v2d/src/v2d_slang_compiler.hpp"

extern "C" bool
v2d_slang_api_compile(const char *source_code, const char *source_name,
                      const char *vs_entry, const char *fs_entry,
                      unsigned char **out_spirv, size_t *out_size) {
  return v2d_slang_compile_to_spirv(source_code, source_name, vs_entry,
                                    fs_entry, out_spirv, out_size);
}

extern "C" bool v2d_slang_api_compile_compute(const char *source_code,
                                              const char *source_name,
                                              const char *cs_entry,
                                              unsigned char **out_spirv,
                                              size_t *out_size) {
  return v2d_slang_compile_compute_to_spirv(source_code, source_name, cs_entry,
                                            out_spirv, out_size);
}
#else
#include <stddef.h>
extern "C" bool
v2d_slang_api_compile(const char *source_code, const char *source_name,
                      const char *vs_entry, const char *fs_entry,
                      unsigned char **out_spirv, size_t *out_size) {
  (void)source_code;
  (void)source_name;
  (void)vs_entry;
  (void)fs_entry;
  *out_spirv = nullptr;
  *out_size = 0;
  return false;
}
extern "C" bool v2d_slang_api_compile_compute(const char *source_code,
                                              const char *source_name,
                                              const char *cs_entry,
                                              unsigned char **out_spirv,
                                              size_t *out_size) {
  (void)source_code;
  (void)source_name;
  (void)cs_entry;
  *out_spirv = nullptr;
  *out_size = 0;
  return false;
}
#endif
