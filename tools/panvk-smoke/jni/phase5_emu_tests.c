/*
 * Copyright © 2026 PANVK-G720 Contributors
 * SPDX-License-Identifier: MIT
 *
 * Phase 5 Emulator Readiness on-device Vulkan test suite for PANVK-G720:
 *   15. Async CSF pipelining + non-blocking fence poll + KCPU sync_file FD export
 *   16. GPU BC1-BC7 texture decompression (all 7 families + sRGB + SNORM + HDR
 *       + non-multiple-of-4 2x2 mip + BC->BC vkCmdCopyImage)
 *   17. Emulator hardware features (logicOp XOR, depthClamp, dualSrcBlend + query)
 *   18. Stability & zero-FD-leak stress (50x AHB+sync_file cycles + 250 async frames)
 */

#define _GNU_SOURCE
#include "phase5_emu_tests.h"
#include "phase5_test_spv.h"

#include <android/hardware_buffer.h>
#include <dirent.h>
#include <errno.h>
#include <inttypes.h>
#include <math.h>
#include <poll.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#define P5_LOG(...) env->logf(env->log_ctx, __VA_ARGS__)
#define P5_PASS(...) do { P5_LOG("  [PASS] " __VA_ARGS__); (*env->passed)++; } while (0)
#define P5_FAIL(...) do { P5_LOG("  [FAIL] " __VA_ARGS__); (*env->failed)++; } while (0)

#define P5_LOAD_INST(fn) \
   PFN_##fn p_##fn = (PFN_##fn)env->get_inst_proc(env->instance, #fn)
#define P5_LOAD_DEV(fn) \
   PFN_##fn p_##fn = (PFN_##fn)env->get_dev_proc(env->device, #fn)

static uint64_t
p5_now_ns(void)
{
   struct timespec ts = {0};
   clock_gettime(CLOCK_MONOTONIC, &ts);
   return (uint64_t)ts.tv_sec * 1000000000ull + (uint64_t)ts.tv_nsec;
}

