# Fatos de Hardware e Kernel — POCO X8 Pro (`MT6899` / Mali-G720 MC8)

> [!NOTE]
> Todos os valores abaixo foram **medidos diretamente no hardware real** pelo APK `panvk-g720-probe-v0.1.0.apk` em contexto real `untrusted_app` (Fase 1 concluída em 2026-12-20).

## 1. Identificação do Dispositivo

| Campo | Valor Medido (`kbase-probe`) |
| :--- | :--- |
| Modelo | Xiaomi POCO X8 Pro (`2511FPC34G`, codename `klee`) |
| SoC | MediaTek Dimensity 8500-Ultra (`mt6899`) |
| OS / ROM | Android 17 (SDK 37) / HyperOS 4.0 (`OS4.0`) |
| Kernel (`uname -r`) | `Linux 6.6.118-android15-8-gc4127a25dcf3-ab15863337-4k` (`aarch64`) |
| Page Size CPU (`_SC_PAGESIZE`) | **4096 bytes (4 KB)** |
| Contexto SELinux (APK) | `u:r:untrusted_app_34:s0:c123,c258,c512,c768` (`uid=10635`) |
| `/dev/mali0` | `mode=0666 uid=1000 gid=1003` — **acessível sem root!** |
| `/dev/dma_heap/system` | `mode=0444`, `open() = OK` — **acessível sem root!** |

## 2. Acesso `/dev/mali0` e Handshake `mali_kbase` CSF

| Verificação | Contexto `untrusted_app` (APK) |
| :--- | :--- |
| `open("/dev/mali0", O_RDWR)` | **OK** (`fd=159`) |
| `KBASE_IOCTL_VERSION_CHECK_CSF` (nr 52) | **OK** (negociado **CSF uAPI `1.30`** com `{1, 0x7fff}`) |
| `KBASE_IOCTL_SET_FLAGS` (`0`) | **OK** |
| Tracking Page `mmap` (`3ULL << 12`) | **OK** (`0x7624120000`) |
| `KBASE_IOCTL_MEM_EXEC_INIT` (64 MiB) | **OK** |
| `USER_REG_PAGE mmap` (`47ULL << 12`) | **OK** (`latest_flush=0x00000083`) |

## 3. Propriedades da GPU (`KBASE_IOCTL_GET_GPUPROPS` — 749 bytes)

| Propriedade | Valor Medido | Interpretação |
| :--- | :--- | :--- |
| `RAW_GPU_ID` | `0x00000000c8700010` | `arch=12.8.7`, `prod_major=0`, **`r0p1`**, casa com `PAN_PROD_ID(12, 8, 0)` |
| `PRODUCT_ID` | `0xc870` | 5th Gen Avalon (`v12`) |
| `RAW_CORE_FEATURES` | `0x50000004` | **`gpu_variant = 4`** (casa diretamente com `pan_model.c` → `Mali-G720 MC8`) |
| `RAW_SHADER_PRESENT` | `0x00550055` | **8 shader cores** (máscara não-contígua: cores 0, 2, 4, 6, 16, 18, 20, 22) |
| `RAW_TILER_PRESENT` | `0x1` | 1 tiler |
| `RAW_L2_PRESENT` | `0x1` (`L2_NUM_L2_SLICES=4`) | 4 slices L2, `L2_LOG2_CACHE_SIZE=19` (512 KB/slice = 2 MiB L2), linha 64 B |
| `RAW_L2_FEATURES` | `0x08130306` | `log2_line_size=6`, `log2_cache_size=19`, bus width 256-bit |
| `RAW_TILER_FEATURES` | `0x00000809` | `bin_size=512 B`, `max_active_levels=8` |
| `RAW_MEM_FEATURES` | `0x00000301` | Coherent core group (`bit 0 = 1`) |
| `RAW_MMU_FEATURES` | `0x00002830` | VA bits = 48 (`0x30`), PA bits = 40 (`0x28`) |
| `RAW_AS_PRESENT` | `0x000000ff` | 8 address spaces |
| `RAW_THREAD_FEATURES` | `0x10010000` | `MAX_THREADS=2048`, `MAX_WORKGROUP_SIZE=1024`, `MAX_REGISTERS=65536`, `TLS_ALLOC=2048` |
| `RAW_TEXTURE_FEATURES_0..3` | `[0xc7fe001e, 0, 0, 0]` | ASTC + ETC2 em hardware; **sem BC1–BC7 em hardware** |
| `RAW_COHERENCY_MODE` | `0x0` | `COHERENCY_COHERENCY=0x301`, `COHERENCY_GROUP_0=0x550055` |
| `RAW_GPU_FEATURES` | `0x0000000f` | Inclui bit `RAY_INTERSECTION` (`bit 2 = 1`) |
| `GPU_FREQ_KHZ_MAX` | `1508000` kHz | 1.508 GHz |
| `GPU_AVAILABLE_MEMORY_SIZE` | `7622746112` bytes | ~7.10 GiB (Vulkan heap relatado: `5492 MiB`) |
| `timestampPeriod` | `76.923 ns` | `cntfrq_el0 = 13 MHz` (64 bits válidos) |

