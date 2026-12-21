/*
 * Copyright © 2026 PANVK-G720 Contributors
 * SPDX-License-Identifier: MIT
 *
 * Phase 4 real-hardware Android WSI / AHardwareBuffer / MediaTek Gralloc4 AFBC
 * + Live On-Screen ASurfaceControl Presentation suite for Mali-G720 PanVK kbase.
 */

#include "phase4_wsi_tests.h"
#include "smoke_shaders.h"

#include <android/hardware_buffer.h>
#include <android/rect.h>
#include <dlfcn.h>
#include <inttypes.h>
#include <math.h>
#include <poll.h>
#include <pthread.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

/*
 * Explicit pure-C declarations for Android NDK SurfaceControl APIs (API 29+,
 * libandroid.so). Avoids including <android/surface_control.h>, which in NDK
 * r27 (e.g. GitHub Actions preinstalled NDK 27.3) had an unguarded C++
 * `const ARect&` parameter in ASurfaceTransaction_setGeometry().
 */
typedef struct ASurfaceControl ASurfaceControl;
typedef struct ASurfaceTransaction ASurfaceTransaction;

enum {
   ASURFACE_TRANSACTION_VISIBILITY_HIDE = 0,
   ASURFACE_TRANSACTION_VISIBILITY_SHOW = 1,
};

enum {
   ASURFACE_TRANSACTION_TRANSPARENCY_TRANSPARENT = 0,
   ASURFACE_TRANSACTION_TRANSPARENCY_TRANSLUCENT = 1,
   ASURFACE_TRANSACTION_TRANSPARENCY_OPAQUE = 2,
};

extern ASurfaceControl *ASurfaceControl_createFromWindow(
   ANativeWindow *parent, const char *debug_name);
extern void ASurfaceControl_release(ASurfaceControl *surface_control);
extern ASurfaceTransaction *ASurfaceTransaction_create(void);
extern void ASurfaceTransaction_delete(ASurfaceTransaction *transaction);
extern void ASurfaceTransaction_apply(ASurfaceTransaction *transaction);
extern void ASurfaceTransaction_reparent(ASurfaceTransaction *transaction,
                                         ASurfaceControl *surface_control,
                                         ASurfaceControl *new_parent);
extern void ASurfaceTransaction_setVisibility(ASurfaceTransaction *transaction,
                                              ASurfaceControl *surface_control,
                                              int8_t visibility);
extern void ASurfaceTransaction_setBufferTransparency(
   ASurfaceTransaction *transaction, ASurfaceControl *surface_control,
   int8_t transparency);
extern void ASurfaceTransaction_setGeometry(ASurfaceTransaction *transaction,
                                            ASurfaceControl *surface_control,
                                            const ARect *source,
                                            const ARect *destination,
                                            int32_t transform);
extern void ASurfaceTransaction_setBuffer(ASurfaceTransaction *transaction,
                                          ASurfaceControl *surface_control,
                                          AHardwareBuffer *buffer,
                                          int acquire_fence_fd);

/* =========================================================================
 * VK_ANDROID_native_buffer ABI definitions (AOSP / Mesa spec v11)
 * ========================================================================= */
#define VK_STRUCTURE_TYPE_NATIVE_BUFFER_ANDROID ((VkStructureType)1000010000)

typedef struct native_handle {
   int version;
   int numFds;
   int numInts;
   int data[];
} native_handle_t;

typedef struct {
   uint64_t consumer;
   uint64_t producer;
} VkNativeBufferUsage2ANDROID;

typedef struct {
   VkStructureType sType;
   const void *pNext;
   const native_handle_t *handle;
   int stride;
   int format;
   int usage;
   VkNativeBufferUsage2ANDROID usage2;
   uint64_t usage3;
   struct AHardwareBuffer *ahb;
} VkNativeBufferANDROID;

typedef VkFlags VkSwapchainImageUsageFlagsANDROID;

typedef VkResult(VKAPI_PTR *PFN_vkGetSwapchainGrallocUsage2ANDROID)(
   VkDevice device, VkFormat format, VkImageUsageFlags imageUsage,
   VkSwapchainImageUsageFlagsANDROID swapchainImageUsage,
   uint64_t *grallocConsumerUsage, uint64_t *grallocProducerUsage);

typedef VkResult(VKAPI_PTR *PFN_vkAcquireImageANDROID)(
   VkDevice device, VkImage image, int nativeFenceFd, VkSemaphore semaphore,
   VkFence fence);

typedef VkResult(VKAPI_PTR *PFN_vkQueueSignalReleaseImageANDROID)(
   VkQueue queue, uint32_t waitSemaphoreCount,
   const VkSemaphore *pWaitSemaphores, VkImage image, int *pNativeFenceFd);

typedef const native_handle_t *(*PFN_AHardwareBuffer_getNativeHandle)(
   const AHardwareBuffer *buffer);

/* =========================================================================
 * Persistent ASurfaceControl so the final presented AFBC frame remains
 * visible on screen after the automated Vulkan suite completes teardown.
 * ========================================================================= */
static pthread_mutex_t g_sc_lock = PTHREAD_MUTEX_INITIALIZER;
static ASurfaceControl *g_surface_control = NULL;

void
phase4_release_surface_control(void)
{
   pthread_mutex_lock(&g_sc_lock);
   if (g_surface_control) {
      ASurfaceTransaction *tx = ASurfaceTransaction_create();
      if (tx) {
         ASurfaceTransaction_reparent(tx, g_surface_control, NULL);
         ASurfaceTransaction_apply(tx);
         ASurfaceTransaction_delete(tx);
      }
      ASurfaceControl_release(g_surface_control);
      g_surface_control = NULL;
   }
   pthread_mutex_unlock(&g_sc_lock);
}

/* =========================================================================
 * Device dispatch table for Phase 4 tests
 * ========================================================================= */
struct p4_ctx {
   const struct smoke_phase4_env *env;
   VkDevice dev;
   VkQueue queue;
   VkCommandPool cmd_pool;
   PFN_AHardwareBuffer_getNativeHandle get_native_handle;

   PFN_vkAllocateMemory AllocateMemory;
   PFN_vkFreeMemory FreeMemory;
   PFN_vkMapMemory MapMemory;
   PFN_vkUnmapMemory UnmapMemory;
   PFN_vkCreateBuffer CreateBuffer;
   PFN_vkDestroyBuffer DestroyBuffer;
   PFN_vkGetBufferMemoryRequirements GetBufferMemoryRequirements;
   PFN_vkBindBufferMemory BindBufferMemory;
   PFN_vkCreateImage CreateImage;
   PFN_vkDestroyImage DestroyImage;
   PFN_vkGetImageMemoryRequirements GetImageMemoryRequirements;
   PFN_vkBindImageMemory BindImageMemory;
   PFN_vkCreateImageView CreateImageView;
   PFN_vkDestroyImageView DestroyImageView;
   PFN_vkCreateShaderModule CreateShaderModule;
   PFN_vkDestroyShaderModule DestroyShaderModule;
   PFN_vkCreatePipelineLayout CreatePipelineLayout;
   PFN_vkDestroyPipelineLayout DestroyPipelineLayout;
   PFN_vkCreateRenderPass CreateRenderPass;
   PFN_vkDestroyRenderPass DestroyRenderPass;
   PFN_vkCreateFramebuffer CreateFramebuffer;
   PFN_vkDestroyFramebuffer DestroyFramebuffer;
   PFN_vkCreateGraphicsPipelines CreateGraphicsPipelines;
   PFN_vkDestroyPipeline DestroyPipeline;
   PFN_vkCreateCommandPool CreateCommandPool;
   PFN_vkDestroyCommandPool DestroyCommandPool;
   PFN_vkAllocateCommandBuffers AllocateCommandBuffers;
   PFN_vkFreeCommandBuffers FreeCommandBuffers;
   PFN_vkResetCommandBuffer ResetCommandBuffer;
   PFN_vkBeginCommandBuffer BeginCommandBuffer;
   PFN_vkEndCommandBuffer EndCommandBuffer;
   PFN_vkCmdBeginRenderPass CmdBeginRenderPass;
   PFN_vkCmdEndRenderPass CmdEndRenderPass;
   PFN_vkCmdBindPipeline CmdBindPipeline;
   PFN_vkCmdSetViewport CmdSetViewport;
   PFN_vkCmdSetScissor CmdSetScissor;
   PFN_vkCmdPushConstants CmdPushConstants;
   PFN_vkCmdDraw CmdDraw;
   PFN_vkCmdPipelineBarrier CmdPipelineBarrier;
   PFN_vkCmdCopyImageToBuffer CmdCopyImageToBuffer;
   PFN_vkQueueSubmit QueueSubmit;
   PFN_vkQueueWaitIdle QueueWaitIdle;
   PFN_vkCreateFence CreateFence;
   PFN_vkDestroyFence DestroyFence;
   PFN_vkWaitForFences WaitForFences;
   PFN_vkResetFences ResetFences;
   PFN_vkCreateSemaphore CreateSemaphore;
   PFN_vkDestroySemaphore DestroySemaphore;
   PFN_vkGetAndroidHardwareBufferPropertiesANDROID GetAHBProps;
   PFN_vkGetSwapchainGrallocUsage2ANDROID GetSwapchainGrallocUsage2;
   PFN_vkAcquireImageANDROID AcquireImage;
   PFN_vkQueueSignalReleaseImageANDROID QueueSignalReleaseImage;
};

