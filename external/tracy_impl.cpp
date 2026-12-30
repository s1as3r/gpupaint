// ----------------------------------------------------------------------------
// tracy profiler client & volk-compatible vulkan gpu zone bridge

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#endif

#include "tracy/public/TracyClient.cpp"

#ifdef TRACY_ENABLE

#define VK_NO_PROTOTYPES
#define TRACY_VK_USE_SYMBOL_TABLE
#include <Volk/volk.h>

#include <new>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include <tracy/TracyVulkan.hpp>
#include <tracy/TracyC.h>

struct V2DProfGpuZoneC {
  uint64_t opaque[6];
};

struct V2DTracyGpuSlot {
  uint64_t magic;
  alignas(tracy::VkCtxScope) uint8_t scope_bytes[sizeof(tracy::VkCtxScope)];
};

static constexpr uint64_t V2D_TRACY_GPU_MAGIC = 0x5632444750555A4EULL;

static_assert(sizeof(V2DTracyGpuSlot) <= sizeof(V2DProfGpuZoneC),
              "V2DProfGpuZone::opaque[6] must fit V2DTracyGpuSlot");
static_assert(sizeof(tracy::SourceLocationData) ==
                  sizeof(struct ___tracy_source_location_data),
              "SourceLocationData size mismatch");
static_assert(offsetof(tracy::SourceLocationData, name) ==
                  offsetof(struct ___tracy_source_location_data, name),
              "SourceLocationData::name offset mismatch");
static_assert(offsetof(tracy::SourceLocationData, function) ==
                  offsetof(struct ___tracy_source_location_data, function),
              "SourceLocationData::function offset mismatch");
static_assert(offsetof(tracy::SourceLocationData, file) ==
                  offsetof(struct ___tracy_source_location_data, file),
              "SourceLocationData::file offset mismatch");
static_assert(offsetof(tracy::SourceLocationData, line) ==
                  offsetof(struct ___tracy_source_location_data, line),
              "SourceLocationData::line offset mismatch");
static_assert(offsetof(tracy::SourceLocationData, color) ==
                  offsetof(struct ___tracy_source_location_data, color),
              "SourceLocationData::color offset mismatch");

extern "C" {

void *v2d_prof_vk_create(VkInstance instance, VkPhysicalDevice gpu,
                         VkDevice device, VkQueue queue, VkCommandBuffer cmdbuf,
                         PFN_vkGetInstanceProcAddr get_inst_proc,
                         PFN_vkGetDeviceProcAddr get_dev_proc,
                         const char *ctx_name) {
  tracy::VkCtx *ctx = tracy::CreateVkContext(
      instance, gpu, device, queue, cmdbuf, get_inst_proc, get_dev_proc);
  if (ctx && ctx_name && ctx_name[0]) {
    ctx->Name(ctx_name, (uint16_t)strlen(ctx_name));
  }
  return (void *)ctx;
}

void v2d_prof_vk_destroy(void *vk_ctx) {
  if (!vk_ctx) {
    return;
  }
  tracy::DestroyVkContext((tracy::VkCtx *)vk_ctx);
}

void v2d_prof_vk_collect(void *vk_ctx, VkCommandBuffer cmdbuf) {
  if (!vk_ctx) {
    return;
  }
  ((tracy::VkCtx *)vk_ctx)->Collect(cmdbuf);
}

void v2d_prof_vk_zone_begin(
    void *vk_ctx, V2DProfGpuZoneC *zone, VkCommandBuffer cmdbuf,
    const struct ___tracy_source_location_data *srcloc) {
  if (!zone) {
    return;
  }
  V2DTracyGpuSlot *slot = (V2DTracyGpuSlot *)zone;
  if (!vk_ctx || !srcloc) {
    slot->magic = 0;
    return;
  }
  slot->magic = V2D_TRACY_GPU_MAGIC;
  new (slot->scope_bytes) tracy::VkCtxScope(
      (tracy::VkCtx *)vk_ctx, (const tracy::SourceLocationData *)srcloc, cmdbuf,
      true);
}

void v2d_prof_vk_zone_end(V2DProfGpuZoneC *zone) {
  if (!zone) {
    return;
  }
  V2DTracyGpuSlot *slot = (V2DTracyGpuSlot *)zone;
  if (slot->magic == V2D_TRACY_GPU_MAGIC) {
    ((tracy::VkCtxScope *)slot->scope_bytes)->~VkCtxScope();
    slot->magic = 0;
  }
}

} // extern "C"

#endif // TRACY_ENABLE