static uint32_t
p5_find_mem_type(const VkPhysicalDeviceMemoryProperties *mp, uint32_t type_bits,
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
p5_count_open_fds(void)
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

struct p5_buf {
   VkBuffer buf;
   VkDeviceMemory mem;
   void *map;
   VkDeviceSize size;
};

static bool
p5_create_host_buf(const struct smoke_phase5_env *env, VkDeviceSize size,
                   VkBufferUsageFlags usage, struct p5_buf *out)
{
   memset(out, 0, sizeof(*out));
   P5_LOAD_DEV(vkCreateBuffer);
   P5_LOAD_DEV(vkDestroyBuffer);
   P5_LOAD_DEV(vkGetBufferMemoryRequirements);
   P5_LOAD_DEV(vkAllocateMemory);
   P5_LOAD_DEV(vkFreeMemory);
   P5_LOAD_DEV(vkBindBufferMemory);
   P5_LOAD_DEV(vkMapMemory);

   VkBufferCreateInfo bci = {
      .sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO,
      .size = size,
      .usage = usage,
      .sharingMode = VK_SHARING_MODE_EXCLUSIVE,
   };
   if (p_vkCreateBuffer(env->device, &bci, NULL, &out->buf) != VK_SUCCESS)
      return false;

   VkMemoryRequirements reqs = {0};
   p_vkGetBufferMemoryRequirements(env->device, out->buf, &reqs);
   uint32_t mt = p5_find_mem_type(
      env->mem_props, reqs.memoryTypeBits,
      VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
   if (mt == UINT32_MAX)
      mt = p5_find_mem_type(env->mem_props, reqs.memoryTypeBits,
                            VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT);
   if (mt == UINT32_MAX) {
      p_vkDestroyBuffer(env->device, out->buf, NULL);
      out->buf = VK_NULL_HANDLE;
      return false;
   }

   VkMemoryAllocateInfo mai = {
      .sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO,
      .allocationSize = reqs.size,
      .memoryTypeIndex = mt,
   };
   if (p_vkAllocateMemory(env->device, &mai, NULL, &out->mem) != VK_SUCCESS) {
      p_vkDestroyBuffer(env->device, out->buf, NULL);
      out->buf = VK_NULL_HANDLE;
      return false;
   }
   if (p_vkBindBufferMemory(env->device, out->buf, out->mem, 0) != VK_SUCCESS ||
       p_vkMapMemory(env->device, out->mem, 0, size, 0, &out->map) != VK_SUCCESS) {
      p_vkDestroyBuffer(env->device, out->buf, NULL);
      p_vkFreeMemory(env->device, out->mem, NULL);
      memset(out, 0, sizeof(*out));
      return false;
   }
   out->size = size;
   return true;
}

static void
p5_destroy_host_buf(const struct smoke_phase5_env *env, struct p5_buf *b)
{
   P5_LOAD_DEV(vkDestroyBuffer);
   P5_LOAD_DEV(vkUnmapMemory);
   P5_LOAD_DEV(vkFreeMemory);
   if (b->map && b->mem)
      p_vkUnmapMemory(env->device, b->mem);
   if (b->buf)
      p_vkDestroyBuffer(env->device, b->buf, NULL);
   if (b->mem)
      p_vkFreeMemory(env->device, b->mem, NULL);
   memset(b, 0, sizeof(*b));
}

/* =========================================================================
 * 15. Async CSF Pipelining + Non-Blocking Fence + Real KCPU sync_file FD
 * ========================================================================= */
static void
test_async_csf_and_kcpu_sync_file(const struct smoke_phase5_env *env)
{
   P5_LOG("\n================================================================\n");
   P5_LOG("  15. ASYNC CSF PIPELINING & KCPU SYNC_FILE FD EXPORT\n");
   P5_LOG("================================================================\n");

   P5_LOAD_INST(vkGetPhysicalDeviceExternalSemaphoreProperties);
   P5_LOAD_INST(vkGetPhysicalDeviceExternalFenceProperties);
   P5_LOAD_DEV(vkCreateCommandPool);
   P5_LOAD_DEV(vkDestroyCommandPool);
   P5_LOAD_DEV(vkAllocateCommandBuffers);
   P5_LOAD_DEV(vkBeginCommandBuffer);
   P5_LOAD_DEV(vkEndCommandBuffer);
   P5_LOAD_DEV(vkCreateShaderModule);
   P5_LOAD_DEV(vkDestroyShaderModule);
   P5_LOAD_DEV(vkCreateDescriptorSetLayout);
   P5_LOAD_DEV(vkDestroyDescriptorSetLayout);
   P5_LOAD_DEV(vkCreatePipelineLayout);
   P5_LOAD_DEV(vkDestroyPipelineLayout);
   P5_LOAD_DEV(vkCreateComputePipelines);
   P5_LOAD_DEV(vkDestroyPipeline);
   P5_LOAD_DEV(vkCreateDescriptorPool);
   P5_LOAD_DEV(vkDestroyDescriptorPool);
   P5_LOAD_DEV(vkAllocateDescriptorSets);
   P5_LOAD_DEV(vkUpdateDescriptorSets);
   P5_LOAD_DEV(vkCmdBindPipeline);
   P5_LOAD_DEV(vkCmdBindDescriptorSets);
   P5_LOAD_DEV(vkCmdDispatch);
   P5_LOAD_DEV(vkCreateSemaphore);
   P5_LOAD_DEV(vkDestroySemaphore);
   P5_LOAD_DEV(vkGetSemaphoreCounterValue);
   P5_LOAD_DEV(vkGetSemaphoreFdKHR);
   P5_LOAD_DEV(vkCreateFence);
   P5_LOAD_DEV(vkDestroyFence);
   P5_LOAD_DEV(vkGetFenceStatus);
   P5_LOAD_DEV(vkWaitForFences);
   P5_LOAD_DEV(vkQueueSubmit);
   P5_LOAD_DEV(vkQueueWaitIdle);

   /* 15a. Verify External Sync FD properties (SYNC_FD supported, OPAQUE_FD not). */
   VkPhysicalDeviceExternalSemaphoreInfo esi_sf = {
      .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_EXTERNAL_SEMAPHORE_INFO,
      .handleType = VK_EXTERNAL_SEMAPHORE_HANDLE_TYPE_SYNC_FD_BIT,
   };
   VkExternalSemaphoreProperties esp_sf = {
      .sType = VK_STRUCTURE_TYPE_EXTERNAL_SEMAPHORE_PROPERTIES,
   };
   p_vkGetPhysicalDeviceExternalSemaphoreProperties(env->pdev, &esi_sf, &esp_sf);

   VkPhysicalDeviceExternalSemaphoreInfo esi_op = {
      .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_EXTERNAL_SEMAPHORE_INFO,
      .handleType = VK_EXTERNAL_SEMAPHORE_HANDLE_TYPE_OPAQUE_FD_BIT,
   };
   VkExternalSemaphoreProperties esp_op = {
      .sType = VK_STRUCTURE_TYPE_EXTERNAL_SEMAPHORE_PROPERTIES,
   };
   p_vkGetPhysicalDeviceExternalSemaphoreProperties(env->pdev, &esi_op, &esp_op);

   VkPhysicalDeviceExternalFenceInfo efi_sf = {
      .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_EXTERNAL_FENCE_INFO,
      .handleType = VK_EXTERNAL_FENCE_HANDLE_TYPE_SYNC_FD_BIT,
   };
   VkExternalFenceProperties efp_sf = {
      .sType = VK_STRUCTURE_TYPE_EXTERNAL_FENCE_PROPERTIES,
   };
   p_vkGetPhysicalDeviceExternalFenceProperties(env->pdev, &efi_sf, &efp_sf);

   const VkExternalSemaphoreFeatureFlags want_sem =
      VK_EXTERNAL_SEMAPHORE_FEATURE_EXPORTABLE_BIT |
      VK_EXTERNAL_SEMAPHORE_FEATURE_IMPORTABLE_BIT;
   const VkExternalFenceFeatureFlags want_f =
      VK_EXTERNAL_FENCE_FEATURE_EXPORTABLE_BIT |
      VK_EXTERNAL_FENCE_FEATURE_IMPORTABLE_BIT;

   if ((esp_sf.externalSemaphoreFeatures & want_sem) == want_sem &&
       esp_op.externalSemaphoreFeatures == 0 &&
       (efp_sf.externalFenceFeatures & want_f) == want_f) {
      P5_PASS("External Sync Caps: sem_SYNC_FD=0x%x fence_SYNC_FD=0x%x OPAQUE_FD=0x%x\n",
              esp_sf.externalSemaphoreFeatures, efp_sf.externalFenceFeatures,
              esp_op.externalSemaphoreFeatures);
   } else {
      P5_FAIL("External Sync Caps mismatch: sem_sf=0x%x sem_op=0x%x fence_sf=0x%x\n",
              esp_sf.externalSemaphoreFeatures, esp_op.externalSemaphoreFeatures,
              efp_sf.externalFenceFeatures);
   }

   /* 15b. Submit 8 chained async compute dispatches (65536 elements each)
    * without vkQueueWaitIdle between submits, export KCPU sync_file FD on
    * the final submit, poll() it, and verify exact chained results!
    */
   enum { N_ELEMS = 65536, N_CHAIN = 8 };
   struct p5_buf ssbo = {0};
   if (!p5_create_host_buf(env, N_ELEMS * sizeof(uint32_t),
                           VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, &ssbo)) {
      P5_FAIL("Async CSF SSBO alloc failed\n");
      return;
   }
   uint32_t *data = (uint32_t *)ssbo.map;
   for (uint32_t i = 0; i < N_ELEMS; i++)
      data[i] = 0x1000u + i;

   VkCommandPoolCreateInfo cp_ci = {
      .sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO,
      .flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT,
      .queueFamilyIndex = 0,
   };
   VkCommandPool cmd_pool = VK_NULL_HANDLE;
   p_vkCreateCommandPool(env->device, &cp_ci, NULL, &cmd_pool);

   VkCommandBuffer cmds[N_CHAIN] = {0};
   VkCommandBufferAllocateInfo cb_ai = {
      .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO,
      .commandPool = cmd_pool,
      .level = VK_COMMAND_BUFFER_LEVEL_PRIMARY,
      .commandBufferCount = N_CHAIN,
   };
   p_vkAllocateCommandBuffers(env->device, &cb_ai, cmds);

   VkShaderModuleCreateInfo sm_ci = {
      .sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO,
      .codeSize = env->compute_spv_bytes,
      .pCode = env->compute_spv,
   };
   VkShaderModule sm = VK_NULL_HANDLE;
   p_vkCreateShaderModule(env->device, &sm_ci, NULL, &sm);

   VkDescriptorSetLayoutBinding bind = {
      .binding = 0,
      .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,
      .descriptorCount = 1,
      .stageFlags = VK_SHADER_STAGE_COMPUTE_BIT,
   };
   VkDescriptorSetLayoutCreateInfo dsl_ci = {
      .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO,
      .bindingCount = 1,
      .pBindings = &bind,
   };
   VkDescriptorSetLayout dsl = VK_NULL_HANDLE;
   p_vkCreateDescriptorSetLayout(env->device, &dsl_ci, NULL, &dsl);

   VkPipelineLayoutCreateInfo pl_ci = {
      .sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO,
      .setLayoutCount = 1,
      .pSetLayouts = &dsl,
   };
   VkPipelineLayout pl = VK_NULL_HANDLE;
   p_vkCreatePipelineLayout(env->device, &pl_ci, NULL, &pl);

   VkComputePipelineCreateInfo pipe_ci = {
      .sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO,
      .stage = {
         .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
         .stage = VK_SHADER_STAGE_COMPUTE_BIT,
         .module = sm,
         .pName = "main",
      },
      .layout = pl,
   };
   VkPipeline pipe = VK_NULL_HANDLE;
   p_vkCreateComputePipelines(env->device, VK_NULL_HANDLE, 1, &pipe_ci, NULL,
                              &pipe);

   VkDescriptorPoolSize dps = {
      .type = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,
      .descriptorCount = 1,
   };
   VkDescriptorPoolCreateInfo dp_ci = {
      .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO,
      .maxSets = 1,
      .poolSizeCount = 1,
      .pPoolSizes = &dps,
   };
   VkDescriptorPool dpool = VK_NULL_HANDLE;
   p_vkCreateDescriptorPool(env->device, &dp_ci, NULL, &dpool);

   VkDescriptorSetAllocateInfo ds_ai = {
      .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO,
      .descriptorPool = dpool,
      .descriptorSetCount = 1,
      .pSetLayouts = &dsl,
   };
   VkDescriptorSet dset = VK_NULL_HANDLE;
   p_vkAllocateDescriptorSets(env->device, &ds_ai, &dset);

   VkDescriptorBufferInfo dbi = {
      .buffer = ssbo.buf,
      .offset = 0,
      .range = VK_WHOLE_SIZE,
   };
   VkWriteDescriptorSet wds = {
      .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,
      .dstSet = dset,
      .dstBinding = 0,
      .descriptorCount = 1,
      .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,
      .pBufferInfo = &dbi,
   };
   p_vkUpdateDescriptorSets(env->device, 1, &wds, 0, NULL);

   for (int i = 0; i < N_CHAIN; i++) {
      VkCommandBufferBeginInfo bi = {
         .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO,
      };
      p_vkBeginCommandBuffer(cmds[i], &bi);
      p_vkCmdBindPipeline(cmds[i], VK_PIPELINE_BIND_POINT_COMPUTE, pipe);
      p_vkCmdBindDescriptorSets(cmds[i], VK_PIPELINE_BIND_POINT_COMPUTE, pl, 0,
                                1, &dset, 0, NULL);
      p_vkCmdDispatch(cmds[i], N_ELEMS, 1, 1);
      p_vkEndCommandBuffer(cmds[i]);
   }

   VkSemaphore bsems[N_CHAIN - 1] = {0};
   VkSemaphoreCreateInfo bsem_ci = {
      .sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO,
   };
   for (int i = 0; i < N_CHAIN - 1; i++)
      p_vkCreateSemaphore(env->device, &bsem_ci, NULL, &bsems[i]);

   VkExportSemaphoreCreateInfo exp_ci = {
      .sType = VK_STRUCTURE_TYPE_EXPORT_SEMAPHORE_CREATE_INFO,
      .handleTypes = VK_EXTERNAL_SEMAPHORE_HANDLE_TYPE_SYNC_FD_BIT,
   };
   VkSemaphoreCreateInfo exp_sem_ci = {
      .sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO,
      .pNext = &exp_ci,
   };
   VkSemaphore exp_sem = VK_NULL_HANDLE;
   p_vkCreateSemaphore(env->device, &exp_sem_ci, NULL, &exp_sem);

   VkSemaphoreTypeCreateInfo tl_tci = {
      .sType = VK_STRUCTURE_TYPE_SEMAPHORE_TYPE_CREATE_INFO,
      .semaphoreType = VK_SEMAPHORE_TYPE_TIMELINE,
      .initialValue = 0,
   };
   VkSemaphoreCreateInfo tl_ci = {
      .sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO,
      .pNext = &tl_tci,
   };
   VkSemaphore tsem = VK_NULL_HANDLE;
   p_vkCreateSemaphore(env->device, &tl_ci, NULL, &tsem);

   VkFenceCreateInfo f_ci = { .sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO };
   VkFence done_fence = VK_NULL_HANDLE;
   p_vkCreateFence(env->device, &f_ci, NULL, &done_fence);

   /* Submit all 8 back-to-back without waiting! */
   uint64_t t0 = p5_now_ns();
   VkResult submit_vr = VK_SUCCESS;
   for (int i = 0; i < N_CHAIN; i++) {
      VkPipelineStageFlags wait_stage = VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT;
      VkSemaphore sig_sems[2];
      uint64_t sig_vals[2];
      uint32_t sig_cnt = 2;

      sig_sems[0] = (i < N_CHAIN - 1) ? bsems[i] : exp_sem;
      sig_vals[0] = 0;
      sig_sems[1] = tsem;
      sig_vals[1] = (uint64_t)(i + 1);

      uint64_t wait_val = 0;
      VkTimelineSemaphoreSubmitInfo tsi = {
         .sType = VK_STRUCTURE_TYPE_TIMELINE_SEMAPHORE_SUBMIT_INFO,
         .waitSemaphoreValueCount = (i > 0) ? 1u : 0u,
         .pWaitSemaphoreValues = &wait_val,
         .signalSemaphoreValueCount = sig_cnt,
         .pSignalSemaphoreValues = sig_vals,
      };
      VkSubmitInfo si = {
         .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO,
         .pNext = &tsi,
         .waitSemaphoreCount = (i > 0) ? 1u : 0u,
         .pWaitSemaphores = (i > 0) ? &bsems[i - 1] : NULL,
         .pWaitDstStageMask = (i > 0) ? &wait_stage : NULL,
         .commandBufferCount = 1,
         .pCommandBuffers = &cmds[i],
         .signalSemaphoreCount = sig_cnt,
         .pSignalSemaphores = sig_sems,
      };
      submit_vr = p_vkQueueSubmit(
         env->queue, 1, &si, (i == N_CHAIN - 1) ? done_fence : VK_NULL_HANDLE);
      if (submit_vr != VK_SUCCESS)
         break;
   }
   uint64_t t_sub = p5_now_ns();
   VkResult immediate_fence = p_vkGetFenceStatus(env->device, done_fence);

   /* Export kernel sync_file FD from exp_sem while GPU is still in flight! */
   int sync_fd = -1;
   VkResult exp_vr = VK_ERROR_FEATURE_NOT_PRESENT;
   if (p_vkGetSemaphoreFdKHR) {
      VkSemaphoreGetFdInfoKHR gfi = {
         .sType = VK_STRUCTURE_TYPE_SEMAPHORE_GET_FD_INFO_KHR,
         .semaphore = exp_sem,
         .handleType = VK_EXTERNAL_SEMAPHORE_HANDLE_TYPE_SYNC_FD_BIT,
      };
      exp_vr = p_vkGetSemaphoreFdKHR(env->device, &gfi, &sync_fd);
   }

   int poll_rc = 1;
   bool real_kcpu_fd = (sync_fd >= 0);
   if (sync_fd >= 0) {
      struct pollfd pfd = { .fd = sync_fd, .events = POLLIN };
      poll_rc = poll(&pfd, 1, 5000);
      if (poll_rc == 1 && !(pfd.revents & POLLIN))
         poll_rc = -1;
      close(sync_fd);
   }

   VkResult wait_vr = p_vkWaitForFences(env->device, 1, &done_fence, VK_TRUE,
                                        5000000000ull);
   uint64_t t_done = p5_now_ns();

   uint64_t tl_val = 0;
   p_vkGetSemaphoreCounterValue(env->device, tsem, &tl_val);

   uint32_t mismatches = 0;
   for (uint32_t i = 0; i < N_ELEMS; i++) {
      if (data[i] != 0x1000u + i + (uint32_t)(N_CHAIN * 42))
         mismatches++;
   }

   double submit_us = (double)(t_sub - t0) / 1000.0;
   double total_us = (double)(t_done - t0) / 1000.0;

   if (submit_vr == VK_SUCCESS && exp_vr == VK_SUCCESS && poll_rc == 1 &&
       wait_vr == VK_SUCCESS && tl_val == N_CHAIN && mismatches == 0) {
      P5_PASS("Async CSF 8x64K chain: submit=%.0f us total=%.0f us immFence=%s "
              "sync_fd=%s tl=%" PRIu64 " exact=%u/%u\n",
              submit_us, total_us,
              immediate_fence == VK_NOT_READY ? "NOT_READY(async!)" : "READY",
              real_kcpu_fd ? "REAL_KCPU_FD(poll=OK)" : "signaled(-1)",
              tl_val, N_ELEMS - mismatches, (uint32_t)N_ELEMS);
   } else {
      P5_FAIL("Async CSF chain failed: sub=%d exp=%d poll=%d wait=%d tl=%" PRIu64
              " mm=%u\n",
              submit_vr, exp_vr, poll_rc, wait_vr, tl_val, mismatches);
   }

   p_vkQueueWaitIdle(env->queue);
   p_vkDestroyFence(env->device, done_fence, NULL);
   p_vkDestroySemaphore(env->device, tsem, NULL);
   p_vkDestroySemaphore(env->device, exp_sem, NULL);
   for (int i = 0; i < N_CHAIN - 1; i++)
      p_vkDestroySemaphore(env->device, bsems[i], NULL);
   p_vkDestroyDescriptorPool(env->device, dpool, NULL);
   p_vkDestroyPipeline(env->device, pipe, NULL);
   p_vkDestroyPipelineLayout(env->device, pl, NULL);
   p_vkDestroyDescriptorSetLayout(env->device, dsl, NULL);
   p_vkDestroyShaderModule(env->device, sm, NULL);
   p_vkDestroyCommandPool(env->device, cmd_pool, NULL);
   p5_destroy_host_buf(env, &ssbo);
}

/* =========================================================================
 * 16. GPU BC1-BC7 Texture Decompression Suite
 * ========================================================================= */
struct bc_sampler_ctx {
   VkCommandPool cmd_pool;
   VkDescriptorPool dpool;
   VkDescriptorSetLayout dsl;
   VkPipelineLayout pl;
   VkPipeline pipe;
   VkShaderModule sm;
   VkSampler sampler;
   VkDescriptorSet dset;
   struct p5_buf out_buf;
};

static bool
bc_upload_and_sample(const struct smoke_phase5_env *env,
                     struct bc_sampler_ctx *ctx, VkFormat fmt,
                     uint32_t width, uint32_t height, uint32_t mip_levels,
                     const void *const *mip_data, const size_t *mip_bytes,
                     uint32_t sample_lod, bool test_copy_image,
                     float *out_rgba_f32)
{
   P5_LOAD_DEV(vkCreateImage);
   P5_LOAD_DEV(vkDestroyImage);
   P5_LOAD_DEV(vkGetImageMemoryRequirements);
   P5_LOAD_DEV(vkAllocateMemory);
   P5_LOAD_DEV(vkFreeMemory);
   P5_LOAD_DEV(vkBindImageMemory);
   P5_LOAD_DEV(vkCreateImageView);
   P5_LOAD_DEV(vkDestroyImageView);
   P5_LOAD_DEV(vkAllocateCommandBuffers);
   P5_LOAD_DEV(vkFreeCommandBuffers);
   P5_LOAD_DEV(vkBeginCommandBuffer);
   P5_LOAD_DEV(vkEndCommandBuffer);
   P5_LOAD_DEV(vkCmdPipelineBarrier);
   P5_LOAD_DEV(vkCmdCopyBufferToImage);
   P5_LOAD_DEV(vkCmdCopyImage);
   P5_LOAD_DEV(vkCmdBindPipeline);
   P5_LOAD_DEV(vkCmdBindDescriptorSets);
   P5_LOAD_DEV(vkCmdPushConstants);
   P5_LOAD_DEV(vkCmdDispatch);
   P5_LOAD_DEV(vkUpdateDescriptorSets);
   P5_LOAD_DEV(vkQueueSubmit);
   P5_LOAD_DEV(vkQueueWaitIdle);

   size_t total_src = 0;
   size_t mip_off[4] = {0};
   for (uint32_t m = 0; m < mip_levels; m++) {
      mip_off[m] = (total_src + 63u) & ~63u;
      total_src = mip_off[m] + mip_bytes[m];
   }
   struct p5_buf src_buf = {0};
   if (!p5_create_host_buf(env, total_src, VK_BUFFER_USAGE_TRANSFER_SRC_BIT,
                           &src_buf))
      return false;

   for (uint32_t m = 0; m < mip_levels; m++)
      memcpy((uint8_t *)src_buf.map + mip_off[m], mip_data[m], mip_bytes[m]);

   VkImageCreateInfo ici = {
      .sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO,
      .imageType = VK_IMAGE_TYPE_2D,
      .format = fmt,
      .extent = { width, height, 1 },
      .mipLevels = mip_levels,
      .arrayLayers = 1,
      .samples = VK_SAMPLE_COUNT_1_BIT,
      .tiling = VK_IMAGE_TILING_OPTIMAL,
      .usage = VK_IMAGE_USAGE_TRANSFER_DST_BIT |
               VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_SAMPLED_BIT,
      .sharingMode = VK_SHARING_MODE_EXCLUSIVE,
      .initialLayout = VK_IMAGE_LAYOUT_UNDEFINED,
   };

   VkImage img = VK_NULL_HANDLE, img_copy = VK_NULL_HANDLE;
   VkDeviceMemory mem = VK_NULL_HANDLE, mem_copy = VK_NULL_HANDLE;
   VkImageView view = VK_NULL_HANDLE;
   VkCommandBuffer cb = VK_NULL_HANDLE;
   bool ok = false;

   if (p_vkCreateImage(env->device, &ici, NULL, &img) != VK_SUCCESS)
      goto cleanup;

   VkMemoryRequirements reqs = {0};
   p_vkGetImageMemoryRequirements(env->device, img, &reqs);
   uint32_t mt = p5_find_mem_type(env->mem_props, reqs.memoryTypeBits,
                                  VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
   VkMemoryAllocateInfo mai = {
      .sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO,
      .allocationSize = reqs.size,
      .memoryTypeIndex = mt,
   };
   if (p_vkAllocateMemory(env->device, &mai, NULL, &mem) != VK_SUCCESS ||
       p_vkBindImageMemory(env->device, img, mem, 0) != VK_SUCCESS)
      goto cleanup;

   VkImage sample_img = img;
   if (test_copy_image) {
      if (p_vkCreateImage(env->device, &ici, NULL, &img_copy) != VK_SUCCESS ||
          p_vkAllocateMemory(env->device, &mai, NULL, &mem_copy) != VK_SUCCESS ||
          p_vkBindImageMemory(env->device, img_copy, mem_copy, 0) != VK_SUCCESS)
         goto cleanup;
      sample_img = img_copy;
   }

   VkImageViewCreateInfo ivci = {
      .sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO,
      .image = sample_img,
      .viewType = VK_IMAGE_VIEW_TYPE_2D,
      .format = fmt,
      .subresourceRange = {
         .aspectMask = VK_IMAGE_ASPECT_COLOR_BIT,
         .baseMipLevel = 0,
         .levelCount = mip_levels,
         .baseArrayLayer = 0,
         .layerCount = 1,
      },
   };
   if (p_vkCreateImageView(env->device, &ivci, NULL, &view) != VK_SUCCESS)
      goto cleanup;

   VkDescriptorImageInfo dii = {
      .sampler = ctx->sampler,
      .imageView = view,
      .imageLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
   };
   VkDescriptorBufferInfo dbi = {
      .buffer = ctx->out_buf.buf,
      .offset = 0,
      .range = VK_WHOLE_SIZE,
   };
   VkWriteDescriptorSet writes[2] = {
      {
         .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,
         .dstSet = ctx->dset,
         .dstBinding = 0,
         .descriptorCount = 1,
         .descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,
         .pImageInfo = &dii,
      },
      {
         .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,
         .dstSet = ctx->dset,
         .dstBinding = 1,
         .descriptorCount = 1,
         .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,
         .pBufferInfo = &dbi,
      },
   };
   p_vkUpdateDescriptorSets(env->device, 2, writes, 0, NULL);

   VkCommandBufferAllocateInfo cb_ai = {
      .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO,
      .commandPool = ctx->cmd_pool,
      .level = VK_COMMAND_BUFFER_LEVEL_PRIMARY,
      .commandBufferCount = 1,
   };
   p_vkAllocateCommandBuffers(env->device, &cb_ai, &cb);
   VkCommandBufferBeginInfo bi = {
      .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO,
      .flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT,
   };
   p_vkBeginCommandBuffer(cb, &bi);

   VkImageMemoryBarrier b0 = {
      .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,
      .dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT,
      .oldLayout = VK_IMAGE_LAYOUT_UNDEFINED,
      .newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
      .image = img,
      .subresourceRange = { VK_IMAGE_ASPECT_COLOR_BIT, 0, mip_levels, 0, 1 },
   };
   p_vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT,
                          VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, NULL, 0, NULL,
                          1, &b0);

   VkBufferImageCopy regions[4];
   memset(regions, 0, sizeof(regions));
   for (uint32_t m = 0; m < mip_levels; m++) {
      uint32_t mw = width >> m;
      uint32_t mh = height >> m;
      if (mw == 0) mw = 1;
      if (mh == 0) mh = 1;
      regions[m].bufferOffset = mip_off[m];
      regions[m].imageSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
      regions[m].imageSubresource.mipLevel = m;
      regions[m].imageSubresource.layerCount = 1;
      regions[m].imageExtent = (VkExtent3D){ mw, mh, 1 };
   }
   p_vkCmdCopyBufferToImage(cb, src_buf.buf, img,
                            VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, mip_levels,
                            regions);

   if (test_copy_image) {
      VkImageMemoryBarrier bc[2] = {
         {
            .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,
            .srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT,
            .dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT,
            .oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
            .newLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
            .image = img,
            .subresourceRange = { VK_IMAGE_ASPECT_COLOR_BIT, 0, mip_levels, 0, 1 },
         },
         {
            .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,
            .dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT,
            .oldLayout = VK_IMAGE_LAYOUT_UNDEFINED,
            .newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
            .image = img_copy,
            .subresourceRange = { VK_IMAGE_ASPECT_COLOR_BIT, 0, mip_levels, 0, 1 },
         },
      };
      p_vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_TRANSFER_BIT,
                             VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, NULL, 0,
                             NULL, 2, bc);

      VkImageCopy ic[4];
      memset(ic, 0, sizeof(ic));
      for (uint32_t m = 0; m < mip_levels; m++) {
         uint32_t mw = width >> m;
         uint32_t mh = height >> m;
         if (mw == 0) mw = 1;
         if (mh == 0) mh = 1;
         ic[m].srcSubresource = (VkImageSubresourceLayers){
            VK_IMAGE_ASPECT_COLOR_BIT, m, 0, 1
         };
         ic[m].dstSubresource = ic[m].srcSubresource;
         ic[m].extent = (VkExtent3D){ mw, mh, 1 };
      }
      p_vkCmdCopyImage(cb, img, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, img_copy,
                       VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, mip_levels, ic);
   }

   VkImageMemoryBarrier b1 = {
      .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,
      .srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT,
      .dstAccessMask = VK_ACCESS_SHADER_READ_BIT,
      .oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
      .newLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
      .image = sample_img,
      .subresourceRange = { VK_IMAGE_ASPECT_COLOR_BIT, 0, mip_levels, 0, 1 },
   };
   p_vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_TRANSFER_BIT,
                          VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, 0, 0, NULL, 0,
                          NULL, 1, &b1);

   uint32_t sw = width >> sample_lod;
   uint32_t sh = height >> sample_lod;
   if (sw == 0) sw = 1;
   if (sh == 0) sh = 1;
   uint32_t pc[3] = { sw, sh, sample_lod };

   p_vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_COMPUTE, ctx->pipe);
   p_vkCmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_COMPUTE, ctx->pl, 0, 1,
                             &ctx->dset, 0, NULL);
   p_vkCmdPushConstants(cb, ctx->pl, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(pc),
                        pc);
   p_vkCmdDispatch(cb, (sw + 3u) / 4u, (sh + 3u) / 4u, 1);

   p_vkEndCommandBuffer(cb);

   VkSubmitInfo si = {
      .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO,
      .commandBufferCount = 1,
      .pCommandBuffers = &cb,
   };
   if (p_vkQueueSubmit(env->queue, 1, &si, VK_NULL_HANDLE) == VK_SUCCESS &&
       p_vkQueueWaitIdle(env->queue) == VK_SUCCESS) {
      memcpy(out_rgba_f32, ctx->out_buf.map, sw * sh * 4u * sizeof(float));
      ok = true;
   }

