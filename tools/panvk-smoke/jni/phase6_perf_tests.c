/*
 * Copyright © 2026 PANVK-G720 Contributors
 * SPDX-License-Identifier: MIT
 *
 * Phase 6.1 Wrapper Compatibility, Performance & Hardware Probe suite:
 *   19. DMA-BUF & OPAQUE_FD export (vkGetMemoryFdKHR) + re-import + GPU verify
 *   20. VK_EXT_map_memory_placed (MAP_FIXED + UNMAP_RESERVE) + GPU coherency
 *   21. Async KCPU FENCE_WAIT (external sync_file import), Android shader disk
 *       cache, and L2-warm 200x in-cache compute throughput benchmark
 *   22. /dev/dma_heap nodes & MT6899 ACE-Lite (BASE_MEM_COHERENT_SYSTEM)
 *       live hardware coherency probe
 */

#define _GNU_SOURCE
#include "phase6_perf_tests.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <inttypes.h>
#include <poll.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

/* Android NDK r29 headers predate VK_EXT_map_memory_placed; define the exact
 * Vulkan spec ABI structs/constants when missing from <vulkan/vulkan_core.h>.
 */
#ifndef VK_EXT_map_memory_placed
#define VK_EXT_map_memory_placed 1
#define VK_EXT_MAP_MEMORY_PLACED_EXTENSION_NAME "VK_EXT_map_memory_placed"
#define VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MAP_MEMORY_PLACED_FEATURES_EXT \
   ((VkStructureType)1000272000)
#define VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MAP_MEMORY_PLACED_PROPERTIES_EXT \
   ((VkStructureType)1000272001)
#define VK_STRUCTURE_TYPE_MEMORY_MAP_PLACED_INFO_EXT \
   ((VkStructureType)1000272002)
#define VK_MEMORY_MAP_PLACED_BIT_EXT    ((VkMemoryMapFlags)0x00000001)
#define VK_MEMORY_UNMAP_RESERVE_BIT_EXT ((VkMemoryUnmapFlagsKHR)0x00000001)

typedef struct VkPhysicalDeviceMapMemoryPlacedFeaturesEXT {
   VkStructureType sType;
   void *pNext;
   VkBool32 memoryMapPlaced;
   VkBool32 memoryMapRangePlaced;
   VkBool32 memoryUnmapReserve;
} VkPhysicalDeviceMapMemoryPlacedFeaturesEXT;

typedef struct VkPhysicalDeviceMapMemoryPlacedPropertiesEXT {
   VkStructureType sType;
   void *pNext;
   VkDeviceSize minPlacedMemoryMapAlignment;
} VkPhysicalDeviceMapMemoryPlacedPropertiesEXT;

typedef struct VkMemoryMapPlacedInfoEXT {
   VkStructureType sType;
   const void *pNext;
   void *pPlacedAddress;
} VkMemoryMapPlacedInfoEXT;
#endif

#define P6_LOG(...)  env->logf(env->log_ctx, __VA_ARGS__)
#define P6_PASS(...) do { P6_LOG("  [PASS] " __VA_ARGS__); (*env->passed)++; } while (0)
#define P6_FAIL(...) do { P6_LOG("  [FAIL] " __VA_ARGS__); (*env->failed)++; } while (0)

#define P6_LOAD_INST(fn) \
   PFN_##fn p_##fn = (PFN_##fn)env->get_inst_proc(env->instance, #fn)
#define P6_LOAD_DEV(dev, gdpa, fn) \
   PFN_##fn p_##fn = (PFN_##fn)(gdpa)((dev), #fn)

static uint64_t
p6_now_ns(void)
{
   struct timespec ts = {0};
   clock_gettime(CLOCK_MONOTONIC, &ts);
   return (uint64_t)ts.tv_sec * 1000000000ull + (uint64_t)ts.tv_nsec;
}

static uint32_t
p6_find_mem_type(const VkPhysicalDeviceMemoryProperties *mp, uint32_t type_bits,
                 VkMemoryPropertyFlags req)
{
   for (uint32_t i = 0; i < mp->memoryTypeCount; i++) {
      if ((type_bits & (1u << i)) &&
          (mp->memoryTypes[i].propertyFlags & req) == req)
         return i;
   }
   return UINT32_MAX;
}

static int
p6_count_open_fds(void)
{
   DIR *d = opendir("/proc/self/fd");
   if (!d)
      return -1;
   int n = 0;
   struct dirent *ent;
   while ((ent = readdir(d)) != NULL) {
      if (ent->d_name[0] == '.')
         continue;
      n++;
   }
   closedir(d);
   return n;
}

/* Helper to dispatch kSmokeComputeSpv (values[i] += 42u) once on a single
 * SSBO bound to (dev, queue) and wait on a fence.
 */
struct p6_compute_ctx {
   VkDevice dev;
   PFN_vkGetDeviceProcAddr gdpa;
   VkCommandPool pool;
   VkDescriptorSetLayout dsl;
   VkPipelineLayout pl;
   VkShaderModule sm;
   VkPipeline pipe;
   VkDescriptorPool dpool;
};

static bool
p6_compute_ctx_init(struct p6_compute_ctx *ctx, VkDevice dev,
                    PFN_vkGetDeviceProcAddr gdpa, const uint32_t *spv,
                    size_t spv_bytes, uint32_t max_sets)
{
   memset(ctx, 0, sizeof(*ctx));
   ctx->dev = dev;
   ctx->gdpa = gdpa;

   P6_LOAD_DEV(dev, gdpa, vkCreateCommandPool);
   P6_LOAD_DEV(dev, gdpa, vkCreateDescriptorSetLayout);
   P6_LOAD_DEV(dev, gdpa, vkCreatePipelineLayout);
   P6_LOAD_DEV(dev, gdpa, vkCreateShaderModule);
   P6_LOAD_DEV(dev, gdpa, vkCreateComputePipelines);
   P6_LOAD_DEV(dev, gdpa, vkCreateDescriptorPool);

   VkCommandPoolCreateInfo cp_ci = {
      .sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO,
      .flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT,
      .queueFamilyIndex = 0,
   };
   if (p_vkCreateCommandPool(dev, &cp_ci, NULL, &ctx->pool) != VK_SUCCESS)
      return false;

   VkDescriptorSetLayoutBinding bnd = {
      .binding = 0,
      .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,
      .descriptorCount = 1,
      .stageFlags = VK_SHADER_STAGE_COMPUTE_BIT,
   };
   VkDescriptorSetLayoutCreateInfo dsl_ci = {
      .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO,
      .bindingCount = 1,
      .pBindings = &bnd,
   };
   if (p_vkCreateDescriptorSetLayout(dev, &dsl_ci, NULL, &ctx->dsl) !=
       VK_SUCCESS)
      return false;

   VkPipelineLayoutCreateInfo pl_ci = {
      .sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO,
      .setLayoutCount = 1,
      .pSetLayouts = &ctx->dsl,
   };
   if (p_vkCreatePipelineLayout(dev, &pl_ci, NULL, &ctx->pl) != VK_SUCCESS)
      return false;

   VkShaderModuleCreateInfo sm_ci = {
      .sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO,
      .codeSize = spv_bytes,
      .pCode = spv,
   };
   if (p_vkCreateShaderModule(dev, &sm_ci, NULL, &ctx->sm) != VK_SUCCESS)
      return false;

   VkComputePipelineCreateInfo pipe_ci = {
      .sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO,
      .stage = {
         .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
         .stage = VK_SHADER_STAGE_COMPUTE_BIT,
         .module = ctx->sm,
         .pName = "main",
      },
      .layout = ctx->pl,
   };
   if (p_vkCreateComputePipelines(dev, VK_NULL_HANDLE, 1, &pipe_ci, NULL,
                                  &ctx->pipe) != VK_SUCCESS)
      return false;

   VkDescriptorPoolSize ps = {
      .type = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,
      .descriptorCount = max_sets,
   };
   VkDescriptorPoolCreateInfo dp_ci = {
      .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO,
      .maxSets = max_sets,
      .poolSizeCount = 1,
      .pPoolSizes = &ps,
   };
   if (p_vkCreateDescriptorPool(dev, &dp_ci, NULL, &ctx->dpool) != VK_SUCCESS)
      return false;

   return true;
}

static void
p6_compute_ctx_fini(struct p6_compute_ctx *ctx)
{
   if (!ctx->dev || !ctx->gdpa)
      return;
   VkDevice dev = ctx->dev;
   PFN_vkGetDeviceProcAddr gdpa = ctx->gdpa;

   P6_LOAD_DEV(dev, gdpa, vkDestroyDescriptorPool);
   P6_LOAD_DEV(dev, gdpa, vkDestroyPipeline);
   P6_LOAD_DEV(dev, gdpa, vkDestroyShaderModule);
   P6_LOAD_DEV(dev, gdpa, vkDestroyPipelineLayout);
   P6_LOAD_DEV(dev, gdpa, vkDestroyDescriptorSetLayout);
   P6_LOAD_DEV(dev, gdpa, vkDestroyCommandPool);

   if (ctx->dpool)
      p_vkDestroyDescriptorPool(dev, ctx->dpool, NULL);
   if (ctx->pipe)
      p_vkDestroyPipeline(dev, ctx->pipe, NULL);
   if (ctx->sm)
      p_vkDestroyShaderModule(dev, ctx->sm, NULL);
   if (ctx->pl)
      p_vkDestroyPipelineLayout(dev, ctx->pl, NULL);
   if (ctx->dsl)
      p_vkDestroyDescriptorSetLayout(dev, ctx->dsl, NULL);
   if (ctx->pool)
      p_vkDestroyCommandPool(dev, ctx->pool, NULL);
   memset(ctx, 0, sizeof(*ctx));
}

