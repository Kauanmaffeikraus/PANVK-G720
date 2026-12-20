/* SPDX-License-Identifier: MIT */
/*
 * kbase-probe — Non-destructive hardware & kernel UAPI fingerprint tool
 * for PANVK-G720 (POCO X8 Pro / MediaTek Dimensity 8500-Ultra / Mali-G720 MC8).
 *
 * Probes:
 *   1. OS/device properties, kernel version, page size, SELinux context
 *   2. /dev/mali0 open + CSF VERSION_CHECK + SET_FLAGS + tracking page mmap
 *   3. KBASE_IOCTL_GET_GPUPROPS (full decoded GPU_ID, cores, features, textures)
 *   4. CSF global interface (CS_GET_GLB_IFACE) & user reg page
 *   5. Memory allocation (MEM_ALLOC, MEM_ALLOC_EX, MEM_EXEC_INIT, SAME_VA mmap)
 *   6. CSF ioctl struct layout probing (QUEUE_GROUP_CREATE 1.6/1.18/1.25,
 *      TILER_HEAP_INIT 1.13/1.14, KCPU_QUEUE_CREATE, GET_CPU_GPU_TIMEINFO)
 *   7. Android Gralloc/AIMapper library scan + AHardwareBuffer native_handle
 *      dump + KBASE_IOCTL_MEM_IMPORT (dma-buf UMM) validation
 */

#define _GNU_SOURCE
#include <dlfcn.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <inttypes.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <sys/utsname.h>
#include <unistd.h>

#ifdef __ANDROID__
#include <sys/system_properties.h>
#endif

#include "kbase_probe_uapi.h"

/* Minimal Android AHardwareBuffer / native_handle_t definitions (loaded via dlopen) */
typedef struct AHardwareBuffer AHardwareBuffer;

typedef struct {
	uint32_t width;
	uint32_t height;
	uint32_t layers;
	uint32_t format;
	uint64_t usage;
	uint32_t stride;
	uint32_t rfu0;
	uint64_t rfu1;
} AHardwareBuffer_Desc_Compat;

typedef struct {
	int version;
	int numFds;
	int numInts;
	int data[];
} native_handle_compat;

#define AHARDWAREBUFFER_FORMAT_R8G8B8A8_UNORM 1
#define AHARDWAREBUFFER_USAGE_CPU_READ_OFTEN   (3ULL << 0)
#define AHARDWAREBUFFER_USAGE_CPU_WRITE_OFTEN  (3ULL << 4)
#define AHARDWAREBUFFER_USAGE_GPU_SAMPLED_IMAGE (1ULL << 8)
#define AHARDWAREBUFFER_USAGE_GPU_FRAMEBUFFER   (1ULL << 9)
#define AHARDWAREBUFFER_USAGE_COMPOSER_OVERLAY  (1ULL << 11)

typedef int (*pfn_AHB_allocate)(const AHardwareBuffer_Desc_Compat *, AHardwareBuffer **);
typedef void (*pfn_AHB_release)(AHardwareBuffer *);
typedef void (*pfn_AHB_describe)(const AHardwareBuffer *, AHardwareBuffer_Desc_Compat *);
typedef const native_handle_compat *(*pfn_AHB_getNativeHandle)(const AHardwareBuffer *);

static void print_section(const char *title)
{
	printf("\n================================================================\n");
	printf("  %s\n", title);
	printf("================================================================\n");
}

static void print_sysprop(const char *name)
{
#ifdef __ANDROID__
	char val[PROP_VALUE_MAX] = {0};
	int len = __system_property_get(name, val);
	printf("  %-32s = %s\n", name, len > 0 ? val : "<unset>");
#else
	printf("  %-32s = <non-android host>\n", name);
#endif
}

static void probe_system_info(long page_size)
{
	print_section("1. SYSTEM & PLATFORM INFO");

	struct utsname uts;
	if (uname(&uts) == 0) {
		printf("  uname                            = %s %s %s %s\n",
		       uts.sysname, uts.release, uts.version, uts.machine);
	}
	printf("  uid / gid                        = %u / %u\n",
	       (unsigned)getuid(), (unsigned)getgid());
	printf("  cpu_page_size (_SC_PAGESIZE)     = %ld bytes (%ld KB)\n",
	       page_size, page_size / 1024);

	FILE *f = fopen("/proc/self/attr/current", "r");
	if (f) {
		char ctx[256] = {0};
		if (fgets(ctx, sizeof(ctx), f)) {
			size_t n = strlen(ctx);
			while (n > 0 && (ctx[n - 1] == '\n' || ctx[n - 1] == '\0'))
				ctx[--n] = '\0';
			printf("  selinux_context                  = %s\n", ctx);
		}
		fclose(f);
	}

	print_sysprop("ro.product.model");
	print_sysprop("ro.product.device");
	print_sysprop("ro.product.manufacturer");
	print_sysprop("ro.board.platform");
	print_sysprop("ro.hardware");
	print_sysprop("ro.hardware.vulkan");
	print_sysprop("ro.hardware.gralloc");
	print_sysprop("ro.build.version.release");
	print_sysprop("ro.build.version.sdk");
	print_sysprop("ro.mi.os.version.name");

	for (int i = 0; i < 4; i++) {
		char path[32];
		snprintf(path, sizeof(path), "/dev/mali%d", i);
		struct stat st;
		if (stat(path, &st) == 0) {
			printf("  device %-25s = mode=%04o uid=%u gid=%u\n",
			       path, (unsigned)(st.st_mode & 07777),
			       (unsigned)st.st_uid, (unsigned)st.st_gid);
		}
	}

	struct stat dst;
	if (stat("/dev/dma_heap/system", &dst) == 0) {
		int dfd = open("/dev/dma_heap/system", O_RDONLY | O_CLOEXEC);
		printf("  /dev/dma_heap/system             = exists (mode=%04o, open=%s)\n",
		       (unsigned)(dst.st_mode & 07777),
		       dfd >= 0 ? "OK" : strerror(errno));
		if (dfd >= 0)
			close(dfd);
	} else {
		printf("  /dev/dma_heap/system             = not accessible (%s)\n", strerror(errno));
	}
}