## 4. Sondagem de Layouts `ioctl` CSF e Memória

| `ioctl` | Resultado no POCO X8 Pro | Observação |
| :--- | :--- | :--- |
| `CS_GET_GLB_IFACE` (nr 51) | **OK** | `glb_version=3.6.0`, `features=0x10`, `group_num=8`, `total_stream_num=64`, `cs_regs=128`, `scoreboards=16` (`bits [15:8]` = `0x10`, sem `+1`), `prfcnt_size=0x3a`, `instr_features=0x71` |
| `GET_CPU_GPU_TIMEINFO` (nr 50) | **OK** | Timestamp e cycle counter disponíveis |
| `MEM_ALLOC` (`SAME_VA`, nr 5) | **OK** | Cookie `0x41000`, `out_flags=0x380f` (**nota crítica:** retorna `BASE_MEM_SAME_VA=0x2000` **sem** `BASE_MEM_NEED_MMAP=0x4000`; `mmap()` no cookie é obrigatório para materializar CPU/GPU VA) |
| `MEM_ALLOC_EX` (nr 59, 64B) | **OK** | Disponível |
| `CS_QUEUE_GROUP_CREATE` (1.25 / 112B, nr 58) | **OK** | `handle=0`, `uid=16356` |
| `CS_QUEUE_GROUP_CREATE` (1.18 / 40B, nr 58) | **OK** | `handle=0`, `uid=16357` |
| `CS_QUEUE_GROUP_CREATE` (1.6 / 32B, nr 42) | **OK** | `handle=0`, `uid=16358` |
| `KCPU_QUEUE_CREATE` (nr 45) | **OK** | `id=0` — filas KCPU para fences `sync_file` disponíveis |
| `CS_TILER_HEAP_INIT` (1.14 / 24B) | **OK** na Fase 2 (com uAPI `1.30` + `MEM_JIT_INIT`) | Na sonda v0.1.0 falhava com `ENOMEM (12)` porque `VERSION_CHECK_CSF = 1.0` (`< 1.9`) sem `MEM_JIT_INIT` deixava `CUSTOM_VA_ZONE` vazio. Confirmado funcional no hardware real na Fase 2. |

## 5. Android Gralloc / AIMapper e `dma-buf` (Descoberta Crítica!)

- **Bibliotecas MediaTek detectadas:** `mapper.mediatek.so`, `android.hardware.graphics.mapper@4.0.so`, `libgralloc_extra.so`, `libgralloc_metadata.so`, `libgralloctypes_mtk.so`, `libcom.xiaomi.grallocutils.so`, `arm.mali.platform-V2-ndk.so`.
- **Layout real do `native_handle_t` (`version=12`, `numFds=3`, `numInts=62`):**
  - **`fd[0]`:** NÃO é o `dma-buf` (`lseek SEEK_END = -1`) — é um FD de controle/sync.
  - **`fd[1]`:** **É O `dma-buf` REAL!**
    - Caso linear (`usage=0x333`, `256x128 RGBA8`): `131072` bytes (32 páginas) → **`KBASE_IOCTL_MEM_IMPORT(UMM) = OK`**, `gpu_va=0x41000` (cookie `NEED_MMAP`), `va_pages=32`, `out_flags=0x4500c`.
    - Caso swapchain/composer (`usage=0xb00`, `256x128 RGBA8`): `135168` bytes (33 páginas, AFBC) → **`KBASE_IOCTL_MEM_IMPORT(UMM) = OK`**, `gpu_va=0x41000`, `va_pages=33`, `out_flags=0x4500c`.
  - **`fd[2]`:** buffer de metadados Arm Gralloc4 (`6480` bytes = `0x1950`, refletido em `ints[54]`).
  - **Assinatura Arm Gralloc:** `ints[18] = 0x03141592` (`private_handle_t::sMagic`), `ints[34] = 0x400` (`byte_stride = 1024`), `ints[14] / ints[30]` diferenciam linear (`0x00000001` / `0x0`) de AFBC (`0x0c310001` / `0x0c310000`).
  - **Implicação direta para o Mesa PanVK:**
    1. Em `panvk_android.c` (`panvk_android_import_ahb_memory`) e `vk_android.c`, **nunca** assumir `handle->data[0]` — localizar o FD `dma-buf` real (ex.: `fd[1]` / primeiro FD com `lseek(SEEK_END) > 0` compatível com o tamanho do buffer).
    2. Em `pan_kmod_kbase`, `KBASE_IOCTL_MEM_IMPORT(UMM)` retorna um *cookie* com `BASE_MEM_NEED_MMAP` (`0x4000`), exigindo `mmap()` em `/dev/mali0` nesse cookie para materializar CPU/GPU VA (`SAME_VA`) antes do uso pela GPU!

