/*
 * Copyright © 2026 PANVK-G720 Contributors
 * SPDX-License-Identifier: MIT
 *
 * Phase 2 on-device Vulkan smoke test for PANVK-G720 (Mali-G720 / kbase CSF).
 * Loads libvulkan_panfrost.so directly via Android Vulkan HAL ("HMI") inside
 * an unprivileged untrusted_app process — no root and no system loader needed.
 */

#define _GNU_SOURCE
#include <dirent.h>
#include <dlfcn.h>
#include <errno.h>
#include <inttypes.h>
#include <jni.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#define VK_NO_PROTOTYPES
#define VK_USE_PLATFORM_ANDROID_KHR
#include <vulkan/vulkan.h>
#include <android/native_window_jni.h>

#include "phase3_gpu_tests.h"
#include "phase4_wsi_tests.h"
#include "phase5_emu_tests.h"
#include "phase6_perf_tests.h"

/* Minimal Android hwvulkan HAL ABI (matching AOSP hardware/hwvulkan.h LP64). */
struct panvk_hw_module_t;
struct panvk_hw_device_t;

struct panvk_hw_module_methods_t {
   int (*open)(const struct panvk_hw_module_t *module, const char *id,
               struct panvk_hw_device_t **device);
};

struct panvk_hw_module_t {
   uint32_t tag;
   uint16_t module_api_version;
   uint16_t hal_api_version;
   const char *id;
   const char *name;
   const char *author;
   struct panvk_hw_module_methods_t *methods;
   void *dso;
   uint64_t reserved[32 - 7];
};

struct panvk_hw_device_t {
   uint32_t tag;
   uint32_t version;
   struct panvk_hw_module_t *module;
   uint64_t reserved[12];
   int (*close)(struct panvk_hw_device_t *device);
};

struct panvk_hwvulkan_device_t {
   struct panvk_hw_device_t common;
   PFN_vkEnumerateInstanceExtensionProperties EnumerateInstanceExtensionProperties;
   PFN_vkCreateInstance CreateInstance;
   PFN_vkGetInstanceProcAddr GetInstanceProcAddr;
};

/* Tiny valid SPIR-V 1.0 compute shader:
 *   layout(local_size_x = 1) in;
 *   layout(set = 0, binding = 0) buffer Data { uint values[]; } data;
 *   void main() { uint idx = gl_GlobalInvocationID.x; data.values[idx] += 42u; }
 */
static const uint32_t kSmokeComputeSpv[] = {
   0x07230203,0x00010000,0x0008000b,0x00000020,0x00000000,0x00020011,0x00000001,0x0006000b,
   0x00000001,0x4c534c47,0x6474732e,0x3035342e,0x00000000,0x0003000e,0x00000000,0x00000001,
   0x0006000f,0x00000005,0x00000004,0x6e69616d,0x00000000,0x0000000b,0x00060010,0x00000004,
   0x00000011,0x00000001,0x00000001,0x00000001,0x00030003,0x00000002,0x000001c2,0x00040005,
   0x00000004,0x6e69616d,0x00000000,0x00030005,0x00000008,0x00786469,0x00080005,0x0000000b,
   0x475f6c67,0x61626f6c,0x766e496c,0x7461636f,0x496e6f69,0x00000044,0x00040005,0x00000011,
   0x61746144,0x00000000,0x00050006,0x00000011,0x00000000,0x756c6176,0x00007365,0x00040005,
   0x00000013,0x61746164,0x00000000,0x00040047,0x0000000b,0x0000000b,0x0000001c,0x00040047,
   0x00000010,0x00000006,0x00000004,0x00030047,0x00000011,0x00000003,0x00050048,0x00000011,
   0x00000000,0x00000023,0x00000000,0x00040047,0x00000013,0x00000021,0x00000000,0x00040047,
   0x00000013,0x00000022,0x00000000,0x00040047,0x0000001f,0x0000000b,0x00000019,0x00020013,
   0x00000002,0x00030021,0x00000003,0x00000002,0x00040015,0x00000006,0x00000020,0x00000000,
   0x00040020,0x00000007,0x00000007,0x00000006,0x00040017,0x00000009,0x00000006,0x00000003,
   0x00040020,0x0000000a,0x00000001,0x00000009,0x0004003b,0x0000000a,0x0000000b,0x00000001,
   0x0004002b,0x00000006,0x0000000c,0x00000000,0x00040020,0x0000000d,0x00000001,0x00000006,
   0x0003001d,0x00000010,0x00000006,0x0003001e,0x00000011,0x00000010,0x00040020,0x00000012,
   0x00000002,0x00000011,0x0004003b,0x00000012,0x00000013,0x00000002,0x00040015,0x00000014,
   0x00000020,0x00000001,0x0004002b,0x00000014,0x00000015,0x00000000,0x00040020,0x00000018,
   0x00000002,0x00000006,0x0004002b,0x00000006,0x0000001b,0x0000002a,0x0004002b,0x00000006,
   0x0000001e,0x00000001,0x0006002c,0x00000009,0x0000001f,0x0000001e,0x0000001e,0x0000001e,
   0x00050036,0x00000002,0x00000004,0x00000000,0x00000003,0x000200f8,0x00000005,0x0004003b,
   0x00000007,0x00000008,0x00000007,0x00050041,0x0000000d,0x0000000e,0x0000000b,0x0000000c,
   0x0004003d,0x00000006,0x0000000f,0x0000000e,0x0003003e,0x00000008,0x0000000f,0x0004003d,
   0x00000006,0x00000016,0x00000008,0x0004003d,0x00000006,0x00000017,0x00000008,0x00060041,
   0x00000018,0x00000019,0x00000013,0x00000015,0x00000017,0x0004003d,0x00000006,0x0000001a,
   0x00000019,0x00050080,0x00000006,0x0000001c,0x0000001a,0x0000001b,0x00060041,0x00000018,
   0x0000001d,0x00000013,0x00000015,0x00000016,0x0003003e,0x0000001d,0x0000001c,0x000100fd,
   0x00010038
};

