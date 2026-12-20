# Matriz de Compatibilidade — Emuladores de Console e Apps Vulkan (POCO X8 Pro)

Esta matriz acompanha a validação progressiva do driver `PANVK-G720` no **POCO X8 Pro** (`Mali-G720 MC8`, HyperOS 3 / Android 16) ao longo das Fases 4, 5 e 6.

## Escada de Validação

| Nível | Alvo | Recursos Vulkan Principais Exercitados | Estado |
| :---: | :--- | :--- | :---: |
| 1 | `kbase-probe` | `/dev/mali0`, CSF UAPI, `GPU_ID`, `AHB` + `MEM_IMPORT` | Pendente (Fase 1) |
| 2 | `tests/vulkan-probe` | Compute, Offscreen, MSAA, WSI `ANativeWindow`, BCn, GS, Tess, XFB, `logicOp` | Pendente (Fases 3–5) |
| 3 | **PPSSPP** | Android WSI, swapchain 60/120 Hz, pipelines gráficos básicos | Pendente (Fase 4/6) |
| 4 | **Dolphin** | `logicOp`, `dualSrcBlend`, `depthClamp`, SSBO/bbox, frame pacing | Pendente (Fase 5/6) |
| 5 | **Vita3K / NetherSX2** | Render passes múltiplos, blending complexo, formatos de textura | Pendente (Fase 5/6) |
| 6 | **Eden / Citron / Sudachi (Switch)** | BC1–BC7, ASTC, GS, Tessellation, XFB, `extendedDynamicState3`, `robustness2` | Pendente (Fase 5/6) |
| 7 | **Cemu (Wii U)** | BCn, GS, XFB, dynamic state, pressão de memória | Pendente (Fase 5/6) |

## Modelo de Registro de Teste

Ao testar uma build no POCO X8 Pro, registre sempre:
- Versão do pacote (`.zip`), `SHA-256` e `Build ID` do `libvulkan_panfrost.so`
- Emulador e versão exata
- Título testado e configurações gráficas (resolução, driver customizado selecionado via Adrenotools)
- Resultado (boot, renderização visual, FPS médio / 1% low, travamentos ou `VK_ERROR_DEVICE_LOST`)
- Trecho relevante do `logcat` (`adb logcat -d | grep -iE "panvk|kbase|vulkan|adreno"`)