static const char *gpuprop_name(uint32_t key)
{
	switch (key) {
	case KBASE_GPUPROP_PRODUCT_ID: return "PRODUCT_ID";
	case KBASE_GPUPROP_VERSION_STATUS: return "VERSION_STATUS";
	case KBASE_GPUPROP_MINOR_REVISION: return "MINOR_REVISION";
	case KBASE_GPUPROP_MAJOR_REVISION: return "MAJOR_REVISION";
	case KBASE_GPUPROP_GPU_FREQ_KHZ_MAX: return "GPU_FREQ_KHZ_MAX";
	case KBASE_GPUPROP_LOG2_PROGRAM_COUNTER_SIZE: return "LOG2_PROGRAM_COUNTER_SIZE";
	case KBASE_GPUPROP_TEXTURE_FEATURES_0: return "TEXTURE_FEATURES_0";
	case KBASE_GPUPROP_TEXTURE_FEATURES_1: return "TEXTURE_FEATURES_1";
	case KBASE_GPUPROP_TEXTURE_FEATURES_2: return "TEXTURE_FEATURES_2";
	case KBASE_GPUPROP_TEXTURE_FEATURES_3: return "TEXTURE_FEATURES_3";
	case KBASE_GPUPROP_GPU_AVAILABLE_MEMORY_SIZE: return "GPU_AVAILABLE_MEMORY_SIZE";
	case KBASE_GPUPROP_L2_LOG2_LINE_SIZE: return "L2_LOG2_LINE_SIZE";
	case KBASE_GPUPROP_L2_LOG2_CACHE_SIZE: return "L2_LOG2_CACHE_SIZE";
	case KBASE_GPUPROP_L2_NUM_L2_SLICES: return "L2_NUM_L2_SLICES";
	case KBASE_GPUPROP_TILER_BIN_SIZE_BYTES: return "TILER_BIN_SIZE_BYTES";
	case KBASE_GPUPROP_TILER_MAX_ACTIVE_LEVELS: return "TILER_MAX_ACTIVE_LEVELS";
	case KBASE_GPUPROP_MAX_THREADS: return "MAX_THREADS";
	case KBASE_GPUPROP_MAX_WORKGROUP_SIZE: return "MAX_WORKGROUP_SIZE";
	case KBASE_GPUPROP_MAX_BARRIER_SIZE: return "MAX_BARRIER_SIZE";
	case KBASE_GPUPROP_MAX_REGISTERS: return "MAX_REGISTERS";
	case KBASE_GPUPROP_RAW_SHADER_PRESENT: return "RAW_SHADER_PRESENT";
	case KBASE_GPUPROP_RAW_TILER_PRESENT: return "RAW_TILER_PRESENT";
	case KBASE_GPUPROP_RAW_L2_PRESENT: return "RAW_L2_PRESENT";
	case KBASE_GPUPROP_RAW_STACK_PRESENT: return "RAW_STACK_PRESENT";
	case KBASE_GPUPROP_RAW_L2_FEATURES: return "RAW_L2_FEATURES";
	case KBASE_GPUPROP_RAW_CORE_FEATURES: return "RAW_CORE_FEATURES";
	case KBASE_GPUPROP_RAW_MEM_FEATURES: return "RAW_MEM_FEATURES";
	case KBASE_GPUPROP_RAW_MMU_FEATURES: return "RAW_MMU_FEATURES";
	case KBASE_GPUPROP_RAW_AS_PRESENT: return "RAW_AS_PRESENT";
	case KBASE_GPUPROP_RAW_TILER_FEATURES: return "RAW_TILER_FEATURES";
	case KBASE_GPUPROP_RAW_TEXTURE_FEATURES_0: return "RAW_TEXTURE_FEATURES_0";
	case KBASE_GPUPROP_RAW_TEXTURE_FEATURES_1: return "RAW_TEXTURE_FEATURES_1";
	case KBASE_GPUPROP_RAW_TEXTURE_FEATURES_2: return "RAW_TEXTURE_FEATURES_2";
	case KBASE_GPUPROP_RAW_TEXTURE_FEATURES_3: return "RAW_TEXTURE_FEATURES_3";
	case KBASE_GPUPROP_RAW_GPU_ID: return "RAW_GPU_ID";
	case KBASE_GPUPROP_RAW_THREAD_MAX_THREADS: return "RAW_THREAD_MAX_THREADS";
	case KBASE_GPUPROP_RAW_THREAD_MAX_WORKGROUP_SIZE: return "RAW_THREAD_MAX_WORKGROUP_SIZE";
	case KBASE_GPUPROP_RAW_THREAD_MAX_BARRIER_SIZE: return "RAW_THREAD_MAX_BARRIER_SIZE";
	case KBASE_GPUPROP_RAW_THREAD_FEATURES: return "RAW_THREAD_FEATURES";
	case KBASE_GPUPROP_RAW_COHERENCY_MODE: return "RAW_COHERENCY_MODE";
	case KBASE_GPUPROP_COHERENCY_NUM_GROUPS: return "COHERENCY_NUM_GROUPS";
	case KBASE_GPUPROP_COHERENCY_NUM_CORE_GROUPS: return "COHERENCY_NUM_CORE_GROUPS";
	case KBASE_GPUPROP_COHERENCY_COHERENCY: return "COHERENCY_COHERENCY";
	case KBASE_GPUPROP_COHERENCY_GROUP_0: return "COHERENCY_GROUP_0";
	case KBASE_GPUPROP_NUM_EXEC_ENGINES: return "NUM_EXEC_ENGINES";
	case KBASE_GPUPROP_RAW_THREAD_TLS_ALLOC: return "RAW_THREAD_TLS_ALLOC";
	case KBASE_GPUPROP_TLS_ALLOC: return "TLS_ALLOC";
	case KBASE_GPUPROP_RAW_GPU_FEATURES: return "RAW_GPU_FEATURES";
	default: return NULL;
	}
}

