#include <float.h>
#include <stdlib.h>
#include <v2d/engine.h>

#include <log.c>

#define INITIAL_WIDTH 1280
#define INITIAL_HEIGHT 840

#define PAINT_CANVAS_W 1920u
#define PAINT_CANVAS_H 1080u
#define PAINT_UNDO_CAPACITY 32u
#define PAINT_MAX_GPU_CMDS 16u

typedef enum PaintTool {
  PaintTool_Brush = 0,
  PaintTool_Eraser = 1,
} PaintTool;

typedef struct PaintPushConstants {
  Vec2f32 prev_pos;
  Vec2f32 curr_pos;
  V2DColor color;
  f32 radius;
  u32 mode;
  u32 canvas_w;
  u32 canvas_h;
} PaintPushConstants;

static_assert(sizeof(PaintPushConstants) < 128,
              "PaintPushConstants must be less than 128 bytes");

typedef enum PaintGpuCmdKind {
  PaintGpuCmdKind_Clear = 0,
  PaintGpuCmdKind_Copy = 1,
  PaintGpuCmdKind_Brush = 2,
} PaintGpuCmdKind;

typedef struct PaintGpuCmd {
  PaintGpuCmdKind kind;
  u32 src_idx;
  u32 dst_idx;
  PaintPushConstants pc;
} PaintGpuCmd;

typedef struct PaintState {
  // ring buffer of RGB8 canvas textures + stop signs
  V2DTexture canvases[PAINT_UNDO_CAPACITY];
  VkDescriptorSet storage_sets[PAINT_UNDO_CAPACITY];
  u32 active_idx;
  u32 start_idx;
  u32 end_idx;

  // vuklan compute pipeline objects
  VkDescriptorSetLayout desc_layout;
  VkDescriptorPool desc_pool;
  VkPipelineLayout pipe_layout;
  VkPipeline compute_pipe;
  bool gpu_ready;

  // per-frame queued gpu compute/transfer cmds
  PaintGpuCmd gpu_cmds[PAINT_MAX_GPU_CMDS];
  u32 gpu_cmd_count;
  u64 total_dispatches;

  // backdrop texture
  V2DTexture checker_light_tex;

  // view camera
  V2DCamera camera;
  bool has_fit_init;
  bool pan_active;
  Vec2f32 pan_start_mouse;
  Vec2f32 pan_start_target;

  // brush & tool settings
  PaintTool tool;
  V2DColor brush_color;
  f32 brush_radius;

  bool show_ui;

  // active stroke tracking
  bool stroke_active;
  bool stroke_snapshot_taken;
  u8 stroke_button;
  PaintTool stroke_tool;
  Vec2f32 prev_canvas_pos;
  f32 last_dispatch_radius;
  bool has_last_paint_pos;
  Vec2f32 last_paint_pos;
} PaintState;

global PaintState g_paint = {0};

static inline void paint_queue_cmd(PaintGpuCmd cmd) {
  if (g_paint.gpu_cmd_count < PAINT_MAX_GPU_CMDS) {
    g_paint.gpu_cmds[g_paint.gpu_cmd_count++] = cmd;
  }
}

static inline bool paint_can_undo(void) {
  return g_paint.active_idx != g_paint.start_idx;
}

static inline bool paint_can_redo(void) {
  return g_paint.active_idx != g_paint.end_idx;
}

static inline u32 paint_undo_count(void) {
  return (g_paint.active_idx + PAINT_UNDO_CAPACITY - g_paint.start_idx) %
         PAINT_UNDO_CAPACITY;
}

static inline u32 paint_redo_count(void) {
  return (g_paint.end_idx + PAINT_UNDO_CAPACITY - g_paint.active_idx) %
         PAINT_UNDO_CAPACITY;
}

void paint_push_undo_slot(bool copy_current) {
  u32 prev = g_paint.active_idx;
  u32 next = (prev + 1u) % PAINT_UNDO_CAPACITY;
  if (next == g_paint.start_idx) {
    g_paint.start_idx = (g_paint.start_idx + 1u) % PAINT_UNDO_CAPACITY;
  }
  g_paint.active_idx = next;
  g_paint.end_idx = next;

  PaintGpuCmd cmd = {
      .kind = copy_current ? PaintGpuCmdKind_Copy : PaintGpuCmdKind_Clear,
      .src_idx = prev,
      .dst_idx = next,
  };
  paint_queue_cmd(cmd);
}

void paint_undo(void) {
  if (g_paint.stroke_active || !paint_can_undo()) {
    log_debug("[paint] cannot undo");
    return;
  }
  g_paint.active_idx =
      (g_paint.active_idx + PAINT_UNDO_CAPACITY - 1u) % PAINT_UNDO_CAPACITY;
}

void paint_redo(void) {
  if (g_paint.stroke_active || !paint_can_redo()) {
    log_debug("[paint] cannot redo");
    return;
  }
  g_paint.active_idx = (g_paint.active_idx + 1u) % PAINT_UNDO_CAPACITY;
}

void paint_clear_canvas(void) {
  if (g_paint.stroke_active) {
    g_paint.stroke_active = false;
    g_paint.stroke_snapshot_taken = false;
  }
  paint_push_undo_slot(false);
}