#define LOAD_P4(field, name)                                                   \
   do {                                                                        \
      c->field = (PFN_##name)env->get_dev_proc(c->dev, #name);                 \
      if (!c->field) {                                                         \
         env->logf(env->log_ctx, "  [FAIL] missing device proc %s\n", #name);  \
         (*env->failed)++;                                                     \
         return false;                                                         \
      }                                                                        \
   } while (0)

static bool
p4_init(struct p4_ctx *c, const struct smoke_phase4_env *env)
{
   memset(c, 0, sizeof(*c));
   c->env = env;
   c->dev = env->device;
   c->queue = env->queue;
   c->get_native_handle = (PFN_AHardwareBuffer_getNativeHandle)dlsym(
      RTLD_DEFAULT, "AHardwareBuffer_getNativeHandle");

   LOAD_P4(AllocateMemory, vkAllocateMemory);
   LOAD_P4(FreeMemory, vkFreeMemory);
   LOAD_P4(MapMemory, vkMapMemory);
   LOAD_P4(UnmapMemory, vkUnmapMemory);
   LOAD_P4(CreateBuffer, vkCreateBuffer);
   LOAD_P4(DestroyBuffer, vkDestroyBuffer);
   LOAD_P4(GetBufferMemoryRequirements, vkGetBufferMemoryRequirements);
   LOAD_P4(BindBufferMemory, vkBindBufferMemory);
   LOAD_P4(CreateImage, vkCreateImage);
   LOAD_P4(DestroyImage, vkDestroyImage);
   LOAD_P4(GetImageMemoryRequirements, vkGetImageMemoryRequirements);
   LOAD_P4(BindImageMemory, vkBindImageMemory);
   LOAD_P4(CreateImageView, vkCreateImageView);
   LOAD_P4(DestroyImageView, vkDestroyImageView);
   LOAD_P4(CreateShaderModule, vkCreateShaderModule);
   LOAD_P4(DestroyShaderModule, vkDestroyShaderModule);
   LOAD_P4(CreatePipelineLayout, vkCreatePipelineLayout);
   LOAD_P4(DestroyPipelineLayout, vkDestroyPipelineLayout);
   LOAD_P4(CreateRenderPass, vkCreateRenderPass);
   LOAD_P4(DestroyRenderPass, vkDestroyRenderPass);
   LOAD_P4(CreateFramebuffer, vkCreateFramebuffer);
   LOAD_P4(DestroyFramebuffer, vkDestroyFramebuffer);
   LOAD_P4(CreateGraphicsPipelines, vkCreateGraphicsPipelines);
   LOAD_P4(DestroyPipeline, vkDestroyPipeline);
   LOAD_P4(CreateCommandPool, vkCreateCommandPool);
   LOAD_P4(DestroyCommandPool, vkDestroyCommandPool);
   LOAD_P4(AllocateCommandBuffers, vkAllocateCommandBuffers);
   LOAD_P4(FreeCommandBuffers, vkFreeCommandBuffers);
   LOAD_P4(ResetCommandBuffer, vkResetCommandBuffer);
   LOAD_P4(BeginCommandBuffer, vkBeginCommandBuffer);
   LOAD_P4(EndCommandBuffer, vkEndCommandBuffer);
   LOAD_P4(CmdBeginRenderPass, vkCmdBeginRenderPass);
   LOAD_P4(CmdEndRenderPass, vkCmdEndRenderPass);
   LOAD_P4(CmdBindPipeline, vkCmdBindPipeline);
   LOAD_P4(CmdSetViewport, vkCmdSetViewport);
   LOAD_P4(CmdSetScissor, vkCmdSetScissor);
   LOAD_P4(CmdPushConstants, vkCmdPushConstants);
   LOAD_P4(CmdDraw, vkCmdDraw);
   LOAD_P4(CmdPipelineBarrier, vkCmdPipelineBarrier);
   LOAD_P4(CmdCopyImageToBuffer, vkCmdCopyImageToBuffer);
   LOAD_P4(QueueSubmit, vkQueueSubmit);
   LOAD_P4(QueueWaitIdle, vkQueueWaitIdle);
   LOAD_P4(CreateFence, vkCreateFence);
   LOAD_P4(DestroyFence, vkDestroyFence);
   LOAD_P4(WaitForFences, vkWaitForFences);
   LOAD_P4(ResetFences, vkResetFences);
   LOAD_P4(CreateSemaphore, vkCreateSemaphore);
   LOAD_P4(DestroySemaphore, vkDestroySemaphore);
   LOAD_P4(GetAHBProps, vkGetAndroidHardwareBufferPropertiesANDROID);
   LOAD_P4(GetSwapchainGrallocUsage2, vkGetSwapchainGrallocUsage2ANDROID);
   LOAD_P4(AcquireImage, vkAcquireImageANDROID);
   LOAD_P4(QueueSignalReleaseImage, vkQueueSignalReleaseImageANDROID);

   VkCommandPoolCreateInfo cp_ci = {
      .sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO,
      .flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT,
      .queueFamilyIndex = 0,
   };
   VkResult vr = c->CreateCommandPool(c->dev, &cp_ci, NULL, &c->cmd_pool);
   if (vr != VK_SUCCESS) {
      env->logf(env->log_ctx, "  [FAIL] Phase 4 CreateCommandPool = %d\n", vr);
      (*env->failed)++;
      return false;
   }
   return true;
}

static uint32_t
find_mem_type(const VkPhysicalDeviceMemoryProperties *mp, uint32_t bits,
              VkMemoryPropertyFlags req)
{
   for (uint32_t i = 0; i < mp->memoryTypeCount; i++) {
      if ((bits & (1u << i)) &&
          (mp->memoryTypes[i].propertyFlags & req) == req)
         return i;
   }
   return UINT32_MAX;
}

static uint64_t
now_ns(void)
{
   struct timespec ts;
   clock_gettime(CLOCK_MONOTONIC, &ts);
   return (uint64_t)ts.tv_sec * 1000000000ull + (uint64_t)ts.tv_nsec;
}

static VkResult
build_color_rp_and_pipe(struct p4_ctx *c, VkImageLayout final_layout,
                        const uint32_t *vs_spv, size_t vs_bytes,
                        const uint32_t *fs_spv, size_t fs_bytes,
                        uint32_t push_const_bytes, VkRenderPass *out_rp,
                        VkPipelineLayout *out_pl, VkPipeline *out_pipe)
{
   VkAttachmentDescription att = {
      .format = VK_FORMAT_R8G8B8A8_UNORM,
      .samples = VK_SAMPLE_COUNT_1_BIT,
      .loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR,
      .storeOp = VK_ATTACHMENT_STORE_OP_STORE,
      .stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE,
      .stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE,
      .initialLayout = VK_IMAGE_LAYOUT_UNDEFINED,
      .finalLayout = final_layout,
   };
   VkAttachmentReference ref = {
      .attachment = 0,
      .layout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
   };
   VkSubpassDescription sub = {
      .pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS,
      .colorAttachmentCount = 1,
      .pColorAttachments = &ref,
   };
   VkRenderPassCreateInfo rp_ci = {
      .sType = VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO,
      .attachmentCount = 1,
      .pAttachments = &att,
      .subpassCount = 1,
      .pSubpasses = &sub,
   };
   VkResult vr = c->CreateRenderPass(c->dev, &rp_ci, NULL, out_rp);
   if (vr != VK_SUCCESS)
      return vr;

   VkPushConstantRange pcr = {
      .stageFlags = VK_SHADER_STAGE_VERTEX_BIT,
      .offset = 0,
      .size = push_const_bytes,
   };
   VkPipelineLayoutCreateInfo pl_ci = {
      .sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO,
      .pushConstantRangeCount = push_const_bytes ? 1 : 0,
      .pPushConstantRanges = push_const_bytes ? &pcr : NULL,
   };
   vr = c->CreatePipelineLayout(c->dev, &pl_ci, NULL, out_pl);
   if (vr != VK_SUCCESS) {
      c->DestroyRenderPass(c->dev, *out_rp, NULL);
      *out_rp = VK_NULL_HANDLE;
      return vr;
   }

   VkShaderModule vs = VK_NULL_HANDLE, fs = VK_NULL_HANDLE;
   VkShaderModuleCreateInfo vs_ci = {
      .sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO,
      .codeSize = vs_bytes,
      .pCode = vs_spv,
   };
   VkShaderModuleCreateInfo fs_ci = {
      .sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO,
      .codeSize = fs_bytes,
      .pCode = fs_spv,
   };
   vr = c->CreateShaderModule(c->dev, &vs_ci, NULL, &vs);
   if (vr == VK_SUCCESS)
      vr = c->CreateShaderModule(c->dev, &fs_ci, NULL, &fs);
   if (vr != VK_SUCCESS) {
      if (vs)
         c->DestroyShaderModule(c->dev, vs, NULL);
      c->DestroyPipelineLayout(c->dev, *out_pl, NULL);
      c->DestroyRenderPass(c->dev, *out_rp, NULL);
      return vr;
   }

   VkPipelineShaderStageCreateInfo stages[2] = {
      {
         .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
         .stage = VK_SHADER_STAGE_VERTEX_BIT,
         .module = vs,
         .pName = "main",
      },
      {
         .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
         .stage = VK_SHADER_STAGE_FRAGMENT_BIT,
         .module = fs,
         .pName = "main",
      },
   };
   VkPipelineVertexInputStateCreateInfo vi = {
      .sType = VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO,
   };
   VkPipelineInputAssemblyStateCreateInfo ia = {
      .sType = VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO,
      .topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST,
   };
   VkPipelineViewportStateCreateInfo vp = {
      .sType = VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO,
      .viewportCount = 1,
      .scissorCount = 1,
   };
   VkPipelineRasterizationStateCreateInfo rs = {
      .sType = VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO,
      .polygonMode = VK_POLYGON_MODE_FILL,
      .cullMode = VK_CULL_MODE_NONE,
      .frontFace = VK_FRONT_FACE_COUNTER_CLOCKWISE,
      .lineWidth = 1.0f,
   };
   VkPipelineMultisampleStateCreateInfo ms = {
      .sType = VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO,
      .rasterizationSamples = VK_SAMPLE_COUNT_1_BIT,
   };
   VkPipelineColorBlendAttachmentState cba = {
      .colorWriteMask = 0xf,
   };
   VkPipelineColorBlendStateCreateInfo cb = {
      .sType = VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO,
      .attachmentCount = 1,
      .pAttachments = &cba,
   };
   VkDynamicState dyn_states[2] = {
      VK_DYNAMIC_STATE_VIEWPORT,
      VK_DYNAMIC_STATE_SCISSOR,
   };
   VkPipelineDynamicStateCreateInfo dyn = {
      .sType = VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO,
      .dynamicStateCount = 2,
      .pDynamicStates = dyn_states,
   };
   VkGraphicsPipelineCreateInfo gp_ci = {
      .sType = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO,
      .stageCount = 2,
      .pStages = stages,
      .pVertexInputState = &vi,
      .pInputAssemblyState = &ia,
      .pViewportState = &vp,
      .pRasterizationState = &rs,
      .pMultisampleState = &ms,
      .pColorBlendState = &cb,
      .pDynamicState = &dyn,
      .layout = *out_pl,
      .renderPass = *out_rp,
      .subpass = 0,
   };
   vr = c->CreateGraphicsPipelines(c->dev, VK_NULL_HANDLE, 1, &gp_ci, NULL,
                                   out_pipe);
   c->DestroyShaderModule(c->dev, vs, NULL);
   c->DestroyShaderModule(c->dev, fs, NULL);
   if (vr != VK_SUCCESS) {
      c->DestroyPipelineLayout(c->dev, *out_pl, NULL);
      c->DestroyRenderPass(c->dev, *out_rp, NULL);
   }
   return vr;
}

static bool
copy_image_to_rgba8(struct p4_ctx *c, VkImage img, uint32_t w, uint32_t h,
                    VkImageLayout current_layout, uint8_t *out_pixels)
{
   VkDeviceSize bytes = (VkDeviceSize)w * h * 4;
   VkBufferCreateInfo b_ci = {
      .sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO,
      .size = bytes,
      .usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT,
      .sharingMode = VK_SHARING_MODE_EXCLUSIVE,
   };
   VkBuffer buf = VK_NULL_HANDLE;
   VkDeviceMemory mem = VK_NULL_HANDLE;
   VkCommandBuffer cmd = VK_NULL_HANDLE;
   bool ok = false;

   if (c->CreateBuffer(c->dev, &b_ci, NULL, &buf) != VK_SUCCESS)
      goto out;

   VkMemoryRequirements mr;
   c->GetBufferMemoryRequirements(c->dev, buf, &mr);
   uint32_t mt = find_mem_type(
      c->env->mem_props, mr.memoryTypeBits,
      VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
   if (mt == UINT32_MAX)
      goto out;

   VkMemoryAllocateInfo ma = {
      .sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO,
      .allocationSize = mr.size,
      .memoryTypeIndex = mt,
   };
   if (c->AllocateMemory(c->dev, &ma, NULL, &mem) != VK_SUCCESS)
      goto out;
   if (c->BindBufferMemory(c->dev, buf, mem, 0) != VK_SUCCESS)
      goto out;

   VkCommandBufferAllocateInfo cba = {
      .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO,
      .commandPool = c->cmd_pool,
      .level = VK_COMMAND_BUFFER_LEVEL_PRIMARY,
      .commandBufferCount = 1,
   };
   if (c->AllocateCommandBuffers(c->dev, &cba, &cmd) != VK_SUCCESS)
      goto out;

   VkCommandBufferBeginInfo bi = {
      .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO,
      .flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT,
   };
   c->BeginCommandBuffer(cmd, &bi);

   if (current_layout != VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL) {
      VkImageMemoryBarrier bar = {
         .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,
         .srcAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT,
         .dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT,
         .oldLayout = current_layout,
         .newLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
         .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
         .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
         .image = img,
         .subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1},
      };
      c->CmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
                            VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, NULL, 0, NULL,
                            1, &bar);
   }

   VkBufferImageCopy reg = {
      .imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1},
      .imageExtent = {w, h, 1},
   };
   c->CmdCopyImageToBuffer(cmd, img, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, buf,
                           1, &reg);
   c->EndCommandBuffer(cmd);

   VkSubmitInfo si = {
      .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO,
      .commandBufferCount = 1,
      .pCommandBuffers = &cmd,
   };
   if (c->QueueSubmit(c->queue, 1, &si, VK_NULL_HANDLE) != VK_SUCCESS)
      goto out;
   if (c->QueueWaitIdle(c->queue) != VK_SUCCESS)
      goto out;

   void *ptr = NULL;
   if (c->MapMemory(c->dev, mem, 0, bytes, 0, &ptr) == VK_SUCCESS && ptr) {
      memcpy(out_pixels, ptr, (size_t)bytes);
      c->UnmapMemory(c->dev, mem);
      ok = true;
   }

out:
   if (cmd)
      c->FreeCommandBuffers(c->dev, c->cmd_pool, 1, &cmd);
   if (buf)
      c->DestroyBuffer(c->dev, buf, NULL);
   if (mem)
      c->FreeMemory(c->dev, mem, NULL);
   return ok;
}

