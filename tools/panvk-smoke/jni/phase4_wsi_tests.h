/*
 * Copyright © 2026 PANVK-G720 Contributors
 * SPDX-License-Identifier: MIT
 */

#pragma once

#define VK_NO_PROTOTYPES
#define VK_USE_PLATFORM_ANDROID_KHR
#include <vulkan/vulkan.h>
#include <android/native_window.h>

#include "phase3_gpu_tests.h"

struct smoke_phase4_env {
   VkDevice device;
   VkQueue queue;
   PFN_vkGetDeviceProcAddr get_dev_proc;
   const VkPhysicalDeviceMemoryProperties *mem_props;
   ANativeWindow *window;
   smoke_log_fn logf;
   void *log_ctx;
   int *passed;
   int *failed;
};

void run_phase4_wsi_suite(const struct smoke_phase4_env *env);
void phase4_release_surface_control(void);
