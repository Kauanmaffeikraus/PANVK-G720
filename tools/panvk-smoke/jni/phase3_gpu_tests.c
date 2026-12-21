/*
 * Copyright © 2026 PANVK-G720 Contributors
 * SPDX-License-Identifier: MIT
 *
 * Phase 3 real GPU execution suite on Arm Mali-G720 via PANVK-G720 kbase CSF:
 *   7. Compute SSBO dispatch (1024 uint32s) + GPU timestamp query readback
 *   8. Offscreen graphics render pass: clear + depth test + rasterized triangle
 *   9. 2D texture upload + sampler + alpha blend + 4x MSAA resolve + readback
 *  10. Binary + timeline semaphore chaining across GPU submits
 */

#include "phase3_gpu_tests.h"
#include "smoke_shaders.h"

#include <inttypes.h>
#include <stdbool.h>
#include <stdlib.h>
#include <string.h>

#define LOG(...) env->logf(env->log_ctx, __VA_ARGS__)
#define PASS(...) do { LOG("  [PASS] " __VA_ARGS__); (*env->passed)++; } while (0)
#define FAIL(...) do { LOG("  [FAIL] " __VA_ARGS__); (*env->failed)++; } while (0)

struct p3_vk {
   const struct smoke_phase3_env *env;
   VkDevice dev;
   VkQueue queue;
   VkCommandPool cmd_pool;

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
   PFN_vkCreateSampler CreateSampler;
   PFN_vkDestroySampler DestroySampler;
   PFN_vkCreateShaderModule CreateShaderModule;
   PFN_vkDestroyShaderModule DestroyShaderModule;
   PFN_vkCreateDescriptorSetLayout CreateDescriptorSetLayout;
   PFN_vkDestroyDescriptorSetLayout DestroyDescriptorSetLayout;
   PFN_vkCreateDescriptorPool CreateDescriptorPool;
   PFN_vkDestroyDescriptorPool DestroyDescriptorPool;
   PFN_vkAllocateDescriptorSets AllocateDescriptorSets;
   PFN_vkUpdateDescriptorSets UpdateDescriptorSets;
   PFN_vkCreatePipelineLayout CreatePipelineLayout;
   PFN_vkDestroyPipelineLayout DestroyPipelineLayout;
   PFN_vkCreateComputePipelines CreateComputePipelines;
   PFN_vkCreateGraphicsPipelines CreateGraphicsPipelines;
   PFN_vkDestroyPipeline DestroyPipeline;
   PFN_vkCreateRenderPass CreateRenderPass;
   PFN_vkDestroyRenderPass DestroyRenderPass;
   PFN_vkCreateFramebuffer CreateFramebuffer;
   PFN_vkDestroyFramebuffer DestroyFramebuffer;
   PFN_vkCreateCommandPool CreateCommandPool;
   PFN_vkDestroyCommandPool DestroyCommandPool;
   PFN_vkAllocateCommandBuffers AllocateCommandBuffers;
   PFN_vkFreeCommandBuffers FreeCommandBuffers;
   PFN_vkBeginCommandBuffer BeginCommandBuffer;
   PFN_vkEndCommandBuffer EndCommandBuffer;
   PFN_vkCreateQueryPool CreateQueryPool;
   PFN_vkDestroyQueryPool DestroyQueryPool;
   PFN_vkGetQueryPoolResults GetQueryPoolResults;
   PFN_vkCreateFence CreateFence;
   PFN_vkDestroyFence DestroyFence;
   PFN_vkWaitForFences WaitForFences;
   PFN_vkCreateSemaphore CreateSemaphore;
   PFN_vkDestroySemaphore DestroySemaphore;
   PFN_vkWaitSemaphores WaitSemaphores;
   PFN_vkGetSemaphoreCounterValue GetSemaphoreCounterValue;
   PFN_vkQueueSubmit QueueSubmit;
   PFN_vkQueueWaitIdle QueueWaitIdle;
   PFN_vkCmdBindPipeline CmdBindPipeline;
   PFN_vkCmdBindDescriptorSets CmdBindDescriptorSets;
   PFN_vkCmdDispatch CmdDispatch;
   PFN_vkCmdPipelineBarrier CmdPipelineBarrier;
   PFN_vkCmdResetQueryPool CmdResetQueryPool;
   PFN_vkCmdWriteTimestamp CmdWriteTimestamp;
   PFN_vkCmdBeginRenderPass CmdBeginRenderPass;
   PFN_vkCmdEndRenderPass CmdEndRenderPass;
   PFN_vkCmdDraw CmdDraw;
   PFN_vkCmdCopyImageToBuffer CmdCopyImageToBuffer;
   PFN_vkCmdCopyBufferToImage CmdCopyBufferToImage;
};

