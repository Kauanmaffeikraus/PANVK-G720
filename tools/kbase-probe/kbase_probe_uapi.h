/* SPDX-License-Identifier: GPL-2.0 WITH Linux-syscall-note */
/*
 * Minimal ARM Mali kbase CSF UAPI definitions for hardware/kernel probing.
 * Derived from public ARM Limited mali_kbase kernel UAPI headers
 * (mali_kbase_ioctl.h, mali_kbase_csf_ioctl.h, mali_kbase_gpuprops.h).
 *
 * Copyright (C) 2010-2023 ARM Limited. All rights reserved.
 */

#ifndef PANVK_G720_KBASE_PROBE_UAPI_H
#define PANVK_G720_KBASE_PROBE_UAPI_H

#include <linux/ioctl.h>
#include <linux/types.h>

#define KBASE_IOCTL_TYPE 0x80

struct kbase_ioctl_version_check {
	__u16 major;
	__u16 minor;
};

#define KBASE_IOCTL_VERSION_CHECK_JM \
	_IOWR(KBASE_IOCTL_TYPE, 0, struct kbase_ioctl_version_check)
#define KBASE_IOCTL_VERSION_CHECK_CSF \
	_IOWR(KBASE_IOCTL_TYPE, 52, struct kbase_ioctl_version_check)

struct kbase_ioctl_set_flags {
	__u32 create_flags;
};
#define KBASE_IOCTL_SET_FLAGS \
	_IOW(KBASE_IOCTL_TYPE, 1, struct kbase_ioctl_set_flags)

struct kbase_ioctl_get_gpuprops {
	__u64 buffer;
	__u32 size;
	__u32 flags;
};
#define KBASE_IOCTL_GET_GPUPROPS \
	_IOW(KBASE_IOCTL_TYPE, 3, struct kbase_ioctl_get_gpuprops)

/* GPU property keys */
#define KBASE_GPUPROP_PRODUCT_ID                    1
#define KBASE_GPUPROP_VERSION_STATUS                2
#define KBASE_GPUPROP_MINOR_REVISION                3
#define KBASE_GPUPROP_MAJOR_REVISION                4
#define KBASE_GPUPROP_GPU_FREQ_KHZ_MAX              6
#define KBASE_GPUPROP_LOG2_PROGRAM_COUNTER_SIZE     8
#define KBASE_GPUPROP_TEXTURE_FEATURES_0            9
#define KBASE_GPUPROP_TEXTURE_FEATURES_1            10
#define KBASE_GPUPROP_TEXTURE_FEATURES_2            11
#define KBASE_GPUPROP_GPU_AVAILABLE_MEMORY_SIZE     12
#define KBASE_GPUPROP_L2_LOG2_LINE_SIZE             13
#define KBASE_GPUPROP_L2_LOG2_CACHE_SIZE            14
#define KBASE_GPUPROP_L2_NUM_L2_SLICES              15
#define KBASE_GPUPROP_TILER_BIN_SIZE_BYTES          16
#define KBASE_GPUPROP_TILER_MAX_ACTIVE_LEVELS       17
#define KBASE_GPUPROP_MAX_THREADS                   18
#define KBASE_GPUPROP_MAX_WORKGROUP_SIZE            19
#define KBASE_GPUPROP_MAX_BARRIER_SIZE              20
#define KBASE_GPUPROP_MAX_REGISTERS                 21
#define KBASE_GPUPROP_RAW_SHADER_PRESENT            25
#define KBASE_GPUPROP_RAW_TILER_PRESENT             26
#define KBASE_GPUPROP_RAW_L2_PRESENT                27
#define KBASE_GPUPROP_RAW_STACK_PRESENT             28
#define KBASE_GPUPROP_RAW_L2_FEATURES               29
#define KBASE_GPUPROP_RAW_CORE_FEATURES             30
#define KBASE_GPUPROP_RAW_MEM_FEATURES              31
#define KBASE_GPUPROP_RAW_MMU_FEATURES              32
#define KBASE_GPUPROP_RAW_AS_PRESENT                33
#define KBASE_GPUPROP_RAW_TILER_FEATURES            51
#define KBASE_GPUPROP_RAW_TEXTURE_FEATURES_0        52
#define KBASE_GPUPROP_RAW_TEXTURE_FEATURES_1        53
#define KBASE_GPUPROP_RAW_TEXTURE_FEATURES_2        54
#define KBASE_GPUPROP_RAW_GPU_ID                    55
#define KBASE_GPUPROP_RAW_THREAD_MAX_THREADS        56
#define KBASE_GPUPROP_RAW_THREAD_MAX_WORKGROUP_SIZE 57
#define KBASE_GPUPROP_RAW_THREAD_MAX_BARRIER_SIZE   58
#define KBASE_GPUPROP_RAW_THREAD_FEATURES           59
#define KBASE_GPUPROP_RAW_COHERENCY_MODE            60
#define KBASE_GPUPROP_COHERENCY_NUM_GROUPS          61
#define KBASE_GPUPROP_COHERENCY_NUM_CORE_GROUPS     62
#define KBASE_GPUPROP_COHERENCY_COHERENCY           63
#define KBASE_GPUPROP_COHERENCY_GROUP_0             64
#define KBASE_GPUPROP_TEXTURE_FEATURES_3            80
#define KBASE_GPUPROP_RAW_TEXTURE_FEATURES_3        81
#define KBASE_GPUPROP_NUM_EXEC_ENGINES              82
#define KBASE_GPUPROP_RAW_THREAD_TLS_ALLOC          83
#define KBASE_GPUPROP_TLS_ALLOC                     84
#define KBASE_GPUPROP_RAW_GPU_FEATURES              85

