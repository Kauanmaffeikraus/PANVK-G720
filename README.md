# PANVK-G720

Driver Vulkan open-source baseado em **Mesa PanVK** voltado para **Arm Mali-G720 MC8** (arquitetura 5th Gen / `v12`, frontend CSF) sobre o driver de kernel Android proprietário **`mali_kbase` (`/dev/mali0`)**, com dispositivo de referência **POCO X8 Pro** (**MediaTek Dimensity 8500-Ultra / MT6899**, HyperOS 3 / Android 16).

O foco principal é **Android WSI nativo (`ANativeWindow` / `AHardwareBuffer` / `dma-buf`)** e compatibilidade com **emuladores de console e apps Vulkan nativos** distribuídos como pacote **Adrenotools (`.zip`)** *rootless*.

> **Aviso:** Projeto em desenvolvimento ativo. Builds de estágio inicial (Fase 0/1) ainda não contêm o backend `mali_kbase` funcional no Android — acompanhe o progresso nas fases abaixo.

## Estado do Desenvolvimento

| Fase | Descrição | Estado |
| :---: | :--- | :---: |
| **Fase 0** | Scaffold do repositório, pin do Mesa (`26.3.2`), cross-build NDK `aarch64` (16 KB), validador ELF, empacotamento Adrenotools e CI | Concluída |
| **Fase 1** | Ferramenta `tools/kbase-probe` para coletar `GPU_ID`, versão CSF UAPI, layouts `ioctl` e `AHB`/`dma-buf` no POCO X8 Pro real | Pronta para execução no aparelho |
| **Fase 2** | Headers UAPI `mali_kbase` + backend `pan_kmod_kbase` (descoberta `/dev/mali*`, `SAME_VA`, `EXEC_VA`, `MEM_IMPORT`) | Aguardando dump da Fase 1 |
| **Fase 3** | Submissão CSF, gerenciamento seguro de tiler heap, `WAIT64` e `KCPU` fences | Planejada |
| **Fase 4** | Android WSI (`ANB v8`, `AHardwareBuffer`, Gralloc/AIMapper MediaTek, `dma-buf` zero-copy, `sync_file`) | Planejada |
| **Fase 5** | Recursos de emuladores (transcodificação BC1–BC7, GS, Tessellation, XFB, `logicOp`, `robustness2`, `extendedDynamicState3`) | Planejada |
| **Fase 6** | Validação em emuladores reais (PPSSPP, Dolphin, Vita3K, Switch, Cemu), VK-GL-CTS e otimização | Planejada |

## Quickstart (Build Reprodutível em Linux x86_64)

```bash
# 1. Instalar dependências do host e baixar/verificar Android NDK (r29)
./scripts/setup-env.sh

# 2. Baixar commit exato do Mesa fixado em sources.lock
./scripts/fetch-mesa.sh

# 3. Aplicar série de patches do perfil POCO X8 Pro
./scripts/apply-patches.sh --profile poco-x8-pro-g720

# 4. Compilar ferramentas offline do Mesa no host (mesa_clc + panfrost_compile)
./scripts/build-host-tools.sh

# 5. Cross-compilar libvulkan_panfrost.so para Android aarch64 (alinhamento 16 KB)
./scripts/build-android.sh --profile poco-x8-pro-g720

# 6. Validar ELF e gerar pacote Adrenotools (.zip + PROVENANCE.txt)
./scripts/package-adrenotools.sh --profile poco-x8-pro-g720
```

## Fase 1 — Rodando o `kbase-probe` no POCO X8 Pro

```bash
# Compilar o binário Android aarch64
./tools/kbase-probe/build.sh

# Enviar e executar no POCO X8 Pro via ADB (sem root)
adb push dist/kbase-probe/kbase-probe /data/local/tmp/
adb shell chmod +x /data/local/tmp/kbase-probe
adb shell /data/local/tmp/kbase-probe > poco-x8-pro-probe.txt
```

Consulte [tools/kbase-probe/README.md](tools/kbase-probe/README.md) para detalhes sobre cada teste executado e como registrar os resultados em [docs/POCO-X8-PRO-FACTS.md](docs/POCO-X8-PRO-FACTS.md).

## Licenciamento

Veja [LICENSING.md](LICENSING.md). Scaffolding, ferramentas e patches userspace do Mesa são distribuídos sob **MIT**; headers UAPI do kernel `mali_kbase` permanecem isolados sob **`GPL-2.0 WITH Linux-syscall-note`**.