/* =========================================================================
 * Helper: Import an AHardwareBuffer as VkImage, draw green triangle on blue
 * background. Used by Test 11 (Linear + CPU lock) and Test 12 (AFBC + GPU copy).
 * ========================================================================= */
static void
run_ahb_import_test(struct p4_ctx *c, const char *label, uint64_t usage,
                    bool readback_via_cpu_lock)
{
   const struct smoke_phase4_env *env = c->env;
   const uint32_t W = 256, H = 128;

   AHardwareBuffer_Desc desc = {
      .width = W,
      .height = H,
      .layers = 1,
      .format = AHARDWAREBUFFER_FORMAT_R8G8B8A8_UNORM,
      .usage = usage,
   };
   AHardwareBuffer *ahb = NULL;
   int rc = AHardwareBuffer_allocate(&desc, &ahb);
   if (rc != 0 || !ahb) {
      env->logf(env->log_ctx, "  [FAIL] %s: AHardwareBuffer_allocate = %d\n",
                label, rc);
      (*env->failed)++;
      return;
   }
   AHardwareBuffer_describe(ahb, &desc);

   VkAndroidHardwareBufferFormatPropertiesANDROID fmt_props = {
      .sType = VK_STRUCTURE_TYPE_ANDROID_HARDWARE_BUFFER_FORMAT_PROPERTIES_ANDROID,
   };
   VkAndroidHardwareBufferPropertiesANDROID ahb_props = {
      .sType = VK_STRUCTURE_TYPE_ANDROID_HARDWARE_BUFFER_PROPERTIES_ANDROID,
      .pNext = &fmt_props,
   };
   VkResult vr = c->GetAHBProps(c->dev, ahb, &ahb_props);
   if (vr != VK_SUCCESS || ahb_props.allocationSize < (VkDeviceSize)W * H * 4 ||
       ahb_props.memoryTypeBits == 0) {
      env->logf(env->log_ctx,
                "  [FAIL] %s: GetAHBProps vr=%d size=%" PRIu64 " mtBits=0x%x\n",
                label, vr, (uint64_t)ahb_props.allocationSize,
                ahb_props.memoryTypeBits);
      AHardwareBuffer_release(ahb);
      (*env->failed)++;
      return;
   }

   VkImage img = VK_NULL_HANDLE;
   VkDeviceMemory mem = VK_NULL_HANDLE;
   VkImageView view = VK_NULL_HANDLE;
   VkRenderPass rp = VK_NULL_HANDLE;
   VkPipelineLayout pl = VK_NULL_HANDLE;
   VkPipeline pipe = VK_NULL_HANDLE;
   VkFramebuffer fb = VK_NULL_HANDLE;
   VkCommandBuffer cmd = VK_NULL_HANDLE;

   VkExternalMemoryImageCreateInfo ext_ci = {
      .sType = VK_STRUCTURE_TYPE_EXTERNAL_MEMORY_IMAGE_CREATE_INFO,
      .handleTypes =
         VK_EXTERNAL_MEMORY_HANDLE_TYPE_ANDROID_HARDWARE_BUFFER_BIT_ANDROID,
   };
   VkImageCreateInfo img_ci = {
      .sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO,
      .pNext = &ext_ci,
      .imageType = VK_IMAGE_TYPE_2D,
      .format = VK_FORMAT_R8G8B8A8_UNORM,
      .extent = {W, H, 1},
      .mipLevels = 1,
      .arrayLayers = 1,
      .samples = VK_SAMPLE_COUNT_1_BIT,
      .tiling = VK_IMAGE_TILING_OPTIMAL,
      .usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT |
               VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT,
      .sharingMode = VK_SHARING_MODE_EXCLUSIVE,
      .initialLayout = VK_IMAGE_LAYOUT_UNDEFINED,
   };
   vr = c->CreateImage(c->dev, &img_ci, NULL, &img);
   if (vr != VK_SUCCESS) {
      env->logf(env->log_ctx, "  [FAIL] %s: vkCreateImage = %d\n", label, vr);
      (*env->failed)++;
      goto cleanup;
   }

   uint32_t mt = find_mem_type(c->env->mem_props, ahb_props.memoryTypeBits,
                               VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
   if (mt == UINT32_MAX)
      mt = (uint32_t)(__builtin_ffs((int)ahb_props.memoryTypeBits) - 1);

   VkImportAndroidHardwareBufferInfoANDROID imp_ahb = {
      .sType = VK_STRUCTURE_TYPE_IMPORT_ANDROID_HARDWARE_BUFFER_INFO_ANDROID,
      .buffer = ahb,
   };
   VkMemoryDedicatedAllocateInfo ded = {
      .sType = VK_STRUCTURE_TYPE_MEMORY_DEDICATED_ALLOCATE_INFO,
      .pNext = &imp_ahb,
      .image = img,
   };
   VkMemoryAllocateInfo ma = {
      .sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO,
      .pNext = &ded,
      .allocationSize = ahb_props.allocationSize,
      .memoryTypeIndex = mt,
   };
   vr = c->AllocateMemory(c->dev, &ma, NULL, &mem);
   if (vr != VK_SUCCESS) {
      env->logf(env->log_ctx, "  [FAIL] %s: vkAllocateMemory(ImportAHB) = %d\n",
                label, vr);
      (*env->failed)++;
      goto cleanup;
   }

   vr = c->BindImageMemory(c->dev, img, mem, 0);
   if (vr != VK_SUCCESS) {
      env->logf(env->log_ctx, "  [FAIL] %s: vkBindImageMemory = %d\n", label,
                vr);
      (*env->failed)++;
      goto cleanup;
   }

   VkImageViewCreateInfo iv_ci = {
      .sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO,
      .image = img,
      .viewType = VK_IMAGE_VIEW_TYPE_2D,
      .format = VK_FORMAT_R8G8B8A8_UNORM,
      .subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1},
   };
   vr = c->CreateImageView(c->dev, &iv_ci, NULL, &view);
   if (vr != VK_SUCCESS) {
      env->logf(env->log_ctx, "  [FAIL] %s: vkCreateImageView = %d\n", label,
                vr);
      (*env->failed)++;
      goto cleanup;
   }

   VkImageLayout final_layout = readback_via_cpu_lock
                                   ? VK_IMAGE_LAYOUT_GENERAL
                                   : VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
   vr = build_color_rp_and_pipe(c, final_layout, kTriVertSpv,
                                sizeof(kTriVertSpv), kTriFragSpv,
                                sizeof(kTriFragSpv), 0, &rp, &pl, &pipe);
   if (vr != VK_SUCCESS) {
      env->logf(env->log_ctx, "  [FAIL] %s: build pipeline = %d\n", label, vr);
      (*env->failed)++;
      goto cleanup;
   }

   VkFramebufferCreateInfo fb_ci = {
      .sType = VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO,
      .renderPass = rp,
      .attachmentCount = 1,
      .pAttachments = &view,
      .width = W,
      .height = H,
      .layers = 1,
   };
   vr = c->CreateFramebuffer(c->dev, &fb_ci, NULL, &fb);
   if (vr != VK_SUCCESS) {
      env->logf(env->log_ctx, "  [FAIL] %s: CreateFramebuffer = %d\n", label,
                vr);
      (*env->failed)++;
      goto cleanup;
   }

   VkCommandBufferAllocateInfo cba = {
      .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO,
      .commandPool = c->cmd_pool,
      .level = VK_COMMAND_BUFFER_LEVEL_PRIMARY,
      .commandBufferCount = 1,
   };
   c->AllocateCommandBuffers(c->dev, &cba, &cmd);

   VkCommandBufferBeginInfo bi = {
      .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO,
      .flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT,
   };
   c->BeginCommandBuffer(cmd, &bi);

   VkClearValue clear = {.color = {.float32 = {0.0f, 0.0f, 1.0f, 1.0f}}};
   VkRenderPassBeginInfo rbi = {
      .sType = VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO,
      .renderPass = rp,
      .framebuffer = fb,
      .renderArea = {{0, 0}, {W, H}},
      .clearValueCount = 1,
      .pClearValues = &clear,
   };
   c->CmdBeginRenderPass(cmd, &rbi, VK_SUBPASS_CONTENTS_INLINE);
   c->CmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipe);
   VkViewport vp = {0.0f, 0.0f, (float)W, (float)H, 0.0f, 1.0f};
   VkRect2D sc = {{0, 0}, {W, H}};
   c->CmdSetViewport(cmd, 0, 1, &vp);
   c->CmdSetScissor(cmd, 0, 1, &sc);
   c->CmdDraw(cmd, 3, 1, 0, 0);
   c->CmdEndRenderPass(cmd);
   c->EndCommandBuffer(cmd);

   VkSubmitInfo si = {
      .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO,
      .commandBufferCount = 1,
      .pCommandBuffers = &cmd,
   };
   vr = c->QueueSubmit(c->queue, 1, &si, VK_NULL_HANDLE);
   if (vr == VK_SUCCESS)
      vr = c->QueueWaitIdle(c->queue);
   if (vr != VK_SUCCESS) {
      env->logf(env->log_ctx, "  [FAIL] %s: GPU submit/wait = %d\n", label, vr);
      (*env->failed)++;
      goto cleanup;
   }

   uint8_t center[4] = {0}, corner[4] = {0};
   bool read_ok = false;

   if (readback_via_cpu_lock) {
      void *cpu_ptr = NULL;
      int lrc = AHardwareBuffer_lock(ahb, AHARDWAREBUFFER_USAGE_CPU_READ_OFTEN,
                                     -1, NULL, &cpu_ptr);
      if (lrc == 0 && cpu_ptr) {
         const uint8_t *base = (const uint8_t *)cpu_ptr;
         size_t row_bytes = (size_t)desc.stride * 4;
         memcpy(center, base + (H / 2) * row_bytes + (W / 2) * 4, 4);
         memcpy(corner, base + 4 * row_bytes + 4 * 4, 4);
         AHardwareBuffer_unlock(ahb, NULL);
         read_ok = true;
      } else {
         env->logf(env->log_ctx, "  [FAIL] %s: AHardwareBuffer_lock = %d\n",
                   label, lrc);
      }
   } else {
      uint8_t *pixels = malloc((size_t)W * H * 4);
      if (pixels) {
         if (copy_image_to_rgba8(c, img, W, H, final_layout, pixels)) {
            memcpy(center, pixels + ((H / 2) * W + (W / 2)) * 4, 4);
            memcpy(corner, pixels + (4 * W + 4) * 4, 4);
            read_ok = true;
         }
         free(pixels);
      }
   }

   bool px_ok = read_ok && center[0] == 0 && center[1] == 255 &&
                center[2] == 0 && center[3] == 255 && corner[0] == 0 &&
                corner[1] == 0 && corner[2] == 255 && corner[3] == 255;

   env->logf(env->log_ctx,
             "  [%s] %s: allocSize=%" PRIu64 " mtBits=0x%x stride=%u "
             "center=(%u,%u,%u,%u) corner=(%u,%u,%u,%u)\n",
             px_ok ? "PASS" : "FAIL", label, (uint64_t)ahb_props.allocationSize,
             ahb_props.memoryTypeBits, desc.stride, center[0], center[1],
             center[2], center[3], corner[0], corner[1], corner[2], corner[3]);
   if (px_ok)
      (*env->passed)++;
   else
      (*env->failed)++;

