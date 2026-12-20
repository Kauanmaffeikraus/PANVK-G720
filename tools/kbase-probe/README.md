# `kbase-probe` — Sondagem de Hardware e Kernel (Fase 1)

Ferramenta leve e **não-destrutiva** em C para coletar o fingerprint exato do **POCO X8 Pro** (`MediaTek Dimensity 8500-Ultra` / `Mali-G720 MC8` / HyperOS 3 Android 16) antes de codificar o backend `pan_kmod_kbase` da Fase 2.

## O que ela verifica

1. **Sistema & Permissões:** `uname`, `uid/gid`, tamanho de página CPU (`4 KB` vs `16 KB`), contexto SELinux, propriedades `ro.*`, permissões de `/dev/mali0` e `/dev/dma_heap/system`.
2. **Handshake `mali_kbase` CSF:** `VERSION_CHECK_CSF` (major/minor exato da UAPI), `SET_FLAGS` e `mmap` da tracking page.
3. **Propriedades da GPU (`GET_GPUPROPS`):** `RAW_GPU_ID`, revisão (`r0p1`), variante (`core_features`), máscara dos 8 shader cores (`RAW_SHADER_PRESENT`), suporte a ray intersection, `TEXTURE_FEATURES` (ASTC/ETC2/BCn) e coerência.
4. **Sondagem de Layouts `ioctl`:** testa automaticamente:
   - `CS_GET_GLB_IFACE` e `USER_REG_PAGE`
   - `GET_CPU_GPU_TIMEINFO`
   - `MEM_EXEC_INIT`, `MEM_ALLOC` (`SAME_VA` + `mmap`) e `MEM_ALLOC_EX`
   - `CS_QUEUE_GROUP_CREATE` nos 3 layouts (`1.25 / 112B`, `1.18 / 40B`, `1.6 / 32B`)
   - `CS_TILER_HEAP_INIT` nos 2 layouts (`1.14 / 24B` e `1.13 / 16B`)
   - `KCPU_QUEUE_CREATE` (base para fences `sync_file` do Android WSI)
5. **Android Gralloc / `AHardwareBuffer` / `dma-buf`:** lista bibliotecas Gralloc/AIMapper da MediaTek, aloca 2 `AHardwareBuffer`s (linear e swapchain/composer), faz dump de todos os FDs e inteiros do `native_handle_t` e testa `KBASE_IOCTL_MEM_IMPORT` (`UMM`) direto no `dma-buf`.

## Como compilar e executar

### Opção A — APK Android (sem precisar de PC, testa permissões reais de `untrusted_app`)

```bash
# Compilar e assinar o APK (alinhamento 16 KB, arm64-v8a)
./tools/kbase-probe/android-app/build-apk.sh
```

Instale `dist/kbase-probe/panvk-g720-probe-v0.1.0.apk` no **POCO X8 Pro**, abra o app **PANVK-G720 Probe** e toque em **Copiar** ou **Compartilhar** para enviar o relatório completo.

### Opção B — Binário CLI via ADB (sem root)

```bash
# 1. Compilar para Android aarch64
./tools/kbase-probe/build.sh

# 2. Enviar e rodar no POCO X8 Pro via ADB (sem precisar de root)
adb push dist/kbase-probe/kbase-probe /data/local/tmp/kbase-probe
adb shell chmod +x /data/local/tmp/kbase-probe
adb shell /data/local/tmp/kbase-probe | tee poco-x8-pro-probe.txt
```

Depois, salve o resultado em [docs/POCO-X8-PRO-FACTS.md](../../docs/POCO-X8-PRO-FACTS.md) (ou envie a saída aqui no chat) para destravarmos a **Fase 2** com 100% de precisão!