struct gpu_summary {
	uint64_t raw_gpu_id;
	uint64_t shader_present;
	uint64_t tiler_present;
	uint64_t l2_present;
	uint64_t gpu_features;
	uint64_t core_features;
	uint32_t tex_feat[4];
};

static void probe_gpuprops(int fd, struct gpu_summary *out)
{
	print_section("3. GPU PROPERTIES (KBASE_IOCTL_GET_GPUPROPS)");
	memset(out, 0, sizeof(*out));

	struct kbase_ioctl_get_gpuprops req = {0};
	int blob_size = ioctl(fd, KBASE_IOCTL_GET_GPUPROPS, &req);
	if (blob_size <= 0) {
		printf("  GET_GPUPROPS size probe FAILED: ret=%d errno=%d (%s)\n",
		       blob_size, errno, strerror(errno));
		return;
	}
	printf("  gpuprops blob size = %d bytes\n", blob_size);

	uint8_t *buf = calloc(1, (size_t)blob_size);
	if (!buf) {
		printf("  calloc failed\n");
		return;
	}
	req.buffer = (uint64_t)(uintptr_t)buf;
	req.size = (uint32_t)blob_size;
	req.flags = 0;

	int ret = ioctl(fd, KBASE_IOCTL_GET_GPUPROPS, &req);
	if (ret < 0) {
		printf("  GET_GPUPROPS fetch FAILED: ret=%d errno=%d (%s)\n",
		       ret, errno, strerror(errno));
		free(buf);
		return;
	}

	size_t off = 0;
	while (off + 4 <= (size_t)blob_size) {
		uint32_t hdr;
		memcpy(&hdr, buf + off, 4);
		off += 4;
		uint32_t key = hdr >> 2;
		uint32_t sz_code = hdr & 3u;
		size_t vlen = (size_t)1u << sz_code;
		if (off + vlen > (size_t)blob_size)
			break;

		uint64_t val = 0;
		memcpy(&val, buf + off, vlen);
		off += vlen;

		const char *name = gpuprop_name(key);
		if (name) {
			printf("  [%3u] %-34s = 0x%016" PRIx64 " (%" PRIu64 ")\n",
			       key, name, val, val);
		} else {
			printf("  [%3u] KEY_%-30u = 0x%016" PRIx64 " (%" PRIu64 ")\n",
			       key, key, val, val);
		}

		switch (key) {
		case KBASE_GPUPROP_RAW_GPU_ID: out->raw_gpu_id = val; break;
		case KBASE_GPUPROP_RAW_SHADER_PRESENT: out->shader_present = val; break;
		case KBASE_GPUPROP_RAW_TILER_PRESENT: out->tiler_present = val; break;
		case KBASE_GPUPROP_RAW_L2_PRESENT: out->l2_present = val; break;
		case KBASE_GPUPROP_RAW_GPU_FEATURES: out->gpu_features = val; break;
		case KBASE_GPUPROP_RAW_CORE_FEATURES: out->core_features = val; break;
		case KBASE_GPUPROP_RAW_TEXTURE_FEATURES_0: out->tex_feat[0] = (uint32_t)val; break;
		case KBASE_GPUPROP_RAW_TEXTURE_FEATURES_1: out->tex_feat[1] = (uint32_t)val; break;
		case KBASE_GPUPROP_RAW_TEXTURE_FEATURES_2: out->tex_feat[2] = (uint32_t)val; break;
		case KBASE_GPUPROP_RAW_TEXTURE_FEATURES_3: out->tex_feat[3] = (uint32_t)val; break;
		default: break;
		}
	}

	/* Decode GPU_ID (supports both legacy 32-bit and 5th-gen 64-bit ARCH_ID) */
	printf("\n  --- Decoded Mali GPU_ID Summary ---\n");
	if (out->raw_gpu_id > 0xffffffffULL) {
		uint32_t arch_major = (out->raw_gpu_id >> 56) & 0xff;
		uint32_t arch_minor = (out->raw_gpu_id >> 48) & 0xff;
		uint32_t arch_rev   = (out->raw_gpu_id >> 40) & 0xff;
		uint32_t prod_major = (out->raw_gpu_id >> 36) & 0xf;
		uint32_t ver_major  = (out->raw_gpu_id >> 12) & 0xf;
		uint32_t ver_minor  = (out->raw_gpu_id >> 4) & 0xff;
		uint32_t ver_status = out->raw_gpu_id & 0xf;
		printf("  Format: 64-bit GPU_ID = 0x%016" PRIx64 "\n", out->raw_gpu_id);
		printf("  arch=%u.%u.%u prod_major=%u rev=r%up%u status=%u\n",
		       arch_major, arch_minor, arch_rev, prod_major,
		       ver_major, ver_minor, ver_status);
	} else {
		uint32_t id = (uint32_t)out->raw_gpu_id;
		uint32_t arch_major = (id >> 28) & 0xf;
		uint32_t arch_minor = (id >> 24) & 0xf;
		uint32_t arch_rev   = (id >> 20) & 0xf;
		uint32_t prod_major = (id >> 16) & 0xf;
		uint32_t ver_major  = (id >> 12) & 0xf;
		uint32_t ver_minor  = (id >> 4) & 0xff;
		uint32_t ver_status = id & 0xf;
		printf("  Format: 32-bit GPU_ID = 0x%08x\n", id);
		printf("  arch=%u.%u.%u prod_major=%u rev=r%up%u status=%u\n",
		       arch_major, arch_minor, arch_rev, prod_major,
		       ver_major, ver_minor, ver_status);
	}
	printf("  shader_present_mask = 0x%" PRIx64 " (popcount=%d cores)\n",
	       out->shader_present, __builtin_popcountll(out->shader_present));
	printf("  core_features       = 0x%" PRIx64 " (gpu_variant=%u)\n",
	       out->core_features, (unsigned)(out->core_features & 0xf));
	printf("  gpu_features        = 0x%" PRIx64 " (ray_intersection=%s)\n",
	       out->gpu_features, (out->gpu_features & (1ULL << 2)) ? "YES" : "NO");
	printf("  texture_features    = [0x%08x, 0x%08x, 0x%08x, 0x%08x]\n",
	       out->tex_feat[0], out->tex_feat[1], out->tex_feat[2], out->tex_feat[3]);

	free(buf);
}