cleanup:
   if (cmd)
      c->FreeCommandBuffers(c->dev, c->cmd_pool, 1, &cmd);
   if (fb)
      c->DestroyFramebuffer(c->dev, fb, NULL);
   if (pipe)
      c->DestroyPipeline(c->dev, pipe, NULL);
   if (pl)
      c->DestroyPipelineLayout(c->dev, pl, NULL);
   if (rp)
      c->DestroyRenderPass(c->dev, rp, NULL);
   if (view)
      c->DestroyImageView(c->dev, view, NULL);
   if (img)
      c->DestroyImage(c->dev, img, NULL);
   if (mem)
      c->FreeMemory(c->dev, mem, NULL);
   AHardwareBuffer_release(ahb);
}

/* =========================================================================
 * Test 13: VK_ANDROID_native_buffer WSI contract
 * ========================================================================= */
static void
run_anb_wsi_contract_test(struct p4_ctx *c)
{
   const struct smoke_phase4_env *env = c->env;
   const uint32_t W = 256, H = 128;

   if (!c->get_native_handle) {
      env->logf(env->log_ctx,
                "  [FAIL] ANB WSI: AHardwareBuffer_getNativeHandle missing\n");
      (*env->failed)++;
      return;
   }

   uint64_t consumer = 0, producer = 0;
   VkResult vr = c->GetSwapchainGrallocUsage2(
      c->dev, VK_FORMAT_R8G8B8A8_UNORM,
      VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT, 0,
      &consumer, &producer);
   if (vr != VK_SUCCESS || producer == 0) {
      env->logf(env->log_ctx,
                "  [FAIL] GetSwapchainGrallocUsage2ANDROID vr=%d c=0x%" PRIx64
                " p=0x%" PRIx64 "\n",
                vr, consumer, producer);
      (*env->failed)++;
      return;
   }

   uint64_t usage = consumer | producer | AHARDWAREBUFFER_USAGE_COMPOSER_OVERLAY;
   AHardwareBuffer_Desc desc = {
      .width = W,
      .height = H,
      .layers = 1,
      .format = AHARDWAREBUFFER_FORMAT_R8G8B8A8_UNORM,
      .usage = usage,
   };
   AHardwareBuffer *ahb = NULL;
   int rc = AHardwareBuffer_allocate(&desc, &ahb);
   if (rc != 0 || !ahb) {
      env->logf(env->log_ctx, "  [FAIL] ANB WSI: AHB allocate = %d\n", rc);
      (*env->failed)++;
      return;
   }
   AHardwareBuffer_describe(ahb, &desc);
   const native_handle_t *hnd = c->get_native_handle(ahb);

   VkImage img = VK_NULL_HANDLE;
   VkImageView view = VK_NULL_HANDLE;
   VkRenderPass rp = VK_NULL_HANDLE;
   VkPipelineLayout pl = VK_NULL_HANDLE;
   VkPipeline pipe = VK_NULL_HANDLE;
   VkFramebuffer fb = VK_NULL_HANDLE;
   VkCommandBuffer cmd = VK_NULL_HANDLE;
   VkSemaphore acq_sem = VK_NULL_HANDLE, rel_sem = VK_NULL_HANDLE;
   VkFence acq_fence = VK_NULL_HANDLE;

   VkNativeBufferANDROID anb = {
      .sType = VK_STRUCTURE_TYPE_NATIVE_BUFFER_ANDROID,
      .handle = hnd,
      .stride = (int)desc.stride,
      .format = (int)desc.format,
      .usage = (int)usage,
      .usage2 = {.consumer = consumer, .producer = producer},
      .usage3 = usage,
      .ahb = ahb,
   };
   VkImageCreateInfo img_ci = {
      .sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO,
      .pNext = &anb,
      .imageType = VK_IMAGE_TYPE_2D,
      .format = VK_FORMAT_R8G8B8A8_UNORM,
      .extent = {W, H, 1},
      .mipLevels = 1,
      .arrayLayers = 1,
      .samples = VK_SAMPLE_COUNT_1_BIT,
      .tiling = VK_IMAGE_TILING_OPTIMAL,
      .usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT |
               VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_SAMPLED_BIT,
      .sharingMode = VK_SHARING_MODE_EXCLUSIVE,
      .initialLayout = VK_IMAGE_LAYOUT_UNDEFINED,
   };
   vr = c->CreateImage(c->dev, &img_ci, NULL, &img);
   if (vr != VK_SUCCESS) {
      env->logf(env->log_ctx,
                "  [FAIL] ANB WSI: vkCreateImage(VkNativeBufferANDROID) = %d\n",
                vr);
      (*env->failed)++;
      goto cleanup;
   }

   VkImageViewCreateInfo iv_ci = {
      .sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO,
      .image = img,
      .viewType = VK_IMAGE_VIEW_TYPE_2D,
      .format = VK_FORMAT_R8G8B8A8_UNORM,
      .subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1},
   };
   if (c->CreateImageView(c->dev, &iv_ci, NULL, &view) != VK_SUCCESS) {
      env->logf(env->log_ctx, "  [FAIL] ANB WSI: CreateImageView failed\n");
      (*env->failed)++;
      goto cleanup;
   }

   vr = build_color_rp_and_pipe(c, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                                kTriVertSpv, sizeof(kTriVertSpv), kTriFragSpv,
                                sizeof(kTriFragSpv), 0, &rp, &pl, &pipe);
   if (vr != VK_SUCCESS) {
      env->logf(env->log_ctx, "  [FAIL] ANB WSI: build pipeline = %d\n", vr);
      (*env->failed)++;
      goto cleanup;
   }

   VkFramebufferCreateInfo fb_ci = {
      .sType = VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO,
      .renderPass = rp,
      .attachmentCount = 1,
      .pAttachments = &view,
      .width = W,
      .height = H,
      .layers = 1,
   };
   c->CreateFramebuffer(c->dev, &fb_ci, NULL, &fb);

   VkSemaphoreCreateInfo s_ci = {.sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO};
   VkFenceCreateInfo f_ci = {.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
   c->CreateSemaphore(c->dev, &s_ci, NULL, &acq_sem);
   c->CreateSemaphore(c->dev, &s_ci, NULL, &rel_sem);
   c->CreateFence(c->dev, &f_ci, NULL, &acq_fence);

   vr = c->AcquireImage(c->dev, img, -1, acq_sem, acq_fence);
   if (vr != VK_SUCCESS) {
      env->logf(env->log_ctx, "  [FAIL] ANB WSI: vkAcquireImageANDROID = %d\n",
                vr);
      (*env->failed)++;
      goto cleanup;
   }
   vr = c->WaitForFences(c->dev, 1, &acq_fence, VK_TRUE, 1000000000ull);
   if (vr != VK_SUCCESS) {
      env->logf(env->log_ctx, "  [FAIL] ANB WSI: acquire fence wait = %d\n", vr);
      (*env->failed)++;
      goto cleanup;
   }

   VkCommandBufferAllocateInfo cba = {
      .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO,
      .commandPool = c->cmd_pool,
      .level = VK_COMMAND_BUFFER_LEVEL_PRIMARY,
      .commandBufferCount = 1,
   };
   c->AllocateCommandBuffers(c->dev, &cba, &cmd);

   VkCommandBufferBeginInfo bi = {
      .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO,
      .flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT,
   };
   c->BeginCommandBuffer(cmd, &bi);
   VkClearValue clear = {.color = {.float32 = {0.0f, 0.0f, 1.0f, 1.0f}}};
   VkRenderPassBeginInfo rbi = {
      .sType = VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO,
      .renderPass = rp,
      .framebuffer = fb,
      .renderArea = {{0, 0}, {W, H}},
      .clearValueCount = 1,
      .pClearValues = &clear,
   };
   c->CmdBeginRenderPass(cmd, &rbi, VK_SUBPASS_CONTENTS_INLINE);
   c->CmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipe);
   VkViewport vp = {0.0f, 0.0f, (float)W, (float)H, 0.0f, 1.0f};
   VkRect2D sc = {{0, 0}, {W, H}};
   c->CmdSetViewport(cmd, 0, 1, &vp);
   c->CmdSetScissor(cmd, 0, 1, &sc);
   c->CmdDraw(cmd, 3, 1, 0, 0);
   c->CmdEndRenderPass(cmd);
   c->EndCommandBuffer(cmd);

   VkPipelineStageFlags wait_stage =
      VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
   VkSubmitInfo si = {
      .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO,
      .waitSemaphoreCount = 1,
      .pWaitSemaphores = &acq_sem,
      .pWaitDstStageMask = &wait_stage,
      .commandBufferCount = 1,
      .pCommandBuffers = &cmd,
      .signalSemaphoreCount = 1,
      .pSignalSemaphores = &rel_sem,
   };
   vr = c->QueueSubmit(c->queue, 1, &si, VK_NULL_HANDLE);
   if (vr != VK_SUCCESS) {
      env->logf(env->log_ctx, "  [FAIL] ANB WSI: QueueSubmit = %d\n", vr);
      (*env->failed)++;
      goto cleanup;
   }

   int release_fd = -2;
   vr = c->QueueSignalReleaseImage(c->queue, 1, &rel_sem, img, &release_fd);
   if (vr != VK_SUCCESS) {
      env->logf(env->log_ctx,
                "  [FAIL] ANB WSI: vkQueueSignalReleaseImageANDROID = %d\n", vr);
      (*env->failed)++;
      goto cleanup;
   }
   if (release_fd >= 0) {
      struct pollfd pfd = {.fd = release_fd, .events = POLLIN};
      poll(&pfd, 1, 1000);
      close(release_fd);
   }

   uint8_t *pixels = malloc((size_t)W * H * 4);
   bool px_ok = false;
   uint8_t center[4] = {0}, corner[4] = {0};
   if (pixels &&
       copy_image_to_rgba8(c, img, W, H, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                           pixels)) {
      memcpy(center, pixels + ((H / 2) * W + (W / 2)) * 4, 4);
      memcpy(corner, pixels + (4 * W + 4) * 4, 4);
      px_ok = center[0] == 0 && center[1] == 255 && center[2] == 0 &&
              center[3] == 255 && corner[0] == 0 && corner[1] == 0 &&
              corner[2] == 255 && corner[3] == 255;
   }
   free(pixels);

   env->logf(env->log_ctx,
             "  [%s] ANB WSI (usage=0x%" PRIx64
             ", releaseFd=%d): center=(%u,%u,%u,%u) corner=(%u,%u,%u,%u)\n",
             px_ok ? "PASS" : "FAIL", usage, release_fd, center[0], center[1],
             center[2], center[3], corner[0], corner[1], corner[2], corner[3]);
   if (px_ok)
      (*env->passed)++;
   else
      (*env->failed)++;