void paint_fit_view(Vec2f32 win) {
  f32 panel_w = g_paint.show_ui ? 290.0f : 0.0f;
  f32 pad = 36.0f;
  f32 avail_w = max(win.x - panel_w - pad * 2.0f, 120.0f);
  f32 avail_h = max(win.y - pad * 2.0f, 120.0f);
  f32 zoom = min(avail_w / (f32)PAINT_CANVAS_W, avail_h / (f32)PAINT_CANVAS_H);

  g_paint.camera.target =
      v2f32((f32)PAINT_CANVAS_W * 0.5f, (f32)PAINT_CANVAS_H * 0.5f);
  g_paint.camera.offset =
      v2f32(panel_w + (win.x - panel_w) * 0.5f, win.y * 0.5f);
  g_paint.camera.rotation = 0.0f;
  g_paint.camera.zoom = clamp(zoom, 0.1f, 32.0f);
}

void paint_reset_view_100(Vec2f32 win) {
  f32 panel_w = g_paint.show_ui ? 290.0f : 0.0f;
  g_paint.camera.target =
      v2f32((f32)PAINT_CANVAS_W * 0.5f, (f32)PAINT_CANVAS_H * 0.5f);
  g_paint.camera.offset =
      v2f32(panel_w + (win.x - panel_w) * 0.5f, win.y * 0.5f);
  g_paint.camera.rotation = 0.0f;
  g_paint.camera.zoom = 1.0f;
}

V2DTexture paint_build_checker_texture(u8 r0, u8 g0, u8 b0, u8 r1, u8 g1,
                                       u8 b1) {
  const u32 cw = PAINT_CANVAS_W / 16u;
  const u32 ch = PAINT_CANVAS_H / 16u;
  Temp scratch = scratch_begin(0, 0);
  u8 *px = push_array(scratch.arena, u8, (u64)cw * (u64)ch * 4);
  for (u32 y = 0; y < ch; y += 1) {
    for (u32 x = 0; x < cw; x += 1) {
      bool odd = ((x + y) & 1) != 0;
      u32 idx = (y * cw + x) * 4u;
      px[idx + 0] = odd ? r1 : r0;
      px[idx + 1] = odd ? g1 : g0;
      px[idx + 2] = odd ? b1 : b0;
      px[idx + 3] = 255u;
    }
  }
  V2DTexture tex = v2d_texture_create(px, cw, ch, V2D_FILTER_NEAREST);
  scratch_end(scratch);
  return tex;
}

bool paint_create_compute_pipeline(void) {
  V2DVulkanContext ctx = v2d_get_vulkan_context();
  Temp scratch = scratch_begin(0, 0);
  Str8 cs_entry = s("cs_paint");
  Str8 slang_path = s("src/shaders/brush.slang");
  Str8 spv_path = str8f(scratch.arena, "%sbrush.spv", SDL_GetBasePath());
  log_debug("[paint] loading brush shader");
  log_debug("[paint]\tslang = %s | spv = %s | entry = %s",
            (char *)slang_path.str, (char *)spv_path.str, (char *)cs_entry.str);
  Str8 spv = v2d_shader_load_compute_spirv(scratch.arena, slang_path, spv_path,
                                           cs_entry);
  if (spv.size == 0 || (spv.size % 4) != 0) {
    scratch_end(scratch);
    log_error("[paint] failed to load/compile brush shader | size = %llu",
              spv.size);
    return false;
  }

  VkShaderModuleCreateInfo sm_ci = {
      .sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO,
      .codeSize = (size_t)spv.size,
      .pCode = (const u32 *)spv.str,
  };
  VkShaderModule shader = VK_NULL_HANDLE;
  VkResult result = vkCreateShaderModule(ctx.device, &sm_ci, NULL, &shader);
  scratch_end(scratch);
  if (result != VK_SUCCESS) {
    log_error("[paint] failed to create shader module");
    return false;
  }

  VkPipelineShaderStageCreateInfo stage_ci = {
      .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
      .stage = VK_SHADER_STAGE_COMPUTE_BIT,
      .module = shader,
      .pName = (const char *)cs_entry.str,
  };
  VkComputePipelineCreateInfo pipe_ci = {
      .sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO,
      .stage = stage_ci,
      .layout = g_paint.pipe_layout,
  };

  VkPipeline compute_pipe = VK_NULL_HANDLE;
  result = vkCreateComputePipelines(ctx.device, VK_NULL_HANDLE, 1, &pipe_ci,
                                    NULL, &compute_pipe);
  vkDestroyShaderModule(ctx.device, shader, NULL);
  if (result != VK_SUCCESS) {
    log_error("[paint] failed to create compute pipeline");
    return false;
  }

  if (g_paint.compute_pipe) {
    vkDestroyPipeline(ctx.device, g_paint.compute_pipe, NULL);
  }
  g_paint.compute_pipe = compute_pipe;
  return true;
}