static void probe_csf_and_memory(int fd, long page_size, const struct gpu_summary *gpu)
{
	print_section("4. CSF GLOBAL INTERFACE & IOCTL LAYOUT PROBING");

	/* CS_GET_GLB_IFACE */
	union kbase_ioctl_cs_get_glb_iface glb = {0};
	if (ioctl(fd, KBASE_IOCTL_CS_GET_GLB_IFACE, &glb) == 0) {
		printf("  CS_GET_GLB_IFACE                 = OK\n");
		printf("    glb_version                    = 0x%08x (%u.%u.%u)\n",
		       glb.out.glb_version,
		       (glb.out.glb_version >> 24) & 0xff,
		       (glb.out.glb_version >> 16) & 0xff,
		       glb.out.glb_version & 0xffff);
		printf("    features                       = 0x%08x\n", glb.out.features);
		printf("    group_num                      = %u\n", glb.out.group_num);
		printf("    total_stream_num               = %u\n", glb.out.total_stream_num);
		printf("    prfcnt_size                    = 0x%08x\n", glb.out.prfcnt_size);
		printf("    instr_features                 = 0x%08x\n", glb.out.instr_features);
	} else {
		printf("  CS_GET_GLB_IFACE                 = FAILED (%d: %s)\n", errno, strerror(errno));
	}

	/* USER_REG_PAGE mmap */
	void *reg_page = mmap(NULL, (size_t)page_size, PROT_READ, MAP_SHARED,
	                      fd, (off_t)BASEP_MEM_CSF_USER_REG_PAGE_HANDLE);
	if (reg_page != MAP_FAILED) {
		uint32_t latest_flush = *(volatile uint32_t *)reg_page;
		printf("  USER_REG_PAGE mmap               = OK (latest_flush=0x%08x)\n", latest_flush);
		munmap(reg_page, (size_t)page_size);
	} else {
		printf("  USER_REG_PAGE mmap               = FAILED (%d: %s)\n", errno, strerror(errno));
	}

	/* GET_CPU_GPU_TIMEINFO */
	union kbase_ioctl_get_cpu_gpu_timeinfo ti = {0};
	ti.in.request_flags = BASE_TIMEINFO_MONOTONIC_FLAG |
	                      BASE_TIMEINFO_TIMESTAMP_FLAG |
	                      BASE_TIMEINFO_CYCLE_COUNTER_FLAG;
	if (ioctl(fd, KBASE_IOCTL_GET_CPU_GPU_TIMEINFO, &ti) == 0) {
		printf("  GET_CPU_GPU_TIMEINFO             = OK (sec=%" PRIu64 " nsec=%u ts=%" PRIu64 " cyc=%" PRIu64 ")\n",
		       (uint64_t)ti.out.sec, ti.out.nsec,
		       (uint64_t)ti.out.timestamp, (uint64_t)ti.out.cycle_counter);
	} else {
		printf("  GET_CPU_GPU_TIMEINFO             = FAILED (%d: %s)\n", errno, strerror(errno));
	}

	/* MEM_EXEC_INIT */
	struct kbase_ioctl_mem_exec_init exec_init = { .va_pages = 16384 };
	if (ioctl(fd, KBASE_IOCTL_MEM_EXEC_INIT, &exec_init) == 0) {
		printf("  MEM_EXEC_INIT (64 MiB)           = OK\n");
	} else {
		printf("  MEM_EXEC_INIT                    = %d (%s) [OK if auto-init in uAPI >= 1.9]\n",
		       errno, strerror(errno));
	}

	/* MEM_ALLOC (SAME_VA) + mmap */
	union kbase_ioctl_mem_alloc ma = {0};
	ma.in.va_pages = 4;
	ma.in.commit_pages = 4;
	ma.in.flags = BASE_MEM_PROT_CPU_RD | BASE_MEM_PROT_CPU_WR |
	              BASE_MEM_PROT_GPU_RD | BASE_MEM_PROT_GPU_WR |
	              BASE_MEM_COHERENT_LOCAL | BASE_MEM_CACHED_CPU |
	              BASE_MEM_SAME_VA;
	if (ioctl(fd, KBASE_IOCTL_MEM_ALLOC, &ma) == 0) {
		printf("  MEM_ALLOC (SAME_VA, 4 pages)     = OK (cookie/va=0x%" PRIx64 ", out_flags=0x%" PRIx64 ")\n",
		       (uint64_t)ma.out.gpu_va, (uint64_t)ma.out.flags);
		void *ptr = mmap(NULL, 4 * 4096, PROT_READ | PROT_WRITE, MAP_SHARED,
		                 fd, (off_t)ma.out.gpu_va);
		if (ptr != MAP_FAILED) {
			*(volatile uint32_t *)ptr = 0xdeadbeef;
			printf("    SAME_VA mmap                   = OK (cpu_va=%p, readback=0x%08x)\n",
			       ptr, *(volatile uint32_t *)ptr);
			munmap(ptr, 4 * 4096);
		} else {
			printf("    SAME_VA mmap                   = FAILED (%d: %s)\n", errno, strerror(errno));
			struct kbase_ioctl_mem_free mf = { .gpu_addr = ma.out.gpu_va };
			ioctl(fd, KBASE_IOCTL_MEM_FREE, &mf);
		}
	} else {
		printf("  MEM_ALLOC (SAME_VA)              = FAILED (%d: %s)\n", errno, strerror(errno));
	}

	/* MEM_ALLOC_EX */
	union kbase_ioctl_mem_alloc_ex maex = {0};
	maex.in.va_pages = 4;
	maex.in.commit_pages = 4;
	maex.in.flags = BASE_MEM_PROT_CPU_RD | BASE_MEM_PROT_CPU_WR |
	                BASE_MEM_PROT_GPU_RD | BASE_MEM_PROT_GPU_WR |
	                BASE_MEM_COHERENT_LOCAL | BASE_MEM_SAME_VA;
	if (ioctl(fd, KBASE_IOCTL_MEM_ALLOC_EX, &maex) == 0) {
		printf("  MEM_ALLOC_EX (nr 59, 64B)        = OK (cookie/va=0x%" PRIx64 ")\n",
		       (uint64_t)maex.out.gpu_va);
		void *ptr = mmap(NULL, 4 * 4096, PROT_READ | PROT_WRITE, MAP_SHARED,
		                 fd, (off_t)maex.out.gpu_va);
		if (ptr != MAP_FAILED) {
			munmap(ptr, 4 * 4096);
		} else {
			struct kbase_ioctl_mem_free mf = { .gpu_addr = maex.out.gpu_va };
			ioctl(fd, KBASE_IOCTL_MEM_FREE, &mf);
		}
	} else {
		printf("  MEM_ALLOC_EX (nr 59, 64B)        = FAILED (%d: %s)\n", errno, strerror(errno));
	}

	/* CS_QUEUE_GROUP_CREATE layout probe (1.25 112B -> 1.18 40B -> 1.6 32B) */
	uint64_t mask = gpu->shader_present ? gpu->shader_present : 0xffULL;
	uint64_t tiler_mask = gpu->tiler_present ? gpu->tiler_present : 1ULL;
	uint8_t core_cnt = (uint8_t)(gpu->shader_present ? __builtin_popcountll(gpu->shader_present) : 1);

	{
		union kbase_ioctl_cs_queue_group_create_1_25 csg = {0};
		csg.in.tiler_mask = tiler_mask;
		csg.in.fragment_mask = mask;
		csg.in.compute_mask = mask;
		csg.in.cs_min = 1;
		csg.in.priority = 1;
		csg.in.tiler_max = 1;
		csg.in.fragment_max = core_cnt;
		csg.in.compute_max = core_cnt;
		if (ioctl(fd, KBASE_IOCTL_CS_QUEUE_GROUP_CREATE_1_25, &csg) == 0) {
			printf("  CS_QUEUE_GROUP_CREATE (1.25/112B)= OK (handle=%u uid=%u)\n",
			       csg.out.group_handle, csg.out.group_uid);
			struct kbase_ioctl_cs_queue_group_term term = { .group_handle = csg.out.group_handle };
			ioctl(fd, KBASE_IOCTL_CS_QUEUE_GROUP_TERMINATE, &term);
		} else {
			printf("  CS_QUEUE_GROUP_CREATE (1.25/112B)= FAILED (%d: %s)\n", errno, strerror(errno));
		}
	}
	{
		union kbase_ioctl_cs_queue_group_create_1_18 csg = {0};
		csg.in.tiler_mask = tiler_mask;
		csg.in.fragment_mask = mask;
		csg.in.compute_mask = mask;
		csg.in.cs_min = 1;
		csg.in.priority = 1;
		csg.in.tiler_max = 1;
		csg.in.fragment_max = core_cnt;
		csg.in.compute_max = core_cnt;
		if (ioctl(fd, KBASE_IOCTL_CS_QUEUE_GROUP_CREATE_1_18, &csg) == 0) {
			printf("  CS_QUEUE_GROUP_CREATE (1.18/40B) = OK (handle=%u uid=%u)\n",
			       csg.out.group_handle, csg.out.group_uid);
			struct kbase_ioctl_cs_queue_group_term term = { .group_handle = csg.out.group_handle };
			ioctl(fd, KBASE_IOCTL_CS_QUEUE_GROUP_TERMINATE, &term);
		} else {
			printf("  CS_QUEUE_GROUP_CREATE (1.18/40B) = FAILED (%d: %s)\n", errno, strerror(errno));
		}
	}
	{
		union kbase_ioctl_cs_queue_group_create_1_6 csg = {0};
		csg.in.tiler_mask = tiler_mask;
		csg.in.fragment_mask = mask;
		csg.in.compute_mask = mask;
		csg.in.cs_min = 1;
		csg.in.priority = 1;
		csg.in.tiler_max = 1;
		csg.in.fragment_max = core_cnt;
		csg.in.compute_max = core_cnt;
		if (ioctl(fd, KBASE_IOCTL_CS_QUEUE_GROUP_CREATE_1_6, &csg) == 0) {
			printf("  CS_QUEUE_GROUP_CREATE (1.6/32B)  = OK (handle=%u uid=%u)\n",
			       csg.out.group_handle, csg.out.group_uid);
			struct kbase_ioctl_cs_queue_group_term term = { .group_handle = csg.out.group_handle };
			ioctl(fd, KBASE_IOCTL_CS_QUEUE_GROUP_TERMINATE, &term);
		} else {
			printf("  CS_QUEUE_GROUP_CREATE (1.6/32B)  = FAILED (%d: %s)\n", errno, strerror(errno));
		}
	}

	/* CS_TILER_HEAP_INIT layout probe (1.14 24B vs 1.13 16B) */
	{
		union kbase_ioctl_cs_tiler_heap_init_1_14 th = {0};
		th.in.chunk_size = 2 * 1024 * 1024;
		th.in.initial_chunks = 2;
		th.in.max_chunks = 8;
		th.in.target_in_flight = 4;
		th.in.group_id = 0;
		th.in.buf_desc_va = 0;
		if (ioctl(fd, KBASE_IOCTL_CS_TILER_HEAP_INIT_1_14, &th) == 0) {
			printf("  CS_TILER_HEAP_INIT (1.14/24B)    = OK (heap_va=0x%" PRIx64 " first_chunk=0x%" PRIx64 ")\n",
			       (uint64_t)th.out.gpu_heap_va, (uint64_t)th.out.first_chunk_va);
			struct kbase_ioctl_cs_tiler_heap_term term = { .gpu_heap_va = th.out.gpu_heap_va };
			ioctl(fd, KBASE_IOCTL_CS_TILER_HEAP_TERM, &term);
		} else {
			printf("  CS_TILER_HEAP_INIT (1.14/24B)    = FAILED (%d: %s)\n", errno, strerror(errno));
		}
	}
	{
		union kbase_ioctl_cs_tiler_heap_init_1_13 th = {0};
		th.in.chunk_size = 2 * 1024 * 1024;
		th.in.initial_chunks = 2;
		th.in.max_chunks = 8;
		th.in.target_in_flight = 4;
		th.in.group_id = 0;
		if (ioctl(fd, KBASE_IOCTL_CS_TILER_HEAP_INIT_1_13, &th) == 0) {
			printf("  CS_TILER_HEAP_INIT (1.13/16B)    = OK (heap_va=0x%" PRIx64 " first_chunk=0x%" PRIx64 ")\n",
			       (uint64_t)th.out.gpu_heap_va, (uint64_t)th.out.first_chunk_va);
			struct kbase_ioctl_cs_tiler_heap_term term = { .gpu_heap_va = th.out.gpu_heap_va };
			ioctl(fd, KBASE_IOCTL_CS_TILER_HEAP_TERM, &term);
		} else {
			printf("  CS_TILER_HEAP_INIT (1.13/16B)    = FAILED (%d: %s)\n", errno, strerror(errno));
		}
	}

	/* KCPU_QUEUE_CREATE (needed for sync_file fences in Android WSI) */
	struct kbase_ioctl_kcpu_queue_new kcpu = {0};
	if (ioctl(fd, KBASE_IOCTL_KCPU_QUEUE_CREATE, &kcpu) == 0) {
		printf("  KCPU_QUEUE_CREATE                = OK (id=%u)\n", kcpu.id);
		struct kbase_ioctl_kcpu_queue_delete del = { .id = kcpu.id };
		ioctl(fd, KBASE_IOCTL_KCPU_QUEUE_DELETE, &del);
	} else {
		printf("  KCPU_QUEUE_CREATE                = FAILED (%d: %s)\n", errno, strerror(errno));
	}
}