#define LOAD_P3(fn) \
   vk->fn = (PFN_vk##fn)env->get_dev_proc(env->device, "vk" #fn); \
   if (!vk->fn) { FAIL("Missing device proc vk" #fn "\n"); return false; }

static bool
p3_load_procs(struct p3_vk *vk, const struct smoke_phase3_env *env)
{
   memset(vk, 0, sizeof(*vk));
   vk->env = env;
   vk->dev = env->device;
   vk->queue = env->queue;

   LOAD_P3(AllocateMemory);
   LOAD_P3(FreeMemory);
   LOAD_P3(MapMemory);
   LOAD_P3(UnmapMemory);
   LOAD_P3(CreateBuffer);
   LOAD_P3(DestroyBuffer);
   LOAD_P3(GetBufferMemoryRequirements);
   LOAD_P3(BindBufferMemory);
   LOAD_P3(CreateImage);
   LOAD_P3(DestroyImage);
   LOAD_P3(GetImageMemoryRequirements);
   LOAD_P3(BindImageMemory);
   LOAD_P3(CreateImageView);
   LOAD_P3(DestroyImageView);
   LOAD_P3(CreateSampler);
   LOAD_P3(DestroySampler);
   LOAD_P3(CreateShaderModule);
   LOAD_P3(DestroyShaderModule);
   LOAD_P3(CreateDescriptorSetLayout);
   LOAD_P3(DestroyDescriptorSetLayout);
   LOAD_P3(CreateDescriptorPool);
   LOAD_P3(DestroyDescriptorPool);
   LOAD_P3(AllocateDescriptorSets);
   LOAD_P3(UpdateDescriptorSets);
   LOAD_P3(CreatePipelineLayout);
   LOAD_P3(DestroyPipelineLayout);
   LOAD_P3(CreateComputePipelines);
   LOAD_P3(CreateGraphicsPipelines);
   LOAD_P3(DestroyPipeline);
   LOAD_P3(CreateRenderPass);
   LOAD_P3(DestroyRenderPass);
   LOAD_P3(CreateFramebuffer);
   LOAD_P3(DestroyFramebuffer);
   LOAD_P3(CreateCommandPool);
   LOAD_P3(DestroyCommandPool);
   LOAD_P3(AllocateCommandBuffers);
   LOAD_P3(FreeCommandBuffers);
   LOAD_P3(BeginCommandBuffer);
   LOAD_P3(EndCommandBuffer);
   LOAD_P3(CreateQueryPool);
   LOAD_P3(DestroyQueryPool);
   LOAD_P3(GetQueryPoolResults);
   LOAD_P3(CreateFence);
   LOAD_P3(DestroyFence);
   LOAD_P3(WaitForFences);
   LOAD_P3(CreateSemaphore);
   LOAD_P3(DestroySemaphore);
   LOAD_P3(WaitSemaphores);
   LOAD_P3(GetSemaphoreCounterValue);
   LOAD_P3(QueueSubmit);
   LOAD_P3(QueueWaitIdle);
   LOAD_P3(CmdBindPipeline);
   LOAD_P3(CmdBindDescriptorSets);
   LOAD_P3(CmdDispatch);
   LOAD_P3(CmdPipelineBarrier);
   LOAD_P3(CmdResetQueryPool);
   LOAD_P3(CmdWriteTimestamp);
   LOAD_P3(CmdBeginRenderPass);
   LOAD_P3(CmdEndRenderPass);
   LOAD_P3(CmdDraw);
   LOAD_P3(CmdCopyImageToBuffer);
   LOAD_P3(CmdCopyBufferToImage);
   return true;
}

static uint32_t
find_mem_type(const VkPhysicalDeviceMemoryProperties *mp, uint32_t type_bits,
              VkMemoryPropertyFlags req)
{
   for (uint32_t i = 0; i < mp->memoryTypeCount; i++) {
      if ((type_bits & (1u << i)) &&
          (mp->memoryTypes[i].propertyFlags & req) == req)
         return i;
   }
   return UINT32_MAX;
}

struct p3_buf {
   VkBuffer buf;
   VkDeviceMemory mem;
   void *mapped;
   VkDeviceSize size;
};

static bool
create_host_buf(struct p3_vk *vk, VkDeviceSize size, VkBufferUsageFlags usage,
                struct p3_buf *out)
{
   memset(out, 0, sizeof(*out));
   out->size = size;

   VkBufferCreateInfo bci = {
      .sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO,
      .size = size,
      .usage = usage,
      .sharingMode = VK_SHARING_MODE_EXCLUSIVE,
   };
   if (vk->CreateBuffer(vk->dev, &bci, NULL, &out->buf) != VK_SUCCESS)
      return false;

   VkMemoryRequirements reqs = {0};
   vk->GetBufferMemoryRequirements(vk->dev, out->buf, &reqs);
   uint32_t mt = find_mem_type(vk->env->mem_props, reqs.memoryTypeBits,
                               VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT |
                                  VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
   if (mt == UINT32_MAX) {
      vk->DestroyBuffer(vk->dev, out->buf, NULL);
      out->buf = VK_NULL_HANDLE;
      return false;
   }

   VkMemoryAllocateInfo mai = {
      .sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO,
      .allocationSize = reqs.size,
      .memoryTypeIndex = mt,
   };
   if (vk->AllocateMemory(vk->dev, &mai, NULL, &out->mem) != VK_SUCCESS ||
       vk->BindBufferMemory(vk->dev, out->buf, out->mem, 0) != VK_SUCCESS ||
       vk->MapMemory(vk->dev, out->mem, 0, size, 0, &out->mapped) != VK_SUCCESS) {
      if (out->mem)
         vk->FreeMemory(vk->dev, out->mem, NULL);
      vk->DestroyBuffer(vk->dev, out->buf, NULL);
      memset(out, 0, sizeof(*out));
      return false;
   }
   return true;
}

static void
destroy_buf(struct p3_vk *vk, struct p3_buf *b)
{
   if (b->mapped && b->mem)
      vk->UnmapMemory(vk->dev, b->mem);
   if (b->buf)
      vk->DestroyBuffer(vk->dev, b->buf, NULL);
   if (b->mem)
      vk->FreeMemory(vk->dev, b->mem, NULL);
   memset(b, 0, sizeof(*b));
}

struct p3_img {
   VkImage img;
   VkDeviceMemory mem;
   VkImageView view;
};

static bool
create_opt_img(struct p3_vk *vk, uint32_t w, uint32_t h, VkFormat fmt,
               VkSampleCountFlagBits samples, VkImageUsageFlags usage,
               VkImageAspectFlags aspect, struct p3_img *out)
{
   memset(out, 0, sizeof(*out));
   VkImageCreateInfo ici = {
      .sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO,
      .imageType = VK_IMAGE_TYPE_2D,
      .format = fmt,
      .extent = {w, h, 1},
      .mipLevels = 1,
      .arrayLayers = 1,
      .samples = samples,
      .tiling = VK_IMAGE_TILING_OPTIMAL,
      .usage = usage,
      .sharingMode = VK_SHARING_MODE_EXCLUSIVE,
      .initialLayout = VK_IMAGE_LAYOUT_UNDEFINED,
   };
   if (vk->CreateImage(vk->dev, &ici, NULL, &out->img) != VK_SUCCESS)
      return false;

   VkMemoryRequirements reqs = {0};
   vk->GetImageMemoryRequirements(vk->dev, out->img, &reqs);
   uint32_t mt = find_mem_type(vk->env->mem_props, reqs.memoryTypeBits,
                               VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
   if (mt == UINT32_MAX)
      mt = find_mem_type(vk->env->mem_props, reqs.memoryTypeBits, 0);
   if (mt == UINT32_MAX)
      goto fail;

   VkMemoryAllocateInfo mai = {
      .sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO,
      .allocationSize = reqs.size,
      .memoryTypeIndex = mt,
   };
   if (vk->AllocateMemory(vk->dev, &mai, NULL, &out->mem) != VK_SUCCESS ||
       vk->BindImageMemory(vk->dev, out->img, out->mem, 0) != VK_SUCCESS)
      goto fail;

   VkImageViewCreateInfo vci = {
      .sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO,
      .image = out->img,
      .viewType = VK_IMAGE_VIEW_TYPE_2D,
      .format = fmt,
      .subresourceRange = {
         .aspectMask = aspect,
         .baseMipLevel = 0,
         .levelCount = 1,
         .baseArrayLayer = 0,
         .layerCount = 1,
      },
   };
   if (vk->CreateImageView(vk->dev, &vci, NULL, &out->view) != VK_SUCCESS)
      goto fail;

   return true;
fail:
   if (out->view)
      vk->DestroyImageView(vk->dev, out->view, NULL);
   if (out->img)
      vk->DestroyImage(vk->dev, out->img, NULL);
   if (out->mem)
      vk->FreeMemory(vk->dev, out->mem, NULL);
   memset(out, 0, sizeof(*out));
   return false;
}

static void
destroy_img(struct p3_vk *vk, struct p3_img *im)
{
   if (im->view)
      vk->DestroyImageView(vk->dev, im->view, NULL);
   if (im->img)
      vk->DestroyImage(vk->dev, im->img, NULL);
   if (im->mem)
      vk->FreeMemory(vk->dev, im->mem, NULL);
   memset(im, 0, sizeof(*im));
}

static VkShaderModule
create_shader(struct p3_vk *vk, const uint32_t *spv, size_t bytes)
{
   VkShaderModuleCreateInfo ci = {
      .sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO,
      .codeSize = bytes,
      .pCode = spv,
   };
   VkShaderModule sm = VK_NULL_HANDLE;
   if (vk->CreateShaderModule(vk->dev, &ci, NULL, &sm) != VK_SUCCESS)
      return VK_NULL_HANDLE;
   return sm;
}

static void
cmd_img_barrier(struct p3_vk *vk, VkCommandBuffer cb, VkImage img,
                VkImageAspectFlags aspect, VkImageLayout old_l,
                VkImageLayout new_l, VkAccessFlags src_acc,
                VkAccessFlags dst_acc, VkPipelineStageFlags src_stg,
                VkPipelineStageFlags dst_stg)
{
   VkImageMemoryBarrier b = {
      .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,
      .srcAccessMask = src_acc,
      .dstAccessMask = dst_acc,
      .oldLayout = old_l,
      .newLayout = new_l,
      .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
      .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
      .image = img,
      .subresourceRange = {
         .aspectMask = aspect,
         .baseMipLevel = 0,
         .levelCount = 1,
         .baseArrayLayer = 0,
         .layerCount = 1,
      },
   };
   vk->CmdPipelineBarrier(cb, src_stg, dst_stg, 0, 0, NULL, 0, NULL, 1, &b);
}

static VkResult
submit_and_wait_one(struct p3_vk *vk, VkCommandBuffer cb)
{
   VkFenceCreateInfo fci = {.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
   VkFence fence = VK_NULL_HANDLE;
   VkResult vr = vk->CreateFence(vk->dev, &fci, NULL, &fence);
   if (vr != VK_SUCCESS)
      return vr;

   VkSubmitInfo si = {
      .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO,
      .commandBufferCount = 1,
      .pCommandBuffers = &cb,
   };
   vr = vk->QueueSubmit(vk->queue, 1, &si, fence);
   if (vr == VK_SUCCESS)
      vr = vk->WaitForFences(vk->dev, 1, &fence, VK_TRUE, 10000000000ull);

   vk->DestroyFence(vk->dev, fence, NULL);
   return vr;
}

/* =========================================================================
 * Test 7: Compute SSBO Dispatch (1024 uint32s) + GPU Timestamp Query
 * ========================================================================= */
static void
test_compute_and_timestamp(struct p3_vk *vk)
{
   const struct smoke_phase3_env *env = vk->env;
   LOG("\n================================================================\n");
   LOG("  7. REAL GPU COMPUTE DISPATCH (1024x SSBO) + GPU TIMESTAMPS\n");
   LOG("================================================================\n");

   const uint32_t N = 1024;
   struct p3_buf ssbo = {0};
   VkShaderModule sm = VK_NULL_HANDLE;
   VkDescriptorSetLayout dsl = VK_NULL_HANDLE;
   VkPipelineLayout pl = VK_NULL_HANDLE;
   VkPipeline pipe = VK_NULL_HANDLE;
   VkDescriptorPool dp = VK_NULL_HANDLE;
   VkDescriptorSet ds = VK_NULL_HANDLE;
   VkQueryPool qp = VK_NULL_HANDLE;
   VkCommandBuffer cb = VK_NULL_HANDLE;

   if (!create_host_buf(vk, N * sizeof(uint32_t),
                        VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, &ssbo)) {
      FAIL("Compute SSBO buffer alloc failed\n");
      goto cleanup;
   }

   uint32_t *vals = (uint32_t *)ssbo.mapped;
   for (uint32_t i = 0; i < N; i++)
      vals[i] = 0x1000u + i * 7u;

   sm = create_shader(vk, env->compute_spv, env->compute_spv_bytes);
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
   VkPipelineLayoutCreateInfo pl_ci = {
      .sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO,
      .setLayoutCount = 1,
   };
   if (!sm ||
       vk->CreateDescriptorSetLayout(vk->dev, &dsl_ci, NULL, &dsl) != VK_SUCCESS) {
      FAIL("Compute shader/DSL creation failed\n");
      goto cleanup;
   }
   pl_ci.pSetLayouts = &dsl;
   if (vk->CreatePipelineLayout(vk->dev, &pl_ci, NULL, &pl) != VK_SUCCESS) {
      FAIL("Compute pipeline layout creation failed\n");
      goto cleanup;
   }

   VkComputePipelineCreateInfo cp_ci = {
      .sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO,
      .stage = {
         .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
         .stage = VK_SHADER_STAGE_COMPUTE_BIT,
         .module = sm,
         .pName = "main",
      },
      .layout = pl,
   };
   if (vk->CreateComputePipelines(vk->dev, VK_NULL_HANDLE, 1, &cp_ci, NULL,
                                  &pipe) != VK_SUCCESS) {
      FAIL("Compute pipeline creation failed\n");
      goto cleanup;
   }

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
   VkDescriptorSetAllocateInfo ds_ai = {
      .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO,
      .descriptorSetCount = 1,
      .pSetLayouts = &dsl,
   };
   if (vk->CreateDescriptorPool(vk->dev, &dp_ci, NULL, &dp) != VK_SUCCESS) {
      FAIL("Compute descriptor pool creation failed\n");
      goto cleanup;
   }
   ds_ai.descriptorPool = dp;
   if (vk->AllocateDescriptorSets(vk->dev, &ds_ai, &ds) != VK_SUCCESS) {
      FAIL("Compute descriptor set alloc failed\n");
      goto cleanup;
   }

   VkDescriptorBufferInfo dbi = {
      .buffer = ssbo.buf,
      .offset = 0,
      .range = N * sizeof(uint32_t),
   };
   VkWriteDescriptorSet wds = {
      .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,
      .dstSet = ds,
      .dstBinding = 0,
      .descriptorCount = 1,
      .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,
      .pBufferInfo = &dbi,
   };
   vk->UpdateDescriptorSets(vk->dev, 1, &wds, 0, NULL);

   VkQueryPoolCreateInfo qp_ci = {
      .sType = VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO,
      .queryType = VK_QUERY_TYPE_TIMESTAMP,
      .queryCount = 2,
   };
   if (vk->CreateQueryPool(vk->dev, &qp_ci, NULL, &qp) != VK_SUCCESS) {
      FAIL("Timestamp VkQueryPool creation failed\n");
      goto cleanup;
   }

   VkCommandBufferAllocateInfo cb_ai = {
      .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO,
      .commandPool = vk->cmd_pool,
      .level = VK_COMMAND_BUFFER_LEVEL_PRIMARY,
      .commandBufferCount = 1,
   };
   if (vk->AllocateCommandBuffers(vk->dev, &cb_ai, &cb) != VK_SUCCESS) {
      FAIL("Compute command buffer alloc failed\n");
      goto cleanup;
   }

   VkCommandBufferBeginInfo cbi = {
      .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO,
      .flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT,
   };
   vk->BeginCommandBuffer(cb, &cbi);
   vk->CmdResetQueryPool(cb, qp, 0, 2);
   vk->CmdWriteTimestamp(cb, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, qp, 0);
   vk->CmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_COMPUTE, pipe);
   vk->CmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_COMPUTE, pl, 0, 1, &ds,
                             0, NULL);
   vk->CmdDispatch(cb, N, 1, 1);

   VkMemoryBarrier mb = {
      .sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER,
      .srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT,
      .dstAccessMask = VK_ACCESS_HOST_READ_BIT,
   };
   vk->CmdPipelineBarrier(cb, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                          VK_PIPELINE_STAGE_HOST_BIT, 0, 1, &mb, 0, NULL, 0,
                          NULL);
   vk->CmdWriteTimestamp(cb, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, qp, 1);
   vk->EndCommandBuffer(cb);

   VkResult vr = submit_and_wait_one(vk, cb);
   if (vr != VK_SUCCESS) {
      FAIL("Compute vkQueueSubmit/WaitForFences = %d\n", vr);
      goto cleanup;
   }

   uint32_t mismatches = 0;
   uint32_t first_bad_idx = 0, first_got = 0, first_exp = 0;
   for (uint32_t i = 0; i < N; i++) {
      uint32_t exp = 0x1000u + i * 7u + 42u;
      if (vals[i] != exp) {
         if (mismatches == 0) {
            first_bad_idx = i;
            first_got = vals[i];
            first_exp = exp;
         }
         mismatches++;
      }
   }

   if (mismatches == 0) {
      PASS("Compute SSBO 1024/1024 exact match (v[0]=0x%x, v[1023]=0x%x)\n",
           vals[0], vals[N - 1]);
   } else {
      FAIL("Compute SSBO %u/%u mismatches (first[%u] got=0x%x exp=0x%x)\n",
           mismatches, N, first_bad_idx, first_got, first_exp);
   }

   uint64_t ts[2] = {0, 0};
   vr = vk->GetQueryPoolResults(vk->dev, qp, 0, 2, sizeof(ts), ts,
                                sizeof(uint64_t),
                                VK_QUERY_RESULT_64_BIT |
                                   VK_QUERY_RESULT_WAIT_BIT);
   if (vr == VK_SUCCESS && ts[0] > 0 && ts[1] >= ts[0]) {
      double dt_us =
         (double)(ts[1] - ts[0]) * (double)env->timestamp_period_ns / 1000.0;
      PASS("GPU Timestamp Query: t0=%" PRIu64 " t1=%" PRIu64 " (dt=%.2f us)\n",
           ts[0], ts[1], dt_us);
   } else {
      FAIL("GPU Timestamp Query failed (vr=%d, t0=%" PRIu64 ", t1=%" PRIu64 ")\n",
           vr, ts[0], ts[1]);
   }

cleanup:
   if (cb)
      vk->FreeCommandBuffers(vk->dev, vk->cmd_pool, 1, &cb);
   if (qp)
      vk->DestroyQueryPool(vk->dev, qp, NULL);
   if (dp)
      vk->DestroyDescriptorPool(vk->dev, dp, NULL);
   if (pipe)
      vk->DestroyPipeline(vk->dev, pipe, NULL);
   if (pl)
      vk->DestroyPipelineLayout(vk->dev, pl, NULL);
   if (dsl)
      vk->DestroyDescriptorSetLayout(vk->dev, dsl, NULL);
   if (sm)
      vk->DestroyShaderModule(vk->dev, sm, NULL);
   destroy_buf(vk, &ssbo);
}

/* =========================================================================
 * Test 8: Offscreen Graphics Render Pass (Clear Blue + Green Triangle + Depth)
 * ========================================================================= */
static void
test_graphics_triangle(struct p3_vk *vk)
{
   const struct smoke_phase3_env *env = vk->env;
   LOG("\n================================================================\n");
   LOG("  8. OFFSCREEN GRAPHICS: CLEAR + DEPTH + RASTERIZED TRIANGLE\n");
   LOG("================================================================\n");

   const uint32_t W = 64, H = 64;
   struct p3_img color = {0}, depth = {0};
   struct p3_buf readback = {0};
   VkRenderPass rp = VK_NULL_HANDLE;
   VkFramebuffer fb = VK_NULL_HANDLE;
   VkShaderModule vs = VK_NULL_HANDLE, fs = VK_NULL_HANDLE;
   VkPipelineLayout pl = VK_NULL_HANDLE;
   VkPipeline pipe = VK_NULL_HANDLE;
   VkCommandBuffer cb = VK_NULL_HANDLE;

   if (!create_opt_img(vk, W, H, VK_FORMAT_R8G8B8A8_UNORM, VK_SAMPLE_COUNT_1_BIT,
                       VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT |
                          VK_IMAGE_USAGE_TRANSFER_SRC_BIT,
                       VK_IMAGE_ASPECT_COLOR_BIT, &color) ||
       !create_opt_img(vk, W, H, VK_FORMAT_D32_SFLOAT, VK_SAMPLE_COUNT_1_BIT,
                       VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT,
                       VK_IMAGE_ASPECT_DEPTH_BIT, &depth) ||
       !create_host_buf(vk, W * H * 4, VK_BUFFER_USAGE_TRANSFER_DST_BIT,
                        &readback)) {
      FAIL("Graphics triangle image/buffer creation failed\n");
      goto cleanup;
   }

   VkAttachmentDescription atts[2] = {
      {
         .format = VK_FORMAT_R8G8B8A8_UNORM,
         .samples = VK_SAMPLE_COUNT_1_BIT,
         .loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR,
         .storeOp = VK_ATTACHMENT_STORE_OP_STORE,
         .stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE,
         .stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE,
         .initialLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
         .finalLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
      },
      {
         .format = VK_FORMAT_D32_SFLOAT,
         .samples = VK_SAMPLE_COUNT_1_BIT,
         .loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR,
         .storeOp = VK_ATTACHMENT_STORE_OP_DONT_CARE,
         .stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE,
         .stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE,
         .initialLayout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL,
         .finalLayout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL,
      },
   };
   VkAttachmentReference col_ref = {
      .attachment = 0,
      .layout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
   };
   VkAttachmentReference dep_ref = {
      .attachment = 1,
      .layout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL,
   };
   VkSubpassDescription subpass = {
      .pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS,
      .colorAttachmentCount = 1,
      .pColorAttachments = &col_ref,
      .pDepthStencilAttachment = &dep_ref,
   };
   VkSubpassDependency dep = {
      .srcSubpass = 0,
      .dstSubpass = VK_SUBPASS_EXTERNAL,
      .srcStageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
      .dstStageMask = VK_PIPELINE_STAGE_TRANSFER_BIT,
      .srcAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT,
      .dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT,
   };
   VkRenderPassCreateInfo rp_ci = {
      .sType = VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO,
      .attachmentCount = 2,
      .pAttachments = atts,
      .subpassCount = 1,
      .pSubpasses = &subpass,
      .dependencyCount = 1,
      .pDependencies = &dep,
   };
   if (vk->CreateRenderPass(vk->dev, &rp_ci, NULL, &rp) != VK_SUCCESS) {
      FAIL("Graphics vkCreateRenderPass failed\n");
      goto cleanup;
   }

   VkImageView fb_views[2] = {color.view, depth.view};
   VkFramebufferCreateInfo fb_ci = {
      .sType = VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO,
      .renderPass = rp,
      .attachmentCount = 2,
      .pAttachments = fb_views,
      .width = W,
      .height = H,
      .layers = 1,
   };
   if (vk->CreateFramebuffer(vk->dev, &fb_ci, NULL, &fb) != VK_SUCCESS) {
      FAIL("Graphics vkCreateFramebuffer failed\n");
      goto cleanup;
   }

   vs = create_shader(vk, kTriVertSpv, sizeof(kTriVertSpv));
   fs = create_shader(vk, kTriFragSpv, sizeof(kTriFragSpv));
   VkPipelineLayoutCreateInfo pl_ci = {
      .sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO,
   };
   if (!vs || !fs ||
       vk->CreatePipelineLayout(vk->dev, &pl_ci, NULL, &pl) != VK_SUCCESS) {
      FAIL("Graphics shader/layout creation failed\n");
      goto cleanup;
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
   VkViewport vp = {0.0f, 0.0f, (float)W, (float)H, 0.0f, 1.0f};
   VkRect2D sc = {{0, 0}, {W, H}};
   VkPipelineViewportStateCreateInfo vps = {
      .sType = VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO,
      .viewportCount = 1,
      .pViewports = &vp,
      .scissorCount = 1,
      .pScissors = &sc,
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
   VkPipelineDepthStencilStateCreateInfo ds = {
      .sType = VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO,
      .depthTestEnable = VK_TRUE,
      .depthWriteEnable = VK_TRUE,
      .depthCompareOp = VK_COMPARE_OP_LESS,
   };
   VkPipelineColorBlendAttachmentState cba = {
      .colorWriteMask = VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_G_BIT |
                        VK_COLOR_COMPONENT_B_BIT | VK_COLOR_COMPONENT_A_BIT,
   };
   VkPipelineColorBlendStateCreateInfo cbs = {
      .sType = VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO,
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
      .pDepthStencilState = &ds,
      .pColorBlendState = &cbs,
      .layout = pl,
      .renderPass = rp,
      .subpass = 0,
   };
   VkResult vr = vk->CreateGraphicsPipelines(vk->dev, VK_NULL_HANDLE, 1, &gp_ci,
                                             NULL, &pipe);
   if (vr != VK_SUCCESS) {
      FAIL("Graphics vkCreateGraphicsPipelines = %d\n", vr);
      goto cleanup;
   }

   VkCommandBufferAllocateInfo cb_ai = {
      .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO,
      .commandPool = vk->cmd_pool,
      .level = VK_COMMAND_BUFFER_LEVEL_PRIMARY,
      .commandBufferCount = 1,
   };
   if (vk->AllocateCommandBuffers(vk->dev, &cb_ai, &cb) != VK_SUCCESS) {
      FAIL("Graphics command buffer alloc failed\n");
      goto cleanup;
   }

   memset(readback.mapped, 0x55, W * H * 4);

   VkCommandBufferBeginInfo cbi = {
      .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO,
      .flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT,
   };
   vk->BeginCommandBuffer(cb, &cbi);

   cmd_img_barrier(vk, cb, color.img, VK_IMAGE_ASPECT_COLOR_BIT,
                   VK_IMAGE_LAYOUT_UNDEFINED,
                   VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, 0,
                   VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT,
                   VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT,
                   VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT);
   cmd_img_barrier(vk, cb, depth.img, VK_IMAGE_ASPECT_DEPTH_BIT,
                   VK_IMAGE_LAYOUT_UNDEFINED,
                   VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL, 0,
                   VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_READ_BIT |
                      VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT,
                   VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT,
                   VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT);

   VkClearValue clears[2] = {
      {.color = {.float32 = {0.0f, 0.0f, 1.0f, 1.0f}}},
      {.depthStencil = {.depth = 1.0f, .stencil = 0}},
   };
   VkRenderPassBeginInfo rbi = {
      .sType = VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO,
      .renderPass = rp,
      .framebuffer = fb,
      .renderArea = {{0, 0}, {W, H}},
      .clearValueCount = 2,
      .pClearValues = clears,
   };
   vk->CmdBeginRenderPass(cb, &rbi, VK_SUBPASS_CONTENTS_INLINE);
   vk->CmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, pipe);
   vk->CmdDraw(cb, 3, 1, 0, 0);
   vk->CmdEndRenderPass(cb);

   VkBufferImageCopy copy = {
      .bufferOffset = 0,
      .imageSubresource = {
         .aspectMask = VK_IMAGE_ASPECT_COLOR_BIT,
         .mipLevel = 0,
         .baseArrayLayer = 0,
         .layerCount = 1,
      },
      .imageOffset = {0, 0, 0},
      .imageExtent = {W, H, 1},
   };
   vk->CmdCopyImageToBuffer(cb, color.img, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                            readback.buf, 1, &copy);

   VkMemoryBarrier mb = {
      .sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER,
      .srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT,
      .dstAccessMask = VK_ACCESS_HOST_READ_BIT,
   };
   vk->CmdPipelineBarrier(cb, VK_PIPELINE_STAGE_TRANSFER_BIT,
                          VK_PIPELINE_STAGE_HOST_BIT, 0, 1, &mb, 0, NULL, 0,
                          NULL);
   vk->EndCommandBuffer(cb);

   vr = submit_and_wait_one(vk, cb);
   if (vr != VK_SUCCESS) {
      FAIL("Graphics triangle submit/wait = %d\n", vr);
      goto cleanup;
   }

   const uint8_t *px = (const uint8_t *)readback.mapped;
   const uint8_t *center = px + (32 * W + 32) * 4;
   const uint8_t *corner = px + (2 * W + 2) * 4;

   uint32_t green_cnt = 0, blue_cnt = 0, other_cnt = 0;
   for (uint32_t i = 0; i < W * H; i++) {
      const uint8_t *p = px + i * 4;
      if (p[0] == 0 && p[1] == 255 && p[2] == 0 && p[3] == 255)
         green_cnt++;
      else if (p[0] == 0 && p[1] == 0 && p[2] == 255 && p[3] == 255)
         blue_cnt++;
      else
         other_cnt++;
   }

   bool center_ok =
      (center[0] == 0 && center[1] == 255 && center[2] == 0 && center[3] == 255);
   bool corner_ok =
      (corner[0] == 0 && corner[1] == 0 && corner[2] == 255 && corner[3] == 255);
   bool counts_ok = (green_cnt > 800 && green_cnt < 1800 && other_cnt == 0);

   if (center_ok && corner_ok && counts_ok) {
      PASS("Triangle 64x64 + D32F: center=(%u,%u,%u,%u) corner=(%u,%u,%u,%u) "
           "green=%u blue=%u\n",
           center[0], center[1], center[2], center[3], corner[0], corner[1],
           corner[2], corner[3], green_cnt, blue_cnt);
   } else {
      FAIL("Triangle mismatch: center=(%u,%u,%u,%u) corner=(%u,%u,%u,%u) "
           "green=%u blue=%u other=%u\n",
           center[0], center[1], center[2], center[3], corner[0], corner[1],
           corner[2], corner[3], green_cnt, blue_cnt, other_cnt);
   }

cleanup:
   if (cb)
      vk->FreeCommandBuffers(vk->dev, vk->cmd_pool, 1, &cb);
   if (pipe)
      vk->DestroyPipeline(vk->dev, pipe, NULL);
   if (pl)
      vk->DestroyPipelineLayout(vk->dev, pl, NULL);
   if (fs)
      vk->DestroyShaderModule(vk->dev, fs, NULL);
   if (vs)
      vk->DestroyShaderModule(vk->dev, vs, NULL);
   if (fb)
      vk->DestroyFramebuffer(vk->dev, fb, NULL);
   if (rp)
      vk->DestroyRenderPass(vk->dev, rp, NULL);
   destroy_buf(vk, &readback);
   destroy_img(vk, &depth);
   destroy_img(vk, &color);
}

/* =========================================================================
 * Test 9: 2D Texture Sampling + Alpha Blending (0.5) + 4x MSAA Resolve
 * ========================================================================= */
static bool
near_u8(uint8_t v, uint8_t target, int tol)
{
   int diff = (int)v - (int)target;
   return diff >= -tol && diff <= tol;
}

static void
test_texture_msaa_blend(struct p3_vk *vk)
{
   const struct smoke_phase3_env *env = vk->env;
   LOG("\n================================================================\n");
   LOG("  9. 2D TEXTURE SAMPLING + ALPHA BLEND + 4x MSAA RESOLVE\n");
   LOG("================================================================\n");

   const uint32_t TW = 16, TH = 16;
   const uint32_t W = 64, H = 64;
   struct p3_buf tex_stage = {0}, readback = {0};
   struct p3_img tex = {0}, msaa = {0}, resolved = {0};
   VkSampler sampler = VK_NULL_HANDLE;
   VkDescriptorSetLayout dsl = VK_NULL_HANDLE;
   VkDescriptorPool dp = VK_NULL_HANDLE;
   VkDescriptorSet ds = VK_NULL_HANDLE;
   VkRenderPass rp = VK_NULL_HANDLE;
   VkFramebuffer fb = VK_NULL_HANDLE;
   VkShaderModule vs = VK_NULL_HANDLE, fs = VK_NULL_HANDLE;
   VkPipelineLayout pl = VK_NULL_HANDLE;
   VkPipeline pipe = VK_NULL_HANDLE;
   VkCommandBuffer cb = VK_NULL_HANDLE;

   if (!create_host_buf(vk, TW * TH * 4, VK_BUFFER_USAGE_TRANSFER_SRC_BIT,
                        &tex_stage) ||
       !create_host_buf(vk, W * H * 4, VK_BUFFER_USAGE_TRANSFER_DST_BIT,
                        &readback) ||
       !create_opt_img(vk, TW, TH, VK_FORMAT_R8G8B8A8_UNORM,
                       VK_SAMPLE_COUNT_1_BIT,
                       VK_IMAGE_USAGE_TRANSFER_DST_BIT |
                          VK_IMAGE_USAGE_SAMPLED_BIT,
                       VK_IMAGE_ASPECT_COLOR_BIT, &tex) ||
       !create_opt_img(vk, W, H, VK_FORMAT_R8G8B8A8_UNORM,
                       VK_SAMPLE_COUNT_4_BIT,
                       VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT,
                       VK_IMAGE_ASPECT_COLOR_BIT, &msaa) ||
       !create_opt_img(vk, W, H, VK_FORMAT_R8G8B8A8_UNORM,
                       VK_SAMPLE_COUNT_1_BIT,
                       VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT |
                          VK_IMAGE_USAGE_TRANSFER_SRC_BIT,
                       VK_IMAGE_ASPECT_COLOR_BIT, &resolved)) {
      FAIL("Texture/MSAA resource creation failed\n");
      goto cleanup;
   }

   /* Fill 16x16 4-quadrant texture: TL=Red, TR=Cyan, BL=Yellow, BR=Magenta */
   uint8_t *tp = (uint8_t *)tex_stage.mapped;
   for (uint32_t y = 0; y < TH; y++) {
      for (uint32_t x = 0; x < TW; x++) {
         uint8_t *p = tp + (y * TW + x) * 4;
         if (y < TH / 2 && x < TW / 2) {
            p[0] = 255; p[1] = 0; p[2] = 0; p[3] = 255;
         } else if (y < TH / 2) {
            p[0] = 0; p[1] = 255; p[2] = 255; p[3] = 255;
         } else if (x < TW / 2) {
            p[0] = 255; p[1] = 255; p[2] = 0; p[3] = 255;
         } else {
            p[0] = 255; p[1] = 0; p[2] = 255; p[3] = 255;
         }
      }
   }

   VkSamplerCreateInfo sci = {
      .sType = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO,
      .magFilter = VK_FILTER_NEAREST,
      .minFilter = VK_FILTER_NEAREST,
      .mipmapMode = VK_SAMPLER_MIPMAP_MODE_NEAREST,
      .addressModeU = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE,
      .addressModeV = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE,
      .addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE,
   };
   if (vk->CreateSampler(vk->dev, &sci, NULL, &sampler) != VK_SUCCESS) {
      FAIL("vkCreateSampler failed\n");
      goto cleanup;
   }

   VkDescriptorSetLayoutBinding bind = {
      .binding = 0,
      .descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,
      .descriptorCount = 1,
      .stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT,
   };
   VkDescriptorSetLayoutCreateInfo dsl_ci = {
      .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO,
      .bindingCount = 1,
      .pBindings = &bind,
   };
   VkDescriptorPoolSize dps = {
      .type = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,
      .descriptorCount = 1,
   };
   VkDescriptorPoolCreateInfo dp_ci = {
      .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO,
      .maxSets = 1,
      .poolSizeCount = 1,
      .pPoolSizes = &dps,
   };
   if (vk->CreateDescriptorSetLayout(vk->dev, &dsl_ci, NULL, &dsl) != VK_SUCCESS ||
       vk->CreateDescriptorPool(vk->dev, &dp_ci, NULL, &dp) != VK_SUCCESS) {
      FAIL("Texture descriptor setup failed\n");
      goto cleanup;
   }
   VkDescriptorSetAllocateInfo ds_ai = {
      .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO,
      .descriptorPool = dp,
      .descriptorSetCount = 1,
      .pSetLayouts = &dsl,
   };
   if (vk->AllocateDescriptorSets(vk->dev, &ds_ai, &ds) != VK_SUCCESS) {
      FAIL("Texture descriptor alloc failed\n");
      goto cleanup;
   }
   VkDescriptorImageInfo dii = {
      .sampler = sampler,
      .imageView = tex.view,
      .imageLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
   };
   VkWriteDescriptorSet wds = {
      .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,
      .dstSet = ds,
      .dstBinding = 0,
      .descriptorCount = 1,
      .descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,
      .pImageInfo = &dii,
   };
   vk->UpdateDescriptorSets(vk->dev, 1, &wds, 0, NULL);

   VkAttachmentDescription atts[2] = {
      {
         .format = VK_FORMAT_R8G8B8A8_UNORM,
         .samples = VK_SAMPLE_COUNT_4_BIT,
         .loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR,
         .storeOp = VK_ATTACHMENT_STORE_OP_DONT_CARE,
         .stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE,
         .stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE,
         .initialLayout = VK_IMAGE_LAYOUT_UNDEFINED,
         .finalLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
      },
      {
         .format = VK_FORMAT_R8G8B8A8_UNORM,
         .samples = VK_SAMPLE_COUNT_1_BIT,
         .loadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE,
         .storeOp = VK_ATTACHMENT_STORE_OP_STORE,
         .stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE,
         .stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE,
         .initialLayout = VK_IMAGE_LAYOUT_UNDEFINED,
         .finalLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
      },
   };
   VkAttachmentReference col_ref = {
      .attachment = 0,
      .layout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
   };
   VkAttachmentReference res_ref = {
      .attachment = 1,
      .layout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
   };
   VkSubpassDescription subpass = {
      .pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS,
      .colorAttachmentCount = 1,
      .pColorAttachments = &col_ref,
      .pResolveAttachments = &res_ref,
   };
   VkSubpassDependency dep = {
      .srcSubpass = 0,
      .dstSubpass = VK_SUBPASS_EXTERNAL,
      .srcStageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
      .dstStageMask = VK_PIPELINE_STAGE_TRANSFER_BIT,
      .srcAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT,
      .dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT,
   };
   VkRenderPassCreateInfo rp_ci = {
      .sType = VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO,
      .attachmentCount = 2,
      .pAttachments = atts,
      .subpassCount = 1,
      .pSubpasses = &subpass,
      .dependencyCount = 1,
      .pDependencies = &dep,
   };
   if (vk->CreateRenderPass(vk->dev, &rp_ci, NULL, &rp) != VK_SUCCESS) {
      FAIL("MSAA render pass creation failed\n");
      goto cleanup;
   }

   VkImageView views[2] = {msaa.view, resolved.view};
   VkFramebufferCreateInfo fb_ci = {
      .sType = VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO,
      .renderPass = rp,
      .attachmentCount = 2,
      .pAttachments = views,
      .width = W,
      .height = H,
      .layers = 1,
   };
   if (vk->CreateFramebuffer(vk->dev, &fb_ci, NULL, &fb) != VK_SUCCESS) {
      FAIL("MSAA framebuffer creation failed\n");
      goto cleanup;
   }

   vs = create_shader(vk, kTexVertSpv, sizeof(kTexVertSpv));
   fs = create_shader(vk, kTexFragSpv, sizeof(kTexFragSpv));
   VkPipelineLayoutCreateInfo pl_ci = {
      .sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO,
      .setLayoutCount = 1,
      .pSetLayouts = &dsl,
   };
   if (!vs || !fs ||
       vk->CreatePipelineLayout(vk->dev, &pl_ci, NULL, &pl) != VK_SUCCESS) {
      FAIL("Texture shader/layout creation failed\n");
      goto cleanup;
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
   VkViewport vp = {0.0f, 0.0f, (float)W, (float)H, 0.0f, 1.0f};
   VkRect2D sc = {{0, 0}, {W, H}};
   VkPipelineViewportStateCreateInfo vps = {
      .sType = VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO,
      .viewportCount = 1,
      .pViewports = &vp,
      .scissorCount = 1,
      .pScissors = &sc,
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
      .rasterizationSamples = VK_SAMPLE_COUNT_4_BIT,
   };
   VkPipelineColorBlendAttachmentState cba = {
      .blendEnable = VK_TRUE,
      .srcColorBlendFactor = VK_BLEND_FACTOR_SRC_ALPHA,
      .dstColorBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA,
      .colorBlendOp = VK_BLEND_OP_ADD,
      .srcAlphaBlendFactor = VK_BLEND_FACTOR_ONE,
      .dstAlphaBlendFactor = VK_BLEND_FACTOR_ZERO,
      .alphaBlendOp = VK_BLEND_OP_ADD,
      .colorWriteMask = VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_G_BIT |
                        VK_COLOR_COMPONENT_B_BIT | VK_COLOR_COMPONENT_A_BIT,
   };
   VkPipelineColorBlendStateCreateInfo cbs = {
      .sType = VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO,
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
      .pColorBlendState = &cbs,
      .layout = pl,
      .renderPass = rp,
      .subpass = 0,
   };
   VkResult vr = vk->CreateGraphicsPipelines(vk->dev, VK_NULL_HANDLE, 1, &gp_ci,
                                             NULL, &pipe);
   if (vr != VK_SUCCESS) {
      FAIL("MSAA/Texture pipeline creation = %d\n", vr);
      goto cleanup;
   }

   VkCommandBufferAllocateInfo cb_ai = {
      .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO,
      .commandPool = vk->cmd_pool,
      .level = VK_COMMAND_BUFFER_LEVEL_PRIMARY,
      .commandBufferCount = 1,
   };
   if (vk->AllocateCommandBuffers(vk->dev, &cb_ai, &cb) != VK_SUCCESS) {
      FAIL("Texture/MSAA command buffer alloc failed\n");
      goto cleanup;
   }

   memset(readback.mapped, 0x33, W * H * 4);

   VkCommandBufferBeginInfo cbi = {
      .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO,
      .flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT,
   };
   vk->BeginCommandBuffer(cb, &cbi);

   /* Upload 16x16 texture */
   cmd_img_barrier(vk, cb, tex.img, VK_IMAGE_ASPECT_COLOR_BIT,
                   VK_IMAGE_LAYOUT_UNDEFINED,
                   VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 0,
                   VK_ACCESS_TRANSFER_WRITE_BIT,
                   VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT,
                   VK_PIPELINE_STAGE_TRANSFER_BIT);
   VkBufferImageCopy up = {
      .imageSubresource = {
         .aspectMask = VK_IMAGE_ASPECT_COLOR_BIT,
         .layerCount = 1,
      },
      .imageExtent = {TW, TH, 1},
   };
   vk->CmdCopyBufferToImage(cb, tex_stage.buf, tex.img,
                            VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &up);
   cmd_img_barrier(vk, cb, tex.img, VK_IMAGE_ASPECT_COLOR_BIT,
                   VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                   VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
                   VK_ACCESS_TRANSFER_WRITE_BIT, VK_ACCESS_SHADER_READ_BIT,
                   VK_PIPELINE_STAGE_TRANSFER_BIT,
                   VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT);

   VkClearValue clear = {.color = {.float32 = {0.0f, 0.0f, 0.0f, 1.0f}}};
   VkRenderPassBeginInfo rbi = {
      .sType = VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO,
      .renderPass = rp,
      .framebuffer = fb,
      .renderArea = {{0, 0}, {W, H}},
      .clearValueCount = 1,
      .pClearValues = &clear,
   };
   vk->CmdBeginRenderPass(cb, &rbi, VK_SUBPASS_CONTENTS_INLINE);
   vk->CmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, pipe);
   vk->CmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, pl, 0, 1, &ds,
                             0, NULL);
   vk->CmdDraw(cb, 3, 1, 0, 0);
   vk->CmdEndRenderPass(cb);

   VkBufferImageCopy dl = {
      .imageSubresource = {
         .aspectMask = VK_IMAGE_ASPECT_COLOR_BIT,
         .layerCount = 1,
      },
      .imageExtent = {W, H, 1},
   };
   vk->CmdCopyImageToBuffer(cb, resolved.img,
                            VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, readback.buf,
                            1, &dl);
   VkMemoryBarrier mb = {
      .sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER,
      .srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT,
      .dstAccessMask = VK_ACCESS_HOST_READ_BIT,
   };
   vk->CmdPipelineBarrier(cb, VK_PIPELINE_STAGE_TRANSFER_BIT,
                          VK_PIPELINE_STAGE_HOST_BIT, 0, 1, &mb, 0, NULL, 0,
                          NULL);
   vk->EndCommandBuffer(cb);

   vr = submit_and_wait_one(vk, cb);
   if (vr != VK_SUCCESS) {
      FAIL("Texture/MSAA/Blend submit/wait = %d\n", vr);
      goto cleanup;
   }

   const uint8_t *px = (const uint8_t *)readback.mapped;
   const uint8_t *tl = px + (16 * W + 16) * 4;
   const uint8_t *tr = px + (16 * W + 48) * 4;
   const uint8_t *bl = px + (48 * W + 16) * 4;
   const uint8_t *br = px + (48 * W + 48) * 4;

   bool ok = near_u8(tl[0], 128, 3) && near_u8(tl[1], 0, 2) && near_u8(tl[2], 0, 2) &&
             near_u8(tr[0], 0, 2) && near_u8(tr[1], 128, 3) && near_u8(tr[2], 128, 3) &&
             near_u8(bl[0], 128, 3) && near_u8(bl[1], 128, 3) && near_u8(bl[2], 0, 2) &&
             near_u8(br[0], 128, 3) && near_u8(br[1], 0, 2) && near_u8(br[2], 128, 3);

   if (ok) {
      PASS("Tex+Blend(0.5)+MSAA4x: TL=(%u,%u,%u) TR=(%u,%u,%u) BL=(%u,%u,%u) BR=(%u,%u,%u)\n",
           tl[0], tl[1], tl[2], tr[0], tr[1], tr[2], bl[0], bl[1], bl[2],
           br[0], br[1], br[2]);
   } else {
      FAIL("Tex+Blend+MSAA4x mismatch: TL=(%u,%u,%u) TR=(%u,%u,%u) BL=(%u,%u,%u) BR=(%u,%u,%u)\n",
           tl[0], tl[1], tl[2], tr[0], tr[1], tr[2], bl[0], bl[1], bl[2],
           br[0], br[1], br[2]);
   }

cleanup:
   if (cb)
      vk->FreeCommandBuffers(vk->dev, vk->cmd_pool, 1, &cb);
   if (pipe)
      vk->DestroyPipeline(vk->dev, pipe, NULL);
   if (pl)
      vk->DestroyPipelineLayout(vk->dev, pl, NULL);
   if (fs)
      vk->DestroyShaderModule(vk->dev, fs, NULL);
   if (vs)
      vk->DestroyShaderModule(vk->dev, vs, NULL);
   if (fb)
      vk->DestroyFramebuffer(vk->dev, fb, NULL);
   if (rp)
      vk->DestroyRenderPass(vk->dev, rp, NULL);
   if (dp)
      vk->DestroyDescriptorPool(vk->dev, dp, NULL);
   if (dsl)
      vk->DestroyDescriptorSetLayout(vk->dev, dsl, NULL);
   if (sampler)
      vk->DestroySampler(vk->dev, sampler, NULL);
   destroy_img(vk, &resolved);
   destroy_img(vk, &msaa);
   destroy_img(vk, &tex);
   destroy_buf(vk, &readback);
   destroy_buf(vk, &tex_stage);
}

/* =========================================================================
 * Test 10: Semaphore Chaining (Compute #1 -> Binary + Timeline -> Compute #2)
 * ========================================================================= */
static void
test_semaphore_chaining(struct p3_vk *vk)
{
   const struct smoke_phase3_env *env = vk->env;
   LOG("\n================================================================\n");
   LOG("  10. SEMAPHORE CHAINING (BINARY + TIMELINE ACROSS GPU SUBMITS)\n");
   LOG("================================================================\n");

   const uint32_t N = 256;
   struct p3_buf ssbo = {0};
   VkShaderModule sm = VK_NULL_HANDLE;
   VkDescriptorSetLayout dsl = VK_NULL_HANDLE;
   VkPipelineLayout pl = VK_NULL_HANDLE;
   VkPipeline pipe = VK_NULL_HANDLE;
   VkDescriptorPool dp = VK_NULL_HANDLE;
   VkDescriptorSet ds = VK_NULL_HANDLE;
   VkCommandBuffer cbs[2] = {VK_NULL_HANDLE, VK_NULL_HANDLE};
   VkSemaphore bsem = VK_NULL_HANDLE, tsem = VK_NULL_HANDLE;
   VkFence fence = VK_NULL_HANDLE;

   if (!create_host_buf(vk, N * sizeof(uint32_t),
                        VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, &ssbo)) {
      FAIL("Chain SSBO alloc failed\n");
      goto cleanup;
   }

   uint32_t *vals = (uint32_t *)ssbo.mapped;
   for (uint32_t i = 0; i < N; i++)
      vals[i] = 100u + i;

   sm = create_shader(vk, env->compute_spv, env->compute_spv_bytes);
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
   if (!sm ||
       vk->CreateDescriptorSetLayout(vk->dev, &dsl_ci, NULL, &dsl) != VK_SUCCESS) {
      FAIL("Chain DSL failed\n");
      goto cleanup;
   }
   VkPipelineLayoutCreateInfo pl_ci = {
      .sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO,
      .setLayoutCount = 1,
      .pSetLayouts = &dsl,
   };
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
   if (vk->CreatePipelineLayout(vk->dev, &pl_ci, NULL, &pl) != VK_SUCCESS ||
       vk->CreateDescriptorPool(vk->dev, &dp_ci, NULL, &dp) != VK_SUCCESS) {
      FAIL("Chain layout/pool failed\n");
      goto cleanup;
   }

   VkComputePipelineCreateInfo cp_ci = {
      .sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO,
      .stage = {
         .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
         .stage = VK_SHADER_STAGE_COMPUTE_BIT,
         .module = sm,
         .pName = "main",
      },
      .layout = pl,
   };
   VkDescriptorSetAllocateInfo ds_ai = {
      .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO,
      .descriptorPool = dp,
      .descriptorSetCount = 1,
      .pSetLayouts = &dsl,
   };
   if (vk->CreateComputePipelines(vk->dev, VK_NULL_HANDLE, 1, &cp_ci, NULL,
                                  &pipe) != VK_SUCCESS ||
       vk->AllocateDescriptorSets(vk->dev, &ds_ai, &ds) != VK_SUCCESS) {
      FAIL("Chain pipeline/ds failed\n");
      goto cleanup;
   }
   VkDescriptorBufferInfo dbi = {.buffer = ssbo.buf, .offset = 0, .range = N * 4};
   VkWriteDescriptorSet wds = {
      .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,
      .dstSet = ds,
      .dstBinding = 0,
      .descriptorCount = 1,
      .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,
      .pBufferInfo = &dbi,
   };
   vk->UpdateDescriptorSets(vk->dev, 1, &wds, 0, NULL);

   VkCommandBufferAllocateInfo cb_ai = {
      .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO,
      .commandPool = vk->cmd_pool,
      .level = VK_COMMAND_BUFFER_LEVEL_PRIMARY,
      .commandBufferCount = 2,
   };
   if (vk->AllocateCommandBuffers(vk->dev, &cb_ai, cbs) != VK_SUCCESS) {
      FAIL("Chain cmdbuf alloc failed\n");
      goto cleanup;
   }

   for (int k = 0; k < 2; k++) {
      VkCommandBufferBeginInfo cbi = {
         .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO,
         .flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT,
      };
      vk->BeginCommandBuffer(cbs[k], &cbi);
      vk->CmdBindPipeline(cbs[k], VK_PIPELINE_BIND_POINT_COMPUTE, pipe);
      vk->CmdBindDescriptorSets(cbs[k], VK_PIPELINE_BIND_POINT_COMPUTE, pl, 0, 1,
                                &ds, 0, NULL);
      vk->CmdDispatch(cbs[k], N, 1, 1);
      VkMemoryBarrier mb = {
         .sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER,
         .srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT,
         .dstAccessMask = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_HOST_READ_BIT,
      };
      vk->CmdPipelineBarrier(cbs[k], VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                             VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT |
                                VK_PIPELINE_STAGE_HOST_BIT,
                             0, 1, &mb, 0, NULL, 0, NULL);
      vk->EndCommandBuffer(cbs[k]);
   }

   VkSemaphoreCreateInfo b_ci = {.sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO};
   VkSemaphoreTypeCreateInfo tl_type = {
      .sType = VK_STRUCTURE_TYPE_SEMAPHORE_TYPE_CREATE_INFO,
      .semaphoreType = VK_SEMAPHORE_TYPE_TIMELINE,
      .initialValue = 0,
   };
   VkSemaphoreCreateInfo t_ci = {
      .sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO,
      .pNext = &tl_type,
   };
   VkFenceCreateInfo f_ci = {.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
   if (vk->CreateSemaphore(vk->dev, &b_ci, NULL, &bsem) != VK_SUCCESS ||
       vk->CreateSemaphore(vk->dev, &t_ci, NULL, &tsem) != VK_SUCCESS ||
       vk->CreateFence(vk->dev, &f_ci, NULL, &fence) != VK_SUCCESS) {
      FAIL("Chain sync object creation failed\n");
      goto cleanup;
   }

   /* Submit #1: +42 -> signals binary bsem + timeline tsem=1 */
   VkSemaphore sig1[2] = {bsem, tsem};
   uint64_t sig1_vals[2] = {0, 1};
   VkTimelineSemaphoreSubmitInfo tl1 = {
      .sType = VK_STRUCTURE_TYPE_TIMELINE_SEMAPHORE_SUBMIT_INFO,
      .signalSemaphoreValueCount = 2,
      .pSignalSemaphoreValues = sig1_vals,
   };
   VkSubmitInfo si1 = {
      .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO,
      .pNext = &tl1,
      .commandBufferCount = 1,
      .pCommandBuffers = &cbs[0],
      .signalSemaphoreCount = 2,
      .pSignalSemaphores = sig1,
   };

   /* Submit #2: waits bsem + tsem=1 -> +42 -> signals tsem=2 + fence */
   VkSemaphore wait2[2] = {bsem, tsem};
   uint64_t wait2_vals[2] = {0, 1};
   VkPipelineStageFlags wait2_stages[2] = {
      VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
      VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
   };
   uint64_t sig2_val = 2;
   VkTimelineSemaphoreSubmitInfo tl2 = {
      .sType = VK_STRUCTURE_TYPE_TIMELINE_SEMAPHORE_SUBMIT_INFO,
      .waitSemaphoreValueCount = 2,
      .pWaitSemaphoreValues = wait2_vals,
      .signalSemaphoreValueCount = 1,
      .pSignalSemaphoreValues = &sig2_val,
   };
   VkSubmitInfo si2 = {
      .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO,
      .pNext = &tl2,
      .waitSemaphoreCount = 2,
      .pWaitSemaphores = wait2,
      .pWaitDstStageMask = wait2_stages,
      .commandBufferCount = 1,
      .pCommandBuffers = &cbs[1],
      .signalSemaphoreCount = 1,
      .pSignalSemaphores = &tsem,
   };

   VkResult r1 = vk->QueueSubmit(vk->queue, 1, &si1, VK_NULL_HANDLE);
   VkResult r2 =
      (r1 == VK_SUCCESS) ? vk->QueueSubmit(vk->queue, 1, &si2, fence) : r1;
   VkResult rf = (r2 == VK_SUCCESS)
                    ? vk->WaitForFences(vk->dev, 1, &fence, VK_TRUE, 10000000000ull)
                    : r2;
   uint64_t wait_target = 2;
   VkSemaphoreWaitInfo wi = {
      .sType = VK_STRUCTURE_TYPE_SEMAPHORE_WAIT_INFO,
      .semaphoreCount = 1,
      .pSemaphores = &tsem,
      .pValues = &wait_target,
   };
   VkResult rt = (rf == VK_SUCCESS)
                    ? vk->WaitSemaphores(vk->dev, &wi, 1000000000ull)
                    : rf;
   uint64_t tval = 0;
   vk->GetSemaphoreCounterValue(vk->dev, tsem, &tval);

   uint32_t bad = 0;
   for (uint32_t i = 0; i < N; i++) {
      if (vals[i] != 100u + i + 84u)
         bad++;
   }

   if (r1 == VK_SUCCESS && r2 == VK_SUCCESS && rf == VK_SUCCESS &&
       rt == VK_SUCCESS && tval == 2 && bad == 0) {
      PASS("Chained Compute x2 + Binary/Timeline Semaphores: tval=%" PRIu64
           " v[0]=%u v[255]=%u (256/256 exact)\n",
           tval, vals[0], vals[N - 1]);
   } else {
      FAIL("Chain failed (r1=%d r2=%d rf=%d rt=%d tval=%" PRIu64 " bad=%u v[0]=%u)\n",
           r1, r2, rf, rt, tval, bad, vals[0]);
   }

cleanup:
   if (fence)
      vk->DestroyFence(vk->dev, fence, NULL);
   if (tsem)
      vk->DestroySemaphore(vk->dev, tsem, NULL);
   if (bsem)
      vk->DestroySemaphore(vk->dev, bsem, NULL);
   if (cbs[0])
      vk->FreeCommandBuffers(vk->dev, vk->cmd_pool, 2, cbs);
   if (dp)
      vk->DestroyDescriptorPool(vk->dev, dp, NULL);
   if (pipe)
      vk->DestroyPipeline(vk->dev, pipe, NULL);
   if (pl)
      vk->DestroyPipelineLayout(vk->dev, pl, NULL);
   if (dsl)
      vk->DestroyDescriptorSetLayout(vk->dev, dsl, NULL);
   if (sm)
      vk->DestroyShaderModule(vk->dev, sm, NULL);
   destroy_buf(vk, &ssbo);
}

void
run_phase3_gpu_suite(const struct smoke_phase3_env *env)
{
   struct p3_vk vk;
   if (!p3_load_procs(&vk, env))
      return;

   VkCommandPoolCreateInfo cp_ci = {
      .sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO,
      .flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT,
      .queueFamilyIndex = 0,
   };
   if (vk.CreateCommandPool(vk.dev, &cp_ci, NULL, &vk.cmd_pool) != VK_SUCCESS) {
      FAIL("vkCreateCommandPool failed\n");
      return;
   }

   test_compute_and_timestamp(&vk);
   test_graphics_triangle(&vk);
   test_texture_msaa_blend(&vk);
   test_semaphore_chaining(&vk);

   vk.QueueWaitIdle(vk.queue);
   vk.DestroyCommandPool(vk.dev, vk.cmd_pool, NULL);
}