void paint_cmd_prepare_layout(VkCommandBuffer cmd, V2DTexture *tex,
                              VkImageLayout target_layout,
                              VkPipelineStageFlags2 dst_stage,
                              VkAccessFlags2 dst_access) {
  VkPipelineStageFlags2 src_stage = VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT |
                                    VK_PIPELINE_STAGE_2_ALL_TRANSFER_BIT |
                                    VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT;
  VkAccessFlags2 src_access =
      VK_ACCESS_2_SHADER_STORAGE_READ_BIT |
      VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT | VK_ACCESS_2_TRANSFER_READ_BIT |
      VK_ACCESS_2_TRANSFER_WRITE_BIT | VK_ACCESS_2_SHADER_SAMPLED_READ_BIT;

  if (tex->current_layout == target_layout) {
    VkImageMemoryBarrier2 barrier = {
        .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2,
        .srcStageMask = src_stage,
        .srcAccessMask = src_access,
        .dstStageMask = dst_stage,
        .dstAccessMask = dst_access,
        .oldLayout = target_layout,
        .newLayout = target_layout,
        .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
        .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
        .image = tex->image,
        .subresourceRange = {.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT,
                             .baseMipLevel = 0,
                             .levelCount = 1,
                             .baseArrayLayer = 0,
                             .layerCount = 1}};
    VkDependencyInfo dep = {.sType = VK_STRUCTURE_TYPE_DEPENDENCY_INFO,
                            .imageMemoryBarrierCount = 1,
                            .pImageMemoryBarriers = &barrier};
    vkCmdPipelineBarrier2(cmd, &dep);
    return;
  }

  v2d_transition_image(cmd, tex->image, tex->current_layout, target_layout,
                       src_stage, src_access, dst_stage, dst_access);
  tex->current_layout = target_layout;
}

void paint_compute_cb(const V2DCustomDrawContext *ctx) {
  if (!g_paint.gpu_ready || !g_paint.compute_pipe ||
      g_paint.gpu_cmd_count == 0u) {
    return;
  }

  VkCommandBuffer cmd = ctx->cmd;
  for (u32 i = 0; i < g_paint.gpu_cmd_count; ++i) {
    const PaintGpuCmd *c = &g_paint.gpu_cmds[i];
    if (c->kind == PaintGpuCmdKind_Clear) {
      V2DTexture *dst = &g_paint.canvases[c->dst_idx];
      paint_cmd_prepare_layout(cmd, dst, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                               VK_PIPELINE_STAGE_2_ALL_TRANSFER_BIT,
                               VK_ACCESS_2_TRANSFER_WRITE_BIT);
      VkClearColorValue zero = {.float32 = {0.0f, 0.0f, 0.0f, 0.0f}};
      VkImageSubresourceRange range = {
          .aspectMask = VK_IMAGE_ASPECT_COLOR_BIT,
          .baseMipLevel = 0,
          .levelCount = 1,
          .baseArrayLayer = 0,
          .layerCount = 1,
      };
      vkCmdClearColorImage(cmd, dst->image,
                           VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, &zero, 1,
                           &range);
    } else if (c->kind == PaintGpuCmdKind_Copy) {
      V2DTexture *src = &g_paint.canvases[c->src_idx];
      V2DTexture *dst = &g_paint.canvases[c->dst_idx];
      paint_cmd_prepare_layout(cmd, src, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                               VK_PIPELINE_STAGE_2_ALL_TRANSFER_BIT,
                               VK_ACCESS_2_TRANSFER_READ_BIT);
      paint_cmd_prepare_layout(cmd, dst, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                               VK_PIPELINE_STAGE_2_ALL_TRANSFER_BIT,
                               VK_ACCESS_2_TRANSFER_WRITE_BIT);
      VkImageCopy region = {
          .srcSubresource =
              {
                  .aspectMask = VK_IMAGE_ASPECT_COLOR_BIT,
                  .layerCount = 1,
              },
          .dstSubresource =
              {
                  .aspectMask = VK_IMAGE_ASPECT_COLOR_BIT,
                  .layerCount = 1,
              },
          .extent = {PAINT_CANVAS_W, PAINT_CANVAS_H, 1},
      };
      vkCmdCopyImage(cmd, src->image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                     dst->image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1,
                     &region);
    } else if (c->kind == PaintGpuCmdKind_Brush) {
      V2DTexture *dst = &g_paint.canvases[c->dst_idx];
      paint_cmd_prepare_layout(cmd, dst, VK_IMAGE_LAYOUT_GENERAL,
                               VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT,
                               VK_ACCESS_2_SHADER_STORAGE_READ_BIT |
                                   VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT);

      u32 base_idx =
          (c->dst_idx + PAINT_UNDO_CAPACITY - 1) % PAINT_UNDO_CAPACITY;

      paint_cmd_prepare_layout(cmd, &g_paint.canvases[base_idx],
                               VK_IMAGE_LAYOUT_GENERAL,
                               VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT,
                               VK_ACCESS_2_SHADER_STORAGE_READ_BIT);

      vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE,
                        g_paint.compute_pipe);
      vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE,
                              g_paint.pipe_layout, 0, 1,
                              &g_paint.storage_sets[c->dst_idx], 0, NULL);
      vkCmdPushConstants(cmd, g_paint.pipe_layout, VK_SHADER_STAGE_COMPUTE_BIT,
                         0, sizeof(PaintPushConstants), &c->pc);
      vkCmdDispatch(cmd, (PAINT_CANVAS_W + 7u) / 8u, (PAINT_CANVAS_H + 7u) / 8u,
                    1u);
      g_paint.total_dispatches++;
    }
  }

  for (u32 i = 0; i < PAINT_UNDO_CAPACITY; ++i) {
    if (g_paint.canvases[i].current_layout !=
        VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL) {
      paint_cmd_prepare_layout(cmd, &g_paint.canvases[i],
                               VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
                               VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT,
                               VK_ACCESS_2_SHADER_SAMPLED_READ_BIT);
    }
  }

  g_paint.gpu_cmd_count = 0u;
}