/* Memory flags */
#define BASE_MEM_PROT_CPU_RD              ((__u64)1 << 0)
#define BASE_MEM_PROT_CPU_WR              ((__u64)1 << 1)
#define BASE_MEM_PROT_GPU_RD              ((__u64)1 << 2)
#define BASE_MEM_PROT_GPU_WR              ((__u64)1 << 3)
#define BASE_MEM_PROT_GPU_EX              ((__u64)1 << 4)
#define BASE_MEM_COHERENT_LOCAL           ((__u64)1 << 11)
#define BASE_MEM_CACHED_CPU               ((__u64)1 << 12)
#define BASE_MEM_SAME_VA                  ((__u64)1 << 13)
#define BASE_MEM_NEED_MMAP                ((__u64)1 << 14)
#define BASE_MEM_IMPORT_SHARED            ((__u64)1 << 18)
#define BASE_MEM_CSF_EVENT                ((__u64)1 << 19)

#define BASE_MEM_MAP_TRACKING_HANDLE        (3ull << 12)
#define BASEP_MEM_CSF_USER_REG_PAGE_HANDLE  (47ull << 12)

union kbase_ioctl_mem_alloc {
	struct {
		__u64 va_pages;
		__u64 commit_pages;
		__u64 extension;
		__u64 flags;
	} in;
	struct {
		__u64 flags;
		__u64 gpu_va;
	} out;
};
#define KBASE_IOCTL_MEM_ALLOC \
	_IOWR(KBASE_IOCTL_TYPE, 5, union kbase_ioctl_mem_alloc)

union kbase_ioctl_mem_alloc_ex {
	struct {
		__u64 va_pages;
		__u64 commit_pages;
		__u64 extension;
		__u64 flags;
		__u64 fixed_address;
		__u64 extra[3];
	} in;
	struct {
		__u64 flags;
		__u64 gpu_va;
	} out;
};
#define KBASE_IOCTL_MEM_ALLOC_EX \
	_IOWR(KBASE_IOCTL_TYPE, 59, union kbase_ioctl_mem_alloc_ex)

struct kbase_ioctl_mem_free {
	__u64 gpu_addr;
};
#define KBASE_IOCTL_MEM_FREE \
	_IOW(KBASE_IOCTL_TYPE, 7, struct kbase_ioctl_mem_free)

union kbase_ioctl_mem_import {
	struct {
		__u64 flags;
		__u64 phandle;
		__u32 type;
		__u32 padding;
	} in;
	struct {
		__u64 flags;
		__u64 gpu_va;
		__u64 va_pages;
	} out;
};
#define KBASE_IOCTL_MEM_IMPORT \
	_IOWR(KBASE_IOCTL_TYPE, 22, union kbase_ioctl_mem_import)

#define BASE_MEM_IMPORT_TYPE_UMM 2

struct kbase_ioctl_mem_exec_init {
	__u64 va_pages;
};
#define KBASE_IOCTL_MEM_EXEC_INIT \
	_IOW(KBASE_IOCTL_TYPE, 38, struct kbase_ioctl_mem_exec_init)

/* CSF Queue Group Create layouts across uAPI versions */
union kbase_ioctl_cs_queue_group_create_1_6 {
	struct {
		__u64 tiler_mask;
		__u64 fragment_mask;
		__u64 compute_mask;
		__u8 cs_min;
		__u8 priority;
		__u8 tiler_max;
		__u8 fragment_max;
		__u8 compute_max;
		__u8 padding[3];
	} in;
	struct {
		__u8 group_handle;
		__u8 padding[3];
		__u32 group_uid;
	} out;
};
#define KBASE_IOCTL_CS_QUEUE_GROUP_CREATE_1_6 \
	_IOWR(KBASE_IOCTL_TYPE, 42, union kbase_ioctl_cs_queue_group_create_1_6)

union kbase_ioctl_cs_queue_group_create_1_18 {
	struct {
		__u64 tiler_mask;
		__u64 fragment_mask;
		__u64 compute_mask;
		__u8 cs_min;
		__u8 priority;
		__u8 tiler_max;
		__u8 fragment_max;
		__u8 compute_max;
		__u8 csi_handlers;
		__u8 padding[2];
		__u64 dvs_buf;
	} in;
	struct {
		__u8 group_handle;
		__u8 padding[3];
		__u32 group_uid;
	} out;
};
#define KBASE_IOCTL_CS_QUEUE_GROUP_CREATE_1_18 \
	_IOWR(KBASE_IOCTL_TYPE, 58, union kbase_ioctl_cs_queue_group_create_1_18)