struct log_buf {
   char *data;
   size_t len;
   size_t cap;
};

static void
lb_appendf(struct log_buf *b, const char *fmt, ...)
{
   va_list ap, ap2;
   va_start(ap, fmt);
   va_copy(ap2, ap);
   int needed = vsnprintf(NULL, 0, fmt, ap);
   va_end(ap);

   if (needed <= 0) {
      va_end(ap2);
      return;
   }

   if (b->len + (size_t)needed + 1 > b->cap) {
      size_t new_cap = b->cap ? b->cap * 2 : 8192;
      while (new_cap < b->len + (size_t)needed + 1)
         new_cap *= 2;
      char *p = realloc(b->data, new_cap);
      if (!p) {
         va_end(ap2);
         return;
      }
      b->data = p;
      b->cap = new_cap;
   }

   vsnprintf(b->data + b->len, b->cap - b->len, fmt, ap2);
   b->len += (size_t)needed;
   va_end(ap2);
}

static void
lb_appendf_cb(void *ctx, const char *fmt, ...)
{
   struct log_buf *b = (struct log_buf *)ctx;
   va_list ap, ap2;
   va_start(ap, fmt);
   va_copy(ap2, ap);
   int needed = vsnprintf(NULL, 0, fmt, ap);
   va_end(ap);

   if (needed <= 0) {
      va_end(ap2);
      return;
   }

   if (b->len + (size_t)needed + 1 > b->cap) {
      size_t new_cap = b->cap ? b->cap * 2 : 8192;
      while (new_cap < b->len + (size_t)needed + 1)
         new_cap *= 2;
      char *p = realloc(b->data, new_cap);
      if (!p) {
         va_end(ap2);
         return;
      }
      b->data = p;
      b->cap = new_cap;
   }

   vsnprintf(b->data + b->len, b->cap - b->len, fmt, ap2);
   b->len += (size_t)needed;
   va_end(ap2);
}

static void
append_mesa_logcat(struct log_buf *b)
{
   char cmd[160];
   snprintf(cmd, sizeof(cmd), "logcat -d --pid=%d -v brief MESA:V *:E 2>&1",
            (int)getpid());
   FILE *fp = popen(cmd, "r");
   if (!fp)
      return;

   lb_appendf(b, "\n================================================================\n");
   lb_appendf(b, "  MESA / ERROR LOGCAT (pid=%d)\n", (int)getpid());
   lb_appendf(b, "================================================================\n");

   char line[512];
   int count = 0;
   while (fgets(line, sizeof(line), fp) && count < 140) {
      lb_appendf(b, "  %s", line);
      count++;
   }
   if (count == 0)
      lb_appendf(b, "  (nenhuma linha capturada)\n");

   pclose(fp);
}

#define LOAD_INST(fn) \
   PFN_##fn p_##fn = (PFN_##fn)get_inst_proc(instance, #fn)

#define LOAD_DEV(fn) \
   PFN_##fn p_##fn = (PFN_##fn)p_vkGetDeviceProcAddr(device, #fn)

static void *
try_dlopen(struct log_buf *b, const char *label, const char *path, int flags)
{
   dlerror();
   void *h = dlopen(path, flags);
   if (h) {
      lb_appendf(b, "  [PASS] %s (%s) = OK (%p)\n", label, path, h);
   } else {
      const char *err = dlerror();
      lb_appendf(b, "  [info] %s (%s): %s\n", label, path,
                 err ? err : "unknown error");
   }
   return h;
}

JNIEXPORT void JNICALL
Java_dev_panvkg720_smoke_MainActivity_releaseSurfaceControl(JNIEnv *env,
                                                            jobject thiz)
{
   (void)env;
   (void)thiz;
   phase4_release_surface_control();
}