bool paint_segment_overlaps_canvas(Vec2f32 a, Vec2f32 b, f32 margin) {
  f32 min_x = min(a.x, b.x) - margin;
  f32 max_x = max(a.x, b.x) + margin;
  f32 min_y = min(a.y, b.y) - margin;
  f32 max_y = max(a.y, b.y) + margin;
  return (max_x >= 0.0f && min_x <= (f32)PAINT_CANVAS_W && max_y >= 0.0f &&
          min_y <= (f32)PAINT_CANVAS_H);
}

void paint_queue_brush_segment(Vec2f32 a, Vec2f32 b, PaintTool tool) {
  PaintGpuCmd cmd = {0};
  cmd.kind = PaintGpuCmdKind_Brush;
  cmd.dst_idx = g_paint.active_idx;
  cmd.pc.prev_pos = a;
  cmd.pc.curr_pos = b;
  cmd.pc.color = g_paint.brush_color;
  cmd.pc.radius = g_paint.brush_radius;
  cmd.pc.mode = (tool == PaintTool_Eraser) ? 1u : 0u;
  cmd.pc.canvas_w = PAINT_CANVAS_W;
  cmd.pc.canvas_h = PAINT_CANVAS_H;
  paint_queue_cmd(cmd);

  g_paint.last_dispatch_radius = g_paint.brush_radius;
  g_paint.has_last_paint_pos = true;
  g_paint.last_paint_pos = b;
}

void paint_init(void) {
  memset(&g_paint, 0, sizeof(g_paint));
  g_paint.tool = PaintTool_Brush;
  g_paint.brush_color = V2D_BLUE;
  g_paint.brush_radius = 12.0f;
  g_paint.show_ui = true;

  g_paint.checker_light_tex =
      paint_build_checker_texture(250, 250, 252, 224, 228, 236);

  V2DVulkanContext ctx = v2d_get_vulkan_context();

  for (u32 i = 0; i < PAINT_UNDO_CAPACITY; ++i) {
    g_paint.canvases[i] = v2d_texture_create_storage(
        PAINT_CANVAS_W, PAINT_CANVAS_H, V2D_FILTER_LINEAR);
  }

  VkDescriptorSetLayoutBinding bindings[] = {
      {
          .binding = 0, // u_canvas
          .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE,
          .descriptorCount = 1,
          .stageFlags = VK_SHADER_STAGE_COMPUTE_BIT,
      },
      {
          .binding = 1, // u_base
          .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE,
          .descriptorCount = 1,
          .stageFlags = VK_SHADER_STAGE_COMPUTE_BIT,
      },
  };
  VkDescriptorSetLayoutCreateInfo dsl_info = {
      .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO,
      .bindingCount = array_count(bindings),
      .pBindings = bindings,
  };
  if (vkCreateDescriptorSetLayout(ctx.device, &dsl_info, NULL,
                                  &g_paint.desc_layout) != VK_SUCCESS) {
    return;
  }

  VkDescriptorPoolSize pool_sz = {
      .type = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE,
      .descriptorCount = PAINT_UNDO_CAPACITY * 2,
  };
  VkDescriptorPoolCreateInfo dp_info = {
      .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO,
      .maxSets = PAINT_UNDO_CAPACITY,
      .poolSizeCount = 1,
      .pPoolSizes = &pool_sz,
  };
  if (vkCreateDescriptorPool(ctx.device, &dp_info, NULL, &g_paint.desc_pool) !=
      VK_SUCCESS) {
    return;
  }

  VkDescriptorSetLayout layouts[PAINT_UNDO_CAPACITY];
  for (u32 i = 0; i < PAINT_UNDO_CAPACITY; ++i) {
    layouts[i] = g_paint.desc_layout;
  }
  VkDescriptorSetAllocateInfo ds_alloc = {
      .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO,
      .descriptorPool = g_paint.desc_pool,
      .descriptorSetCount = PAINT_UNDO_CAPACITY,
      .pSetLayouts = layouts,
  };
  if (vkAllocateDescriptorSets(ctx.device, &ds_alloc, g_paint.storage_sets) !=
      VK_SUCCESS) {
    return;
  }

  for (u32 i = 0; i < PAINT_UNDO_CAPACITY; i += 1) {
    u32 base = (i + PAINT_UNDO_CAPACITY - 1u) % PAINT_UNDO_CAPACITY;
    VkDescriptorImageInfo infos[] = {
        {
            .imageView = g_paint.canvases[i].view,
            .imageLayout = VK_IMAGE_LAYOUT_GENERAL,
        },
        {
            .imageView = g_paint.canvases[base].view,
            .imageLayout = VK_IMAGE_LAYOUT_GENERAL,
        },
    };
    VkWriteDescriptorSet writes[] = {
        {
            .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,
            .dstSet = g_paint.storage_sets[i],
            .dstBinding = 0,
            .descriptorCount = 1,
            .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE,
            .pImageInfo = &infos[0],
        },
        {
            .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,
            .dstSet = g_paint.storage_sets[i],
            .dstBinding = 1,
            .descriptorCount = 1,
            .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE,
            .pImageInfo = &infos[1],
        },
    };
    vkUpdateDescriptorSets(ctx.device, array_count(writes), writes, 0, NULL);
  }

  VkPushConstantRange pc_range = {
      .stageFlags = VK_SHADER_STAGE_COMPUTE_BIT,
      .offset = 0,
      .size = sizeof(PaintPushConstants),
  };
  VkPipelineLayoutCreateInfo pl_info = {
      .sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO,
      .setLayoutCount = 1,
      .pSetLayouts = &g_paint.desc_layout,
      .pushConstantRangeCount = 1,
      .pPushConstantRanges = &pc_range,
  };
  if (vkCreatePipelineLayout(ctx.device, &pl_info, NULL,
                             &g_paint.pipe_layout) != VK_SUCCESS) {
    return;
  }

  if (paint_create_compute_pipeline()) {
    g_paint.gpu_ready = true;
  }
}

