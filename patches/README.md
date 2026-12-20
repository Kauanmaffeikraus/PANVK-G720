# Famílias de Patches (`patches/`)

Os patches aplicados sobre o commit fixado do Mesa em [sources.lock](../sources.lock) são organizados em famílias ordenadas e independentes, aplicadas sem *fuzz* por [scripts/apply-patches.sh](../scripts/apply-patches.sh):

| Ordem | Diretório | Fase | Escopo |
| :---: | :--- | :---: | :--- |
| 01 | `01-build-android/` | Fase 2 | Opção `-Dpanfrost-kmds=kbase` no Meson e ajustes de build NDK/Android |
| 02 | `02-kbase-uapi/` | Fase 2 | Headers UAPI `mali_kbase` CSF (`GPL-2.0 WITH Linux-syscall-note`), verificados contra o POCO X8 Pro |
| 03 | `03-kmod-kbase-csf/` | Fase 2 | Backend `pan_kmod_kbase.c` (descoberta `/dev/mali*`, `SAME_VA`, `EXEC_VA`, `MEM_IMPORT` dma-buf) |
| 04 | `04-panvk-csf-kbase/` | Fase 3 | Submissão CSF, gerenciamento seguro de tiler heap, `WAIT64` e `KCPU` fences |
| 05 | `05-android-wsi-ahb/` | Fase 4 | `VK_KHR_android_surface`, ANB v8, `AHardwareBuffer`, Gralloc/AIMapper MediaTek e `sync_file` |
| 06 | `06-g720-v12-emulators/` | Fase 5 | Mali-G720 MC8 `r0p1`, 128 registradores CS, transcodificação BCn, GS/Tess/XFB/`logicOp` |

## Convenções

- Cada patch deve ter nome numerado (`0001-descricao-curta.patch`).
- Patches compartilhados com caminhos upstream (`pan_kmod`, `panvk`) não podem quebrar o build padrão com `panfrost,panthor`.
- Sempre valide com `./scripts/apply-patches.sh --check` após atualizar qualquer patch.