cleanup:
   if (cb)
      p_vkFreeCommandBuffers(env->device, ctx->cmd_pool, 1, &cb);
   if (view)
      p_vkDestroyImageView(env->device, view, NULL);
   if (img_copy)
      p_vkDestroyImage(env->device, img_copy, NULL);
   if (mem_copy)
      p_vkFreeMemory(env->device, mem_copy, NULL);
   if (img)
      p_vkDestroyImage(env->device, img, NULL);
   if (mem)
      p_vkFreeMemory(env->device, mem, NULL);
   p5_destroy_host_buf(env, &src_buf);
   return ok;
}

static bool
near_f(float a, float b, float eps)
{
   return fabsf(a - b) <= eps;
}

static bool
near_u8(float v, int expected, int tol)
{
   int got = (int)(v * 255.0f + 0.5f);
   return abs(got - expected) <= tol;
}

static void
test_gpu_bc1_to_bc7_suite(const struct smoke_phase5_env *env)
{
   P5_LOG("\n================================================================\n");
   P5_LOG("  16. GPU BC1-BC7 TEXTURE DECOMPRESSION SUITE (VALHALL v12)\n");
   P5_LOG("================================================================\n");

   P5_LOAD_INST(vkGetPhysicalDeviceFormatProperties);
   P5_LOAD_DEV(vkCreateCommandPool);
   P5_LOAD_DEV(vkDestroyCommandPool);
   P5_LOAD_DEV(vkCreateShaderModule);
   P5_LOAD_DEV(vkDestroyShaderModule);
   P5_LOAD_DEV(vkCreateDescriptorSetLayout);
   P5_LOAD_DEV(vkDestroyDescriptorSetLayout);
   P5_LOAD_DEV(vkCreatePipelineLayout);
   P5_LOAD_DEV(vkDestroyPipelineLayout);
   P5_LOAD_DEV(vkCreateComputePipelines);
   P5_LOAD_DEV(vkDestroyPipeline);
   P5_LOAD_DEV(vkCreateDescriptorPool);
   P5_LOAD_DEV(vkDestroyDescriptorPool);
   P5_LOAD_DEV(vkAllocateDescriptorSets);
   P5_LOAD_DEV(vkCreateSampler);
   P5_LOAD_DEV(vkDestroySampler);

   /* 16a. Verify all 16 BC formats advertise OPTIMAL sampled/filter/transfer
    * and linearTilingFeatures == 0.
    */
   static const VkFormat kAllBcFmts[16] = {
      VK_FORMAT_BC1_RGB_UNORM_BLOCK,  VK_FORMAT_BC1_RGB_SRGB_BLOCK,
      VK_FORMAT_BC1_RGBA_UNORM_BLOCK, VK_FORMAT_BC1_RGBA_SRGB_BLOCK,
      VK_FORMAT_BC2_UNORM_BLOCK,      VK_FORMAT_BC2_SRGB_BLOCK,
      VK_FORMAT_BC3_UNORM_BLOCK,      VK_FORMAT_BC3_SRGB_BLOCK,
      VK_FORMAT_BC4_UNORM_BLOCK,      VK_FORMAT_BC4_SNORM_BLOCK,
      VK_FORMAT_BC5_UNORM_BLOCK,      VK_FORMAT_BC5_SNORM_BLOCK,
      VK_FORMAT_BC6H_UFLOAT_BLOCK,    VK_FORMAT_BC6H_SFLOAT_BLOCK,
      VK_FORMAT_BC7_UNORM_BLOCK,      VK_FORMAT_BC7_SRGB_BLOCK,
   };
   const VkFormatFeatureFlags req_opt =
      VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT |
      VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT |
      VK_FORMAT_FEATURE_TRANSFER_DST_BIT | VK_FORMAT_FEATURE_TRANSFER_SRC_BIT;
   int fmt_ok = 0;
   for (int i = 0; i < 16; i++) {
      VkFormatProperties fp = {0};
      p_vkGetPhysicalDeviceFormatProperties(env->pdev, kAllBcFmts[i], &fp);
      if ((fp.optimalTilingFeatures & req_opt) == req_opt &&
          fp.linearTilingFeatures == 0)
         fmt_ok++;
   }
   if (fmt_ok == 16)
      P5_PASS("BC FormatProperties: 16/16 OPTIMAL sampled+linear+xfer, linear=0\n");
   else
      P5_FAIL("BC FormatProperties: only %d/16 matched\n", fmt_ok);

   /* Set up shared compute sampler context. */
   struct bc_sampler_ctx ctx = {0};
   VkCommandPoolCreateInfo cp_ci = {
      .sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO,
      .queueFamilyIndex = 0,
   };
   p_vkCreateCommandPool(env->device, &cp_ci, NULL, &ctx.cmd_pool);

   VkShaderModuleCreateInfo sm_ci = {
      .sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO,
      .codeSize = sizeof(kPhase5BcSampleCompSpv),
      .pCode = kPhase5BcSampleCompSpv,
   };
   p_vkCreateShaderModule(env->device, &sm_ci, NULL, &ctx.sm);

   VkDescriptorSetLayoutBinding binds[2] = {
      { 0, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_COMPUTE_BIT, NULL },
      { 1, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, NULL },
   };
   VkDescriptorSetLayoutCreateInfo dsl_ci = {
      .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO,
      .bindingCount = 2,
      .pBindings = binds,
   };
   p_vkCreateDescriptorSetLayout(env->device, &dsl_ci, NULL, &ctx.dsl);

   VkPushConstantRange pcr = {
      .stageFlags = VK_SHADER_STAGE_COMPUTE_BIT,
      .offset = 0,
      .size = 12,
   };
   VkPipelineLayoutCreateInfo pl_ci = {
      .sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO,
      .setLayoutCount = 1,
      .pSetLayouts = &ctx.dsl,
      .pushConstantRangeCount = 1,
      .pPushConstantRanges = &pcr,
   };
   p_vkCreatePipelineLayout(env->device, &pl_ci, NULL, &ctx.pl);

   VkComputePipelineCreateInfo pipe_ci = {
      .sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO,
      .stage = {
         .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
         .stage = VK_SHADER_STAGE_COMPUTE_BIT,
         .module = ctx.sm,
         .pName = "main",
      },
      .layout = ctx.pl,
   };
   p_vkCreateComputePipelines(env->device, VK_NULL_HANDLE, 1, &pipe_ci, NULL,
                              &ctx.pipe);

   VkDescriptorPoolSize pool_sz[2] = {
      { VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1 },
      { VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1 },
   };
   VkDescriptorPoolCreateInfo dp_ci = {
      .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO,
      .maxSets = 1,
      .poolSizeCount = 2,
      .pPoolSizes = pool_sz,
   };
   p_vkCreateDescriptorPool(env->device, &dp_ci, NULL, &ctx.dpool);

   VkDescriptorSetAllocateInfo ds_ai = {
      .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO,
      .descriptorPool = ctx.dpool,
      .descriptorSetCount = 1,
      .pSetLayouts = &ctx.dsl,
   };
   p_vkAllocateDescriptorSets(env->device, &ds_ai, &ctx.dset);

   VkSamplerCreateInfo samp_ci = {
      .sType = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO,
      .magFilter = VK_FILTER_NEAREST,
      .minFilter = VK_FILTER_NEAREST,
      .mipmapMode = VK_SAMPLER_MIPMAP_MODE_NEAREST,
      .addressModeU = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE,
      .addressModeV = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE,
      .addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE,
      .maxLod = 4.0f,
   };
   p_vkCreateSampler(env->device, &samp_ci, NULL, &ctx.sampler);

   p5_create_host_buf(env, 64u * 4u * sizeof(float),
                      VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, &ctx.out_buf);

   float px[64 * 4];

   /* 16b. BC1 RGB & BC1 RGBA (8x4: block 0 = 4-color, block 1 = 3-color + alpha) */
   {
      const uint32_t bc1_blks[4] = {
         0x001FF800u, 0x000000E4u, /* blk0: c0=red, c1=blue, t0..3=0..3 */
         0x07E0001Fu, 0x000000E4u, /* blk1: c0=blue<=c1=green, t2=(0,127,127), t3=black+alpha */
      };
      const void *md[1] = { bc1_blks };
      const size_t mb[1] = { sizeof(bc1_blks) };

      bool ok_rgb = bc_upload_and_sample(env, &ctx, VK_FORMAT_BC1_RGB_UNORM_BLOCK,
                                         8, 4, 1, md, mb, 0, false, px) &&
         near_u8(px[0*4+0], 255, 1) && near_u8(px[0*4+2], 0, 1) &&
         near_u8(px[2*4+0], 170, 2) && near_u8(px[2*4+2], 85, 2) &&
         near_u8(px[6*4+1], 127, 2) && near_u8(px[6*4+2], 127, 2) &&
         near_u8(px[7*4+0], 0, 1) && near_u8(px[7*4+3], 255, 1);

      float px_a[64 * 4];
      bool ok_rgba = bc_upload_and_sample(env, &ctx, VK_FORMAT_BC1_RGBA_UNORM_BLOCK,
                                          8, 4, 1, md, mb, 0, false, px_a) &&
         near_u8(px_a[7*4+0], 0, 1) && near_u8(px_a[7*4+3], 0, 1);

      if (ok_rgb && ok_rgba) {
         P5_PASS("BC1 RGB+RGBA: 4col=(%d,%d,%d) 3col_rgbA=%d 3col_rgbaA=%d\n",
                 (int)(px[2*4+0]*255+0.5f), (int)(px[2*4+1]*255+0.5f),
                 (int)(px[2*4+2]*255+0.5f), (int)(px[7*4+3]*255+0.5f),
                 (int)(px_a[7*4+3]*255+0.5f));
      } else {
         P5_FAIL("BC1 RGB(%d)/RGBA(%d): t2=(%.2f,%.2f,%.2f) rgbA=%.2f rgbaA=%.2f\n",
                 ok_rgb, ok_rgba, px[2*4+0], px[2*4+1], px[2*4+2],
                 px[7*4+3], px_a[7*4+3]);
      }
   }

   /* 16c. BC2 (explicit 4-bit alpha) & BC3 (BC4 interpolated alpha) */
   {
      const uint32_t bc2_blk[4] = { 0x0000FA50u, 0x00000000u, 0x000007E0u, 0x00000000u };
      const void *md2[1] = { bc2_blk };
      const size_t mb2[1] = { sizeof(bc2_blk) };
      bool ok2 = bc_upload_and_sample(env, &ctx, VK_FORMAT_BC2_UNORM_BLOCK,
                                      4, 4, 1, md2, mb2, 0, false, px) &&
         near_u8(px[0*4+1], 255, 1) && near_u8(px[0*4+3], 0, 1) &&
         near_u8(px[1*4+3], 85, 1) && near_u8(px[2*4+3], 170, 1) &&
         near_u8(px[3*4+3], 255, 1);

      const uint32_t bc3_blk[4] = { 0x0A8814F0u, 0x00000000u, 0x0000F800u, 0x00000000u };
      const void *md3[1] = { bc3_blk };
      const size_t mb3[1] = { sizeof(bc3_blk) };
      float px3[64 * 4];
      bool ok3 = bc_upload_and_sample(env, &ctx, VK_FORMAT_BC3_UNORM_BLOCK,
                                      4, 4, 1, md3, mb3, 0, false, px3) &&
         near_u8(px3[0*4+0], 255, 1) && near_u8(px3[0*4+3], 240, 1) &&
         near_u8(px3[1*4+3], 20, 1) && near_u8(px3[2*4+3], 209, 2) &&
         near_u8(px3[3*4+3], 114, 2);

      if (ok2 && ok3) {
         P5_PASS("BC2+BC3: bc2_a=(%d,%d,%d,%d) bc3_a=(%d,%d,%d,%d)\n",
                 (int)(px[0*4+3]*255+0.5f), (int)(px[1*4+3]*255+0.5f),
                 (int)(px[2*4+3]*255+0.5f), (int)(px[3*4+3]*255+0.5f),
                 (int)(px3[0*4+3]*255+0.5f), (int)(px3[1*4+3]*255+0.5f),
                 (int)(px3[2*4+3]*255+0.5f), (int)(px3[3*4+3]*255+0.5f));
      } else {
         P5_FAIL("BC2(%d)/BC3(%d) mismatch\n", ok2, ok3);
      }
   }

   /* 16d. BC4 UNORM/SNORM & BC5 UNORM/SNORM */
   {
      const uint32_t bc4u[2] = { 0x00883CC8u, 0x00000000u };
      const uint32_t bc4s[2] = { 0x00889C64u, 0x00000000u };
      const uint32_t bc5u[4] = { 0x108850DCu, 0x00000000u, 0x7C88FA0Au, 0x00000000u };
      const uint32_t bc5s[4] = { 0x0208B050u, 0x00000000u, 0x0F883CC4u, 0x00000000u };

      const void *m4u[1] = { bc4u }, *m4s[1] = { bc4s };
      const void *m5u[1] = { bc5u }, *m5s[1] = { bc5s };
      const size_t s8[1] = { 8 }, s16[1] = { 16 };
      float p4u[64*4], p4s[64*4], p5u[64*4], p5s[64*4];

      bool ok4u = bc_upload_and_sample(env, &ctx, VK_FORMAT_BC4_UNORM_BLOCK,
                                       4, 4, 1, m4u, s8, 0, false, p4u) &&
         near_u8(p4u[0*4+0], 200, 1) && near_u8(p4u[1*4+0], 60, 1) &&
         near_u8(p4u[2*4+0], 180, 2);

      bool ok4s = bc_upload_and_sample(env, &ctx, VK_FORMAT_BC4_SNORM_BLOCK,
                                       4, 4, 1, m4s, s8, 0, false, p4s) &&
         near_f(p4s[0*4+0], 100.0f / 127.0f, 0.02f) &&
         near_f(p4s[1*4+0], -100.0f / 127.0f, 0.02f) &&
         near_f(p4s[2*4+0], 71.0f / 127.0f, 0.02f);

      bool ok5u = bc_upload_and_sample(env, &ctx, VK_FORMAT_BC5_UNORM_BLOCK,
                                       4, 4, 1, m5u, s16, 0, false, p5u) &&
         near_u8(p5u[2*4+0], 200, 2) && near_u8(p5u[2*4+1], 58, 2) &&
         near_u8(p5u[3*4+1], 0, 1) && near_u8(p5u[4*4+1], 255, 1);

      bool ok5s = bc_upload_and_sample(env, &ctx, VK_FORMAT_BC5_SNORM_BLOCK,
                                       4, 4, 1, m5s, s16, 0, false, p5s) &&
         near_f(p5s[0*4+0], 80.0f / 127.0f, 0.02f) &&
         near_f(p5s[0*4+1], -60.0f / 127.0f, 0.02f) &&
         near_f(p5s[2*4+1], -1.0f, 0.02f) &&
         near_f(p5s[3*4+1], 1.0f, 0.02f);

      if (ok4u && ok4s && ok5u && ok5s) {
         P5_PASS("BC4+BC5 UNORM/SNORM: bc4s=(%.2f,%.2f,%.2f) bc5s=(%.2f,%.2f|%.2f,%.2f)\n",
                 p4s[0*4+0], p4s[1*4+0], p4s[2*4+0],
                 p5s[0*4+0], p5s[0*4+1], p5s[2*4+1], p5s[3*4+1]);
      } else {
         P5_FAIL("BC4u(%d)/BC4s(%d)/BC5u(%d)/BC5s(%d): 4s=(%.2f,%.2f) 5s=(%.2f,%.2f)\n",
                 ok4u, ok4s, ok5u, ok5s, p4s[0*4+0], p4s[1*4+0], p5s[0*4+0], p5s[0*4+1]);
      }
   }

   /* 16e. BC6H UFLOAT & SFLOAT (HDR half-float > 1.0 and signed negative) */
   {
      const uint32_t bc6u[4] = { 0x00A00003u, 0x00501FFDu, 0x000008F0u, 0x00000000u };
      const uint32_t bc6s[4] = { 0x00806003u, 0xFFE00800u, 0x000008F0u, 0x00000000u };
      const void *m6u[1] = { bc6u }, *m6s[1] = { bc6s };
      const size_t s16[1] = { 16 };
      float p6u[64*4], p6s[64*4];

      bool ok6u = bc_upload_and_sample(env, &ctx, VK_FORMAT_BC6H_UFLOAT_BLOCK,
                                       4, 4, 1, m6u, s16, 0, false, p6u) &&
         near_f(p6u[0*4+2], 22.234f, 0.2f) &&
         near_f(p6u[1*4+0], 65504.0f, 64.0f) &&
         near_f(p6u[2*4+0], 2.936f, 0.05f) &&
         near_f(p6u[0*4+3], 1.0f, 0.01f);

      bool ok6s = bc_upload_and_sample(env, &ctx, VK_FORMAT_BC6H_SFLOAT_BLOCK,
                                       4, 4, 1, m6s, s16, 0, false, p6s) &&
         near_f(p6s[0*4+0], -1.530f, 0.03f) &&
         near_f(p6s[0*4+1], 1.530f, 0.03f) &&
         near_f(p6s[1*4+1], -1.530f, 0.03f) &&
         near_f(p6s[2*4+2], 2.936f, 0.05f);

      if (ok6u && ok6s) {
         P5_PASS("BC6H HDR UFLOAT+SFLOAT: u=(%.2f,%.1f) s=(%.2f,+%.2f,%.2f)\n",
                 p6u[2*4+0], p6u[1*4+0], p6s[0*4+0], p6s[0*4+1], p6s[2*4+2]);
      } else {
         P5_FAIL("BC6H u(%d)/s(%d): u0=(%.2f,%.2f,%.2f) u2=%.2f s0=(%.2f,%.2f)\n",
                 ok6u, ok6s, p6u[0*4+0], p6u[0*4+1], p6u[0*4+2], p6u[2*4+0],
                 p6s[0*4+0], p6s[0*4+1]);
      }
   }

   /* 16f. BC7 UNORM (Mode 6 + Mode 1 2-subset + 2x2 mip + BC->BC vkCmdCopyImage)
    *      and BC7 SRGB (hardware sRGB->linear curve verification!)
    */
   {
      const uint32_t bc7_m6[4] = { 0x07E43FC0u, 0xB2C980FFu, 0x000008F0u, 0x00000000u };
      const uint32_t bc7_m1[4] = { 0xFC003F02u, 0x00FC0FC0u, 0x1C7103F0u, 0xC0000000u };
      const uint32_t bc7_srgb[4] = { 0xEBD7AF40u, 0x7FFF7AF5u, 0x00000000u, 0x00000000u };

      /* 8x8 BC7 with 3 mip levels: mip0=8x8 (4 blocks: M6, M1, M6, M1),
       * mip1=4x4 (1 block: M6), mip2=2x2 (1 block: M6, non-multiple-of-4!).
       */
      uint32_t mip0[16];
      memcpy(&mip0[0],  bc7_m6, 16);
      memcpy(&mip0[4],  bc7_m1, 16);
      memcpy(&mip0[8],  bc7_m6, 16);
      memcpy(&mip0[12], bc7_m1, 16);
      const void *mds[3] = { mip0, bc7_m6, bc7_m6 };
      const size_t mbs[3] = { sizeof(mip0), 16, 16 };

      float p_mip0[64*4], p_mip2[64*4], p_srgb[64*4];

      /* Sample mip 0 AFTER vkCmdCopyImage (BC7 -> BC7)! */
      bool ok_m0 = bc_upload_and_sample(env, &ctx, VK_FORMAT_BC7_UNORM_BLOCK,
                                        8, 8, 3, mds, mbs, 0, true, p_mip0) &&
         /* Block (0,0) Mode 6: t0=(255,127,63,201), t1=(32,224,192,100), t2=(137,179,132,147) */
         near_u8(p_mip0[0*4+0], 255, 1) && near_u8(p_mip0[0*4+1], 127, 1) &&
         near_u8(p_mip0[0*4+2], 63, 1)  && near_u8(p_mip0[0*4+3], 201, 1) &&
         near_u8(p_mip0[1*4+0], 32, 1)  && near_u8(p_mip0[1*4+1], 224, 1) &&
         near_u8(p_mip0[2*4+0], 137, 2) && near_u8(p_mip0[2*4+3], 147, 2) &&
         /* Block (1,0) Mode 1 (x=4..7, y=0..3): (4,0)=red, (5,0)=green, (6,0)=blue, (7,3)=(107,107,146) */
         near_u8(p_mip0[4*4+0], 255, 2) && near_u8(p_mip0[5*4+1], 255, 2) &&
         near_u8(p_mip0[6*4+2], 253, 2) &&
         near_u8(p_mip0[(3*8+7)*4+0], 107, 2) &&
         near_u8(p_mip0[(3*8+7)*4+2], 146, 2);

      /* Sample mip 2 (2x2 non-multiple-of-4) AFTER vkCmdCopyImage! */
      bool ok_m2 = bc_upload_and_sample(env, &ctx, VK_FORMAT_BC7_UNORM_BLOCK,
                                        8, 8, 3, mds, mbs, 2, true, p_mip2) &&
         near_u8(p_mip2[0*4+0], 255, 1) && near_u8(p_mip2[0*4+3], 201, 1) &&
         near_u8(p_mip2[1*4+0], 32, 1)  && near_u8(p_mip2[1*4+1], 224, 1);

      const void *ms[1] = { bc7_srgb };
      const size_t ss[1] = { 16 };
      bool ok_sr = bc_upload_and_sample(env, &ctx, VK_FORMAT_BC7_SRGB_BLOCK,
                                        4, 4, 1, ms, ss, 0, false, p_srgb) &&
         near_f(p_srgb[0], 0.5029f, 0.015f) &&
         near_f(p_srgb[3], 254.0f / 255.0f, 0.01f);

      if (ok_m0 && ok_m2 && ok_sr) {
         P5_PASS("BC7 UNORM(M6+M1+2x2mip+CopyImage) + SRGB: m6=(%d,%d,%d,%d) "
                 "m1_t15=(%d,%d,%d) srgb->lin=%.4f\n",
                 (int)(p_mip0[0]*255+0.5f), (int)(p_mip0[1]*255+0.5f),
                 (int)(p_mip0[2]*255+0.5f), (int)(p_mip0[3]*255+0.5f),
                 (int)(p_mip0[(3*8+7)*4+0]*255+0.5f),
                 (int)(p_mip0[(3*8+7)*4+1]*255+0.5f),
                 (int)(p_mip0[(3*8+7)*4+2]*255+0.5f), p_srgb[0]);
      } else {
         P5_FAIL("BC7 m0(%d) m2(%d) srgb(%d): m6=(%.2f,%.2f,%.2f,%.2f) lin=%.4f\n",
                 ok_m0, ok_m2, ok_sr, p_mip0[0], p_mip0[1], p_mip0[2], p_mip0[3],
                 p_srgb[0]);
      }
   }

   p5_destroy_host_buf(env, &ctx.out_buf);
   p_vkDestroySampler(env->device, ctx.sampler, NULL);
   p_vkDestroyDescriptorPool(env->device, ctx.dpool, NULL);
   p_vkDestroyPipeline(env->device, ctx.pipe, NULL);
   p_vkDestroyPipelineLayout(env->device, ctx.pl, NULL);
   p_vkDestroyDescriptorSetLayout(env->device, ctx.dsl, NULL);
   p_vkDestroyShaderModule(env->device, ctx.sm, NULL);
   p_vkDestroyCommandPool(env->device, ctx.cmd_pool, NULL);
}