void paint_shutdown(void) {
  V2DVulkanContext ctx = v2d_get_vulkan_context();
  vkDeviceWaitIdle(ctx.device);

  if (g_paint.compute_pipe) {
    vkDestroyPipeline(ctx.device, g_paint.compute_pipe, NULL);
  }
  if (g_paint.pipe_layout) {
    vkDestroyPipelineLayout(ctx.device, g_paint.pipe_layout, NULL);
  }
  if (g_paint.desc_pool) {
    vkDestroyDescriptorPool(ctx.device, g_paint.desc_pool, NULL);
  }
  if (g_paint.desc_layout) {
    vkDestroyDescriptorSetLayout(ctx.device, g_paint.desc_layout, NULL);
  }

  for (u32 i = 0; i < PAINT_UNDO_CAPACITY; ++i) {
    v2d_texture_destroy(&g_paint.canvases[i]);
  }
  v2d_texture_destroy(&g_paint.checker_light_tex);
}

void paint_draw_ui(V2DFont *font, f32 dt, Vec2f32 win, Vec2f32 canvas_mouse) {
  if (!g_paint.show_ui) {
    v2d_text_draw(font, s("[tab] show tools"), v2f32(14.0f, 14.0f), 1.3f,
                  v4f32(0.85f, 0.90f, 0.98f, 0.85f));
    return;
  }

  igSetNextWindowPos((ImVec2){14.0f, 14.0f}, ImGuiCond_FirstUseEver,
                     (ImVec2){0.0f, 0.0f});
  igSetNextWindowSize((ImVec2){272.0f, max(win.y - 28.0f, 360.0f)},
                      ImGuiCond_FirstUseEver);
  if (igBegin("v2d gpu paint###paint_tools", NULL, 0)) {
    // tool jelection
    igText("Tool:");
    if (igRadioButton_Bool("brush [b]", g_paint.tool == PaintTool_Brush)) {
      g_paint.tool = PaintTool_Brush;
    }
    igSameLine(0.0f, 12.0f);
    if (igRadioButton_Bool("eraser [e]", g_paint.tool == PaintTool_Eraser)) {
      g_paint.tool = PaintTool_Eraser;
    }

    // brush sdf thingies
    igSeparator();
    igSliderFloat("radius", &g_paint.brush_radius, 1.0f, 150.0f, "%.1f px", 0);
    igSliderFloat("opacity", &g_paint.brush_color.w, 0.05f, 1.0f, "%.2f", 0);

    // color picker
    igSeparator();
    igText("color:");
    igPushItemWidth(215.0f);
    igColorEdit4("##color_edit", g_paint.brush_color.v,
                 ImGuiColorEditFlags_AlphaBar);
    igColorPicker4("##color_wheel", g_paint.brush_color.v,
                   ImGuiColorEditFlags_NoSidePreview |
                       ImGuiColorEditFlags_NoInputs |
                       ImGuiColorEditFlags_AlphaBar,
                   NULL);
    igPopItemWidth();

    // undo / redo ring buffer controls & visualizer
    igSeparator();
    igText("undo / redo ring buffer (%u slots):", PAINT_UNDO_CAPACITY);

    igBeginDisabled(!paint_can_undo() || g_paint.stroke_active);
    char undo_lbl[32];
    snprintf(undo_lbl, sizeof(undo_lbl), "undo (%u)##btn", paint_undo_count());
    if (igButton(undo_lbl, (ImVec2){120.0f, 26.0f})) {
      paint_undo();
    }
    igEndDisabled();

    igSameLine(0.0f, 8.0f);
    igBeginDisabled(!paint_can_redo() || g_paint.stroke_active);
    char redo_lbl[32];
    snprintf(redo_lbl, sizeof(redo_lbl), "redo (%u)##btn", paint_redo_count());
    if (igButton(redo_lbl, (ImVec2){120.0f, 26.0f})) {
      paint_redo();
    }
    igEndDisabled();

    if (igButton("clear canvas [c]", (ImVec2){250.0f, 24.0f})) {
      paint_clear_canvas();
    }

    {
      ImDrawList *dl = igGetWindowDrawList();
      ImVec2_c cur = igGetCursorScreenPos();
      f32 cell_w = 6.8f;
      f32 cell_h = 12.0f;
      for (u32 i = 0; i < PAINT_UNDO_CAPACITY; ++i) {
        f32 x0 = cur.x + (f32)i * (cell_w + 1.0f);
        f32 y0 = cur.y + 2.0f;
        bool is_active = (i == g_paint.active_idx);
        bool is_start = (i == g_paint.start_idx);
        bool is_end = (i == g_paint.end_idx);
        ImVec4_c col = {0.20f, 0.23f, 0.28f, 1.0f};
        if (is_active) {
          col = (ImVec4_c){0.25f, 0.85f, 1.00f, 1.0f};
        } else if (is_start || is_end) {
          col = (ImVec4_c){0.95f, 0.65f, 0.20f, 1.0f};
        }
        ImDrawList_AddRectFilled(dl, (ImVec2_c){x0, y0},
                                 (ImVec2_c){x0 + cell_w, y0 + cell_h},
                                 igGetColorU32_Vec4(col), 2.0f, 0);
      }
      igDummy((ImVec2_c){250.0f, 18.0f});
      igTextDisabled("active: %u | start: %u | end: %u", g_paint.active_idx,
                     g_paint.start_idx, g_paint.end_idx);
    }

    //  view
    igSeparator();
    if (igButton("fit [f]", (ImVec2){78.0f, 24.0f})) {
      paint_fit_view(win);
    }
    igSameLine(0.0f, 6.0f);
    if (igButton("100% [1]", (ImVec2){78.0f, 24.0f})) {
      paint_reset_view_100(win);
    }

    // compute shader & memory telemetry
    igSeparator();
    u64 vma_used = 0;
    u64 vma_budget = 0;
    u32 vma_allocs = 0;
    v2d_stat_vma(&vma_used, &vma_budget, &vma_allocs);

    f64 ring_mb = ((f64)PAINT_CANVAS_W * (f64)PAINT_CANVAS_H * 4.0 *
                   (f64)PAINT_UNDO_CAPACITY) /
                  (1024.0 * 1024.0);
    igText("canvas: %ux%u rgba8", PAINT_CANVAS_W, PAINT_CANVAS_H);
    igText("dispatch: %ux%u groups (8x8)", (PAINT_CANVAS_W + 7u) / 8u,
           (PAINT_CANVAS_H + 7u) / 8u);
    igText("ring vram: %.1f MB (%u x %.1f MB)", ring_mb, PAINT_UNDO_CAPACITY,
           ring_mb / (f64)PAINT_UNDO_CAPACITY);
    igText("vma used: %.1f MB (%u allocs)", (f64)vma_used / (1024.0 * 1024.0),
           vma_allocs);
    igText("mouse: (%.0f, %.0f) | zoom: %.0f%%", canvas_mouse.x, canvas_mouse.y,
           g_paint.camera.zoom * 100.0f);
    igText("fps: %.1f | dispatches: %llu", (dt > 0.00001f) ? (1.0f / dt) : 0.0f,
           g_paint.total_dispatches);
    // if (igButton("hot-reload compute shader", (ImVec2){248.0f, 24.0f})) {
    //   V2DVulkanContext ctx = v2d_get_vulkan_context();
    //   vkDeviceWaitIdle(ctx.device);
    //   paint_create_compute_pipeline();
    // }
    igSeparator();
    igTextDisabled(
        "[tab] hide ui\n[space+drag] pan\n[right click] eraser\n[v] vsync");
  }
  igEnd();
}