static bool
p6_run_compute_once(struct p6_compute_ctx *ctx, VkQueue queue, VkBuffer buf,
                    VkDeviceSize buf_size, uint32_t dispatch_x)
{
   VkDevice dev = ctx->dev;
   PFN_vkGetDeviceProcAddr gdpa = ctx->gdpa;

   P6_LOAD_DEV(dev, gdpa, vkAllocateDescriptorSets);
   P6_LOAD_DEV(dev, gdpa, vkUpdateDescriptorSets);
   P6_LOAD_DEV(dev, gdpa, vkAllocateCommandBuffers);
   P6_LOAD_DEV(dev, gdpa, vkFreeCommandBuffers);
   P6_LOAD_DEV(dev, gdpa, vkBeginCommandBuffer);
   P6_LOAD_DEV(dev, gdpa, vkEndCommandBuffer);
   P6_LOAD_DEV(dev, gdpa, vkCmdBindPipeline);
   P6_LOAD_DEV(dev, gdpa, vkCmdBindDescriptorSets);
   P6_LOAD_DEV(dev, gdpa, vkCmdDispatch);
   P6_LOAD_DEV(dev, gdpa, vkCreateFence);
   P6_LOAD_DEV(dev, gdpa, vkDestroyFence);
   P6_LOAD_DEV(dev, gdpa, vkWaitForFences);
   P6_LOAD_DEV(dev, gdpa, vkQueueSubmit);

   VkDescriptorSet dset = VK_NULL_HANDLE;
   VkDescriptorSetAllocateInfo ds_ai = {
      .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO,
      .descriptorPool = ctx->dpool,
      .descriptorSetCount = 1,
      .pSetLayouts = &ctx->dsl,
   };
   if (p_vkAllocateDescriptorSets(dev, &ds_ai, &dset) != VK_SUCCESS)
      return false;

   VkDescriptorBufferInfo dbi = {
      .buffer = buf,
      .offset = 0,
      .range = buf_size,
   };
   VkWriteDescriptorSet wds = {
      .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,
      .dstSet = dset,
      .dstBinding = 0,
      .descriptorCount = 1,
      .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,
      .pBufferInfo = &dbi,
   };
   p_vkUpdateDescriptorSets(dev, 1, &wds, 0, NULL);

   VkCommandBuffer cmd = VK_NULL_HANDLE;
   VkCommandBufferAllocateInfo cb_ai = {
      .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO,
      .commandPool = ctx->pool,
      .level = VK_COMMAND_BUFFER_LEVEL_PRIMARY,
      .commandBufferCount = 1,
   };
   if (p_vkAllocateCommandBuffers(dev, &cb_ai, &cmd) != VK_SUCCESS)
      return false;

   VkCommandBufferBeginInfo bi = {
      .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO,
      .flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT,
   };
   if (p_vkBeginCommandBuffer(cmd, &bi) != VK_SUCCESS) {
      p_vkFreeCommandBuffers(dev, ctx->pool, 1, &cmd);
      return false;
   }
   p_vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, ctx->pipe);
   p_vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, ctx->pl, 0, 1,
                             &dset, 0, NULL);
   p_vkCmdDispatch(cmd, dispatch_x, 1, 1);
   if (p_vkEndCommandBuffer(cmd) != VK_SUCCESS) {
      p_vkFreeCommandBuffers(dev, ctx->pool, 1, &cmd);
      return false;
   }

   VkFenceCreateInfo f_ci = { .sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO };
   VkFence fence = VK_NULL_HANDLE;
   if (p_vkCreateFence(dev, &f_ci, NULL, &fence) != VK_SUCCESS) {
      p_vkFreeCommandBuffers(dev, ctx->pool, 1, &cmd);
      return false;
   }

   VkSubmitInfo si = {
      .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO,
      .commandBufferCount = 1,
      .pCommandBuffers = &cmd,
   };
   VkResult sr = p_vkQueueSubmit(queue, 1, &si, fence);
   VkResult wr = (sr == VK_SUCCESS)
                    ? p_vkWaitForFences(dev, 1, &fence, VK_TRUE, 5000000000ull)
                    : sr;

   p_vkDestroyFence(dev, fence, NULL);
   p_vkFreeCommandBuffers(dev, ctx->pool, 1, &cmd);
   return wr == VK_SUCCESS;
}

/* =========================================================================
 * 19. DMA-BUF & OPAQUE_FD Export (vkGetMemoryFdKHR) + Re-Import + GPU Verify
 * ========================================================================= */