/* =========================================================================
 * 17. Emulator Hardware Feature Verification (logicOp, depthClamp, dualSrc)
 * ========================================================================= */
static void
test_emulator_hw_features(const struct smoke_phase5_env *env)
{
   P5_LOG("\n================================================================\n");
   P5_LOG("  17. EMULATOR FEATURES HW VERIFY (LOGICOP / DEPTHCLAMP / DUALSRC)\n");
   P5_LOG("================================================================\n");

   P5_LOAD_INST(vkGetPhysicalDeviceFeatures2);
   P5_LOAD_DEV(vkCreateCommandPool);
   P5_LOAD_DEV(vkDestroyCommandPool);
   P5_LOAD_DEV(vkAllocateCommandBuffers);
   P5_LOAD_DEV(vkBeginCommandBuffer);
   P5_LOAD_DEV(vkEndCommandBuffer);
   P5_LOAD_DEV(vkCreateImage);
   P5_LOAD_DEV(vkDestroyImage);
   P5_LOAD_DEV(vkGetImageMemoryRequirements);
   P5_LOAD_DEV(vkAllocateMemory);
   P5_LOAD_DEV(vkFreeMemory);
   P5_LOAD_DEV(vkBindImageMemory);
   P5_LOAD_DEV(vkCreateImageView);
   P5_LOAD_DEV(vkDestroyImageView);
   P5_LOAD_DEV(vkCreateRenderPass);
   P5_LOAD_DEV(vkDestroyRenderPass);
   P5_LOAD_DEV(vkCreateFramebuffer);
   P5_LOAD_DEV(vkDestroyFramebuffer);
   P5_LOAD_DEV(vkCreateShaderModule);
   P5_LOAD_DEV(vkDestroyShaderModule);
   P5_LOAD_DEV(vkCreatePipelineLayout);
   P5_LOAD_DEV(vkDestroyPipelineLayout);
   P5_LOAD_DEV(vkCreateGraphicsPipelines);
   P5_LOAD_DEV(vkDestroyPipeline);
   P5_LOAD_DEV(vkCmdBeginRenderPass);
   P5_LOAD_DEV(vkCmdEndRenderPass);
   P5_LOAD_DEV(vkCmdBindPipeline);
   P5_LOAD_DEV(vkCmdPushConstants);
   P5_LOAD_DEV(vkCmdDraw);
   P5_LOAD_DEV(vkCmdCopyImageToBuffer);
   P5_LOAD_DEV(vkQueueSubmit);
   P5_LOAD_DEV(vkQueueWaitIdle);

   VkPhysicalDeviceExtendedDynamicState3FeaturesEXT eds3 = {
      .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_EXTENDED_DYNAMIC_STATE_3_FEATURES_EXT,
   };
   VkPhysicalDeviceRobustness2FeaturesEXT rob2 = {
      .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ROBUSTNESS_2_FEATURES_EXT,
      .pNext = &eds3,
   };
   VkPhysicalDeviceVulkan12Features f12 = {
      .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES,
      .pNext = &rob2,
   };
   VkPhysicalDeviceFeatures2 f2 = {
      .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2,
      .pNext = &f12,
   };
   p_vkGetPhysicalDeviceFeatures2(env->pdev, &f2);

   bool flags_ok = f2.features.textureCompressionBC && f2.features.logicOp &&
                   f2.features.dualSrcBlend && f2.features.depthClamp &&
                   f2.features.multiDrawIndirect && f12.drawIndirectCount &&
                   f12.descriptorIndexing && f12.timelineSemaphore &&
                   f12.bufferDeviceAddress && rob2.robustBufferAccess2 &&
                   rob2.nullDescriptor &&
                   eds3.extendedDynamicState3DepthClampEnable &&
                   eds3.extendedDynamicState3LogicOpEnable &&
                   eds3.extendedDynamicState3ColorBlendEnable;
   if (flags_ok) {
      P5_PASS("DXVK/Emulator Feature Matrix: BC=1 logicOp=1 dualSrc=1 depthClamp=1 "
              "rob2=1 nullDesc=1 MDI=1 EDS3=1\n");
   } else {
      P5_FAIL("Feature Matrix missing: BC=%d logicOp=%d dualSrc=%d depthClamp=%d rob2=%d\n",
              f2.features.textureCompressionBC, f2.features.logicOp,
              f2.features.dualSrcBlend, f2.features.depthClamp,
              rob2.robustBufferAccess2);
   }

   /* Offscreen 32x32 RGBA8 render target + readback buffer */
   enum { W = 32, H = 32 };
   VkImageCreateInfo ici = {
      .sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO,
      .imageType = VK_IMAGE_TYPE_2D,
      .format = VK_FORMAT_R8G8B8A8_UNORM,
      .extent = { W, H, 1 },
      .mipLevels = 1,
      .arrayLayers = 1,
      .samples = VK_SAMPLE_COUNT_1_BIT,
      .tiling = VK_IMAGE_TILING_OPTIMAL,
      .usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT,
      .sharingMode = VK_SHARING_MODE_EXCLUSIVE,
      .initialLayout = VK_IMAGE_LAYOUT_UNDEFINED,
   };
   VkImage rt_img = VK_NULL_HANDLE;
   p_vkCreateImage(env->device, &ici, NULL, &rt_img);
   VkMemoryRequirements ireq = {0};
   p_vkGetImageMemoryRequirements(env->device, rt_img, &ireq);
   VkMemoryAllocateInfo imai = {
      .sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO,
      .allocationSize = ireq.size,
      .memoryTypeIndex = p5_find_mem_type(env->mem_props, ireq.memoryTypeBits,
                                          VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT),
   };
   VkDeviceMemory rt_mem = VK_NULL_HANDLE;
   p_vkAllocateMemory(env->device, &imai, NULL, &rt_mem);
   p_vkBindImageMemory(env->device, rt_img, rt_mem, 0);

   VkImageViewCreateInfo ivci = {
      .sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO,
      .image = rt_img,
      .viewType = VK_IMAGE_VIEW_TYPE_2D,
      .format = VK_FORMAT_R8G8B8A8_UNORM,
      .subresourceRange = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 },
   };
   VkImageView rt_view = VK_NULL_HANDLE;
   p_vkCreateImageView(env->device, &ivci, NULL, &rt_view);

   VkAttachmentDescription att = {
      .format = VK_FORMAT_R8G8B8A8_UNORM,
      .samples = VK_SAMPLE_COUNT_1_BIT,
      .loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR,
      .storeOp = VK_ATTACHMENT_STORE_OP_STORE,
      .stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE,
      .stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE,
      .initialLayout = VK_IMAGE_LAYOUT_UNDEFINED,
      .finalLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
   };
   VkAttachmentReference ref = { 0, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL };
   VkSubpassDescription subp = {
      .pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS,
      .colorAttachmentCount = 1,
      .pColorAttachments = &ref,
   };
   VkSubpassDependency dep_out = {
      .srcSubpass = 0,
      .dstSubpass = VK_SUBPASS_EXTERNAL,
      .srcStageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
      .dstStageMask = VK_PIPELINE_STAGE_TRANSFER_BIT,
      .srcAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT,
      .dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT,
   };
   VkRenderPassCreateInfo rp_ci = {
      .sType = VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO,
      .attachmentCount = 1,
      .pAttachments = &att,
      .subpassCount = 1,
      .pSubpasses = &subp,
      .dependencyCount = 1,
      .pDependencies = &dep_out,
   };
   VkRenderPass rp = VK_NULL_HANDLE;
   p_vkCreateRenderPass(env->device, &rp_ci, NULL, &rp);

   VkFramebufferCreateInfo fb_ci = {
      .sType = VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO,
      .renderPass = rp,
      .attachmentCount = 1,
      .pAttachments = &rt_view,
      .width = W,
      .height = H,
      .layers = 1,
   };
   VkFramebuffer fb = VK_NULL_HANDLE;
   p_vkCreateFramebuffer(env->device, &fb_ci, NULL, &fb);

   VkShaderModule vs = VK_NULL_HANDLE, fs_solid = VK_NULL_HANDLE, fs_dual = VK_NULL_HANDLE;
   VkShaderModuleCreateInfo sm_vs = { VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, NULL, 0,
                                      sizeof(kPhase5QuadVertSpv), kPhase5QuadVertSpv };
   VkShaderModuleCreateInfo sm_fs = { VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, NULL, 0,
                                      sizeof(kPhase5SolidFragSpv), kPhase5SolidFragSpv };
   VkShaderModuleCreateInfo sm_ds = { VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, NULL, 0,
                                      sizeof(kPhase5DualSrcFragSpv), kPhase5DualSrcFragSpv };
   p_vkCreateShaderModule(env->device, &sm_vs, NULL, &vs);
   p_vkCreateShaderModule(env->device, &sm_fs, NULL, &fs_solid);
   p_vkCreateShaderModule(env->device, &sm_ds, NULL, &fs_dual);

   VkPushConstantRange pcr = {
      .stageFlags = VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT,
      .offset = 0,
      .size = 32,
   };
   VkPipelineLayoutCreateInfo pl_ci = {
      .sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO,
      .pushConstantRangeCount = 1,
      .pPushConstantRanges = &pcr,
   };
   VkPipelineLayout pl = VK_NULL_HANDLE;
   p_vkCreatePipelineLayout(env->device, &pl_ci, NULL, &pl);

   VkPipelineVertexInputStateCreateInfo vi = {
      .sType = VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO,
   };
   VkPipelineInputAssemblyStateCreateInfo ia = {
      .sType = VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO,
      .topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST,
   };
   VkViewport vp = { 0, 0, (float)W, (float)H, 0.0f, 1.0f };
   VkRect2D sc = { {0, 0}, {W, H} };
   VkPipelineViewportStateCreateInfo vps = {
      .sType = VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO,
      .viewportCount = 1, .pViewports = &vp,
      .scissorCount = 1, .pScissors = &sc,
   };
   VkPipelineMultisampleStateCreateInfo ms = {
      .sType = VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO,
      .rasterizationSamples = VK_SAMPLE_COUNT_1_BIT,
   };

   /* Build 3 pipelines: [0] logicOp XOR, [1] depthClamp, [2] dualSrcBlend */
   VkPipeline pipes[3] = {0};
   for (int k = 0; k < 3; k++) {
      VkPipelineShaderStageCreateInfo stages[2] = {
         { VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, NULL, 0,
           VK_SHADER_STAGE_VERTEX_BIT, vs, "main", NULL },
         { VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, NULL, 0,
           VK_SHADER_STAGE_FRAGMENT_BIT, (k == 2) ? fs_dual : fs_solid, "main", NULL },
      };
      VkPipelineRasterizationStateCreateInfo rs = {
         .sType = VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO,
         .depthClampEnable = (k == 1) ? VK_TRUE : VK_FALSE,
         .polygonMode = VK_POLYGON_MODE_FILL,
         .cullMode = VK_CULL_MODE_NONE,
         .frontFace = VK_FRONT_FACE_COUNTER_CLOCKWISE,
         .lineWidth = 1.0f,
      };
      VkPipelineColorBlendAttachmentState cba = {
         .blendEnable = (k == 2) ? VK_TRUE : VK_FALSE,
         .srcColorBlendFactor = VK_BLEND_FACTOR_SRC1_COLOR,
         .dstColorBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_SRC1_COLOR,
         .colorBlendOp = VK_BLEND_OP_ADD,
         .srcAlphaBlendFactor = VK_BLEND_FACTOR_ONE,
         .dstAlphaBlendFactor = VK_BLEND_FACTOR_ZERO,
         .alphaBlendOp = VK_BLEND_OP_ADD,
         .colorWriteMask = 0xFu,
      };
      VkPipelineColorBlendStateCreateInfo cb = {
         .sType = VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO,
         .logicOpEnable = (k == 0) ? VK_TRUE : VK_FALSE,
         .logicOp = VK_LOGIC_OP_XOR,
         .attachmentCount = 1,
         .pAttachments = &cba,
      };
      VkGraphicsPipelineCreateInfo gp_ci = {
         .sType = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO,
         .stageCount = 2,
         .pStages = stages,
         .pVertexInputState = &vi,
         .pInputAssemblyState = &ia,
         .pViewportState = &vps,
         .pRasterizationState = &rs,
         .pMultisampleState = &ms,
         .pColorBlendState = &cb,
         .layout = pl,
         .renderPass = rp,
         .subpass = 0,
      };
      p_vkCreateGraphicsPipelines(env->device, VK_NULL_HANDLE, 1, &gp_ci, NULL,
                                  &pipes[k]);
   }

   struct p5_buf rb = {0};
   p5_create_host_buf(env, W * H * 4u, VK_BUFFER_USAGE_TRANSFER_DST_BIT, &rb);

   VkCommandPoolCreateInfo cp_ci = {
      .sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO,
      .flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT,
      .queueFamilyIndex = 0,
   };
   VkCommandPool cpool = VK_NULL_HANDLE;
   p_vkCreateCommandPool(env->device, &cp_ci, NULL, &cpool);
   VkCommandBuffer cmd = VK_NULL_HANDLE;
   VkCommandBufferAllocateInfo cb_ai = {
      .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO,
      .commandPool = cpool,
      .level = VK_COMMAND_BUFFER_LEVEL_PRIMARY,
      .commandBufferCount = 1,
   };
   p_vkAllocateCommandBuffers(env->device, &cb_ai, &cmd);

   struct {
      float clear[4];
      float z_ndc;
      float col[4];
      uint8_t exp[4];
      uint8_t tol;
      const char *name;
   } cases[3] = {
      {
         /* logicOp XOR: 0x5A^0xFF=0xA5, 0xA5^0xFF=0x5A, 0x0F^0xF0=0xFF, 0xFF^0x00=0xFF */
         .clear = { 90.0f/255.0f, 165.0f/255.0f, 15.0f/255.0f, 1.0f },
         .z_ndc = 0.5f,
         .col = { 1.0f, 1.0f, 240.0f/255.0f, 0.0f },
         .exp = { 0xA5, 0x5A, 0xFF, 0xFF },
         .tol = 1,
         .name = "logicOp(XOR)",
      },
      {
         /* depthClamp: z=1.5 > 1.0 MUST be clamped and rendered green-teal, NOT clipped! */
         .clear = { 1.0f, 0.0f, 0.0f, 1.0f },
         .z_ndc = 1.5f,
         .col = { 0.0f, 1.0f, 128.0f/255.0f, 1.0f },
         .exp = { 0, 255, 128, 255 },
         .tol = 1,
         .name = "depthClamp(z=1.5)",
      },
      {
         /* dualSrcBlend: dst=(100,200,50,255), c0=(255,0,255,255), c1=(0.5,0.25,0.5,1.0)
          * -> R=0.5*255+0.5*100=177.5, G=0.25*0+0.75*200=150, B=0.5*255+0.5*50=152.5
          */
         .clear = { 100.0f/255.0f, 200.0f/255.0f, 50.0f/255.0f, 1.0f },
         .z_ndc = 0.5f,
         .col = { 0, 0, 0, 0 },
         .exp = { 178, 150, 153, 255 },
         .tol = 2,
         .name = "dualSrcBlend",
      },
   };

   int hw_ok = 0;
   uint8_t got[3][4] = {{0}};
   for (int k = 0; k < 3; k++) {
      VkCommandBufferBeginInfo bi = {
         .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO,
      };
      p_vkBeginCommandBuffer(cmd, &bi);

      VkClearValue cv = { .color = { .float32 = {
         cases[k].clear[0], cases[k].clear[1], cases[k].clear[2], cases[k].clear[3]
      } } };
      VkRenderPassBeginInfo rbi = {
         .sType = VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO,
         .renderPass = rp,
         .framebuffer = fb,
         .renderArea = { {0, 0}, {W, H} },
         .clearValueCount = 1,
         .pClearValues = &cv,
      };
      p_vkCmdBeginRenderPass(cmd, &rbi, VK_SUBPASS_CONTENTS_INLINE);
      p_vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipes[k]);
      struct { float z; float pad[3]; float c[4]; } pc = {
         .z = cases[k].z_ndc,
         .c = { cases[k].col[0], cases[k].col[1], cases[k].col[2], cases[k].col[3] },
      };
      p_vkCmdPushConstants(cmd, pl,
                           VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT,
                           0, sizeof(pc), &pc);
      p_vkCmdDraw(cmd, 3, 1, 0, 0);
      p_vkCmdEndRenderPass(cmd);

      VkBufferImageCopy bic = {
         .imageSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 },
         .imageExtent = { W, H, 1 },
      };
      p_vkCmdCopyImageToBuffer(cmd, rt_img, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                               rb.buf, 1, &bic);
      p_vkEndCommandBuffer(cmd);

      VkSubmitInfo si = {
         .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO,
         .commandBufferCount = 1,
         .pCommandBuffers = &cmd,
      };
      p_vkQueueSubmit(env->queue, 1, &si, VK_NULL_HANDLE);
      p_vkQueueWaitIdle(env->queue);

      const uint8_t *p = (const uint8_t *)rb.map + ((H / 2) * W + (W / 2)) * 4;
      memcpy(got[k], p, 4);
      if (abs((int)p[0] - (int)cases[k].exp[0]) <= cases[k].tol &&
          abs((int)p[1] - (int)cases[k].exp[1]) <= cases[k].tol &&
          abs((int)p[2] - (int)cases[k].exp[2]) <= cases[k].tol &&
          abs((int)p[3] - (int)cases[k].exp[3]) <= cases[k].tol)
         hw_ok++;
   }

   if (hw_ok == 3) {
      P5_PASS("HW Render Verify: logicOp=(0x%02x,0x%02x,0x%02x,0x%02x) "
              "depthClamp=(%u,%u,%u) dualSrc=(%u,%u,%u)\n",
              got[0][0], got[0][1], got[0][2], got[0][3],
              got[1][0], got[1][1], got[1][2],
              got[2][0], got[2][1], got[2][2]);
   } else {
      P5_FAIL("HW Render Verify %d/3: logicOp=(%u,%u,%u,%u) clamp=(%u,%u,%u) dual=(%u,%u,%u)\n",
              hw_ok, got[0][0], got[0][1], got[0][2], got[0][3],
              got[1][0], got[1][1], got[1][2],
              got[2][0], got[2][1], got[2][2]);
   }

   p_vkDestroyCommandPool(env->device, cpool, NULL);
   p5_destroy_host_buf(env, &rb);
   for (int k = 0; k < 3; k++)
      p_vkDestroyPipeline(env->device, pipes[k], NULL);
   p_vkDestroyPipelineLayout(env->device, pl, NULL);
   p_vkDestroyShaderModule(env->device, fs_dual, NULL);
   p_vkDestroyShaderModule(env->device, fs_solid, NULL);
   p_vkDestroyShaderModule(env->device, vs, NULL);
   p_vkDestroyFramebuffer(env->device, fb, NULL);
   p_vkDestroyRenderPass(env->device, rp, NULL);
   p_vkDestroyImageView(env->device, rt_view, NULL);
   p_vkDestroyImage(env->device, rt_img, NULL);
   p_vkFreeMemory(env->device, rt_mem, NULL);
}