## 6. Display Engine MT6899 (`OVL`) e Swapchain no Android 17 (Fase 6)

- **Loader Vulkan do Android 14–17 (`libvulkan.so` → `swapchain.cpp::getProducerUsage`):** não chama `vkGetSwapchainGrallocUsage2ANDROID` quando `vkGetPhysicalDeviceImageFormatProperties2` existe; em vez disso consulta `VkAndroidHardwareBufferUsageANDROID` via `vkGetPhysicalDeviceImageFormatProperties2`.
- **Regras de hardware AFBC do OVL MT6899 (`mtk_disp_ovl_exdma.c`):** o display engine exige `AFBC_V1_2` `32×8` com altura alinhada a **8 px** (`ALIGN(height, 8)`) e `body_offset` alinhado a **1024 bytes** (`ALIGN(tiles * 16, 1024)`), enquanto o Mesa padrão usava altura `16 px` e `128 bytes` — causando corrupção cinza na tela física enquanto capturas de tela (compostas pelo RenderEngine GPU) saíam normais.
- **Solução adotada em `v0.5.3-phase6`:**
  1. `panvk_android_adjust_ahb_usage()` (em `panvk_GetPhysicalDeviceImageFormatProperties2`) e `panvk_GetSwapchainGrallocUsage{,2}ANDROID` solicitam `AHARDWAREBUFFER_USAGE_CPU_READ_RARELY` (fallback `CPU_WRITE_RARELY`) por padrão no `mali_kbase`, garantindo swapchain **LINEAR (`mod=0x0`)** para o OVL enquanto todos os render targets internos permanecem em AFBC.
  2. `pan_mod_afbc_init_slice_layout()` e `pan_desc.c` também alinham buffers AFBC `32×8` importados no Android a `8 px` / `1024 bytes` (para `ASurfaceControl` e `PANVK_WSI_AFBC=1`).
- **KCPU `sync_file` (`mali_kbase`):** `kbase_csf_kcpu_queue_enqueue()` exige `nr_commands == 1` por `ioctl` (retorna `-EINVAL` para comandos em lote); enfileirar `CQS_WAIT_OPERATION` e `FENCE_SIGNAL` em dois `ioctl`s individuais sob `kcpu_lock` produz FDs `sync_file` reais de kernel com zero vazamento (`openFDs delta = 0`).

## 7. Wrappers de PC (`dma-heap`, `placed maps`) e Otimizações CSF (Fase 6.1 — `v0.6.0-phase6`)

- **Exportação `DMA_BUF`/`OPAQUE_FD` e `VK_EXT_map_memory_placed` (`0007`):** alocações compartilháveis/exportáveis (`exclusive_vm == NULL`) e `HOST_VISIBLE` com `memoryMapPlaced` ativo usam `/dev/dma_heap/system` (preferindo `-uncached` quando disponível) + `KBASE_IOCTL_MEM_IMPORT(UMM)`, mantendo `dmabuf_fd` duplicado para `vkGetMemoryFdKHR` e `mmap(MAP_FIXED)` (`placed_cpu_addr` separado do `SAME_VA` do kbase). BOs `HOST_COHERENT` em heap cached são sincronizados automaticamente via `DMA_BUF_IOCTL_SYNC` em map/unmap, antes de cada submit e na conclusão do fence GPU.
- **Preservação da cache L2 (2 MiB) + KCPU `FENCE_WAIT` (`0008`):** removido o `CLEAN_AND_INVALIDATE` redundante pós-`cs_call` (o `finish_cs()` já executa `L2=CLEAN, LSC=CLEAN`), reduzindo quedas de hit-rate na L2 em jogos e emuladores; esperas em `sync_file` pendentes são descarregadas de forma assíncrona na fila KCPU (`FENCE_WAIT` + `CQS_SET_OPERATION` no slot 3 -> `SYNC_WAIT64` na GPU).
- **Cache de shaders Android + pool cap:** `disk_cache_os.c` descobre automaticamente `/data/user/<uId>/<pkg>/cache` via `/proc/self/cmdline` e ativa o cache em disco por padrão no Android; `panvk_bo_pool` limita BOs ociosos por command pool a **16 MiB**.
- **ACE-Lite (`PANVK_KBASE_IO_COHERENT=1`):** hook opt-in adicionado para sondagem direta da coerência de sistema (`RAW_COHERENCY_MODE = 0`) no MT6899 antes de ativá-la por padrão.