static void
test_dmabuf_export_and_reimport(const struct smoke_phase6_env *env)
{
   P6_LOG("\n================================================================\n");
   P6_LOG("  19. DMA-BUF / OPAQUE_FD EXPORT & RE-IMPORT (GAME WRAPPERS)\n");
   P6_LOG("================================================================\n");

   P6_LOAD_INST(vkGetPhysicalDeviceExternalBufferProperties);
   P6_LOAD_DEV(env->device, env->get_dev_proc, vkCreateBuffer);
   P6_LOAD_DEV(env->device, env->get_dev_proc, vkDestroyBuffer);
   P6_LOAD_DEV(env->device, env->get_dev_proc, vkGetBufferMemoryRequirements);
   P6_LOAD_DEV(env->device, env->get_dev_proc, vkAllocateMemory);
   P6_LOAD_DEV(env->device, env->get_dev_proc, vkFreeMemory);
   P6_LOAD_DEV(env->device, env->get_dev_proc, vkBindBufferMemory);
   P6_LOAD_DEV(env->device, env->get_dev_proc, vkMapMemory);
   P6_LOAD_DEV(env->device, env->get_dev_proc, vkUnmapMemory);
   P6_LOAD_DEV(env->device, env->get_dev_proc, vkGetMemoryFdKHR);
   P6_LOAD_DEV(env->device, env->get_dev_proc, vkGetMemoryFdPropertiesKHR);

   if (!p_vkGetMemoryFdKHR) {
      P6_FAIL("vkGetMemoryFdKHR entry point missing\n");
      return;
   }

   /* 19a. Check ExternalBufferProperties for DMA_BUF and OPAQUE_FD */
   VkPhysicalDeviceExternalBufferInfo ebi_dma = {
      .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_EXTERNAL_BUFFER_INFO,
      .usage = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT |
               VK_BUFFER_USAGE_TRANSFER_SRC_BIT,
      .handleType = VK_EXTERNAL_MEMORY_HANDLE_TYPE_DMA_BUF_BIT_EXT,
   };
   VkExternalBufferProperties ebp_dma = {
      .sType = VK_STRUCTURE_TYPE_EXTERNAL_BUFFER_PROPERTIES,
   };
   p_vkGetPhysicalDeviceExternalBufferProperties(env->pdev, &ebi_dma, &ebp_dma);

   VkPhysicalDeviceExternalBufferInfo ebi_op = ebi_dma;
   ebi_op.handleType = VK_EXTERNAL_MEMORY_HANDLE_TYPE_OPAQUE_FD_BIT;
   VkExternalBufferProperties ebp_op = {
      .sType = VK_STRUCTURE_TYPE_EXTERNAL_BUFFER_PROPERTIES,
   };
   p_vkGetPhysicalDeviceExternalBufferProperties(env->pdev, &ebi_op, &ebp_op);

   const VkExternalMemoryFeatureFlags want =
      VK_EXTERNAL_MEMORY_FEATURE_EXPORTABLE_BIT |
      VK_EXTERNAL_MEMORY_FEATURE_IMPORTABLE_BIT;
   if ((ebp_dma.externalMemoryProperties.externalMemoryFeatures & want) == want &&
       (ebp_op.externalMemoryProperties.externalMemoryFeatures & want) == want) {
      P6_PASS("ExternalBuffer Caps: DMA_BUF=0x%x OPAQUE_FD=0x%x\n",
              ebp_dma.externalMemoryProperties.externalMemoryFeatures,
              ebp_op.externalMemoryProperties.externalMemoryFeatures);
   } else {
      P6_FAIL("ExternalBuffer Caps missing export/import: DMA_BUF=0x%x OPAQUE_FD=0x%x\n",
              ebp_dma.externalMemoryProperties.externalMemoryFeatures,
              ebp_op.externalMemoryProperties.externalMemoryFeatures);
      return;
   }

   /* 19b. Allocate exportable HOST_COHERENT buffer, export both DMA_BUF and
    * OPAQUE_FD, re-import DMA_BUF into a second VkDeviceMemory, run GPU
    * compute on mem1, and verify zero-flush readback on mem2 with 0 FD leaks!
    */
   int fds_before = p6_count_open_fds();
   enum { N_ELEMS = 1024 };
   const VkDeviceSize buf_size = 16384;

   VkExternalMemoryBufferCreateInfo emb_ci = {
      .sType = VK_STRUCTURE_TYPE_EXTERNAL_MEMORY_BUFFER_CREATE_INFO,
      .handleTypes = VK_EXTERNAL_MEMORY_HANDLE_TYPE_DMA_BUF_BIT_EXT |
                     VK_EXTERNAL_MEMORY_HANDLE_TYPE_OPAQUE_FD_BIT,
   };
   VkBufferCreateInfo b_ci = {
      .sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO,
      .pNext = &emb_ci,
      .size = buf_size,
      .usage = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT,
      .sharingMode = VK_SHARING_MODE_EXCLUSIVE,
   };

   VkBuffer buf1 = VK_NULL_HANDLE, buf2 = VK_NULL_HANDLE;
   VkDeviceMemory mem1 = VK_NULL_HANDLE, mem2 = VK_NULL_HANDLE;
   void *map1 = NULL, *map2 = NULL;
   int dma_fd = -1, opaque_fd = -1;
   struct p6_compute_ctx cctx = {0};

   if (p_vkCreateBuffer(env->device, &b_ci, NULL, &buf1) != VK_SUCCESS) {
      P6_FAIL("DMA-BUF export vkCreateBuffer(buf1) failed\n");
      return;
   }

   VkMemoryRequirements reqs = {0};
   p_vkGetBufferMemoryRequirements(env->device, buf1, &reqs);
   uint32_t mt = p6_find_mem_type(
      env->mem_props, reqs.memoryTypeBits,
      VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
   if (mt == UINT32_MAX) {
      P6_FAIL("DMA-BUF export: no HOST_VISIBLE|HOST_COHERENT memType\n");
      goto cleanup;
   }

   VkExportMemoryAllocateInfo exp_ai = {
      .sType = VK_STRUCTURE_TYPE_EXPORT_MEMORY_ALLOCATE_INFO,
      .handleTypes = VK_EXTERNAL_MEMORY_HANDLE_TYPE_DMA_BUF_BIT_EXT |
                     VK_EXTERNAL_MEMORY_HANDLE_TYPE_OPAQUE_FD_BIT,
   };
   VkMemoryAllocateInfo mai1 = {
      .sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO,
      .pNext = &exp_ai,
      .allocationSize = reqs.size,
      .memoryTypeIndex = mt,
   };
   VkResult vr = p_vkAllocateMemory(env->device, &mai1, NULL, &mem1);
   if (vr != VK_SUCCESS) {
      P6_FAIL("DMA-BUF export vkAllocateMemory(mem1) = %d\n", vr);
      goto cleanup;
   }
   if (p_vkBindBufferMemory(env->device, buf1, mem1, 0) != VK_SUCCESS) {
      P6_FAIL("DMA-BUF export vkBindBufferMemory(buf1) failed\n");
      goto cleanup;
   }

   VkMemoryGetFdInfoKHR gfi_dma = {
      .sType = VK_STRUCTURE_TYPE_MEMORY_GET_FD_INFO_KHR,
      .memory = mem1,
      .handleType = VK_EXTERNAL_MEMORY_HANDLE_TYPE_DMA_BUF_BIT_EXT,
   };
   vr = p_vkGetMemoryFdKHR(env->device, &gfi_dma, &dma_fd);
   if (vr != VK_SUCCESS || dma_fd < 0) {
      P6_FAIL("vkGetMemoryFdKHR(DMA_BUF) failed: vr=%d fd=%d\n", vr, dma_fd);
      goto cleanup;
   }
   off_t dma_len = lseek(dma_fd, 0, SEEK_END);

   VkMemoryGetFdInfoKHR gfi_op = gfi_dma;
   gfi_op.handleType = VK_EXTERNAL_MEMORY_HANDLE_TYPE_OPAQUE_FD_BIT;
   vr = p_vkGetMemoryFdKHR(env->device, &gfi_op, &opaque_fd);
   if (vr != VK_SUCCESS || opaque_fd < 0) {
      P6_FAIL("vkGetMemoryFdKHR(OPAQUE_FD) failed: vr=%d fd=%d\n", vr, opaque_fd);
      goto cleanup;
   }
   off_t op_len = lseek(opaque_fd, 0, SEEK_END);
   close(opaque_fd);
   opaque_fd = -1;

   VkMemoryFdPropertiesKHR fd_props = {
      .sType = VK_STRUCTURE_TYPE_MEMORY_FD_PROPERTIES_KHR,
   };
   uint32_t import_bits = reqs.memoryTypeBits;
   if (p_vkGetMemoryFdPropertiesKHR &&
       p_vkGetMemoryFdPropertiesKHR(
          env->device, VK_EXTERNAL_MEMORY_HANDLE_TYPE_DMA_BUF_BIT_EXT, dma_fd,
          &fd_props) == VK_SUCCESS &&
       fd_props.memoryTypeBits != 0) {
      import_bits &= fd_props.memoryTypeBits;
   }
   uint32_t mt2 = p6_find_mem_type(
      env->mem_props, import_bits,
      VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
   if (mt2 == UINT32_MAX)
      mt2 = p6_find_mem_type(env->mem_props, import_bits,
                             VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT);
   if (mt2 == UINT32_MAX) {
      P6_FAIL("DMA-BUF re-import: no HOST_VISIBLE memType in bits 0x%x\n",
              import_bits);
      goto cleanup;
   }

   if (p_vkCreateBuffer(env->device, &b_ci, NULL, &buf2) != VK_SUCCESS) {
      P6_FAIL("DMA-BUF re-import vkCreateBuffer(buf2) failed\n");
      goto cleanup;
   }

   VkImportMemoryFdInfoKHR imp_fi = {
      .sType = VK_STRUCTURE_TYPE_IMPORT_MEMORY_FD_INFO_KHR,
      .handleType = VK_EXTERNAL_MEMORY_HANDLE_TYPE_DMA_BUF_BIT_EXT,
      .fd = dma_fd,
   };
   VkMemoryAllocateInfo mai2 = {
      .sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO,
      .pNext = &imp_fi,
      .allocationSize = reqs.size,
      .memoryTypeIndex = mt2,
   };
   vr = p_vkAllocateMemory(env->device, &mai2, NULL, &mem2);
   if (vr != VK_SUCCESS) {
      P6_FAIL("DMA-BUF re-import vkAllocateMemory(mem2) = %d\n", vr);
      goto cleanup;
   }
   /* Ownership of dma_fd transferred to mem2 on VK_SUCCESS. */
   dma_fd = -1;

   if (p_vkBindBufferMemory(env->device, buf2, mem2, 0) != VK_SUCCESS ||
       p_vkMapMemory(env->device, mem1, 0, buf_size, 0, &map1) != VK_SUCCESS ||
       p_vkMapMemory(env->device, mem2, 0, buf_size, 0, &map2) != VK_SUCCESS) {
      P6_FAIL("DMA-BUF bind/map failed\n");
      goto cleanup;
   }

   volatile uint32_t *u1 = (volatile uint32_t *)map1;
   for (uint32_t i = 0; i < N_ELEMS; i++)
      u1[i] = 0x2000u + i;

   if (!p6_compute_ctx_init(&cctx, env->device, env->get_dev_proc,
                            env->compute_spv, env->compute_spv_bytes, 2) ||
       !p6_run_compute_once(&cctx, env->queue, buf1, buf_size, N_ELEMS)) {
      P6_FAIL("DMA-BUF compute dispatch failed\n");
      goto cleanup;
   }

   volatile uint32_t *u2 = (volatile uint32_t *)map2;
   uint32_t exact = 0;
   for (uint32_t i = 0; i < N_ELEMS; i++) {
      if (u2[i] == 0x2000u + i + 42u)
         exact++;
   }

   p6_compute_ctx_fini(&cctx);
   p_vkUnmapMemory(env->device, mem2);
   map2 = NULL;
   p_vkUnmapMemory(env->device, mem1);
   map1 = NULL;
   p_vkDestroyBuffer(env->device, buf2, NULL);
   buf2 = VK_NULL_HANDLE;
   p_vkDestroyBuffer(env->device, buf1, NULL);
   buf1 = VK_NULL_HANDLE;
   p_vkFreeMemory(env->device, mem2, NULL);
   mem2 = VK_NULL_HANDLE;
   p_vkFreeMemory(env->device, mem1, NULL);
   mem1 = VK_NULL_HANDLE;

   int fds_after = p6_count_open_fds();
   bool ok = (exact == N_ELEMS && dma_len >= (off_t)buf_size &&
              op_len >= (off_t)buf_size && fds_after == fds_before);
   if (ok) {
      P6_PASS("DMA-BUF+OPAQUE_FD export/import: len=%lld/%lldB gpu_cross_readback=%u/%u openFDs=%d->%d\n",
              (long long)dma_len, (long long)op_len, exact, N_ELEMS, fds_before,
              fds_after);
   } else {
      P6_FAIL("DMA-BUF export/import mismatch: len=%lld/%lldB exact=%u/%u openFDs=%d->%d\n",
              (long long)dma_len, (long long)op_len, exact, N_ELEMS, fds_before,
              fds_after);
   }
   return;

cleanup:
   p6_compute_ctx_fini(&cctx);
   if (map2 && mem2)
      p_vkUnmapMemory(env->device, mem2);
   if (map1 && mem1)
      p_vkUnmapMemory(env->device, mem1);
   if (buf2)
      p_vkDestroyBuffer(env->device, buf2, NULL);
   if (buf1)
      p_vkDestroyBuffer(env->device, buf1, NULL);
   if (mem2)
      p_vkFreeMemory(env->device, mem2, NULL);
   if (mem1)
      p_vkFreeMemory(env->device, mem1, NULL);
   if (dma_fd >= 0)
      close(dma_fd);
   if (opaque_fd >= 0)
      close(opaque_fd);
}

/* =========================================================================
 * 20. VK_EXT_map_memory_placed (MAP_FIXED + UNMAP_RESERVE) + GPU Coherency
 * ========================================================================= */
static void
test_map_memory_placed(const struct smoke_phase6_env *env)
{
   P6_LOG("\n================================================================\n");
   P6_LOG("  20. VK_EXT_map_memory_placed (MAP_FIXED / UNMAP_RESERVE)\n");
   P6_LOG("================================================================\n");

   P6_LOAD_INST(vkGetPhysicalDeviceFeatures2);
   P6_LOAD_INST(vkGetPhysicalDeviceProperties2);
   P6_LOAD_INST(vkCreateDevice);
   P6_LOAD_INST(vkGetDeviceProcAddr);

   VkPhysicalDeviceMapMemoryPlacedFeaturesEXT placed_feats = {
      .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MAP_MEMORY_PLACED_FEATURES_EXT,
   };
   VkPhysicalDeviceFeatures2 feats2 = {
      .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2,
      .pNext = &placed_feats,
   };
   p_vkGetPhysicalDeviceFeatures2(env->pdev, &feats2);

   VkPhysicalDeviceMapMemoryPlacedPropertiesEXT placed_props = {
      .sType =
         VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MAP_MEMORY_PLACED_PROPERTIES_EXT,
   };
   VkPhysicalDeviceProperties2 props2 = {
      .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2,
      .pNext = &placed_props,
   };
   p_vkGetPhysicalDeviceProperties2(env->pdev, &props2);

   if (!placed_feats.memoryMapPlaced || !placed_feats.memoryUnmapReserve ||
       placed_props.minPlacedMemoryMapAlignment == 0) {
      P6_FAIL("VK_EXT_map_memory_placed unavailable (placed=%d reserve=%d align=%" PRIu64 ")\n",
              placed_feats.memoryMapPlaced, placed_feats.memoryUnmapReserve,
              (uint64_t)placed_props.minPlacedMemoryMapAlignment);
      return;
   }

   float q_prio = 1.0f;
   VkDeviceQueueCreateInfo q_ci = {
      .sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO,
      .queueFamilyIndex = 0,
      .queueCount = 1,
      .pQueuePriorities = &q_prio,
   };
   VkPhysicalDeviceMapMemoryPlacedFeaturesEXT enable_placed = {
      .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MAP_MEMORY_PLACED_FEATURES_EXT,
      .memoryMapPlaced = VK_TRUE,
      .memoryUnmapReserve = VK_TRUE,
   };
   static const char *const kExts[] = {
      "VK_KHR_map_memory2",
      VK_EXT_MAP_MEMORY_PLACED_EXTENSION_NAME,
   };
   VkDeviceCreateInfo dev_ci = {
      .sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO,
      .pNext = &enable_placed,
      .queueCreateInfoCount = 1,
      .pQueueCreateInfos = &q_ci,
      .enabledExtensionCount = (uint32_t)(sizeof(kExts) / sizeof(kExts[0])),
      .ppEnabledExtensionNames = kExts,
   };
   VkDevice pdev_dev = VK_NULL_HANDLE;
   VkResult vr = p_vkCreateDevice(env->pdev, &dev_ci, NULL, &pdev_dev);
   if (vr != VK_SUCCESS || pdev_dev == VK_NULL_HANDLE) {
      P6_FAIL("Placed-map vkCreateDevice failed: %d\n", vr);
      return;
   }

   P6_LOAD_DEV(pdev_dev, p_vkGetDeviceProcAddr, vkDestroyDevice);
   P6_LOAD_DEV(pdev_dev, p_vkGetDeviceProcAddr, vkGetDeviceQueue);
   P6_LOAD_DEV(pdev_dev, p_vkGetDeviceProcAddr, vkCreateBuffer);
   P6_LOAD_DEV(pdev_dev, p_vkGetDeviceProcAddr, vkDestroyBuffer);
   P6_LOAD_DEV(pdev_dev, p_vkGetDeviceProcAddr, vkGetBufferMemoryRequirements);
   P6_LOAD_DEV(pdev_dev, p_vkGetDeviceProcAddr, vkAllocateMemory);
   P6_LOAD_DEV(pdev_dev, p_vkGetDeviceProcAddr, vkFreeMemory);
   P6_LOAD_DEV(pdev_dev, p_vkGetDeviceProcAddr, vkBindBufferMemory);
   P6_LOAD_DEV(pdev_dev, p_vkGetDeviceProcAddr, vkMapMemory2KHR);
   P6_LOAD_DEV(pdev_dev, p_vkGetDeviceProcAddr, vkUnmapMemory2KHR);

   VkQueue pqueue = VK_NULL_HANDLE;
   p_vkGetDeviceQueue(pdev_dev, 0, 0, &pqueue);

   const size_t align = (size_t)placed_props.minPlacedMemoryMapAlignment;
   const size_t map_size = (align > 16384) ? align : 16384;
   const size_t reserve_len = map_size + align;
   void *raw_reserve = mmap(NULL, reserve_len, PROT_NONE,
                            MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
   if (raw_reserve == MAP_FAILED) {
      P6_FAIL("Placed-map PROT_NONE reservation failed: errno=%d\n", errno);
      p_vkDestroyDevice(pdev_dev, NULL);
      return;
   }
   uintptr_t aligned_u = ((uintptr_t)raw_reserve + (align - 1)) & ~(align - 1);
   void *placed_addr = (void *)aligned_u;

   VkBuffer buf = VK_NULL_HANDLE;
   VkDeviceMemory mem = VK_NULL_HANDLE;
   struct p6_compute_ctx cctx = {0};
   bool mapped = false;

   VkBufferCreateInfo b_ci = {
      .sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO,
      .size = map_size,
      .usage = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT,
      .sharingMode = VK_SHARING_MODE_EXCLUSIVE,
   };
   if (p_vkCreateBuffer(pdev_dev, &b_ci, NULL, &buf) != VK_SUCCESS) {
      P6_FAIL("Placed-map vkCreateBuffer failed\n");
      goto cleanup;
   }

   VkMemoryRequirements reqs = {0};
   p_vkGetBufferMemoryRequirements(pdev_dev, buf, &reqs);
   uint32_t mt = p6_find_mem_type(
      env->mem_props, reqs.memoryTypeBits,
      VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
   if (mt == UINT32_MAX) {
      P6_FAIL("Placed-map: no HOST_VISIBLE|HOST_COHERENT memType\n");
      goto cleanup;
   }

   VkMemoryAllocateInfo mai = {
      .sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO,
      .allocationSize = (reqs.size > map_size) ? reqs.size : map_size,
      .memoryTypeIndex = mt,
   };
   vr = p_vkAllocateMemory(pdev_dev, &mai, NULL, &mem);
   if (vr != VK_SUCCESS ||
       p_vkBindBufferMemory(pdev_dev, buf, mem, 0) != VK_SUCCESS) {
      P6_FAIL("Placed-map alloc/bind failed: %d\n", vr);
      goto cleanup;
   }

   VkMemoryMapPlacedInfoEXT pinfo = {
      .sType = VK_STRUCTURE_TYPE_MEMORY_MAP_PLACED_INFO_EXT,
      .pPlacedAddress = placed_addr,
   };
   VkMemoryMapInfoKHR mmi = {
      .sType = VK_STRUCTURE_TYPE_MEMORY_MAP_INFO_KHR,
      .pNext = &pinfo,
      .flags = VK_MEMORY_MAP_PLACED_BIT_EXT,
      .memory = mem,
      .offset = 0,
      .size = map_size,
   };
   void *ptr1 = NULL;
   vr = p_vkMapMemory2KHR(pdev_dev, &mmi, &ptr1);
   if (vr != VK_SUCCESS || ptr1 != placed_addr) {
      P6_FAIL("vkMapMemory2KHR(PLACED) failed: vr=%d ptr=%p want=%p\n",
              vr, ptr1, placed_addr);
      goto cleanup;
   }
   mapped = true;

   enum { N_ELEMS = 1024 };
   volatile uint32_t *u = (volatile uint32_t *)ptr1;
   for (uint32_t i = 0; i < N_ELEMS; i++)
      u[i] = 0x5000u + i;

   if (!p6_compute_ctx_init(&cctx, pdev_dev, p_vkGetDeviceProcAddr,
                            env->compute_spv, env->compute_spv_bytes, 2) ||
       !p6_run_compute_once(&cctx, pqueue, buf, map_size, N_ELEMS)) {
      P6_FAIL("Placed-map compute dispatch failed\n");
      goto cleanup;
   }

   uint32_t exact1 = 0;
   for (uint32_t i = 0; i < N_ELEMS; i++) {
      if (u[i] == 0x5000u + i + 42u)
         exact1++;
   }

   /* Unmap with RESERVE_BIT_EXT, then re-place at the exact same address! */
   VkMemoryUnmapInfoKHR umi_res = {
      .sType = VK_STRUCTURE_TYPE_MEMORY_UNMAP_INFO_KHR,
      .flags = VK_MEMORY_UNMAP_RESERVE_BIT_EXT,
      .memory = mem,
   };
   vr = p_vkUnmapMemory2KHR(pdev_dev, &umi_res);
   mapped = false;
   if (vr != VK_SUCCESS) {
      P6_FAIL("vkUnmapMemory2KHR(RESERVE) failed: %d\n", vr);
      goto cleanup;
   }

   void *ptr2 = NULL;
   vr = p_vkMapMemory2KHR(pdev_dev, &mmi, &ptr2);
   if (vr != VK_SUCCESS || ptr2 != placed_addr) {
      P6_FAIL("Placed re-map after UNMAP_RESERVE failed: vr=%d ptr2=%p want=%p\n",
              vr, ptr2, placed_addr);
      goto cleanup;
   }
   mapped = true;

   volatile uint32_t *u2 = (volatile uint32_t *)ptr2;
   uint32_t exact2 = 0;
   for (uint32_t i = 0; i < N_ELEMS; i++) {
      if (u2[i] == 0x5000u + i + 42u)
         exact2++;
   }

   VkMemoryUnmapInfoKHR umi_end = {
      .sType = VK_STRUCTURE_TYPE_MEMORY_UNMAP_INFO_KHR,
      .flags = VK_MEMORY_UNMAP_RESERVE_BIT_EXT,
      .memory = mem,
   };
   p_vkUnmapMemory2KHR(pdev_dev, &umi_end);
   mapped = false;

   if (exact1 == N_ELEMS && exact2 == N_ELEMS) {
      P6_PASS("Placed MAP_FIXED + UNMAP_RESERVE (align=%zu): addr=%p gpu=%u/%u remap=%u/%u\n",
              align, placed_addr, exact1, N_ELEMS, exact2, N_ELEMS);
   } else {
      P6_FAIL("Placed-map coherency mismatch: gpu=%u/%u remap=%u/%u\n",
              exact1, N_ELEMS, exact2, N_ELEMS);
   }

cleanup:
   p6_compute_ctx_fini(&cctx);
   if (mapped && mem) {
      VkMemoryUnmapInfoKHR umi = {
         .sType = VK_STRUCTURE_TYPE_MEMORY_UNMAP_INFO_KHR,
         .flags = VK_MEMORY_UNMAP_RESERVE_BIT_EXT,
         .memory = mem,
      };
      p_vkUnmapMemory2KHR(pdev_dev, &umi);
   }
   if (buf)
      p_vkDestroyBuffer(pdev_dev, buf, NULL);
   if (mem)
      p_vkFreeMemory(pdev_dev, mem, NULL);
   p_vkDestroyDevice(pdev_dev, NULL);
   munmap(raw_reserve, reserve_len);
}

/* =========================================================================
 * 21. Async External sync_file KCPU FENCE_WAIT + Android Shader Disk Cache
 *     + L2-Warm Multi-Submit Throughput Benchmark
 * ========================================================================= */
static void
p6_scan_dir_bytes(const char *path, int *out_files, uint64_t *out_bytes)
{
   DIR *d = opendir(path);
   if (!d)
      return;
   struct dirent *ent;
   char child[512];
   while ((ent = readdir(d)) != NULL) {
      if (ent->d_name[0] == '.')
         continue;
      snprintf(child, sizeof(child), "%s/%s", path, ent->d_name);
      struct stat st;
      if (stat(child, &st) != 0)
         continue;
      if (S_ISDIR(st.st_mode)) {
         p6_scan_dir_bytes(child, out_files, out_bytes);
      } else if (S_ISREG(st.st_mode)) {
         (*out_files)++;
         *out_bytes += (uint64_t)st.st_size;
      }
   }
   closedir(d);
}

static void
test_kcpu_in_fence_shader_cache_and_l2_bench(const struct smoke_phase6_env *env)
{
   P6_LOG("\n================================================================\n");
   P6_LOG("  21. KCPU FENCE_WAIT + SHADER DISK CACHE + L2-WARM BENCHMARK\n");
   P6_LOG("================================================================\n");

   VkDevice dev = env->device;
   PFN_vkGetDeviceProcAddr gdpa = env->get_dev_proc;

   P6_LOAD_DEV(dev, gdpa, vkCreateBuffer);
   P6_LOAD_DEV(dev, gdpa, vkDestroyBuffer);
   P6_LOAD_DEV(dev, gdpa, vkGetBufferMemoryRequirements);
   P6_LOAD_DEV(dev, gdpa, vkAllocateMemory);
   P6_LOAD_DEV(dev, gdpa, vkFreeMemory);
   P6_LOAD_DEV(dev, gdpa, vkBindBufferMemory);
   P6_LOAD_DEV(dev, gdpa, vkMapMemory);
   P6_LOAD_DEV(dev, gdpa, vkUnmapMemory);
   P6_LOAD_DEV(dev, gdpa, vkAllocateDescriptorSets);
   P6_LOAD_DEV(dev, gdpa, vkUpdateDescriptorSets);
   P6_LOAD_DEV(dev, gdpa, vkAllocateCommandBuffers);
   P6_LOAD_DEV(dev, gdpa, vkFreeCommandBuffers);
   P6_LOAD_DEV(dev, gdpa, vkBeginCommandBuffer);
   P6_LOAD_DEV(dev, gdpa, vkEndCommandBuffer);
   P6_LOAD_DEV(dev, gdpa, vkCmdBindPipeline);
   P6_LOAD_DEV(dev, gdpa, vkCmdBindDescriptorSets);
   P6_LOAD_DEV(dev, gdpa, vkCmdDispatch);
   P6_LOAD_DEV(dev, gdpa, vkCreateSemaphore);
   P6_LOAD_DEV(dev, gdpa, vkDestroySemaphore);
   P6_LOAD_DEV(dev, gdpa, vkGetSemaphoreFdKHR);
   P6_LOAD_DEV(dev, gdpa, vkImportSemaphoreFdKHR);
   P6_LOAD_DEV(dev, gdpa, vkCreateFence);
   P6_LOAD_DEV(dev, gdpa, vkDestroyFence);
   P6_LOAD_DEV(dev, gdpa, vkResetFences);
   P6_LOAD_DEV(dev, gdpa, vkGetFenceStatus);
   P6_LOAD_DEV(dev, gdpa, vkWaitForFences);
   P6_LOAD_DEV(dev, gdpa, vkQueueSubmit);

   /* 21a. Async External sync_file Import (KCPU FENCE_WAIT -> GPU SYNC_WAIT64) */
   {
      int fds_before = p6_count_open_fds();
      enum { N_ELEMS = 65536, N_PRE = 6 };
      const VkDeviceSize bsz = (VkDeviceSize)N_ELEMS * sizeof(uint32_t);

      struct p6_compute_ctx cctx = {0};
      VkBuffer buf = VK_NULL_HANDLE;
      VkDeviceMemory mem = VK_NULL_HANDLE;
      void *map = NULL;
      VkSemaphore sem_exp = VK_NULL_HANDLE, sem_imp = VK_NULL_HANDLE;
      VkFence fence = VK_NULL_HANDLE;
      VkCommandBuffer cmd = VK_NULL_HANDLE;
      int sync_fd = -1;

      if (!p6_compute_ctx_init(&cctx, dev, gdpa, env->compute_spv,
                               env->compute_spv_bytes, 2)) {
         P6_FAIL("KCPU FENCE_WAIT: compute ctx init failed\n");
         goto end_21a;
      }

      VkBufferCreateInfo b_ci = {
         .sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO,
         .size = bsz,
         .usage = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT,
         .sharingMode = VK_SHARING_MODE_EXCLUSIVE,
      };
      if (p_vkCreateBuffer(dev, &b_ci, NULL, &buf) != VK_SUCCESS)
         goto fail_21a;
      VkMemoryRequirements reqs = {0};
      p_vkGetBufferMemoryRequirements(dev, buf, &reqs);
      uint32_t mt = p6_find_mem_type(
         env->mem_props, reqs.memoryTypeBits,
         VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT |
            VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
      VkMemoryAllocateInfo mai = {
         .sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO,
         .allocationSize = reqs.size,
         .memoryTypeIndex = mt,
      };
      if (mt == UINT32_MAX ||
          p_vkAllocateMemory(dev, &mai, NULL, &mem) != VK_SUCCESS ||
          p_vkBindBufferMemory(dev, buf, mem, 0) != VK_SUCCESS ||
          p_vkMapMemory(dev, mem, 0, bsz, 0, &map) != VK_SUCCESS)
         goto fail_21a;

      volatile uint32_t *u = (volatile uint32_t *)map;
      for (uint32_t i = 0; i < N_ELEMS; i++)
         u[i] = 0x100u + i;

      VkDescriptorSet dset = VK_NULL_HANDLE;
      VkDescriptorSetAllocateInfo ds_ai = {
         .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO,
         .descriptorPool = cctx.dpool,
         .descriptorSetCount = 1,
         .pSetLayouts = &cctx.dsl,
      };
      if (p_vkAllocateDescriptorSets(dev, &ds_ai, &dset) != VK_SUCCESS)
         goto fail_21a;
      VkDescriptorBufferInfo dbi = { .buffer = buf, .offset = 0, .range = bsz };
      VkWriteDescriptorSet wds = {
         .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,
         .dstSet = dset,
         .dstBinding = 0,
         .descriptorCount = 1,
         .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,
         .pBufferInfo = &dbi,
      };
      p_vkUpdateDescriptorSets(dev, 1, &wds, 0, NULL);

      VkCommandBufferAllocateInfo cb_ai = {
         .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO,
         .commandPool = cctx.pool,
         .level = VK_COMMAND_BUFFER_LEVEL_PRIMARY,
         .commandBufferCount = 1,
      };
      if (p_vkAllocateCommandBuffers(dev, &cb_ai, &cmd) != VK_SUCCESS)
         goto fail_21a;
      VkCommandBufferBeginInfo bi = {
         .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO,
         .flags = VK_COMMAND_BUFFER_USAGE_SIMULTANEOUS_USE_BIT,
      };
      p_vkBeginCommandBuffer(cmd, &bi);
      p_vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, cctx.pipe);
      p_vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, cctx.pl, 0,
                                1, &dset, 0, NULL);
      p_vkCmdDispatch(cmd, N_ELEMS, 1, 1);
      p_vkEndCommandBuffer(cmd);

      VkExportSemaphoreCreateInfo es_ci = {
         .sType = VK_STRUCTURE_TYPE_EXPORT_SEMAPHORE_CREATE_INFO,
         .handleTypes = VK_EXTERNAL_SEMAPHORE_HANDLE_TYPE_SYNC_FD_BIT,
      };
      VkSemaphoreCreateInfo s_exp_ci = {
         .sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO,
         .pNext = &es_ci,
      };
      VkSemaphoreCreateInfo s_imp_ci = {
         .sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO,
      };
      VkFenceCreateInfo f_ci = { .sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO };
      if (p_vkCreateSemaphore(dev, &s_exp_ci, NULL, &sem_exp) != VK_SUCCESS ||
          p_vkCreateSemaphore(dev, &s_imp_ci, NULL, &sem_imp) != VK_SUCCESS ||
          p_vkCreateFence(dev, &f_ci, NULL, &fence) != VK_SUCCESS)
         goto fail_21a;

      /* Submit N_PRE heavy compute dispatches; final one signals sem_exp. */
      for (int k = 0; k < N_PRE; k++) {
         VkSubmitInfo si = {
            .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO,
            .commandBufferCount = 1,
            .pCommandBuffers = &cmd,
            .signalSemaphoreCount = (k == N_PRE - 1) ? 1u : 0u,
            .pSignalSemaphores = (k == N_PRE - 1) ? &sem_exp : NULL,
         };
         if (p_vkQueueSubmit(env->queue, 1, &si, VK_NULL_HANDLE) != VK_SUCCESS)
            goto fail_21a;
      }

      VkSemaphoreGetFdInfoKHR sgfi = {
         .sType = VK_STRUCTURE_TYPE_SEMAPHORE_GET_FD_INFO_KHR,
         .semaphore = sem_exp,
         .handleType = VK_EXTERNAL_SEMAPHORE_HANDLE_TYPE_SYNC_FD_BIT,
      };
      if (p_vkGetSemaphoreFdKHR(dev, &sgfi, &sync_fd) != VK_SUCCESS ||
          sync_fd < 0) {
         P6_FAIL("KCPU FENCE_WAIT: vkGetSemaphoreFdKHR failed (fd=%d)\n",
                 sync_fd);
         goto end_21a;
      }

      struct pollfd pfd = { .fd = sync_fd, .events = POLLIN };
      bool was_pending = (poll(&pfd, 1, 0) == 0);

      VkImportSemaphoreFdInfoKHR isfi = {
         .sType = VK_STRUCTURE_TYPE_IMPORT_SEMAPHORE_FD_INFO_KHR,
         .semaphore = sem_imp,
         .flags = VK_SEMAPHORE_IMPORT_TEMPORARY_BIT,
         .handleType = VK_EXTERNAL_SEMAPHORE_HANDLE_TYPE_SYNC_FD_BIT,
         .fd = sync_fd,
      };
      if (p_vkImportSemaphoreFdKHR(dev, &isfi) != VK_SUCCESS) {
         P6_FAIL("KCPU FENCE_WAIT: vkImportSemaphoreFdKHR failed\n");
         goto end_21a;
      }
      sync_fd = -1; /* owned by sem_imp */

      VkPipelineStageFlags wait_stage = VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT;
      VkSubmitInfo dep_si = {
         .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO,
         .waitSemaphoreCount = 1,
         .pWaitSemaphores = &sem_imp,
         .pWaitDstStageMask = &wait_stage,
         .commandBufferCount = 1,
         .pCommandBuffers = &cmd,
      };
      uint64_t t0 = p6_now_ns();
      VkResult sr = p_vkQueueSubmit(env->queue, 1, &dep_si, fence);
      uint64_t submit_us = (p6_now_ns() - t0) / 1000ull;
      VkResult imm = p_vkGetFenceStatus(dev, fence);
      VkResult wr = (sr == VK_SUCCESS)
                       ? p_vkWaitForFences(dev, 1, &fence, VK_TRUE,
                                           5000000000ull)
                       : sr;
      uint64_t total_us = (p6_now_ns() - t0) / 1000ull;

      uint32_t exact = 0;
      const uint32_t expected_add = (uint32_t)(N_PRE + 1) * 42u;
      for (uint32_t i = 0; i < N_ELEMS; i++) {
         if (u[i] == 0x100u + i + expected_add)
            exact++;
      }

      p_vkDestroyFence(dev, fence, NULL);
      fence = VK_NULL_HANDLE;
      p_vkDestroySemaphore(dev, sem_imp, NULL);
      sem_imp = VK_NULL_HANDLE;
      p_vkDestroySemaphore(dev, sem_exp, NULL);
      sem_exp = VK_NULL_HANDLE;
      p_vkFreeCommandBuffers(dev, cctx.pool, 1, &cmd);
      cmd = VK_NULL_HANDLE;
      p_vkUnmapMemory(dev, mem);
      map = NULL;
      p_vkDestroyBuffer(dev, buf, NULL);
      buf = VK_NULL_HANDLE;
      p_vkFreeMemory(dev, mem, NULL);
      mem = VK_NULL_HANDLE;
      p6_compute_ctx_fini(&cctx);

      int fds_after = p6_count_open_fds();
      if (wr == VK_SUCCESS && exact == N_ELEMS && fds_after == fds_before) {
         P6_PASS("Async KCPU sync_file wait: pending=%d submit=%" PRIu64 "us total=%" PRIu64 "us imm=%s exact=%u/%u openFDs=%d->%d\n",
                 was_pending ? 1 : 0, submit_us, total_us,
                 imm == VK_NOT_READY ? "NOT_READY(async!)" : "SIGNALED",
                 exact, N_ELEMS, fds_before, fds_after);
      } else {
         P6_FAIL("Async KCPU sync_file wait failed: wr=%d exact=%u/%u openFDs=%d->%d\n",
                 wr, exact, N_ELEMS, fds_before, fds_after);
      }
      goto done_21a;

   fail_21a:
      P6_FAIL("Async KCPU sync_file wait setup failed\n");
   end_21a:
      if (sync_fd >= 0)
         close(sync_fd);
      if (fence)
         p_vkDestroyFence(dev, fence, NULL);
      if (sem_imp)
         p_vkDestroySemaphore(dev, sem_imp, NULL);
      if (sem_exp)
         p_vkDestroySemaphore(dev, sem_exp, NULL);
      if (cmd)
         p_vkFreeCommandBuffers(dev, cctx.pool, 1, &cmd);
      if (map && mem)
         p_vkUnmapMemory(dev, mem);
      if (buf)
         p_vkDestroyBuffer(dev, buf, NULL);
      if (mem)
         p_vkFreeMemory(dev, mem, NULL);
      p6_compute_ctx_fini(&cctx);
   done_21a:;
   }

   /* 21b. Android Mesa Shader Disk Cache verification */
   {
      unsigned uid_user = (unsigned)(getuid() / 100000u);
      static const char *const kSubdirs[] = {
         "mesa_shader_cache_db",
         "mesa_shader_cache",
      };
      int total_files = 0;
      uint64_t total_bytes = 0;
      char found_path[256] = "(none)";

      /* Give Mesa's background disk-cache writer thread a brief moment to flush
       * compiled pipelines from earlier tests on a cold first install.
       */
      for (int attempt = 0; attempt < 5 && total_files == 0; attempt++) {
         for (size_t i = 0; i < sizeof(kSubdirs) / sizeof(kSubdirs[0]); i++) {
            char dir_path[256];
            snprintf(dir_path, sizeof(dir_path),
                     "/data/user/%u/dev.panvkg720.smoke/cache/%s", uid_user,
                     kSubdirs[i]);
            int f = 0;
            uint64_t b = 0;
            p6_scan_dir_bytes(dir_path, &f, &b);
            if (f > 0) {
               total_files += f;
               total_bytes += b;
               snprintf(found_path, sizeof(found_path), "%s", kSubdirs[i]);
            }
         }
         if (total_files == 0)
            usleep(20000);
      }

      if (total_files > 0 && total_bytes > 0) {
         P6_PASS("Android Shader Disk Cache: %s (%d files, %" PRIu64 " bytes persisted)\n",
                 found_path, total_files, total_bytes);
      } else {
         P6_FAIL("Android Shader Disk Cache empty under /data/user/%u/dev.panvkg720.smoke/cache\n",
                 uid_user);
      }
   }

   /* 21c. L2-Warm Multi-Submit Throughput Benchmark (200x 512 KiB working set
    * inside Mali-G720's 2 MiB L2 cache with 4-deep async ring pipelining)
    */
   {
      int fds_before = p6_count_open_fds();
      enum { N_ELEMS = 131072, N_ITERS = 200, RING = 4 };
      const VkDeviceSize bsz = (VkDeviceSize)N_ELEMS * sizeof(uint32_t); /* 512 KiB */

      struct p6_compute_ctx cctx = {0};
      VkBuffer buf = VK_NULL_HANDLE;
      VkDeviceMemory mem = VK_NULL_HANDLE;
      void *map = NULL;
      VkCommandBuffer cmd = VK_NULL_HANDLE;
      VkFence fences[RING] = {0};

      if (!p6_compute_ctx_init(&cctx, dev, gdpa, env->compute_spv,
                               env->compute_spv_bytes, 2))
         goto fail_21c;

      VkBufferCreateInfo b_ci = {
         .sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO,
         .size = bsz,
         .usage = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT,
         .sharingMode = VK_SHARING_MODE_EXCLUSIVE,
      };
      if (p_vkCreateBuffer(dev, &b_ci, NULL, &buf) != VK_SUCCESS)
         goto fail_21c;
      VkMemoryRequirements reqs = {0};
      p_vkGetBufferMemoryRequirements(dev, buf, &reqs);
      uint32_t mt = p6_find_mem_type(
         env->mem_props, reqs.memoryTypeBits,
         VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT |
            VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
      VkMemoryAllocateInfo mai = {
         .sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO,
         .allocationSize = reqs.size,
         .memoryTypeIndex = mt,
      };
      if (mt == UINT32_MAX ||
          p_vkAllocateMemory(dev, &mai, NULL, &mem) != VK_SUCCESS ||
          p_vkBindBufferMemory(dev, buf, mem, 0) != VK_SUCCESS ||
          p_vkMapMemory(dev, mem, 0, bsz, 0, &map) != VK_SUCCESS)
         goto fail_21c;

      volatile uint32_t *u = (volatile uint32_t *)map;
      for (uint32_t i = 0; i < N_ELEMS; i++)
         u[i] = i;

      VkDescriptorSet dset = VK_NULL_HANDLE;
      VkDescriptorSetAllocateInfo ds_ai = {
         .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO,
         .descriptorPool = cctx.dpool,
         .descriptorSetCount = 1,
         .pSetLayouts = &cctx.dsl,
      };
      if (p_vkAllocateDescriptorSets(dev, &ds_ai, &dset) != VK_SUCCESS)
         goto fail_21c;
      VkDescriptorBufferInfo dbi = { .buffer = buf, .offset = 0, .range = bsz };
      VkWriteDescriptorSet wds = {
         .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,
         .dstSet = dset,
         .dstBinding = 0,
         .descriptorCount = 1,
         .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,
         .pBufferInfo = &dbi,
      };
      p_vkUpdateDescriptorSets(dev, 1, &wds, 0, NULL);

      VkCommandBufferAllocateInfo cb_ai = {
         .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO,
         .commandPool = cctx.pool,
         .level = VK_COMMAND_BUFFER_LEVEL_PRIMARY,
         .commandBufferCount = 1,
      };
      if (p_vkAllocateCommandBuffers(dev, &cb_ai, &cmd) != VK_SUCCESS)
         goto fail_21c;
      VkCommandBufferBeginInfo bi = {
         .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO,
         .flags = VK_COMMAND_BUFFER_USAGE_SIMULTANEOUS_USE_BIT,
      };
      p_vkBeginCommandBuffer(cmd, &bi);
      p_vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, cctx.pipe);
      p_vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, cctx.pl, 0,
                                1, &dset, 0, NULL);
      p_vkCmdDispatch(cmd, N_ELEMS, 1, 1);
      p_vkEndCommandBuffer(cmd);

      VkFenceCreateInfo f_ci = {
         .sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO,
         .flags = VK_FENCE_CREATE_SIGNALED_BIT,
      };
      for (int r = 0; r < RING; r++) {
         if (p_vkCreateFence(dev, &f_ci, NULL, &fences[r]) != VK_SUCCESS)
            goto fail_21c;
      }

      uint64_t t0 = p6_now_ns();
      bool sub_ok = true;
      for (int it = 0; it < N_ITERS; it++) {
         VkFence f = fences[it % RING];
         if (p_vkWaitForFences(dev, 1, &f, VK_TRUE, 5000000000ull) !=
             VK_SUCCESS) {
            sub_ok = false;
            break;
         }
         p_vkResetFences(dev, 1, &f);
         VkSubmitInfo si = {
            .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO,
            .commandBufferCount = 1,
            .pCommandBuffers = &cmd,
         };
         if (p_vkQueueSubmit(env->queue, 1, &si, f) != VK_SUCCESS) {
            sub_ok = false;
            break;
         }
      }
      if (sub_ok &&
          p_vkWaitForFences(dev, RING, fences, VK_TRUE, 5000000000ull) !=
             VK_SUCCESS)
         sub_ok = false;
      uint64_t dt_ns = p6_now_ns() - t0;

      uint32_t exact = 0;
      const uint32_t want_add = (uint32_t)N_ITERS * 42u;
      for (uint32_t i = 0; i < N_ELEMS; i++) {
         if (u[i] == i + want_add)
            exact++;
      }

      for (int r = 0; r < RING; r++) {
         if (fences[r]) {
            p_vkDestroyFence(dev, fences[r], NULL);
            fences[r] = VK_NULL_HANDLE;
         }
      }
      p_vkFreeCommandBuffers(dev, cctx.pool, 1, &cmd);
      cmd = VK_NULL_HANDLE;
      p_vkUnmapMemory(dev, mem);
      map = NULL;
      p_vkDestroyBuffer(dev, buf, NULL);
      buf = VK_NULL_HANDLE;
      p_vkFreeMemory(dev, mem, NULL);
      mem = VK_NULL_HANDLE;
      p6_compute_ctx_fini(&cctx);

      int fds_after = p6_count_open_fds();
      double ms = (double)dt_ns / 1e6;
      double sps = (dt_ns > 0) ? ((double)N_ITERS * 1e9 / (double)dt_ns) : 0.0;
      double bw_gbs = (dt_ns > 0)
                         ? ((double)N_ITERS * 2.0 * (double)bsz / (double)dt_ns)
                         : 0.0;

      if (sub_ok && exact == N_ELEMS && fds_after == fds_before) {
         P6_PASS("L2-Warm 200x512KiB RMW: %.1f submits/s (%.2f ms total, %.2f GB/s) exact=%u/%u openFDs=%d->%d\n",
                 sps, ms, bw_gbs, exact, N_ELEMS, fds_before, fds_after);
      } else {
         P6_FAIL("L2-Warm 200x512KiB failed: ok=%d exact=%u/%u openFDs=%d->%d\n",
                 sub_ok ? 1 : 0, exact, N_ELEMS, fds_before, fds_after);
      }
      goto done_21c;

   fail_21c:
      P6_FAIL("L2-Warm 200x512KiB setup failed\n");
      for (int r = 0; r < RING; r++) {
         if (fences[r])
            p_vkDestroyFence(dev, fences[r], NULL);
      }
      if (cmd)
         p_vkFreeCommandBuffers(dev, cctx.pool, 1, &cmd);
      if (map && mem)
         p_vkUnmapMemory(dev, mem);
      if (buf)
         p_vkDestroyBuffer(dev, buf, NULL);
      if (mem)
         p_vkFreeMemory(dev, mem, NULL);
      p6_compute_ctx_fini(&cctx);
   done_21c:;
   }
}

/* =========================================================================
 * 22. Hardware Probe: /dev/dma_heap nodes & MT6899 ACE-Lite HW Coherency
 * ========================================================================= */
static void
test_dma_heap_and_acelite_probe(const struct smoke_phase6_env *env)
{
   P6_LOG("\n================================================================\n");
   P6_LOG("  22. HW PROBE: /dev/dma_heap/* & MT6899 ACE-LITE COHERENCY\n");
   P6_LOG("================================================================\n");

   /* 22a. Probe available dma_heap nodes */
   static const char *const kHeaps[] = {
      "/dev/dma_heap/system",
      "/dev/dma_heap/system-uncached",
      "/dev/dma_heap/mtk_mm",
      "/dev/dma_heap/mtk_mm-uncached",
   };
   for (size_t i = 0; i < sizeof(kHeaps) / sizeof(kHeaps[0]); i++) {
      int fd = open(kHeaps[i], O_RDONLY | O_CLOEXEC);
      if (fd >= 0) {
         P6_LOG("  [info] %-32s = OPEN OK\n", kHeaps[i]);
         close(fd);
      } else {
         P6_LOG("  [info] %-32s = %s (errno=%d)\n", kHeaps[i], strerror(errno),
                errno);
      }
   }

   /* 22b. Non-fatal live ACE-Lite hardware coherency probe via opt-in
    * PANVK_KBASE_IO_COHERENT=1 on an isolated VkInstance/VkDevice.
    */
   if (!env->create_instance || !env->hal_get_inst_proc) {
      P6_LOG("  [info] ACE-Lite probe skipped (HAL pointers unavailable)\n");
      return;
   }

   setenv("PANVK_KBASE_IO_COHERENT", "1", 1);

   VkApplicationInfo app = {
      .sType = VK_STRUCTURE_TYPE_APPLICATION_INFO,
      .pApplicationName = "panvk-acelite-probe",
      .apiVersion = VK_API_VERSION_1_3,
   };
   VkInstanceCreateInfo ici = {
      .sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO,
      .pApplicationInfo = &app,
   };
   VkInstance p_inst = VK_NULL_HANDLE;
   VkResult vr = env->create_instance(&ici, NULL, &p_inst);
   if (vr != VK_SUCCESS || p_inst == VK_NULL_HANDLE) {
      unsetenv("PANVK_KBASE_IO_COHERENT");
      P6_LOG("  [info] ACE-Lite probe instance creation failed (%d)\n", vr);
      return;
   }

   PFN_vkDestroyInstance p_vkDestroyInstance =
      (PFN_vkDestroyInstance)env->hal_get_inst_proc(p_inst,
                                                    "vkDestroyInstance");
   PFN_vkEnumeratePhysicalDevices p_vkEnumPD =
      (PFN_vkEnumeratePhysicalDevices)env->hal_get_inst_proc(
         p_inst, "vkEnumeratePhysicalDevices");
   PFN_vkGetPhysicalDeviceMemoryProperties p_vkGetPDMP =
      (PFN_vkGetPhysicalDeviceMemoryProperties)env->hal_get_inst_proc(
         p_inst, "vkGetPhysicalDeviceMemoryProperties");
   PFN_vkCreateDevice p_vkCreateDevice =
      (PFN_vkCreateDevice)env->hal_get_inst_proc(p_inst, "vkCreateDevice");
   PFN_vkGetDeviceProcAddr p_vkGDPA =
      (PFN_vkGetDeviceProcAddr)env->hal_get_inst_proc(p_inst,
                                                      "vkGetDeviceProcAddr");

   uint32_t pd_count = 1;
   VkPhysicalDevice pd = VK_NULL_HANDLE;
   if (!p_vkEnumPD || p_vkEnumPD(p_inst, &pd_count, &pd) != VK_SUCCESS ||
       pd_count == 0) {
      unsetenv("PANVK_KBASE_IO_COHERENT");
      P6_LOG("  [info] ACE-Lite probe found no physical device\n");
      p_vkDestroyInstance(p_inst, NULL);
      return;
   }

   VkPhysicalDeviceMemoryProperties mp = {0};
   p_vkGetPDMP(pd, &mp);

   uint32_t coh_cached_mt = p6_find_mem_type(
      &mp, ~0u,
      VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT |
         VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT |
         VK_MEMORY_PROPERTY_HOST_COHERENT_BIT |
         VK_MEMORY_PROPERTY_HOST_CACHED_BIT);

   if (coh_cached_mt == UINT32_MAX) {
      unsetenv("PANVK_KBASE_IO_COHERENT");
      P6_LOG("  [info] ACE-Lite probe: kbase did not advertise COHERENT+CACHED memType (count=%u)\n",
             mp.memoryTypeCount);
      p_vkDestroyInstance(p_inst, NULL);
      return;
   }

   float prio = 1.0f;
   VkDeviceQueueCreateInfo qci = {
      .sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO,
      .queueFamilyIndex = 0,
      .queueCount = 1,
      .pQueuePriorities = &prio,
   };
   VkDeviceCreateInfo dci = {
      .sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO,
      .queueCreateInfoCount = 1,
      .pQueueCreateInfos = &qci,
   };
   VkDevice p_dev = VK_NULL_HANDLE;
   vr = p_vkCreateDevice(pd, &dci, NULL, &p_dev);
   /* Restore env immediately so nothing else inherits it! */
   unsetenv("PANVK_KBASE_IO_COHERENT");

   if (vr != VK_SUCCESS || p_dev == VK_NULL_HANDLE) {
      P6_LOG("  [info] ACE-Lite probe vkCreateDevice failed (%d)\n", vr);
      p_vkDestroyInstance(p_inst, NULL);
      return;
   }

   P6_LOAD_DEV(p_dev, p_vkGDPA, vkDestroyDevice);
   P6_LOAD_DEV(p_dev, p_vkGDPA, vkGetDeviceQueue);
   P6_LOAD_DEV(p_dev, p_vkGDPA, vkCreateBuffer);
   P6_LOAD_DEV(p_dev, p_vkGDPA, vkDestroyBuffer);
   P6_LOAD_DEV(p_dev, p_vkGDPA, vkGetBufferMemoryRequirements);
   P6_LOAD_DEV(p_dev, p_vkGDPA, vkAllocateMemory);
   P6_LOAD_DEV(p_dev, p_vkGDPA, vkFreeMemory);
   P6_LOAD_DEV(p_dev, p_vkGDPA, vkBindBufferMemory);
   P6_LOAD_DEV(p_dev, p_vkGDPA, vkMapMemory);
   P6_LOAD_DEV(p_dev, p_vkGDPA, vkUnmapMemory);

   VkQueue p_q = VK_NULL_HANDLE;
   p_vkGetDeviceQueue(p_dev, 0, 0, &p_q);

   enum { N_ELEMS = 1024, N_ROUNDS = 4 };
   const VkDeviceSize bsz = 65536;
   VkBuffer buf = VK_NULL_HANDLE;
   VkDeviceMemory mem = VK_NULL_HANDLE;
   void *map = NULL;
   struct p6_compute_ctx cctx = {0};

   VkBufferCreateInfo b_ci = {
      .sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO,
      .size = bsz,
      .usage = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT,
      .sharingMode = VK_SHARING_MODE_EXCLUSIVE,
   };
   if (p_vkCreateBuffer(p_dev, &b_ci, NULL, &buf) != VK_SUCCESS)
      goto cleanup_ace;

   VkMemoryRequirements reqs = {0};
   p_vkGetBufferMemoryRequirements(p_dev, buf, &reqs);
   uint32_t mt = p6_find_mem_type(
      &mp, reqs.memoryTypeBits,
      VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT |
         VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT |
         VK_MEMORY_PROPERTY_HOST_COHERENT_BIT |
         VK_MEMORY_PROPERTY_HOST_CACHED_BIT);
   VkMemoryAllocateInfo mai = {
      .sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO,
      .allocationSize = reqs.size,
      .memoryTypeIndex = mt,
   };
   if (mt == UINT32_MAX ||
       p_vkAllocateMemory(p_dev, &mai, NULL, &mem) != VK_SUCCESS ||
       p_vkBindBufferMemory(p_dev, buf, mem, 0) != VK_SUCCESS ||
       p_vkMapMemory(p_dev, mem, 0, bsz, 0, &map) != VK_SUCCESS ||
       !p6_compute_ctx_init(&cctx, p_dev, p_vkGDPA, env->compute_spv,
                            env->compute_spv_bytes, N_ROUNDS + 1)) {
      P6_LOG("  [info] ACE-Lite probe buffer/compute setup failed\n");
      goto cleanup_ace;
   }

   volatile uint32_t *u = (volatile uint32_t *)map;
   uint32_t total_exact = 0;
   uint32_t rounds_ok = 0;
   for (uint32_t r = 0; r < N_ROUNDS; r++) {
      uint32_t base = 0xA0000000u ^ (r << 16);
      /* Write without ANY CPU cache flush, keeping lines dirty in CPU L1/L2. */
      for (uint32_t i = 0; i < N_ELEMS; i++)
         u[i] = base ^ i;
      /* Ensure compiler/store-buffer order only (NO DC CIVAC / NO MEM_SYNC). */
      __sync_synchronize();

      if (!p6_run_compute_once(&cctx, p_q, buf, bsz, N_ELEMS))
         break;

      /* Read back directly from WB-cached CPU mapping without ANY invalidate. */
      uint32_t r_exact = 0;
      for (uint32_t i = 0; i < N_ELEMS; i++) {
         if (u[i] == (base ^ i) + 42u)
            r_exact++;
      }
      total_exact += r_exact;
      if (r_exact == N_ELEMS)
         rounds_ok++;
   }

   if (rounds_ok == N_ROUNDS) {
      P6_PASS("MT6899 ACE-Lite HW Coherency (flags=0x%x, zero MEM_SYNC): %u/%u rounds (%u/%u exact!) -> SAFE TO ENABLE!\n",
              mp.memoryTypes[mt].propertyFlags, rounds_ok, N_ROUNDS,
              total_exact, N_ROUNDS * N_ELEMS);
   } else {
      /* Non-fatal informational report: software MEM_SYNC remains default. */
      P6_LOG("  [info] MT6899 ACE-Lite HW Coherency NOT wired (flags=0x%x): %u/%u rounds (%u/%u exact) -> keep software MEM_SYNC\n",
             mp.memoryTypes[mt].propertyFlags, rounds_ok, N_ROUNDS, total_exact,
             N_ROUNDS * N_ELEMS);
   }

cleanup_ace:
   p6_compute_ctx_fini(&cctx);
   if (map && mem)
      p_vkUnmapMemory(p_dev, mem);
   if (buf)
      p_vkDestroyBuffer(p_dev, buf, NULL);
   if (mem)
      p_vkFreeMemory(p_dev, mem, NULL);
   p_vkDestroyDevice(p_dev, NULL);
   p_vkDestroyInstance(p_inst, NULL);
}

void
run_phase6_perf_suite(const struct smoke_phase6_env *env)
{
   test_dmabuf_export_and_reimport(env);
   test_map_memory_placed(env);
   test_kcpu_in_fence_shader_cache_and_l2_bench(env);
   test_dma_heap_and_acelite_probe(env);
}
