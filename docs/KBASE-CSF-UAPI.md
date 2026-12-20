# Referência Técnica — `mali_kbase` CSF UAPI para Mali-G720 (`v12`)

Este documento resume os contratos da interface kernel-userspace (`mali_kbase` `/dev/mali0`, frontend CSF) utilizados no planejamento das **Fases 1–4** do projeto `PANVK-G720`.

## 1. Sequência Obrigatória de Handshake (`/dev/mali0`)

Qualquer `ioctl` emitido antes do handshake completo retorna `-EPERM`:

1. `open("/dev/mali0", O_RDWR | O_CLOEXEC)`
2. `KBASE_IOCTL_VERSION_CHECK_CSF` (`_IOWR(0x80, 52, struct kbase_ioctl_version_check)`)
   - Retorna `major.minor` da CSF UAPI (ex.: `1.21`, `1.25+`).
   - *Nota:* `nr 0` é reservado para GPUs JM (`arch <= 9`) e retorna `-EPERM` em GPUs CSF (`arch >= 10`).
3. `KBASE_IOCTL_SET_FLAGS` (`_IOW(0x80, 1, struct kbase_ioctl_set_flags)`) com `create_flags = 0`.
4. `mmap(NULL, page_size, PROT_NONE, MAP_SHARED, fd, BASE_MEM_MAP_TRACKING_HANDLE)` onde `BASE_MEM_MAP_TRACKING_HANDLE = 3ULL << 12`.
5. `KBASE_IOCTL_MEM_EXEC_INIT` (`nr 38`) — necessário em clientes 64-bit antes de alocações executáveis (`BASE_MEM_PROT_GPU_EX`), podendo retornar `-EEXIST`/`-EINVAL` se já auto-inicializado na UAPI `>= 1.9`.

## 2. Modelo de Memória (`SAME_VA` vs `EXEC_VA` vs `UMM` Import)

- **BOs normais (dados, buffers, imagens, descriptors):** em clientes 64-bit, o kernel exige `BASE_MEM_SAME_VA`. `KBASE_IOCTL_MEM_ALLOC` (`nr 5`) ou `MEM_ALLOC_EX` (`nr 59`) retorna um *cookie* em `out.gpu_va`; o `mmap()` no fd `/dev/mali0` nesse offset cria o mapeamento onde **CPU VA == GPU VA**. A liberação ocorre no `munmap()` (*free-on-close*).
- **BOs executáveis (shaders Valhall / 5th Gen):** alocados na zona `EXEC_VA` (`BASE_MEM_PROT_GPU_EX`), retornam um GPU VA real que também serve como offset para `mmap()`.
- **Importação `dma-buf` (`AHardwareBuffer` / Android WSI):** `KBASE_IOCTL_MEM_IMPORT` (`nr 22`) com `type = BASE_MEM_IMPORT_TYPE_UMM (2)` e `phandle = (uintptr_t)&dma_buf_fd`.
  - **Ponto de atenção MediaTek:** em implementações Gralloc MediaTek, o `dma-buf` FD em `native_handle_t` nem sempre está em `data[0]`. O driver deve inspecionar os FDs (ex.: `lseek(fd, 0, SEEK_END)`) para localizar o FD de buffer real, e sincronizar cache (`KBASE_IOCTL_MEM_SYNC`) antes do submit/present quando não-coerente.

## 3. Evolução de Structs CSF (Sondados na Fase 1)

| `ioctl` | Versão UAPI | Nr | Tamanho | Observação |
| :--- | :---: | :---: | :---: | :--- |
| `CS_QUEUE_GROUP_CREATE_1_6` | `>= 1.6` | `42` | 32 B | Layout base sem `csi_handlers`/`dvs_buf` |
| `CS_QUEUE_GROUP_CREATE_1_18` | `>= 1.18` | `58` | 40 B | Adiciona `csi_handlers` e `dvs_buf` |
| `CS_QUEUE_GROUP_CREATE_1_25` | `>= 1.25` | `58` | 112 B | Adiciona `neural_mask`/`comp_pri_*` + tail reservado |
| `CS_TILER_HEAP_INIT_1_13` | `<= 1.13` | `48` | 16 B | Sem `buf_desc_va` |
| `CS_TILER_HEAP_INIT_1_14` | `>= 1.14` | `48` | 24 B | Adiciona `buf_desc_va` |
| `KCPU_QUEUE_CREATE` | CSF | `45` | 8 B | Base para fences `sync_file` no Android WSI |
| `GET_CPU_GPU_TIMEINFO` | `>= 1.13` | `50` | 32 B | Correlação CPU/GPU para `VkQueryPool` timestamps |

## 4. Peculiaridades Específicas da Mali-G720 (`v12`) sobre `mali_kbase`

1. **128 Registradores CS:** a arquitetura 5th Gen (`v12+`) utiliza 128 registradores no Command Stream (diferente dos 96 da `v10`/`v11`).
2. **Tiler Heap OOM no `mali_kbase`:** o kernel valida os contadores de heap (`vt_start`, `vt_end`, `frag_end`) a cada requisição de crescimento e encerra o CSG com `EINVAL` se detectar inconsistência cruzada entre CSGs. Por isso, no backend kbase deve-se emitir apenas `VERTEX_TILER_STARTED` e usar renovação de heap com múltiplos slots aposentados em voo (evitando `0xc0` faults por destruição prematura de chunk list).
3. **Alinhamento e Page Size (Android 15/16):** nunca hardcodar `4096` no `pan_kmod_kbase`; usar `sysconf(_SC_PAGESIZE)` para mapeamentos CPU e o page size do MMU GPU reportado pelo kbase para páginas VA da GPU.