cleanup:
   if (cmd)
      c->FreeCommandBuffers(c->dev, c->cmd_pool, 1, &cmd);
   if (acq_fence)
      c->DestroyFence(c->dev, acq_fence, NULL);
   if (acq_sem)
      c->DestroySemaphore(c->dev, acq_sem, NULL);
   if (rel_sem)
      c->DestroySemaphore(c->dev, rel_sem, NULL);
   if (fb)
      c->DestroyFramebuffer(c->dev, fb, NULL);
   if (pipe)
      c->DestroyPipeline(c->dev, pipe, NULL);
   if (pl)
      c->DestroyPipelineLayout(c->dev, pl, NULL);
   if (rp)
      c->DestroyRenderPass(c->dev, rp, NULL);
   if (view)
      c->DestroyImageView(c->dev, view, NULL);
   if (img)
      c->DestroyImage(c->dev, img, NULL);
   AHardwareBuffer_release(ahb);
}

/* =========================================================================
 * Test 14: LIVE ON-SCREEN TRIPLE-BUFFERED AFBC SWAPCHAIN PRESENTATION
 *   SurfaceView -> ASurfaceControl -> 3x AFBC AHardwareBuffer (0xb00)
 *   -> VkNativeBufferANDROID -> Spinning Neon RGB Triangle on Mali-G720
 *   -> vkQueueSignalReleaseImageANDROID -> ASurfaceTransaction_setBuffer!
 * ========================================================================= */