static void scan_vendor_libs(const char *dir_path)
{
	DIR *d = opendir(dir_path);
	if (!d)
		return;
	struct dirent *de;
	while ((de = readdir(d)) != NULL) {
		if (strstr(de->d_name, "gralloc") ||
		    strstr(de->d_name, "mapper") ||
		    strstr(de->d_name, "vulkan") ||
		    strstr(de->d_name, "mali") ||
		    strstr(de->d_name, "GLES")) {
			printf("  lib: %s/%s\n", dir_path, de->d_name);
		}
	}
	closedir(d);
}

static void probe_ahb_and_dmabuf_import(int kbase_fd)
{
	print_section("5. ANDROID GRALLOC / AHB / DMA-BUF MEM_IMPORT PROBE");

	scan_vendor_libs("/vendor/lib64");
	scan_vendor_libs("/vendor/lib64/hw");
	scan_vendor_libs("/vendor/lib64/egl");
	scan_vendor_libs("/system/lib64");

	void *libandroid = dlopen("libandroid.so", RTLD_NOW);
	if (!libandroid) {
		printf("  dlopen(libandroid.so) FAILED: %s\n", dlerror());
		return;
	}
	void *libnw = dlopen("libnativewindow.so", RTLD_NOW);

	pfn_AHB_allocate fn_alloc = (pfn_AHB_allocate)dlsym(libandroid, "AHardwareBuffer_allocate");
	pfn_AHB_release fn_release = (pfn_AHB_release)dlsym(libandroid, "AHardwareBuffer_release");
	pfn_AHB_describe fn_describe = (pfn_AHB_describe)dlsym(libandroid, "AHardwareBuffer_describe");
	pfn_AHB_getNativeHandle fn_handle = NULL;
	if (libnw)
		fn_handle = (pfn_AHB_getNativeHandle)dlsym(libnw, "AHardwareBuffer_getNativeHandle");
	if (!fn_handle)
		fn_handle = (pfn_AHB_getNativeHandle)dlsym(libandroid, "AHardwareBuffer_getNativeHandle");

	if (!fn_alloc || !fn_release || !fn_describe || !fn_handle) {
		printf("  AHardwareBuffer symbols missing (alloc=%p rel=%p desc=%p handle=%p)\n",
		       (void *)fn_alloc, (void *)fn_release, (void *)fn_describe, (void *)fn_handle);
		return;
	}

	const struct {
		const char *label;
		uint64_t usage;
	} cases[] = {
		{
			"CPU+GPU (linear candidate)",
			AHARDWAREBUFFER_USAGE_CPU_READ_OFTEN |
			AHARDWAREBUFFER_USAGE_CPU_WRITE_OFTEN |
			AHARDWAREBUFFER_USAGE_GPU_SAMPLED_IMAGE |
			AHARDWAREBUFFER_USAGE_GPU_FRAMEBUFFER,
		},
		{
			"GPU+COMPOSER (swapchain / AFBC candidate)",
			AHARDWAREBUFFER_USAGE_GPU_SAMPLED_IMAGE |
			AHARDWAREBUFFER_USAGE_GPU_FRAMEBUFFER |
			AHARDWAREBUFFER_USAGE_COMPOSER_OVERLAY,
		},
	};

	for (size_t c = 0; c < sizeof(cases) / sizeof(cases[0]); c++) {
		printf("\n  --- AHB Case %zu: %s ---\n", c, cases[c].label);
		AHardwareBuffer_Desc_Compat desc = {
			.width = 256,
			.height = 128,
			.layers = 1,
			.format = AHARDWAREBUFFER_FORMAT_R8G8B8A8_UNORM,
			.usage = cases[c].usage,
		};
		AHardwareBuffer *ahb = NULL;
		int rc = fn_alloc(&desc, &ahb);
		if (rc != 0 || !ahb) {
			printf("  AHardwareBuffer_allocate FAILED: rc=%d\n", rc);
			continue;
		}
		AHardwareBuffer_Desc_Compat actual = {0};
		fn_describe(ahb, &actual);
		printf("  described: %ux%u layers=%u fmt=%u stride=%u usage=0x%" PRIx64 "\n",
		       actual.width, actual.height, actual.layers,
		       actual.format, actual.stride, actual.usage);

		const native_handle_compat *nh = fn_handle(ahb);
		if (!nh) {
			printf("  AHardwareBuffer_getNativeHandle returned NULL\n");
			fn_release(ahb);
			continue;
		}
		printf("  native_handle: version=%d numFds=%d numInts=%d\n",
		       nh->version, nh->numFds, nh->numInts);

		for (int i = 0; i < nh->numFds; i++) {
			int fd = nh->data[i];
			off_t sz = (fd >= 0) ? lseek(fd, 0, SEEK_END) : -1;
			printf("    fd[%d] = %d (lseek SEEK_END = %lld bytes)\n",
			       i, fd, (long long)sz);

			if (kbase_fd >= 0 && fd >= 0 && sz > 0) {
				int import_fd = fd;
				union kbase_ioctl_mem_import imp = {0};
				imp.in.flags = BASE_MEM_PROT_GPU_RD | BASE_MEM_PROT_GPU_WR |
				               BASE_MEM_IMPORT_SHARED;
				imp.in.phandle = (uint64_t)(uintptr_t)&import_fd;
				imp.in.type = BASE_MEM_IMPORT_TYPE_UMM;
				if (ioctl(kbase_fd, KBASE_IOCTL_MEM_IMPORT, &imp) == 0) {
					printf("      KBASE_IOCTL_MEM_IMPORT(UMM) = OK (gpu_va=0x%" PRIx64 " va_pages=%" PRIu64 " out_flags=0x%" PRIx64 ")\n",
					       (uint64_t)imp.out.gpu_va,
					       (uint64_t)imp.out.va_pages,
					       (uint64_t)imp.out.flags);
					struct kbase_ioctl_mem_free mf = { .gpu_addr = imp.out.gpu_va };
					ioctl(kbase_fd, KBASE_IOCTL_MEM_FREE, &mf);
				} else {
					printf("      KBASE_IOCTL_MEM_IMPORT(UMM) = FAILED (%d: %s)\n",
					       errno, strerror(errno));
				}
			}
		}

		printf("    ints (hex):");
		int max_dump = nh->numInts < 64 ? nh->numInts : 64;
		for (int i = 0; i < max_dump; i++) {
			if (i % 8 == 0)
				printf("\n      [%02d]:", i);
			printf(" 0x%08x", (uint32_t)nh->data[nh->numFds + i]);
		}
		printf("\n");

		fn_release(ahb);
	}
}