union kbase_ioctl_cs_queue_group_create_1_25 {
	struct {
		__u64 tiler_mask;
		__u64 fragment_mask;
		__u64 compute_mask;
		__u8 cs_min;
		__u8 priority;
		__u8 tiler_max;
		__u8 fragment_max;
		__u8 compute_max;
		__u8 csi_handlers;
		__u8 neural_max;
		__u8 cs_fault_report_enable;
		__u64 dvs_buf;
		__u64 neural_mask;
		__u8 comp_pri_threshold;
		__u8 comp_pri_ratio;
		__u8 padding[62];
	} in;
	struct {
		__u8 group_handle;
		__u8 padding[3];
		__u32 group_uid;
	} out;
};
#define KBASE_IOCTL_CS_QUEUE_GROUP_CREATE_1_25 \
	_IOWR(KBASE_IOCTL_TYPE, 58, union kbase_ioctl_cs_queue_group_create_1_25)

struct kbase_ioctl_cs_queue_group_term {
	__u8 group_handle;
	__u8 padding[7];
};
#define KBASE_IOCTL_CS_QUEUE_GROUP_TERMINATE \
	_IOW(KBASE_IOCTL_TYPE, 43, struct kbase_ioctl_cs_queue_group_term)

typedef __u8 base_kcpu_queue_id;

struct kbase_ioctl_kcpu_queue_new {
	base_kcpu_queue_id id;
	__u8 padding[7];
};
#define KBASE_IOCTL_KCPU_QUEUE_CREATE \
	_IOR(KBASE_IOCTL_TYPE, 45, struct kbase_ioctl_kcpu_queue_new)

struct kbase_ioctl_kcpu_queue_delete {
	base_kcpu_queue_id id;
	__u8 padding[7];
};
#define KBASE_IOCTL_KCPU_QUEUE_DELETE \
	_IOW(KBASE_IOCTL_TYPE, 46, struct kbase_ioctl_kcpu_queue_delete)

union kbase_ioctl_cs_tiler_heap_init_1_13 {
	struct {
		__u32 chunk_size;
		__u32 initial_chunks;
		__u32 max_chunks;
		__u16 target_in_flight;
		__u8 group_id;
		__u8 padding;
	} in;
	struct {
		__u64 gpu_heap_va;
		__u64 first_chunk_va;
	} out;
};
#define KBASE_IOCTL_CS_TILER_HEAP_INIT_1_13 \
	_IOWR(KBASE_IOCTL_TYPE, 48, union kbase_ioctl_cs_tiler_heap_init_1_13)

union kbase_ioctl_cs_tiler_heap_init_1_14 {
	struct {
		__u32 chunk_size;
		__u32 initial_chunks;
		__u32 max_chunks;
		__u16 target_in_flight;
		__u8 group_id;
		__u8 padding;
		__u64 buf_desc_va;
	} in;
	struct {
		__u64 gpu_heap_va;
		__u64 first_chunk_va;
	} out;
};
#define KBASE_IOCTL_CS_TILER_HEAP_INIT_1_14 \
	_IOWR(KBASE_IOCTL_TYPE, 48, union kbase_ioctl_cs_tiler_heap_init_1_14)

struct kbase_ioctl_cs_tiler_heap_term {
	__u64 gpu_heap_va;
};
#define KBASE_IOCTL_CS_TILER_HEAP_TERM \
	_IOW(KBASE_IOCTL_TYPE, 49, struct kbase_ioctl_cs_tiler_heap_term)

union kbase_ioctl_get_cpu_gpu_timeinfo {
	struct {
		__u32 request_flags;
		__u32 paddings[7];
	} in;
	struct {
		__u64 sec;
		__u32 nsec;
		__u32 padding;
		__u64 timestamp;
		__u64 cycle_counter;
	} out;
};
#define KBASE_IOCTL_GET_CPU_GPU_TIMEINFO \
	_IOWR(KBASE_IOCTL_TYPE, 50, union kbase_ioctl_get_cpu_gpu_timeinfo)

#define BASE_TIMEINFO_MONOTONIC_FLAG     (1u << 0)
#define BASE_TIMEINFO_TIMESTAMP_FLAG     (1u << 1)
#define BASE_TIMEINFO_CYCLE_COUNTER_FLAG (1u << 2)

union kbase_ioctl_cs_get_glb_iface {
	struct {
		__u32 max_group_num;
		__u32 max_total_stream_num;
		__u64 groups_ptr;
		__u64 streams_ptr;
	} in;
	struct {
		__u32 glb_version;
		__u32 features;
		__u32 group_num;
		__u32 prfcnt_size;
		__u32 total_stream_num;
		__u32 instr_features;
	} out;
};
#define KBASE_IOCTL_CS_GET_GLB_IFACE \
	_IOWR(KBASE_IOCTL_TYPE, 51, union kbase_ioctl_cs_get_glb_iface)

#endif /* PANVK_G720_KBASE_PROBE_UAPI_H */
