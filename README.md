# PANVK-G720

Driver Vulkan **1.4** open-source baseado em **Mesa PanVK (`mesa-26.3.2`)** para **Arm Mali-G720 MC8** (arquitetura 5th Gen / `v12`, frontend CSF) rodando *rootless* diretamente sobre o driver de kernel Android proprietário **`mali_kbase` (`/dev/mali0`)**, validado em hardware real no **POCO X8 Pro** (**MediaTek Dimensity 8500-Ultra / MT6899**, Android 17 / HyperOS 4.0).

Distribuído como pacote **Adrenotools (`.zip`)** *rootless* com **alinhamento ELF de 16 KB** e **zero dependência de blobs proprietários** — pronto para emuladores Android (**ARMSX2**, **Dolphin**, **PPSSPP**, **Eden / Citron**, **Winlator Bionic**, **GameNative**, **GameHub**).

> **Release atual:** **`v0.5.3-phase6`** (`mesa-26.3.2-959338a325+p15`) — **34/34 PASS** na suíte de hardware real no POCO X8 Pro e **renderização limpa a 60 FPS no ARMSX2 3.0** (*Crash Bandicoot* e *Star Wars: Bounty Hunter*).

## Estado do Desenvolvimento

| Fase | Descrição | Estado |
| :---: | :--- | :---: |
| **Fase 0** | Scaffold do repositório, pin do Mesa (`26.3.2`), cross-build NDK `aarch64` (16 KB), validador ELF, empacotamento Adrenotools e CI | Concluída |
| **Fase 1** | APK/binário `tools/kbase-probe` coletando `GPU_ID` (`0xc8700010`), CSF uAPI `1.30`, layouts `ioctl` e `AHB`/`dma-buf` no POCO X8 Pro real | Concluída |
| **Fase 2** | Headers UAPI `mali_kbase` + backend `pan_kmod_kbase` (`/dev/mali0`, `SAME_VA`, `EXEC_VA`, `MEM_IMPORT`, `CSG`, tiler heap) | Concluída (`13/13 PASS`) |
| **Fase 3** | Submissão CSF real (`VERTEX_TILER`, `FRAGMENT`, `COMPUTE`), GPU timestamps, MSAA 4x, texturas e encadeamento de semáforos binários/timeline | Concluída (`18/18 PASS`) |
| **Fase 4** | Android WSI (`VK_ANDROID_native_buffer`, `AHardwareBuffer`, MediaTek Gralloc `fd[1]` + decodificação AFBC `32×8`, `ASurfaceControl` ao vivo) | Concluída (`22/22 PASS`) |
| **Fase 5** | Async CSF pipelining, exportação real de `sync_file` via **KCPU** (`CQS_WAIT_OPERATION` + `FENCE_SIGNAL`), decodificação **GPU BC1–BC7** (Valhall v12) e recursos de emuladores (`logicOp`, `dualSrcBlend`, `depthClamp`, `robustness2`, `nullDescriptor`, `multiDrawIndirect`, `extendedDynamicState3`) | Concluída (`34/34 PASS`) |
| **Fase 6** | Validação e correções em emuladores reais no POCO X8 Pro (swapchain linear Android 14–17 via `GetPhysicalDeviceImageFormatProperties2` + layout AFBC `32×8` 1024B para MediaTek MT6899 OVL) | Em andamento (`v0.5.3-phase6` validado no **ARMSX2 3.0**) |

## Resultados Validados no POCO X8 Pro (`Mali-G720 MC8` / `MT6899`)

- **Vulkan API:** `1.4.363` (`161` device extensions, `ETC2`, `ASTC_LDR`, **`BC1–BC7` via compute GPU**, `logicOp`, `dualSrcBlend`, `depthClamp`, `robustness2`, `nullDescriptor`, `multiDrawIndirect`, `extendedDynamicState3`)
- **Smoke Test `v0.5.2` / `v0.5.3`:** **`34 PASS / 0 FAIL`**, `real KCPU sync_file fd`, `50x AHB churn` com **zero vazamento de FDs (`openFDs delta = 0`)**, `250` frames assíncronos em pipeline (**~4960–7877 FPS**), `BC1–BC7` 100% exato por pixel
- **ARMSX2 3.0 (PS2):** *Crash Bandicoot* (`1920×1344`, **~60 FPS / 100% speed**) e *Star Wars: Bounty Hunter* (`1280×892`, **60 FPS / 100% speed**) renderizando limpos na tela física

## Instalação em Emuladores (Adrenotools)

1. Baixe `PanVK-G720-poco-x8-pro-g720-0.5.3-phase6.zip` na aba **[Releases](https://github.com/Kauanmaffeikraus/PANVK-G720/releases)**.
2. No emulador com suporte a drivers customizados (ex.: **ARMSX2**, **Dolphin**, **Eden/Citron**, **Winlator Bionic**, **GameNative**), vá em **GPU Driver Manager → Install** e selecione o arquivo `.zip`.
3. Selecione **PanVK-G720 (POCO X8 Pro)** como driver ativo e use backend **Vulkan**.

> **Variável de ambiente opcional:** por padrão, o driver usa swapchain **LINEAR** para máxima compatibilidade com o display engine (OVL) do MediaTek MT6899 mantendo todos os render targets internos comprimidos em AFBC. Para testar AFBC `32×8` direto no swapchain, defina `PANVK_WSI_AFBC=1`.

## Quickstart (Build Reprodutível em Linux x86_64)

```bash
# 1. Instalar dependências do host e baixar/verificar Android NDK (r29)
./scripts/setup-env.sh

# 2. Baixar commit exato do Mesa fixado em sources.lock
./scripts/fetch-mesa.sh

# 3. Aplicar série completa de 15 patches do perfil POCO X8 Pro
./scripts/apply-patches.sh --profile poco-x8-pro-g720

# 4. Compilar ferramentas offline do Mesa no host (mesa_clc + panfrost_compile)
./scripts/build-host-tools.sh

# 5. Cross-compilar libvulkan_panfrost.so para Android aarch64 (alinhamento 16 KB)
./scripts/build-android.sh --profile poco-x8-pro-g720

# 6. Validar ELF e gerar pacote Adrenotools (.zip + PROVENANCE.txt)
./scripts/package-adrenotools.sh --profile poco-x8-pro-g720

# 7. (Opcional) Gerar APK assinado de testes em hardware (panvk-smoke)
./tools/panvk-smoke/build-apk.sh --profile poco-x8-pro-g720
```

## Ferramentas e Documentação

- [docs/POCO-X8-PRO-FACTS.md](docs/POCO-X8-PRO-FACTS.md) — fatos de hardware, `ioctl`s CSF, Gralloc MediaTek e display engine MT6899 medidos no aparelho real
- [tools/kbase-probe/README.md](tools/kbase-probe/README.md) — sonda `/dev/mali0` para coletar fatos em novos dispositivos Mali-G720/G715/G925
- [tools/panvk-smoke/](tools/panvk-smoke/) — APK de diagnóstico Vulkan 1.4 end-to-end (Fases 2–6)

## Licenciamento

Veja [LICENSING.md](LICENSING.md). Scaffolding, ferramentas e patches userspace do Mesa são distribuídos sob **MIT**; headers UAPI do kernel `mali_kbase` permanecem isolados sob **`GPL-2.0 WITH Linux-syscall-note`**.
