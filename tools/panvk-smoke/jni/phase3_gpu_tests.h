/*
 * Copyright © 2026 PANVK-G720 Contributors
 * SPDX-License-Identifier: MIT
 */

#pragma once

#define VK_NO_PROTOTYPES
#include <vulkan/vulkan.h>

typedef void (*smoke_log_fn)(void *ctx, const char *fmt, ...)
   __attribute__((format(printf, 2, 3)));

struct smoke_phase3_env {
   VkDevice device;
   VkQueue queue;
   PFN_vkGetDeviceProcAddr get_dev_proc;
   const VkPhysicalDeviceMemoryProperties *mem_props;
   float timestamp_period_ns;
   const uint32_t *compute_spv;
   size_t compute_spv_bytes;
   smoke_log_fn logf;
   void *log_ctx;
   int *passed;
   int *failed;
};

void run_phase3_gpu_suite(const struct smoke_phase3_env *env);
