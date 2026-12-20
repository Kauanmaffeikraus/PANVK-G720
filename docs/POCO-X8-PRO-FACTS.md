# Fatos de Hardware e Kernel — POCO X8 Pro (`MT6899` / Mali-G720 MC8)

> [!NOTE]
> Este documento registra os fatos **medidos diretamente no hardware real** pela ferramenta `tools/kbase-probe` (Fase 1). Nenhum layout de `ioctl` ou `GPU_ID` deve ser assumido sem evidência aqui registrada.

## 1. Identificação do Dispositivo

| Campo | Valor Esperado | Valor Medido (`kbase-probe`) |
| :--- | :--- | :--- |
| Modelo | POCO X8 Pro | _pendente (Fase 1)_ |
| SoC | MediaTek Dimensity 8500-Ultra (`MT6899`) | _pendente_ |
| OS / ROM | HyperOS 3 / Android 16 (API 36) | _pendente_ |
| Kernel (`uname -r`) | Linux 6.6+ aarch64 | _pendente_ |
| Page Size CPU (`_SC_PAGESIZE`) | 4096 ou 16384 | _pendente_ |

## 2. Acesso `/dev/mali0` e Handshake `mali_kbase` CSF

| Verificação | Contexto `adb shell` | Contexto `untrusted_app` (APK) |
| :--- | :--- | :--- |
| `open("/dev/mali0", O_RDWR)` | _pendente_ | _pendente_ |
| `KBASE_IOCTL_VERSION_CHECK_CSF` | _pendente_ | _pendente_ |
| `KBASE_IOCTL_SET_FLAGS` | _pendente_ | _pendente_ |
| Tracking Page `mmap` | _pendente_ | _pendente_ |
| `KBASE_IOCTL_MEM_EXEC_INIT` | _pendente_ | _pendente_ |

## 3. Propriedades da GPU (`KBASE_IOCTL_GET_GPUPROPS`)

| Propriedade | Valor Medido |
| :--- | :--- |
| `GPU_ID` (raw hex) | _pendente_ |
| `ARCH_ID` / `PRODUCT_ID` / `VERSION_STATUS` | _pendente_ |
| `SHADER_PRESENT` (core mask) | _pendente_ |
| `L2_FEATURES` | _pendente_ |
| `TILER_FEATURES` | _pendente_ |
| `MEM_FEATURES` | _pendente_ |
| `MMU_FEATURES` | _pendente_ |
| `THREAD_FEATURES` | _pendente_ |
| `TEXTURE_FEATURES_0..3` | _pendente_ |
| `COHERENCY_FEATURES` / `RAW_COHERENCY_MODE` | _pendente_ |
| `GPU_FEATURES` (ray tracing / etc.) | _pendente_ |

## 4. Sondagem de Layouts `ioctl` CSF e Memória

| `ioctl` | Layout / Resultado | Observação |
| :--- | :--- | :--- |
| `KBASE_IOCTL_MEM_ALLOC` (`SAME_VA`) | _pendente_ | Testar cookie + `mmap` CPU VA == GPU VA |
| `KBASE_IOCTL_MEM_ALLOC_EX` | _pendente_ | Verificar disponibilidade na UAPI |
| `KBASE_IOCTL_CS_QUEUE_GROUP_CREATE` | _pendente_ | Detectar tamanho exato (32B / 40B / 112B+) |
| `KBASE_IOCTL_CS_TILER_HEAP_INIT` | _pendente_ | Detectar 16B legado vs estendido |
| `KBASE_IOCTL_KCPU_QUEUE_CREATE` | _pendente_ | Base para fences `sync_file` no Android WSI |
| `KBASE_IOCTL_GET_CPU_GPU_TIMEINFO` | _pendente_ | Necessário para timestamp queries |
| `KBASE_IOCTL_MEM_IMPORT` (`UMM` / `dma-buf`) | _pendente_ | Testado com `AHardwareBuffer` real |

## 5. Android Gralloc / AIMapper e `dma-buf`

| Item | Valor Medido |
| :--- | :--- |
| `/dev/dma_heap/system` acessível? | _pendente_ |
| Bibliotecas Gralloc / AIMapper MediaTek presentes | _pendente_ |
| `AHardwareBuffer_allocate` (`R8G8B8A8_UNORM`, GPU_SAMPLED + GPU_COLOR_OUTPUT) | _pendente_ |
| FD `dma-buf` extraído de `native_handle_t` | _pendente_ |
| `KBASE_IOCTL_MEM_IMPORT` sobre AHB `dma-buf` | _pendente_ |

## 6. Dump Bruto do `kbase-probe`

_Cole aqui o relatório JSON/texto gerado pelo `kbase-probe` após executar no POCO X8 Pro._