static void
run_live_surface_present_test(struct p4_ctx *c)
{
   const struct smoke_phase4_env *env = c->env;

   if (!env->window || !c->get_native_handle) {
      env->logf(env->log_ctx,
                "  [FAIL] Live SurfaceControl: ANativeWindow not available\n");
      (*env->failed)++;
      return;
   }

   int32_t win_w = ANativeWindow_getWidth(env->window);
   int32_t win_h = ANativeWindow_getHeight(env->window);
   if (win_w <= 0)
      win_w = 640;
   if (win_h <= 0)
      win_h = 320;

   /* Align swapchain render target to 32x16 for clean AFBC 32x8 superblocks. */
   const uint32_t W = 640;
   const uint32_t H = 320;
   const float aspect = (float)win_w / (float)win_h;

   phase4_release_surface_control();
   ASurfaceControl *sc =
      ASurfaceControl_createFromWindow(env->window, "panvk-g720-afbc-live");
   if (!sc) {
      env->logf(env->log_ctx,
                "  [FAIL] ASurfaceControl_createFromWindow failed\n");
      (*env->failed)++;
      return;
   }

   enum { RING = 3 };
   AHardwareBuffer *ahbs[RING] = {0};
   VkImage imgs[RING] = {0};
   VkImageView views[RING] = {0};
   VkFramebuffer fbs[RING] = {0};
   VkCommandBuffer cmds[RING] = {0};
   VkSemaphore acq_sems[RING] = {0};
   VkSemaphore rel_sems[RING] = {0};
   VkRenderPass rp = VK_NULL_HANDLE;
   VkPipelineLayout pl = VK_NULL_HANDLE;
   VkPipeline pipe = VK_NULL_HANDLE;

   VkResult vr = build_color_rp_and_pipe(
      c, VK_IMAGE_LAYOUT_PRESENT_SRC_KHR, kSpinVertSpv, sizeof(kSpinVertSpv),
      kSpinFragSpv, sizeof(kSpinFragSpv), 8 /* float angle, float aspect */,
      &rp, &pl, &pipe);
   if (vr != VK_SUCCESS) {
      env->logf(env->log_ctx, "  [FAIL] Live present: build pipeline = %d\n",
                vr);
      ASurfaceControl_release(sc);
      (*env->failed)++;
      return;
   }

   const uint64_t usage = AHARDWAREBUFFER_USAGE_GPU_FRAMEBUFFER |
                          AHARDWAREBUFFER_USAGE_GPU_SAMPLED_IMAGE |
                          AHARDWAREBUFFER_USAGE_COMPOSER_OVERLAY;

   bool setup_ok = true;
   for (int i = 0; i < RING; i++) {
      AHardwareBuffer_Desc desc = {
         .width = W,
         .height = H,
         .layers = 1,
         .format = AHARDWAREBUFFER_FORMAT_R8G8B8A8_UNORM,
         .usage = usage,
      };
      if (AHardwareBuffer_allocate(&desc, &ahbs[i]) != 0 || !ahbs[i]) {
         setup_ok = false;
         break;
      }
      AHardwareBuffer_describe(ahbs[i], &desc);
      const native_handle_t *hnd = c->get_native_handle(ahbs[i]);

      VkNativeBufferANDROID anb = {
         .sType = VK_STRUCTURE_TYPE_NATIVE_BUFFER_ANDROID,
         .handle = hnd,
         .stride = (int)desc.stride,
         .format = (int)desc.format,
         .usage = (int)usage,
         .usage2 = {.consumer = AHARDWAREBUFFER_USAGE_GPU_SAMPLED_IMAGE,
                    .producer = AHARDWAREBUFFER_USAGE_GPU_FRAMEBUFFER},
         .usage3 = usage,
         .ahb = ahbs[i],
      };
      VkImageCreateInfo img_ci = {
         .sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO,
         .pNext = &anb,
         .imageType = VK_IMAGE_TYPE_2D,
         .format = VK_FORMAT_R8G8B8A8_UNORM,
         .extent = {W, H, 1},
         .mipLevels = 1,
         .arrayLayers = 1,
         .samples = VK_SAMPLE_COUNT_1_BIT,
         .tiling = VK_IMAGE_TILING_OPTIMAL,
         .usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT |
                  VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT,
         .sharingMode = VK_SHARING_MODE_EXCLUSIVE,
         .initialLayout = VK_IMAGE_LAYOUT_UNDEFINED,
      };
      if (c->CreateImage(c->dev, &img_ci, NULL, &imgs[i]) != VK_SUCCESS) {
         setup_ok = false;
         break;
      }

      VkImageViewCreateInfo iv_ci = {
         .sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO,
         .image = imgs[i],
         .viewType = VK_IMAGE_VIEW_TYPE_2D,
         .format = VK_FORMAT_R8G8B8A8_UNORM,
         .subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1},
      };
      if (c->CreateImageView(c->dev, &iv_ci, NULL, &views[i]) != VK_SUCCESS) {
         setup_ok = false;
         break;
      }

      VkFramebufferCreateInfo fb_ci = {
         .sType = VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO,
         .renderPass = rp,
         .attachmentCount = 1,
         .pAttachments = &views[i],
         .width = W,
         .height = H,
         .layers = 1,
      };
      if (c->CreateFramebuffer(c->dev, &fb_ci, NULL, &fbs[i]) != VK_SUCCESS) {
         setup_ok = false;
         break;
      }

      VkCommandBufferAllocateInfo cba = {
         .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO,
         .commandPool = c->cmd_pool,
         .level = VK_COMMAND_BUFFER_LEVEL_PRIMARY,
         .commandBufferCount = 1,
      };
      c->AllocateCommandBuffers(c->dev, &cba, &cmds[i]);

      VkSemaphoreCreateInfo s_ci = {
         .sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO,
      };
      c->CreateSemaphore(c->dev, &s_ci, NULL, &acq_sems[i]);
      c->CreateSemaphore(c->dev, &s_ci, NULL, &rel_sems[i]);
   }

   if (!setup_ok) {
      env->logf(env->log_ctx,
                "  [FAIL] Live present: 3x AFBC swapchain ring setup failed\n");
      (*env->failed)++;
      ASurfaceControl_release(sc);
      goto cleanup;
   }

   /* Phase A: 30 unthrottled frames to measure raw PanVK + SurfaceFlinger FPS.
    * Phase B: 60 smooth animated frames (~1.0s) so the spinning neon RGB
    *          triangle is clearly visible live on the POCO X8 Pro OLED display!
    */
   const int BENCH_FRAMES = 30;
   const int ANIM_FRAMES = 60;
   const int TOTAL_FRAMES = BENCH_FRAMES + ANIM_FRAMES;
   int presented = 0;
   uint64_t t_bench_start = now_ns();
   uint64_t t_bench_end = t_bench_start;

   for (int f = 0; f < TOTAL_FRAMES; f++) {
      int idx = f % RING;
      vr = c->AcquireImage(c->dev, imgs[idx], -1, acq_sems[idx], VK_NULL_HANDLE);
      if (vr != VK_SUCCESS)
         break;

      c->ResetCommandBuffer(cmds[idx], 0);
      VkCommandBufferBeginInfo bi = {
         .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO,
         .flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT,
      };
      c->BeginCommandBuffer(cmds[idx], &bi);

      VkClearValue clear = {.color = {.float32 = {0.06f, 0.09f, 0.16f, 1.0f}}};
      VkRenderPassBeginInfo rbi = {
         .sType = VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO,
         .renderPass = rp,
         .framebuffer = fbs[idx],
         .renderArea = {{0, 0}, {W, H}},
         .clearValueCount = 1,
         .pClearValues = &clear,
      };
      c->CmdBeginRenderPass(cmds[idx], &rbi, VK_SUBPASS_CONTENTS_INLINE);
      c->CmdBindPipeline(cmds[idx], VK_PIPELINE_BIND_POINT_GRAPHICS, pipe);
      VkViewport vp = {0.0f, 0.0f, (float)W, (float)H, 0.0f, 1.0f};
      VkRect2D scissor = {{0, 0}, {W, H}};
      c->CmdSetViewport(cmds[idx], 0, 1, &vp);
      c->CmdSetScissor(cmds[idx], 0, 1, &scissor);

      float pc[2] = {(float)f * 0.105f, aspect};
      c->CmdPushConstants(cmds[idx], pl, VK_SHADER_STAGE_VERTEX_BIT, 0,
                          sizeof(pc), pc);
      c->CmdDraw(cmds[idx], 3, 1, 0, 0);
      c->CmdEndRenderPass(cmds[idx]);
      c->EndCommandBuffer(cmds[idx]);

      VkPipelineStageFlags stage =
         VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
      VkSubmitInfo si = {
         .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO,
         .waitSemaphoreCount = 1,
         .pWaitSemaphores = &acq_sems[idx],
         .pWaitDstStageMask = &stage,
         .commandBufferCount = 1,
         .pCommandBuffers = &cmds[idx],
         .signalSemaphoreCount = 1,
         .pSignalSemaphores = &rel_sems[idx],
      };
      vr = c->QueueSubmit(c->queue, 1, &si, VK_NULL_HANDLE);
      if (vr != VK_SUCCESS)
         break;

      int release_fd = -1;
      vr = c->QueueSignalReleaseImage(c->queue, 1, &rel_sems[idx], imgs[idx],
                                      &release_fd);
      if (vr != VK_SUCCESS)
         break;

      ASurfaceTransaction *tx = ASurfaceTransaction_create();
      if (!tx) {
         if (release_fd >= 0)
            close(release_fd);
         break;
      }
      ARect src_rect = {0, 0, (int32_t)W, (int32_t)H};
      ARect dst_rect = {0, 0, win_w, win_h};
      ASurfaceTransaction_setVisibility(tx, sc,
                                        ASURFACE_TRANSACTION_VISIBILITY_SHOW);
      ASurfaceTransaction_setBufferTransparency(
         tx, sc, ASURFACE_TRANSACTION_TRANSPARENCY_OPAQUE);
      ASurfaceTransaction_setGeometry(tx, sc, &src_rect, &dst_rect, 0);
      ASurfaceTransaction_setBuffer(tx, sc, ahbs[idx], release_fd);
      ASurfaceTransaction_apply(tx);
      ASurfaceTransaction_delete(tx);

      presented++;
      if (f == BENCH_FRAMES - 1)
         t_bench_end = now_ns();
      if (f >= BENCH_FRAMES)
         usleep(16000);
   }

   c->QueueWaitIdle(c->queue);

   /* Keep sc alive so the last presented AFBC triangle stays visible on screen! */
   pthread_mutex_lock(&g_sc_lock);
   g_surface_control = sc;
   pthread_mutex_unlock(&g_sc_lock);

   double bench_ms = (double)(t_bench_end - t_bench_start) / 1e6;
   double avg_ms = bench_ms / (double)BENCH_FRAMES;
   double fps = avg_ms > 0.0 ? (1000.0 / avg_ms) : 0.0;
   bool ok = (presented == TOTAL_FRAMES);

   env->logf(env->log_ctx,
             "  [%s] Live AFBC SurfaceControl Present (%dx%d -> win %dx%d): "
             "%d/%d frames (raw %.1f FPS, %.2f ms/frame)\n",
             ok ? "PASS" : "FAIL", W, H, win_w, win_h, presented, TOTAL_FRAMES,
             fps, avg_ms);
   if (ok)
      (*env->passed)++;
   else
      (*env->failed)++;