void paint_update_and_render(f32 dt, V2DFont *font) {
  Vec2f32 win = v2d_get_window_size();
  if (!g_paint.has_fit_init && win.x >= 100.0f && win.y >= 100.0f) {
    paint_fit_view(win);
    g_paint.has_fit_init = true;
  }

  if (v2d_key_pressed(SDL_SCANCODE_ESCAPE)) {
    v2d_request_close();
  }

  ImGuiIO *io = igGetIO_Nil();
  bool ctrl_down =
      v2d_key_down(SDL_SCANCODE_LCTRL) || v2d_key_down(SDL_SCANCODE_RCTRL);
  bool shift_down =
      v2d_key_down(SDL_SCANCODE_LSHIFT) || v2d_key_down(SDL_SCANCODE_RSHIFT);
  bool space_down = v2d_key_down(SDL_SCANCODE_SPACE);

  if (!io->WantTextInput) {
    if (v2d_key_pressed(SDL_SCANCODE_TAB) || v2d_key_pressed(SDL_SCANCODE_H)) {
      g_paint.show_ui = !g_paint.show_ui;
    }
    if (v2d_key_pressed(SDL_SCANCODE_B)) {
      g_paint.tool = PaintTool_Brush;
    }
    if (v2d_key_pressed(SDL_SCANCODE_E)) {
      g_paint.tool = PaintTool_Eraser;
    }
    if (v2d_key_pressed(SDL_SCANCODE_LEFTBRACKET)) {
      g_paint.brush_radius = max(1.0f, g_paint.brush_radius - 2.0f);
    }
    if (v2d_key_pressed(SDL_SCANCODE_RIGHTBRACKET)) {
      g_paint.brush_radius = min(150.0f, g_paint.brush_radius + 2.0f);
    }
    if (v2d_key_pressed(SDL_SCANCODE_F) || v2d_key_pressed(SDL_SCANCODE_0)) {
      paint_fit_view(win);
    }
    if (v2d_key_pressed(SDL_SCANCODE_1)) {
      paint_reset_view_100(win);
    }
    if (v2d_key_pressed(SDL_SCANCODE_C) && !ctrl_down) {
      paint_clear_canvas();
    }

    bool z = v2d_key_pressed(SDL_SCANCODE_Z);
    bool redo =
        v2d_key_pressed(SDL_SCANCODE_Y) || (z && ctrl_down && shift_down);
    if (z) {
      paint_undo();
    }
    if (redo) {
      paint_redo();
    }
  }

  Vec2f32 mouse_scr = v2d_mouse_pos();

  // brush size
  f32 wheel = v2d_mouse_wheel();
  if (wheel != 0.0f && !io->WantCaptureMouse) {
    if (shift_down) {
      g_paint.brush_radius =
          clamp(g_paint.brush_radius + wheel * 2.0f, 1.0f, 150.0f);
    } else {
      Vec2f32 before = v2d_screen_to_world(mouse_scr, g_paint.camera);
      f32 factor = (wheel > 0.0f) ? 1.15f : (1.0f / 1.15f);
      g_paint.camera.zoom = clamp(g_paint.camera.zoom * factor, 0.1f, 32.0f);
      Vec2f32 after = v2d_screen_to_world(mouse_scr, g_paint.camera);
      g_paint.camera.target =
          add_2f32(g_paint.camera.target, sub_2f32(before, after));
    }
  }

  // panning
  bool pan_trigger = (!g_paint.pan_active && !io->WantCaptureMouse &&
                      (v2d_mouse_pressed(SDL_BUTTON_MIDDLE) ||
                       (space_down && v2d_mouse_pressed(SDL_BUTTON_LEFT))));
  if (pan_trigger) {
    g_paint.pan_active = true;
    g_paint.pan_start_mouse = mouse_scr;
    g_paint.pan_start_target = g_paint.camera.target;
  }
  if (g_paint.pan_active) {
    Vec2f32 delta = scale_2f32(sub_2f32(mouse_scr, g_paint.pan_start_mouse),
                               1.0f / g_paint.camera.zoom);
    g_paint.camera.target = sub_2f32(g_paint.pan_start_target, delta);
    if (!v2d_mouse_down(SDL_BUTTON_MIDDLE) &&
        !(space_down && v2d_mouse_down(SDL_BUTTON_LEFT))) {
      g_paint.pan_active = false;
    }
  }

  Vec2f32 canvas_pos = v2d_screen_to_world(mouse_scr, g_paint.camera);

  // schedule gpu compute shader dispatches
  if (!g_paint.pan_active && !g_paint.stroke_active && !io->WantCaptureMouse &&
      !space_down) {
    bool left_down = v2d_mouse_pressed(SDL_BUTTON_LEFT);
    bool right_down = v2d_mouse_pressed(SDL_BUTTON_RIGHT);
    if (left_down || right_down) {
      g_paint.stroke_active = true;
      g_paint.stroke_snapshot_taken = false;
      g_paint.stroke_button =
          left_down ? (u8)SDL_BUTTON_LEFT : (u8)SDL_BUTTON_RIGHT;
      g_paint.stroke_tool = right_down ? PaintTool_Eraser : g_paint.tool;
      g_paint.prev_canvas_pos = (shift_down && g_paint.has_last_paint_pos &&
                                 g_paint.stroke_tool == PaintTool_Brush)
                                    ? g_paint.last_paint_pos
                                    : canvas_pos;
      g_paint.last_dispatch_radius = -1.0f;
    }
  }

  if (g_paint.stroke_active) {
    bool moved = (fabsf(canvas_pos.x - g_paint.prev_canvas_pos.x) > 0.001f ||
                  fabsf(canvas_pos.y - g_paint.prev_canvas_pos.y) > 0.001f);
    bool radius_changed =
        (g_paint.last_dispatch_radius != g_paint.brush_radius);
    bool need_dispatch =
        !g_paint.stroke_snapshot_taken || moved || radius_changed;

    if (need_dispatch &&
        paint_segment_overlaps_canvas(g_paint.prev_canvas_pos, canvas_pos,
                                      g_paint.brush_radius + 2.0f)) {
      if (!g_paint.stroke_snapshot_taken) {
        paint_push_undo_slot(true);
        g_paint.stroke_snapshot_taken = true;
      }
      paint_queue_brush_segment(g_paint.prev_canvas_pos, canvas_pos,
                                g_paint.stroke_tool);
    }

    g_paint.prev_canvas_pos = canvas_pos;
    if (!v2d_mouse_down(g_paint.stroke_button)) {
      g_paint.stroke_active = false;
      g_paint.stroke_snapshot_taken = false;
    }
  }

  if (g_paint.gpu_cmd_count > 0u) {
    v2d_compute_custom(paint_compute_cb, &g_paint);
  }

  // visualize the active canvas texture onto the screen
  v2d_reset_shader();
  v2d_set_blend_mode(V2D_BLEND_ALPHA);
  v2d_begin_camera(g_paint.camera);

  V2DRect canvas_rect =
      v2d_rect(0.0f, 0.0f, (f32)PAINT_CANVAS_W, (f32)PAINT_CANVAS_H);

  // drop shadow behind canvas
  v2d_draw_rect(v2f32(10.0f, 12.0f),
                v2f32((f32)PAINT_CANVAS_W, (f32)PAINT_CANVAS_H),
                v4f32(0.0f, 0.0f, 0.0f, 0.35f));

  // backdrop behind transparent canvas pixels
  v2d_draw_texture_pro(g_paint.checker_light_tex,
                       v2d_rect(0.0f, 0.0f,
                                (f32)g_paint.checker_light_tex.width,
                                (f32)g_paint.checker_light_tex.height),
                       canvas_rect, v2f32(0.0f, 0.0f), 0.0f, false, false,
                       v4f32(1.0f, 1.0f, 1.0f, 1.0f));

  // composite the active gpu canvas texture over the backdrop
  v2d_draw_texture_pro(g_paint.canvases[g_paint.active_idx], canvas_rect,
                       canvas_rect, v2f32(0.0f, 0.0f), 0.0f, false, false,
                       v4f32(1.0f, 1.0f, 1.0f, 1.0f));

  // canvas frame outline
  v2d_draw_rect_lines(v2f32(0.0f, 0.0f),
                      v2f32((f32)PAINT_CANVAS_W, (f32)PAINT_CANVAS_H),
                      2.0f / max(g_paint.camera.zoom, 0.01f),
                      v4f32(0.45f, 0.52f, 0.65f, 0.85f));
  v2d_end_camera();

  // brush cursor preview
  if (!io->WantCaptureMouse && !g_paint.pan_active) {
    f32 scr_r = max(g_paint.brush_radius * g_paint.camera.zoom, 1.5f);
    bool erasing =
        (g_paint.tool == PaintTool_Eraser) ||
        (g_paint.stroke_active && g_paint.stroke_tool == PaintTool_Eraser) ||
        v2d_mouse_down(SDL_BUTTON_RIGHT);
    Vec4f32 inner_col = erasing ? v4f32(1.0f, 0.35f, 0.35f, 0.90f)
                                : v4f32(1.0f, 1.0f, 1.0f, 0.90f);
    Vec4f32 outer_col = v4f32(0.05f, 0.06f, 0.08f, 0.75f);

    v2d_draw_circle_lines(mouse_scr, scr_r + 1.0f, 1.5f, outer_col);
    v2d_draw_circle_lines(mouse_scr, scr_r, 1.2f, inner_col);
  }

  paint_draw_ui(font, dt, win, canvas_pos);
}