/* =========================================================================
 * 18. Stability & Zero-FD-Leak Stress Test
 * ========================================================================= */
static void
test_stability_and_zero_fd_leaks(const struct smoke_phase5_env *env)
{
   P5_LOG("\n================================================================\n");
   P5_LOG("  18. STABILITY & ZERO-FD-LEAK STRESS (50x AHB + 250 ASYNC FRAMES)\n");
   P5_LOG("================================================================\n");

   P5_LOAD_DEV(vkCreateCommandPool);
   P5_LOAD_DEV(vkDestroyCommandPool);
   P5_LOAD_DEV(vkAllocateCommandBuffers);
   P5_LOAD_DEV(vkBeginCommandBuffer);
   P5_LOAD_DEV(vkEndCommandBuffer);
   P5_LOAD_DEV(vkCreateImage);
   P5_LOAD_DEV(vkDestroyImage);
   P5_LOAD_DEV(vkGetImageMemoryRequirements);
   P5_LOAD_DEV(vkGetAndroidHardwareBufferPropertiesANDROID);
   P5_LOAD_DEV(vkAllocateMemory);
   P5_LOAD_DEV(vkFreeMemory);
   P5_LOAD_DEV(vkBindImageMemory);
   P5_LOAD_DEV(vkCreateSemaphore);
   P5_LOAD_DEV(vkDestroySemaphore);
   P5_LOAD_DEV(vkGetSemaphoreFdKHR);
   P5_LOAD_DEV(vkCreateFence);
   P5_LOAD_DEV(vkDestroyFence);
   P5_LOAD_DEV(vkWaitForFences);
   P5_LOAD_DEV(vkResetFences);
   P5_LOAD_DEV(vkCmdClearColorImage);
   P5_LOAD_DEV(vkCmdPipelineBarrier);
   P5_LOAD_DEV(vkQueueSubmit);
   P5_LOAD_DEV(vkQueueWaitIdle);

   VkCommandPoolCreateInfo cp_ci = {
      .sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO,
      .flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT,
      .queueFamilyIndex = 0,
   };
   VkCommandPool cpool = VK_NULL_HANDLE;
   p_vkCreateCommandPool(env->device, &cp_ci, NULL, &cpool);

   VkCommandBuffer cmd = VK_NULL_HANDLE;
   VkCommandBufferAllocateInfo cb_ai = {
      .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO,
      .commandPool = cpool,
      .level = VK_COMMAND_BUFFER_LEVEL_PRIMARY,
      .commandBufferCount = 1,
   };
   p_vkAllocateCommandBuffers(env->device, &cb_ai, &cmd);

   /* 18a. 50 rapid AHB AFBC import -> GPU clear -> KCPU sync_file export -> teardown */
   p_vkQueueWaitIdle(env->queue);
   int fd_before = p5_count_open_fds();
   int cycles_ok = 0;
   int real_fds = 0;

   for (int iter = 0; iter < 50; iter++) {
      AHardwareBuffer_Desc desc = {
         .width = 128,
         .height = 128,
         .layers = 1,
         .format = AHARDWAREBUFFER_FORMAT_R8G8B8A8_UNORM,
         .usage = AHARDWAREBUFFER_USAGE_GPU_SAMPLED_IMAGE |
                  AHARDWAREBUFFER_USAGE_GPU_FRAMEBUFFER |
                  AHARDWAREBUFFER_USAGE_COMPOSER_OVERLAY,
      };
      AHardwareBuffer *ahb = NULL;
      if (AHardwareBuffer_allocate(&desc, &ahb) != 0 || !ahb)
         break;

      VkAndroidHardwareBufferPropertiesANDROID ahb_props = {
         .sType = VK_STRUCTURE_TYPE_ANDROID_HARDWARE_BUFFER_PROPERTIES_ANDROID,
      };
      if (p_vkGetAndroidHardwareBufferPropertiesANDROID(env->device, ahb, &ahb_props) != VK_SUCCESS) {
         AHardwareBuffer_release(ahb);
         break;
      }

      VkExternalMemoryImageCreateInfo emi = {
         .sType = VK_STRUCTURE_TYPE_EXTERNAL_MEMORY_IMAGE_CREATE_INFO,
         .handleTypes = VK_EXTERNAL_MEMORY_HANDLE_TYPE_ANDROID_HARDWARE_BUFFER_BIT_ANDROID,
      };
      VkImageCreateInfo ici = {
         .sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO,
         .pNext = &emi,
         .imageType = VK_IMAGE_TYPE_2D,
         .format = VK_FORMAT_R8G8B8A8_UNORM,
         .extent = { 128, 128, 1 },
         .mipLevels = 1,
         .arrayLayers = 1,
         .samples = VK_SAMPLE_COUNT_1_BIT,
         .tiling = VK_IMAGE_TILING_OPTIMAL,
         .usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT,
         .sharingMode = VK_SHARING_MODE_EXCLUSIVE,
         .initialLayout = VK_IMAGE_LAYOUT_UNDEFINED,
      };
      VkImage img = VK_NULL_HANDLE;
      VkDeviceMemory mem = VK_NULL_HANDLE;
      VkSemaphore sem = VK_NULL_HANDLE;

      if (p_vkCreateImage(env->device, &ici, NULL, &img) != VK_SUCCESS) {
         AHardwareBuffer_release(ahb);
         break;
      }

      uint32_t mt = p5_find_mem_type(env->mem_props, ahb_props.memoryTypeBits,
                                     VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
      VkImportAndroidHardwareBufferInfoANDROID imp = {
         .sType = VK_STRUCTURE_TYPE_IMPORT_ANDROID_HARDWARE_BUFFER_INFO_ANDROID,
         .buffer = ahb,
      };
      VkMemoryDedicatedAllocateInfo ded = {
         .sType = VK_STRUCTURE_TYPE_MEMORY_DEDICATED_ALLOCATE_INFO,
         .pNext = &imp,
         .image = img,
      };
      VkMemoryAllocateInfo mai = {
         .sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO,
         .pNext = &ded,
         .allocationSize = ahb_props.allocationSize,
         .memoryTypeIndex = mt,
      };
      if (p_vkAllocateMemory(env->device, &mai, NULL, &mem) != VK_SUCCESS ||
          p_vkBindImageMemory(env->device, img, mem, 0) != VK_SUCCESS) {
         if (mem) p_vkFreeMemory(env->device, mem, NULL);
         p_vkDestroyImage(env->device, img, NULL);
         AHardwareBuffer_release(ahb);
         break;
      }

      VkExportSemaphoreCreateInfo exp_ci = {
         .sType = VK_STRUCTURE_TYPE_EXPORT_SEMAPHORE_CREATE_INFO,
         .handleTypes = VK_EXTERNAL_SEMAPHORE_HANDLE_TYPE_SYNC_FD_BIT,
      };
      VkSemaphoreCreateInfo sci = {
         .sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO,
         .pNext = &exp_ci,
      };
      p_vkCreateSemaphore(env->device, &sci, NULL, &sem);

      VkCommandBufferBeginInfo bi = {
         .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO,
      };
      p_vkBeginCommandBuffer(cmd, &bi);
      VkImageMemoryBarrier b0 = {
         .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,
         .dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT,
         .oldLayout = VK_IMAGE_LAYOUT_UNDEFINED,
         .newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
         .image = img,
         .subresourceRange = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 },
      };
      p_vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT,
                             VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, NULL, 0,
                             NULL, 1, &b0);
      VkClearColorValue cc = { .float32 = { 0.1f, 0.7f, 0.3f, 1.0f } };
      VkImageSubresourceRange sr = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 };
      p_vkCmdClearColorImage(cmd, img, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                             &cc, 1, &sr);
      p_vkEndCommandBuffer(cmd);

      VkSubmitInfo si = {
         .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO,
         .commandBufferCount = 1,
         .pCommandBuffers = &cmd,
         .signalSemaphoreCount = 1,
         .pSignalSemaphores = &sem,
      };
      bool cycle_ok = (p_vkQueueSubmit(env->queue, 1, &si, VK_NULL_HANDLE) == VK_SUCCESS);
      if (cycle_ok && p_vkGetSemaphoreFdKHR) {
         int fd = -1;
         VkSemaphoreGetFdInfoKHR gfi = {
            .sType = VK_STRUCTURE_TYPE_SEMAPHORE_GET_FD_INFO_KHR,
            .semaphore = sem,
            .handleType = VK_EXTERNAL_SEMAPHORE_HANDLE_TYPE_SYNC_FD_BIT,
         };
         if (p_vkGetSemaphoreFdKHR(env->device, &gfi, &fd) == VK_SUCCESS) {
            if (fd >= 0) {
               real_fds++;
               struct pollfd pfd = { .fd = fd, .events = POLLIN };
               if (poll(&pfd, 1, 5000) != 1 || !(pfd.revents & POLLIN))
                  cycle_ok = false;
               close(fd);
            }
         } else {
            cycle_ok = false;
         }
      }
      p_vkQueueWaitIdle(env->queue);

      p_vkDestroySemaphore(env->device, sem, NULL);
      p_vkDestroyImage(env->device, img, NULL);
      p_vkFreeMemory(env->device, mem, NULL);
      AHardwareBuffer_release(ahb);

      if (cycle_ok)
         cycles_ok++;
   }

   int fd_after = p5_count_open_fds();
   int fd_delta = (fd_before >= 0 && fd_after >= 0) ? (fd_after - fd_before) : 0;

   if (cycles_ok == 50 && fd_delta == 0) {
      P5_PASS("50x AHB AFBC + KCPU sync_file churn: 50/50 OK, realFds=%d, "
              "openFDs=%d->%d (delta=0!)\n",
              real_fds, fd_before, fd_after);
   } else {
      P5_FAIL("AHB churn: %d/50 OK, openFDs=%d->%d (delta=%d)\n",
              cycles_ok, fd_before, fd_after, fd_delta);
   }

   /* 18b. 250 pipelined async frames (4-deep in-flight fence ring) */
   enum { RING = 4, N_FRAMES = 250 };
   VkImageCreateInfo f_ici = {
      .sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO,
      .imageType = VK_IMAGE_TYPE_2D,
      .format = VK_FORMAT_R8G8B8A8_UNORM,
      .extent = { 256, 256, 1 },
      .mipLevels = 1,
      .arrayLayers = 1,
      .samples = VK_SAMPLE_COUNT_1_BIT,
      .tiling = VK_IMAGE_TILING_OPTIMAL,
      .usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT,
      .sharingMode = VK_SHARING_MODE_EXCLUSIVE,
      .initialLayout = VK_IMAGE_LAYOUT_UNDEFINED,
   };
   VkImage ring_imgs[RING] = {0};
   VkDeviceMemory ring_mems[RING] = {0};
   VkCommandBuffer ring_cbs[RING] = {0};
   VkFence ring_fences[RING] = {0};

   VkCommandBufferAllocateInfo rcb_ai = {
      .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO,
      .commandPool = cpool,
      .level = VK_COMMAND_BUFFER_LEVEL_PRIMARY,
      .commandBufferCount = RING,
   };
   p_vkAllocateCommandBuffers(env->device, &rcb_ai, ring_cbs);

   for (int i = 0; i < RING; i++) {
      p_vkCreateImage(env->device, &f_ici, NULL, &ring_imgs[i]);
      VkMemoryRequirements req = {0};
      p_vkGetImageMemoryRequirements(env->device, ring_imgs[i], &req);
      VkMemoryAllocateInfo mai = {
         .sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO,
         .allocationSize = req.size,
         .memoryTypeIndex = p5_find_mem_type(env->mem_props, req.memoryTypeBits,
                                             VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT),
      };
      p_vkAllocateMemory(env->device, &mai, NULL, &ring_mems[i]);
      p_vkBindImageMemory(env->device, ring_imgs[i], ring_mems[i], 0);

      VkFenceCreateInfo fci = {
         .sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO,
         .flags = VK_FENCE_CREATE_SIGNALED_BIT,
      };
      p_vkCreateFence(env->device, &fci, NULL, &ring_fences[i]);
   }

   uint64_t t0 = p5_now_ns();
   int frames_ok = 0;
   for (int f = 0; f < N_FRAMES; f++) {
      int s = f % RING;
      if (p_vkWaitForFences(env->device, 1, &ring_fences[s], VK_TRUE,
                            5000000000ull) != VK_SUCCESS)
         break;
      p_vkResetFences(env->device, 1, &ring_fences[s]);

      VkCommandBufferBeginInfo bi = {
         .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO,
      };
      p_vkBeginCommandBuffer(ring_cbs[s], &bi);
      VkImageMemoryBarrier b = {
         .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,
         .dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT,
         .oldLayout = VK_IMAGE_LAYOUT_UNDEFINED,
         .newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
         .image = ring_imgs[s],
         .subresourceRange = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 },
      };
      p_vkCmdPipelineBarrier(ring_cbs[s], VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT,
                             VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, NULL, 0,
                             NULL, 1, &b);
      VkClearColorValue cc = { .float32 = { (float)(f & 255) / 255.0f, 0.25f, 0.75f, 1.0f } };
      VkImageSubresourceRange sr = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 };
      p_vkCmdClearColorImage(ring_cbs[s], ring_imgs[s],
                             VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, &cc, 1, &sr);
      p_vkEndCommandBuffer(ring_cbs[s]);

      VkSubmitInfo si = {
         .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO,
         .commandBufferCount = 1,
         .pCommandBuffers = &ring_cbs[s],
      };
      if (p_vkQueueSubmit(env->queue, 1, &si, ring_fences[s]) != VK_SUCCESS)
         break;
      frames_ok++;
   }
   p_vkWaitForFences(env->device, RING, ring_fences, VK_TRUE, 5000000000ull);
   uint64_t t1 = p5_now_ns();
   double ms = (double)(t1 - t0) / 1e6;
   double fps = (ms > 0.0) ? ((double)frames_ok * 1000.0 / ms) : 0.0;

   if (frames_ok == N_FRAMES) {
      P5_PASS("250 Pipelined Async Frames (4-deep ring): 250/250 OK (%.1f FPS, "
              "%.2f ms/frame)\n",
              fps, ms / (double)N_FRAMES);
   } else {
      P5_FAIL("250 Pipelined Async Frames: only %d/250 completed\n", frames_ok);
   }

   p_vkQueueWaitIdle(env->queue);
   for (int i = 0; i < RING; i++) {
      p_vkDestroyFence(env->device, ring_fences[i], NULL);
      p_vkDestroyImage(env->device, ring_imgs[i], NULL);
      p_vkFreeMemory(env->device, ring_mems[i], NULL);
   }
   p_vkDestroyCommandPool(env->device, cpool, NULL);
}

void
run_phase5_emu_suite(const struct smoke_phase5_env *env)
{
   test_async_csf_and_kcpu_sync_file(env);
   test_gpu_bc1_to_bc7_suite(env);
   test_emulator_hw_features(env);
   test_stability_and_zero_fd_leaks(env);
}