cleanup:
   for (int i = 0; i < RING; i++) {
      if (cmds[i])
         c->FreeCommandBuffers(c->dev, c->cmd_pool, 1, &cmds[i]);
      if (acq_sems[i])
         c->DestroySemaphore(c->dev, acq_sems[i], NULL);
      if (rel_sems[i])
         c->DestroySemaphore(c->dev, rel_sems[i], NULL);
      if (fbs[i])
         c->DestroyFramebuffer(c->dev, fbs[i], NULL);
      if (views[i])
         c->DestroyImageView(c->dev, views[i], NULL);
      if (imgs[i])
         c->DestroyImage(c->dev, imgs[i], NULL);
      if (ahbs[i])
         AHardwareBuffer_release(ahbs[i]);
   }
   if (pipe)
      c->DestroyPipeline(c->dev, pipe, NULL);
   if (pl)
      c->DestroyPipelineLayout(c->dev, pl, NULL);
   if (rp)
      c->DestroyRenderPass(c->dev, rp, NULL);
}

void
run_phase4_wsi_suite(const struct smoke_phase4_env *env)
{
   struct p4_ctx ctx;
   if (!p4_init(&ctx, env))
      return;

   env->logf(env->log_ctx,
             "\n================================================================\n");
   env->logf(env->log_ctx,
             "  11. AHB LINEAR ZERO-COPY IMPORT + GPU DRAW + CPU LOCK\n");
   env->logf(env->log_ctx,
             "================================================================\n");
   run_ahb_import_test(
      &ctx, "AHB Linear (0x333) + CPU lock",
      AHARDWAREBUFFER_USAGE_GPU_FRAMEBUFFER |
         AHARDWAREBUFFER_USAGE_GPU_SAMPLED_IMAGE |
         AHARDWAREBUFFER_USAGE_CPU_READ_OFTEN |
         AHARDWAREBUFFER_USAGE_CPU_WRITE_OFTEN,
      true);

   env->logf(env->log_ctx,
             "\n================================================================\n");
   env->logf(env->log_ctx,
             "  12. AHB AFBC SWAPCHAIN (0xb00 / 32x8 SPLIT YTR) + GPU READBACK\n");
   env->logf(env->log_ctx,
             "================================================================\n");
   run_ahb_import_test(
      &ctx, "AHB AFBC (0xb00) + GPU copy",
      AHARDWAREBUFFER_USAGE_GPU_FRAMEBUFFER |
         AHARDWAREBUFFER_USAGE_GPU_SAMPLED_IMAGE |
         AHARDWAREBUFFER_USAGE_COMPOSER_OVERLAY,
      false);

   env->logf(env->log_ctx,
             "\n================================================================\n");
   env->logf(env->log_ctx,
             "  13. VK_ANDROID_native_buffer WSI SWAPCHAIN CONTRACT\n");
   env->logf(env->log_ctx,
             "================================================================\n");
   run_anb_wsi_contract_test(&ctx);

   env->logf(env->log_ctx,
             "\n================================================================\n");
   env->logf(env->log_ctx,
             "  14. LIVE ON-SCREEN AFBC PRESENTATION (ASurfaceControl)\n");
   env->logf(env->log_ctx,
             "================================================================\n");
   run_live_surface_present_test(&ctx);

   ctx.DestroyCommandPool(ctx.dev, ctx.cmd_pool, NULL);
}
