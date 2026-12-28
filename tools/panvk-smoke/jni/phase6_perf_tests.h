/*
 * Copyright © 2026 PANVK-G720 Contributors
 * SPDX-License-Identifier: MIT
 */

#pragma once

#define VK_NO_PROTOTYPES
#define VK_USE_PLATFORM_ANDROID_KHR
#include <vulkan/vulkan.h>

#include "phase3_gpu_tests.h"

struct smoke_phase6_env {
   PFN_vkCreateInstance create_instance;
   PFN_vkGetInstanceProcAddr hal_get_inst_proc;
   VkInstance instance;
   VkPhysicalDevice pdev;
   PFN_vkGetInstanceProcAddr get_inst_proc;
   VkDevice device;
   VkQueue queue;
   PFN_vkGetDeviceProcAddr get_dev_proc;
   const VkPhysicalDeviceMemoryProperties *mem_props;
   const uint32_t *compute_spv;
   size_t compute_spv_bytes;
   smoke_log_fn logf;
   void *log_ctx;
   int *passed;
   int *failed;
};

void run_phase6_perf_suite(const struct smoke_phase6_env *env);