int kbase_probe_run(void)
{
	long page_size = sysconf(_SC_PAGESIZE);
	if (page_size <= 0)
		page_size = 4096;

	printf("PANVK-G720 kbase-probe v0.1.0\n");
	probe_system_info(page_size);

	print_section("2. /dev/mali0 HANDSHAKE (mali_kbase CSF)");
	int fd = open("/dev/mali0", O_RDWR | O_CLOEXEC);
	if (fd < 0) {
		printf("  open(\"/dev/mali0\", O_RDWR) FAILED: %d (%s)\n", errno, strerror(errno));
		probe_ahb_and_dmabuf_import(-1);
		fflush(stdout);
		return 1;
	}
	printf("  open(\"/dev/mali0\", O_RDWR)       = OK (fd=%d)\n", fd);

	struct kbase_ioctl_version_check vc = { .major = 1, .minor = 0 };
	if (ioctl(fd, KBASE_IOCTL_VERSION_CHECK_CSF, &vc) == 0) {
		printf("  VERSION_CHECK_CSF (nr 52)        = OK (uAPI %u.%u)\n", vc.major, vc.minor);
	} else {
		printf("  VERSION_CHECK_CSF (nr 52)        = FAILED (%d: %s)\n", errno, strerror(errno));
		struct kbase_ioctl_version_check vc_jm = { .major = 11, .minor = 0 };
		if (ioctl(fd, KBASE_IOCTL_VERSION_CHECK_JM, &vc_jm) == 0) {
			printf("  VERSION_CHECK_JM (nr 0)          = OK (uAPI %u.%u) [NOT CSF!]\n",
			       vc_jm.major, vc_jm.minor);
		}
		close(fd);
		fflush(stdout);
		return 1;
	}

	struct kbase_ioctl_set_flags sf = { .create_flags = 0 };
	if (ioctl(fd, KBASE_IOCTL_SET_FLAGS, &sf) == 0) {
		printf("  SET_FLAGS (0)                    = OK\n");
	} else {
		printf("  SET_FLAGS (0)                    = FAILED (%d: %s)\n", errno, strerror(errno));
		close(fd);
		fflush(stdout);
		return 1;
	}

	void *tracking = mmap(NULL, (size_t)page_size, PROT_NONE, MAP_SHARED,
	                      fd, (off_t)BASE_MEM_MAP_TRACKING_HANDLE);
	if (tracking != MAP_FAILED) {
		printf("  TRACKING_PAGE mmap               = OK (%p)\n", tracking);
	} else {
		printf("  TRACKING_PAGE mmap               = FAILED (%d: %s)\n", errno, strerror(errno));
	}

	struct gpu_summary gpu;
	probe_gpuprops(fd, &gpu);
	probe_csf_and_memory(fd, page_size, &gpu);
	probe_ahb_and_dmabuf_import(fd);

	if (tracking != MAP_FAILED)
		munmap(tracking, (size_t)page_size);
	close(fd);

	printf("\n================================================================\n");
	printf("  PROBE COMPLETE — share this output to unlock Phase 2!\n");
	printf("================================================================\n");
	fflush(stdout);
	return 0;
}

#ifndef KBASE_PROBE_NO_MAIN
int main(void)
{
	return kbase_probe_run();
}
#endif