int main(int argc, char *argv[]) {
  bace_os_state_init();
  log_set_level(LOG_TRACE);

  log_info("[paint] shader exists = %d",
           file_path_exists(s("src/shaders/brush.slang")));

  log_info("[paint] argc = %d", argc);
  for (i32 i = 0; i < argc; i += 1) {
    log_info("\t argv[%d] = %s", i, argv[i]);
  }
  if (!v2d_init(s("gpupaint"), INITIAL_WIDTH, INITIAL_HEIGHT)) {
    log_error("[paint] v2d init failed");
    return EXIT_FAILURE;
  }
  log_info("[paint] created instance with width = %d, height = %d",
           INITIAL_WIDTH, INITIAL_HEIGHT);

  paint_init();
  log_info("[paint] init done");

  Str8 font_path = s("C:/Windows/Fonts/times.ttf");
  if (argc == 2) {
    font_path = str8_cstring(argv[1]);
  }
  V2DFont font = v2d_font_load(font_path, 16.0f);

  log_info("[v2d] started main loop");
  while (!v2d_should_close()) {
    if (v2d_key_pressed(SDL_SCANCODE_V)) {
      v2d_set_vsync(!v2d_get_vsync());
      log_info("[paint] vsync: %s", v2d_get_vsync() ? "on" : "off");
    }
    f32 dt = v2d_begin_frame((Vec4f32){{0.0f, 0.0f, 0.0f, 1.0f}});
    {
      paint_update_and_render(dt, &font); //
    }
    v2d_end_frame();
  }

  paint_shutdown();
  v2d_font_free(&font);
  v2d_shutdown();

  return EXIT_SUCCESS;
}