JNIEXPORT jstring JNICALL
Java_dev_panvkg720_smoke_MainActivity_runVulkanSmoke(JNIEnv *env, jobject thiz,
                                                     jstring j_lib_dir,
                                                     jstring j_source_dir,
                                                     jstring j_java_load_status,
                                                     jobject j_surface)
{
   (void)thiz;
   struct log_buf b = {0};
   int passed = 0;
   int failed = 0;
   ANativeWindow *native_win =
      j_surface ? ANativeWindow_fromSurface(env, j_surface) : NULL;

   setenv("PANVK_DEBUG", "startup", 1);

   const char *lib_dir_raw =
      j_lib_dir ? (*env)->GetStringUTFChars(env, j_lib_dir, NULL) : NULL;
   const char *src_dir_raw =
      j_source_dir ? (*env)->GetStringUTFChars(env, j_source_dir, NULL) : NULL;
   const char *java_status_raw =
      j_java_load_status
         ? (*env)->GetStringUTFChars(env, j_java_load_status, NULL)
         : NULL;

   char lib_dir[512] = {0};
   char src_dir[512] = {0};
   char java_status[512] = {0};
   if (lib_dir_raw)
      snprintf(lib_dir, sizeof(lib_dir), "%s", lib_dir_raw);
   if (src_dir_raw)
      snprintf(src_dir, sizeof(src_dir), "%s", src_dir_raw);
   if (java_status_raw)
      snprintf(java_status, sizeof(java_status), "%s", java_status_raw);

   if (lib_dir_raw)
      (*env)->ReleaseStringUTFChars(env, j_lib_dir, lib_dir_raw);
   if (src_dir_raw)
      (*env)->ReleaseStringUTFChars(env, j_source_dir, src_dir_raw);
   if (java_status_raw)
      (*env)->ReleaseStringUTFChars(env, j_java_load_status, java_status_raw);

   char so_path[640];
   snprintf(so_path, sizeof(so_path), "%s/libvulkan_panfrost.so", lib_dir);

   char apk_so_path[640];
   snprintf(apk_so_path, sizeof(apk_so_path),
            "%s!/lib/arm64-v8a/libvulkan_panfrost.so", src_dir);

   Dl_info self_info = {0};
   char sibling_path[640] = {0};
   if (dladdr((void *)Java_dev_panvkg720_smoke_MainActivity_runVulkanSmoke,
              &self_info) &&
       self_info.dli_fname) {
      const char *slash = strrchr(self_info.dli_fname, '/');
      if (slash && (size_t)(slash - self_info.dli_fname) < sizeof(sibling_path) - 32) {
         size_t dir_len = (size_t)(slash - self_info.dli_fname);
         snprintf(sibling_path, sizeof(sibling_path), "%.*s/libvulkan_panfrost.so",
                  (int)dir_len, self_info.dli_fname);
      }
   }

   lb_appendf(&b, "PANVK-G720 Phase 6.1 Perf & Wrapper Test v0.6.0\n");
   lb_appendf(&b, "================================================================\n");
   lb_appendf(&b, "  1. DLOPEN & ANDROID VULKAN HAL (HMI)\n");
   lb_appendf(&b, "================================================================\n");
   lb_appendf(&b, "  self_so          = %s\n",
              self_info.dli_fname ? self_info.dli_fname : "(dladdr failed)");
   lb_appendf(&b, "  nativeLibraryDir = %s\n", lib_dir);
   lb_appendf(&b, "  sourceDir        = %s\n", src_dir);
   lb_appendf(&b, "  Java loadLibrary = %s\n", java_status);

   struct stat st = {0};
   if (stat(so_path, &st) == 0) {
      lb_appendf(&b, "  stat(so_path)    = OK (size=%" PRIu64 " mode=0%o)\n",
                 (uint64_t)st.st_size, (unsigned)(st.st_mode & 0777));
   } else {
      lb_appendf(&b, "  stat(so_path)    = ERR (%d: %s)\n", errno, strerror(errno));
   }

   DIR *d = opendir(lib_dir);
   if (d) {
      lb_appendf(&b, "  readdir(libDir)  =");
      struct dirent *ent;
      int n = 0;
      while ((ent = readdir(d)) != NULL) {
         if (strcmp(ent->d_name, ".") == 0 || strcmp(ent->d_name, "..") == 0)
            continue;
         lb_appendf(&b, " %s", ent->d_name);
         n++;
      }
      if (n == 0)
         lb_appendf(&b, " (empty)");
      lb_appendf(&b, "\n");
      closedir(d);
   } else {
      lb_appendf(&b, "  readdir(libDir)  = ERR (%d: %s)\n", errno, strerror(errno));
   }

   void *dl = NULL;
   bool dl_owned = false;

   if (strcmp(java_status, "OK") == 0) {
      dl = try_dlopen(&b, "dlopen(NOLOAD, soname)", "libvulkan_panfrost.so",
                      RTLD_NOW | RTLD_NOLOAD);
      if (!dl && sibling_path[0])
         dl = try_dlopen(&b, "dlopen(NOLOAD, sibling)", sibling_path,
                         RTLD_NOW | RTLD_NOLOAD);
      if (!dl)
         dl = try_dlopen(&b, "dlopen(NOLOAD, libDir)", so_path,
                         RTLD_NOW | RTLD_NOLOAD);
   }
   if (!dl) {
      dl = try_dlopen(&b, "dlopen(soname)", "libvulkan_panfrost.so",
                      RTLD_NOW | RTLD_LOCAL);
      if (dl)
         dl_owned = true;
   }
   if (!dl && sibling_path[0] && strcmp(sibling_path, so_path) != 0) {
      dl = try_dlopen(&b, "dlopen(sibling)", sibling_path,
                      RTLD_NOW | RTLD_LOCAL);
      if (dl)
         dl_owned = true;
   }
   if (!dl) {
      dl = try_dlopen(&b, "dlopen(libDir)", so_path, RTLD_NOW | RTLD_LOCAL);
      if (dl)
         dl_owned = true;
   }
   if (!dl && src_dir[0]) {
      dl = try_dlopen(&b, "dlopen(apk!)", apk_so_path, RTLD_NOW | RTLD_LOCAL);
      if (dl)
         dl_owned = true;
   }

   if (!dl) {
      lb_appendf(&b, "  [FAIL] All attempts to load libvulkan_panfrost.so failed\n");
      failed++;
      goto done;
   }
   passed++;

   struct panvk_hw_module_t *hmi =
      (struct panvk_hw_module_t *)dlsym(dl, "HMI");
   if (!hmi || !hmi->methods || !hmi->methods->open) {
      lb_appendf(&b, "  [FAIL] dlsym(\"HMI\") invalid\n");
      failed++;
      if (dl_owned)
         dlclose(dl);
      goto done;
   }
   lb_appendf(&b, "  HMI name=\"%s\" author=\"%s\" id=\"%s\"\n",
              hmi->name ? hmi->name : "?",
              hmi->author ? hmi->author : "?",
              hmi->id ? hmi->id : "?");

   struct panvk_hw_device_t *raw_hal_dev = NULL;
   int hal_rc = hmi->methods->open(hmi, "vk0", &raw_hal_dev);
   if (hal_rc != 0 || !raw_hal_dev) {
      lb_appendf(&b, "  [FAIL] HMI->open(\"vk0\") returned %d\n", hal_rc);
      failed++;
      if (dl_owned)
         dlclose(dl);
      goto done;
   }
   struct panvk_hwvulkan_device_t *hal =
      (struct panvk_hwvulkan_device_t *)raw_hal_dev;
   PFN_vkGetInstanceProcAddr get_inst_proc = hal->GetInstanceProcAddr;
   if (!get_inst_proc || !hal->CreateInstance) {
      lb_appendf(&b, "  [FAIL] HAL proc pointers are NULL\n");
      failed++;
      raw_hal_dev->close(raw_hal_dev);
      if (dl_owned)
         dlclose(dl);
      goto done;
   }
   lb_appendf(&b, "  [PASS] HMI->open(\"vk0\") = OK\n");
   passed++;

   /* ====================================================================== */
   lb_appendf(&b, "\n================================================================\n");
   lb_appendf(&b, "  2. INSTANCE & PHYSICAL DEVICE ENUMERATION (/dev/mali0)\n");
   lb_appendf(&b, "================================================================\n");

   PFN_vkEnumerateInstanceVersion p_vkEnumerateInstanceVersion =
      (PFN_vkEnumerateInstanceVersion)get_inst_proc(NULL, "vkEnumerateInstanceVersion");
   if (p_vkEnumerateInstanceVersion) {
      uint32_t api_ver = 0;
      VkResult vr = p_vkEnumerateInstanceVersion(&api_ver);
      lb_appendf(&b, "  vkEnumerateInstanceVersion = %d (%u.%u.%u)\n", vr,
                 VK_API_VERSION_MAJOR(api_ver), VK_API_VERSION_MINOR(api_ver),
                 VK_API_VERSION_PATCH(api_ver));
   }

   VkApplicationInfo app_info = {
      .sType = VK_STRUCTURE_TYPE_APPLICATION_INFO,
      .pApplicationName = "PANVK-G720 Smoke Phase 2",
      .applicationVersion = 1,
      .apiVersion = VK_API_VERSION_1_3,
   };
   VkInstanceCreateInfo inst_ci = {
      .sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO,
      .pApplicationInfo = &app_info,
   };
   VkInstance instance = VK_NULL_HANDLE;
   VkResult vr = hal->CreateInstance(&inst_ci, NULL, &instance);
   if (vr != VK_SUCCESS || instance == VK_NULL_HANDLE) {
      lb_appendf(&b, "  [FAIL] vkCreateInstance = %d\n", vr);
      failed++;
      raw_hal_dev->close(raw_hal_dev);
      if (dl_owned)
         dlclose(dl);
      goto done;
   }
   lb_appendf(&b, "  [PASS] vkCreateInstance = VK_SUCCESS\n");
   passed++;

   LOAD_INST(vkDestroyInstance);
   LOAD_INST(vkEnumeratePhysicalDevices);
   LOAD_INST(vkGetPhysicalDeviceProperties2);
   LOAD_INST(vkGetPhysicalDeviceFeatures2);
   LOAD_INST(vkGetPhysicalDeviceMemoryProperties);
   LOAD_INST(vkGetPhysicalDeviceQueueFamilyProperties);
   LOAD_INST(vkEnumerateDeviceExtensionProperties);
   LOAD_INST(vkCreateDevice);
   LOAD_INST(vkGetDeviceProcAddr);

   uint32_t pd_count = 0;
   vr = p_vkEnumeratePhysicalDevices(instance, &pd_count, NULL);
   lb_appendf(&b, "  vkEnumeratePhysicalDevices(count) = %d (count=%u)\n", vr,
              pd_count);
   if (vr != VK_SUCCESS || pd_count == 0) {
      lb_appendf(&b, "  [FAIL] No PanVK physical devices found\n");
      failed++;
      p_vkDestroyInstance(instance, NULL);
      raw_hal_dev->close(raw_hal_dev);
      if (dl_owned)
         dlclose(dl);
      goto done;
   }

   VkPhysicalDevice pdevs[4];
   if (pd_count > 4)
      pd_count = 4;
   vr = p_vkEnumeratePhysicalDevices(instance, &pd_count, pdevs);
   VkPhysicalDevice pdev = pdevs[0];

   VkPhysicalDeviceDriverProperties drv_props = {
      .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DRIVER_PROPERTIES,
   };
   VkPhysicalDeviceProperties2 props2 = {
      .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2,
      .pNext = &drv_props,
   };
   p_vkGetPhysicalDeviceProperties2(pdev, &props2);

   lb_appendf(&b, "  [PASS] deviceName      = %s\n", props2.properties.deviceName);
   lb_appendf(&b, "         vendorID/devID  = 0x%04x / 0x%08x\n",
              props2.properties.vendorID, props2.properties.deviceID);
   lb_appendf(&b, "         apiVersion      = %u.%u.%u\n",
              VK_API_VERSION_MAJOR(props2.properties.apiVersion),
              VK_API_VERSION_MINOR(props2.properties.apiVersion),
              VK_API_VERSION_PATCH(props2.properties.apiVersion));
   lb_appendf(&b, "         driverName      = %s\n", drv_props.driverName);
   lb_appendf(&b, "         driverInfo      = %s\n", drv_props.driverInfo);
   lb_appendf(&b, "         timestampPeriod = %.3f ns\n",
              props2.properties.limits.timestampPeriod);
   passed++;

   VkPhysicalDeviceFeatures2 feats2 = {
      .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2,
   };
   p_vkGetPhysicalDeviceFeatures2(pdev, &feats2);
   lb_appendf(&b, "         ETC2=%d ASTC_LDR=%d BC=%d sparse=%d\n",
              feats2.features.textureCompressionETC2,
              feats2.features.textureCompressionASTC_LDR,
              feats2.features.textureCompressionBC,
              feats2.features.sparseBinding);

   uint32_t ext_count = 0;
   p_vkEnumerateDeviceExtensionProperties(pdev, NULL, &ext_count, NULL);
   lb_appendf(&b, "         deviceExtensions= %u\n", ext_count);

   VkPhysicalDeviceMemoryProperties mem_props = {0};
   p_vkGetPhysicalDeviceMemoryProperties(pdev, &mem_props);
   lb_appendf(&b, "         memoryHeaps=%u (heap[0]=%" PRIu64 " MiB), memoryTypes=%u\n",
              mem_props.memoryHeapCount,
              mem_props.memoryHeaps[0].size / (1024ull * 1024ull),
              mem_props.memoryTypeCount);
   for (uint32_t i = 0; i < mem_props.memoryTypeCount; i++) {
      lb_appendf(&b, "           memType[%u]: flags=0x%x heap=%u\n", i,
                 mem_props.memoryTypes[i].propertyFlags,
                 mem_props.memoryTypes[i].heapIndex);
   }

   uint32_t qf_count = 0;
   p_vkGetPhysicalDeviceQueueFamilyProperties(pdev, &qf_count, NULL);
   VkQueueFamilyProperties qfs[4];
   if (qf_count > 4)
      qf_count = 4;
   p_vkGetPhysicalDeviceQueueFamilyProperties(pdev, &qf_count, qfs);
   for (uint32_t i = 0; i < qf_count; i++) {
      lb_appendf(&b, "         queueFamily[%u]: flags=0x%x count=%u tsBits=%u\n",
                 i, qfs[i].queueFlags, qfs[i].queueCount,
                 qfs[i].timestampValidBits);
   }

   PFN_vkGetPhysicalDeviceImageFormatProperties2 p_vkGetPDIFP2 =
      (PFN_vkGetPhysicalDeviceImageFormatProperties2)get_inst_proc(
         instance, "vkGetPhysicalDeviceImageFormatProperties2");
   if (p_vkGetPDIFP2) {
      VkPhysicalDeviceExternalImageFormatInfo ext_ifi = {
         .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_EXTERNAL_IMAGE_FORMAT_INFO,
         .handleType =
            VK_EXTERNAL_MEMORY_HANDLE_TYPE_ANDROID_HARDWARE_BUFFER_BIT_ANDROID,
      };
      VkPhysicalDeviceImageFormatInfo2 ifi2 = {
         .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_IMAGE_FORMAT_INFO_2,
         .pNext = &ext_ifi,
         .format = VK_FORMAT_R8G8B8A8_UNORM,
         .type = VK_IMAGE_TYPE_2D,
         .tiling = VK_IMAGE_TILING_OPTIMAL,
         .usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT |
                  VK_IMAGE_USAGE_TRANSFER_SRC_BIT,
      };
      VkAndroidHardwareBufferUsageANDROID ahb_u = {
         .sType = VK_STRUCTURE_TYPE_ANDROID_HARDWARE_BUFFER_USAGE_ANDROID,
      };
      VkExternalImageFormatProperties ext_ifp = {
         .sType = VK_STRUCTURE_TYPE_EXTERNAL_IMAGE_FORMAT_PROPERTIES,
         .pNext = &ahb_u,
      };
      VkImageFormatProperties2 ifp2 = {
         .sType = VK_STRUCTURE_TYPE_IMAGE_FORMAT_PROPERTIES_2,
         .pNext = &ext_ifp,
      };
      VkResult uvr = p_vkGetPDIFP2(pdev, &ifi2, &ifp2);
      lb_appendf(&b, "         ahbProducerUsage=0x%" PRIx64 " (vr=%d)\n",
                 (uint64_t)ahb_u.androidHardwareBufferUsage, uvr);
   }

   /* ====================================================================== */
   lb_appendf(&b, "\n================================================================\n");
   lb_appendf(&b, "  3. DEVICE CREATION (kbase CSG + TILER HEAP + 2x RINGBUF ALIAS)\n");
   lb_appendf(&b, "================================================================\n");

   float q_prio = 1.0f;
   VkDeviceQueueCreateInfo q_ci = {
      .sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO,
      .queueFamilyIndex = 0,
      .queueCount = 1,
      .pQueuePriorities = &q_prio,
   };
   VkPhysicalDeviceVulkan12Features feat12 = {
      .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES,
      .timelineSemaphore = VK_TRUE,
      .bufferDeviceAddress = VK_TRUE,
   };
   static const char *const kDevExts[] = {
      "VK_ANDROID_native_buffer",
      "VK_ANDROID_external_memory_android_hardware_buffer",
      "VK_KHR_external_memory_fd",
      "VK_EXT_external_memory_dma_buf",
      "VK_EXT_image_drm_format_modifier",
      "VK_KHR_external_semaphore_fd",
      "VK_KHR_external_fence_fd",
      "VK_EXT_queue_family_foreign",
   };
   VkPhysicalDeviceFeatures enabled_feats = {
      .textureCompressionBC = feats2.features.textureCompressionBC,
      .logicOp = feats2.features.logicOp,
      .dualSrcBlend = feats2.features.dualSrcBlend,
      .depthClamp = feats2.features.depthClamp,
      .multiDrawIndirect = feats2.features.multiDrawIndirect,
   };
   VkDeviceCreateInfo dev_ci = {
      .sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO,
      .pNext = &feat12,
      .queueCreateInfoCount = 1,
      .pQueueCreateInfos = &q_ci,
      .enabledExtensionCount = (uint32_t)(sizeof(kDevExts) / sizeof(kDevExts[0])),
      .ppEnabledExtensionNames = kDevExts,
      .pEnabledFeatures = &enabled_feats,
   };
   VkDevice device = VK_NULL_HANDLE;
   vr = p_vkCreateDevice(pdev, &dev_ci, NULL, &device);
   if (vr != VK_SUCCESS || device == VK_NULL_HANDLE) {
      lb_appendf(&b, "  [FAIL] vkCreateDevice = %d\n", vr);
      failed++;
      p_vkDestroyInstance(instance, NULL);
      raw_hal_dev->close(raw_hal_dev);
      if (dl_owned)
         dlclose(dl);
      goto done;
   }
   lb_appendf(&b, "  [PASS] vkCreateDevice = VK_SUCCESS (real kbase CSG + tiler heap + 2x alias!)\n");
   passed++;

   LOAD_DEV(vkDestroyDevice);
   LOAD_DEV(vkGetDeviceQueue);
   LOAD_DEV(vkAllocateMemory);
   LOAD_DEV(vkFreeMemory);
   LOAD_DEV(vkMapMemory);
   LOAD_DEV(vkUnmapMemory);
   LOAD_DEV(vkFlushMappedMemoryRanges);
   LOAD_DEV(vkInvalidateMappedMemoryRanges);
   LOAD_DEV(vkCreateBuffer);
   LOAD_DEV(vkDestroyBuffer);
   LOAD_DEV(vkGetBufferMemoryRequirements);
   LOAD_DEV(vkBindBufferMemory);
   LOAD_DEV(vkGetBufferDeviceAddress);
   LOAD_DEV(vkCreateImage);
   LOAD_DEV(vkDestroyImage);
   LOAD_DEV(vkGetImageMemoryRequirements);
   LOAD_DEV(vkBindImageMemory);
   LOAD_DEV(vkCreateShaderModule);
   LOAD_DEV(vkDestroyShaderModule);
   LOAD_DEV(vkCreateDescriptorSetLayout);
   LOAD_DEV(vkDestroyDescriptorSetLayout);
   LOAD_DEV(vkCreatePipelineLayout);
   LOAD_DEV(vkDestroyPipelineLayout);
   LOAD_DEV(vkCreateComputePipelines);
   LOAD_DEV(vkDestroyPipeline);
   LOAD_DEV(vkCreateFence);
   LOAD_DEV(vkDestroyFence);
   LOAD_DEV(vkGetFenceStatus);
   LOAD_DEV(vkResetFences);
   LOAD_DEV(vkCreateSemaphore);
   LOAD_DEV(vkDestroySemaphore);
   LOAD_DEV(vkSignalSemaphore);
   LOAD_DEV(vkGetSemaphoreCounterValue);
   LOAD_DEV(vkWaitSemaphores);

   VkQueue queue = VK_NULL_HANDLE;
   p_vkGetDeviceQueue(device, 0, 0, &queue);
   lb_appendf(&b, "  vkGetDeviceQueue(0,0) = %p\n", (void *)queue);

   /* ====================================================================== */
   lb_appendf(&b, "\n================================================================\n");
   lb_appendf(&b, "  4. MEMORY ALLOC / SAME_VA MAP / FLUSH / UNMAP / RE-MAP\n");
   lb_appendf(&b, "================================================================\n");

   uint32_t host_visible_type = UINT32_MAX;
   for (uint32_t i = 0; i < mem_props.memoryTypeCount; i++) {
      VkMemoryPropertyFlags f = mem_props.memoryTypes[i].propertyFlags;
      if (!(f & VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT))
         continue;
      if (host_visible_type == UINT32_MAX)
         host_visible_type = i;

      VkMemoryAllocateInfo mai = {
         .sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO,
         .allocationSize = 65536,
         .memoryTypeIndex = i,
      };
      VkDeviceMemory mem = VK_NULL_HANDLE;
      vr = p_vkAllocateMemory(device, &mai, NULL, &mem);
      if (vr != VK_SUCCESS) {
         lb_appendf(&b, "  [FAIL] memType[%u] vkAllocateMemory = %d\n", i, vr);
         failed++;
         continue;
      }

      void *ptr1 = NULL;
      vr = p_vkMapMemory(device, mem, 0, 65536, 0, &ptr1);
      if (vr != VK_SUCCESS || !ptr1) {
         lb_appendf(&b, "  [FAIL] memType[%u] vkMapMemory #1 = %d\n", i, vr);
         failed++;
         p_vkFreeMemory(device, mem, NULL);
         continue;
      }

      volatile uint32_t *u32 = (volatile uint32_t *)ptr1;
      u32[0] = 0xCAFEBABEu ^ i;
      u32[1024] = 0x1337C0DEu + i;

      VkMappedMemoryRange range = {
         .sType = VK_STRUCTURE_TYPE_MAPPED_MEMORY_RANGE,
         .memory = mem,
         .offset = 0,
         .size = VK_WHOLE_SIZE,
      };
      if (!(f & VK_MEMORY_PROPERTY_HOST_COHERENT_BIT)) {
         p_vkFlushMappedMemoryRanges(device, 1, &range);
         p_vkInvalidateMappedMemoryRanges(device, 1, &range);
      }

      /* Critical kbase SAME_VA test: Unmap must NOT destroy the GPU/CPU VA! */
      p_vkUnmapMemory(device, mem);

      void *ptr2 = NULL;
      vr = p_vkMapMemory(device, mem, 0, 65536, 0, &ptr2);
      if (vr != VK_SUCCESS || !ptr2) {
         lb_appendf(&b, "  [FAIL] memType[%u] vkMapMemory #2 after Unmap = %d\n", i, vr);
         failed++;
         p_vkFreeMemory(device, mem, NULL);
         continue;
      }

      volatile uint32_t *u32_2 = (volatile uint32_t *)ptr2;
      bool ok = (u32_2[0] == (0xCAFEBABEu ^ i)) && (u32_2[1024] == (0x1337C0DEu + i));
      lb_appendf(&b, "  [%s] memType[%u] (flags=0x%x): ptr1=%p ptr2=%p readback=%s\n",
                 ok ? "PASS" : "FAIL", i, f, ptr1, ptr2, ok ? "OK" : "MISMATCH");
      if (ok)
         passed++;
      else
         failed++;

      p_vkUnmapMemory(device, mem);
      p_vkFreeMemory(device, mem, NULL);
   }

   /* ====================================================================== */
   lb_appendf(&b, "\n================================================================\n");
   lb_appendf(&b, "  5. BUFFER + BDA + IMAGE + VALHALL v12 COMPUTE PIPELINE COMPILE\n");
   lb_appendf(&b, "================================================================\n");

   VkBufferCreateInfo buf_ci = {
      .sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO,
      .size = 4096,
      .usage = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT |
               VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT,
      .sharingMode = VK_SHARING_MODE_EXCLUSIVE,
   };
   VkBuffer buf = VK_NULL_HANDLE;
   vr = p_vkCreateBuffer(device, &buf_ci, NULL, &buf);
   if (vr == VK_SUCCESS) {
      VkMemoryRequirements reqs = {0};
      p_vkGetBufferMemoryRequirements(device, buf, &reqs);
      VkMemoryAllocateFlagsInfo afi = {
         .sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_FLAGS_INFO,
         .flags = VK_MEMORY_ALLOCATE_DEVICE_ADDRESS_BIT,
      };
      VkMemoryAllocateInfo mai = {
         .sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO,
         .pNext = &afi,
         .allocationSize = reqs.size,
         .memoryTypeIndex = host_visible_type,
      };
      VkDeviceMemory bmem = VK_NULL_HANDLE;
      vr = p_vkAllocateMemory(device, &mai, NULL, &bmem);
      if (vr == VK_SUCCESS) {
         vr = p_vkBindBufferMemory(device, buf, bmem, 0);
         VkBufferDeviceAddressInfo bdai = {
            .sType = VK_STRUCTURE_TYPE_BUFFER_DEVICE_ADDRESS_INFO,
            .buffer = buf,
         };
         VkDeviceAddress bda = p_vkGetBufferDeviceAddress(device, &bdai);
         lb_appendf(&b, "  [%s] Buffer + BDA = 0x%" PRIx64 " (bind=%d)\n",
                    (vr == VK_SUCCESS && bda != 0) ? "PASS" : "FAIL",
                    (uint64_t)bda, vr);
         if (vr == VK_SUCCESS && bda != 0)
            passed++;
         else
            failed++;
         p_vkDestroyBuffer(device, buf, NULL);
         p_vkFreeMemory(device, bmem, NULL);
      } else {
         lb_appendf(&b, "  [FAIL] Buffer vkAllocateMemory = %d\n", vr);
         failed++;
         p_vkDestroyBuffer(device, buf, NULL);
      }
   } else {
      lb_appendf(&b, "  [FAIL] vkCreateBuffer = %d\n", vr);
      failed++;
   }

   /* Test Image creation + optimal tiling bind (AFBC/U-interleaved) */
   VkImageCreateInfo img_ci = {
      .sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO,
      .imageType = VK_IMAGE_TYPE_2D,
      .format = VK_FORMAT_R8G8B8A8_UNORM,
      .extent = {256, 256, 1},
      .mipLevels = 1,
      .arrayLayers = 1,
      .samples = VK_SAMPLE_COUNT_1_BIT,
      .tiling = VK_IMAGE_TILING_OPTIMAL,
      .usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT,
      .sharingMode = VK_SHARING_MODE_EXCLUSIVE,
      .initialLayout = VK_IMAGE_LAYOUT_UNDEFINED,
   };
   VkImage img = VK_NULL_HANDLE;
   vr = p_vkCreateImage(device, &img_ci, NULL, &img);
   if (vr == VK_SUCCESS) {
      VkMemoryRequirements ireqs = {0};
      p_vkGetImageMemoryRequirements(device, img, &ireqs);
      VkMemoryAllocateInfo imai = {
         .sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO,
         .allocationSize = ireqs.size,
         .memoryTypeIndex = 0,
      };
      VkDeviceMemory imem = VK_NULL_HANDLE;
      vr = p_vkAllocateMemory(device, &imai, NULL, &imem);
      if (vr == VK_SUCCESS) {
         vr = p_vkBindImageMemory(device, img, imem, 0);
         lb_appendf(&b, "  [%s] Image 256x256 RGBA8 OPTIMAL (size=%" PRIu64 ", bind=%d)\n",
                    vr == VK_SUCCESS ? "PASS" : "FAIL", (uint64_t)ireqs.size, vr);
         if (vr == VK_SUCCESS)
            passed++;
         else
            failed++;
         p_vkDestroyImage(device, img, NULL);
         p_vkFreeMemory(device, imem, NULL);
      } else {
         lb_appendf(&b, "  [FAIL] Image vkAllocateMemory = %d\n", vr);
         failed++;
         p_vkDestroyImage(device, img, NULL);
      }
   } else {
      lb_appendf(&b, "  [FAIL] vkCreateImage = %d\n", vr);
      failed++;
   }

   /* Test SPIR-V -> NIR -> Valhall v12 compiler + EXEC_VA upload! */
   VkShaderModuleCreateInfo sm_ci = {
      .sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO,
      .codeSize = sizeof(kSmokeComputeSpv),
      .pCode = kSmokeComputeSpv,
   };
   VkShaderModule sm = VK_NULL_HANDLE;
   vr = p_vkCreateShaderModule(device, &sm_ci, NULL, &sm);
   if (vr == VK_SUCCESS) {
      VkDescriptorSetLayoutBinding binding = {
         .binding = 0,
         .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,
         .descriptorCount = 1,
         .stageFlags = VK_SHADER_STAGE_COMPUTE_BIT,
      };
      VkDescriptorSetLayoutCreateInfo dsl_ci = {
         .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO,
         .bindingCount = 1,
         .pBindings = &binding,
      };
      VkDescriptorSetLayout dsl = VK_NULL_HANDLE;
      p_vkCreateDescriptorSetLayout(device, &dsl_ci, NULL, &dsl);

      VkPipelineLayoutCreateInfo pl_ci = {
         .sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO,
         .setLayoutCount = 1,
         .pSetLayouts = &dsl,
      };
      VkPipelineLayout pl = VK_NULL_HANDLE;
      p_vkCreatePipelineLayout(device, &pl_ci, NULL, &pl);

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
      VkPipeline pipe = VK_NULL_HANDLE;
      vr = p_vkCreateComputePipelines(device, VK_NULL_HANDLE, 1, &cp_ci, NULL,
                                      &pipe);
      lb_appendf(&b, "  [%s] Valhall v12 Compute Pipeline compile + EXEC_VA upload = %d\n",
                 (vr == VK_SUCCESS && pipe != VK_NULL_HANDLE) ? "PASS" : "FAIL", vr);
      if (vr == VK_SUCCESS && pipe != VK_NULL_HANDLE) {
         passed++;
         p_vkDestroyPipeline(device, pipe, NULL);
      } else {
         failed++;
      }
      if (pl)
         p_vkDestroyPipelineLayout(device, pl, NULL);
      if (dsl)
         p_vkDestroyDescriptorSetLayout(device, dsl, NULL);
      p_vkDestroyShaderModule(device, sm, NULL);
   } else {
      lb_appendf(&b, "  [FAIL] vkCreateShaderModule = %d\n", vr);
      failed++;
   }

   /* ====================================================================== */
   lb_appendf(&b, "\n================================================================\n");
   lb_appendf(&b, "  6. SYNC PROVIDER (FENCE + TIMELINE SEMAPHORE)\n");
   lb_appendf(&b, "================================================================\n");

   VkFenceCreateInfo f_ci = {
      .sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO,
      .flags = VK_FENCE_CREATE_SIGNALED_BIT,
   };
   VkFence fence = VK_NULL_HANDLE;
   vr = p_vkCreateFence(device, &f_ci, NULL, &fence);
   if (vr == VK_SUCCESS) {
      VkResult st1 = p_vkGetFenceStatus(device, fence);
      p_vkResetFences(device, 1, &fence);
      VkResult st2 = p_vkGetFenceStatus(device, fence);
      bool ok = (st1 == VK_SUCCESS && st2 == VK_NOT_READY);
      lb_appendf(&b, "  [%s] Fence signaled->reset (st1=%d, st2=%d)\n",
                 ok ? "PASS" : "FAIL", st1, st2);
      if (ok)
         passed++;
      else
         failed++;
      p_vkDestroyFence(device, fence, NULL);
   } else {
      lb_appendf(&b, "  [FAIL] vkCreateFence = %d\n", vr);
      failed++;
   }

   VkSemaphoreTypeCreateInfo st_ci = {
      .sType = VK_STRUCTURE_TYPE_SEMAPHORE_TYPE_CREATE_INFO,
      .semaphoreType = VK_SEMAPHORE_TYPE_TIMELINE,
      .initialValue = 10,
   };
   VkSemaphoreCreateInfo sem_ci = {
      .sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO,
      .pNext = &st_ci,
   };
   VkSemaphore tsem = VK_NULL_HANDLE;
   vr = p_vkCreateSemaphore(device, &sem_ci, NULL, &tsem);
   if (vr == VK_SUCCESS) {
      uint64_t v0 = 0, v1 = 0;
      p_vkGetSemaphoreCounterValue(device, tsem, &v0);
      VkSemaphoreSignalInfo sig = {
         .sType = VK_STRUCTURE_TYPE_SEMAPHORE_SIGNAL_INFO,
         .semaphore = tsem,
         .value = 42,
      };
      p_vkSignalSemaphore(device, &sig);
      p_vkGetSemaphoreCounterValue(device, tsem, &v1);
      uint64_t wait_val = 42;
      VkSemaphoreWaitInfo wi = {
         .sType = VK_STRUCTURE_TYPE_SEMAPHORE_WAIT_INFO,
         .semaphoreCount = 1,
         .pSemaphores = &tsem,
         .pValues = &wait_val,
      };
      VkResult wr = p_vkWaitSemaphores(device, &wi, 100000000ull);
      bool ok = (v0 == 10 && v1 == 42 && wr == VK_SUCCESS);
      lb_appendf(&b, "  [%s] TimelineSemaphore (init=%" PRIu64 ", sig=%" PRIu64 ", wait=%d)\n",
                 ok ? "PASS" : "FAIL", v0, v1, wr);
      if (ok)
         passed++;
      else
         failed++;
      p_vkDestroySemaphore(device, tsem, NULL);
   } else {
      lb_appendf(&b, "  [FAIL] Timeline vkCreateSemaphore = %d\n", vr);
      failed++;
   }

   struct smoke_phase3_env p3_env = {
      .device = device,
      .queue = queue,
      .get_dev_proc = p_vkGetDeviceProcAddr,
      .mem_props = &mem_props,
      .timestamp_period_ns = props2.properties.limits.timestampPeriod,
      .compute_spv = kSmokeComputeSpv,
      .compute_spv_bytes = sizeof(kSmokeComputeSpv),
      .logf = lb_appendf_cb,
      .log_ctx = &b,
      .passed = &passed,
      .failed = &failed,
   };
   run_phase3_gpu_suite(&p3_env);

   struct smoke_phase4_env p4_env = {
      .device = device,
      .queue = queue,
      .get_dev_proc = p_vkGetDeviceProcAddr,
      .mem_props = &mem_props,
      .window = native_win,
      .logf = lb_appendf_cb,
      .log_ctx = &b,
      .passed = &passed,
      .failed = &failed,
   };
   run_phase4_wsi_suite(&p4_env);

   struct smoke_phase5_env p5_env = {
      .instance = instance,
      .pdev = pdev,
      .get_inst_proc = get_inst_proc,
      .device = device,
      .queue = queue,
      .get_dev_proc = p_vkGetDeviceProcAddr,
      .mem_props = &mem_props,
      .compute_spv = kSmokeComputeSpv,
      .compute_spv_bytes = sizeof(kSmokeComputeSpv),
      .logf = lb_appendf_cb,
      .log_ctx = &b,
      .passed = &passed,
      .failed = &failed,
   };
   run_phase5_emu_suite(&p5_env);

   struct smoke_phase6_env p6_env = {
      .create_instance = hal->CreateInstance,
      .hal_get_inst_proc = hal->GetInstanceProcAddr,
      .instance = instance,
      .pdev = pdev,
      .get_inst_proc = get_inst_proc,
      .device = device,
      .queue = queue,
      .get_dev_proc = p_vkGetDeviceProcAddr,
      .mem_props = &mem_props,
      .compute_spv = kSmokeComputeSpv,
      .compute_spv_bytes = sizeof(kSmokeComputeSpv),
      .logf = lb_appendf_cb,
      .log_ctx = &b,
      .passed = &passed,
      .failed = &failed,
   };
   run_phase6_perf_suite(&p6_env);

   /* ====================================================================== */
   lb_appendf(&b, "\n================================================================\n");
   lb_appendf(&b, "  23. CLEAN TEARDOWN\n");
   lb_appendf(&b, "================================================================\n");

   p_vkDestroyDevice(device, NULL);
   p_vkDestroyInstance(instance, NULL);
   raw_hal_dev->close(raw_hal_dev);
   if (dl_owned)
      dlclose(dl);
   lb_appendf(&b, "  [PASS] vkDestroyDevice + vkDestroyInstance + HAL close%s = OK\n",
              dl_owned ? " + dlclose" : "");
   passed++;

done:
   if (native_win)
      ANativeWindow_release(native_win);

   lb_appendf(&b, "\n================================================================\n");
   lb_appendf(&b, "  RESULTADO FASE 6.1: %d PASS / %d FAIL\n", passed, failed);
   lb_appendf(&b, "================================================================\n");

   append_mesa_logcat(&b);

   jstring out = (*env)->NewStringUTF(env, b.data ? b.data : "OOM");
   free(b.data);
   return out;
}
