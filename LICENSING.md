# Licenciamento e Proveniência — PANVK-G720

Este projeto separa estritamente a licença de seus próprios arquivos de scaffolding/ferramentas das licenças upstream de terceiros:

1. **Scripts, perfis, documentação, testes e ferramentas próprias deste repositório (`scripts/`, `profiles/`, `meson/`, `tools/kbase-probe/`, `tests/`, `docs/`):**
   - Licenciados sob **MIT License** (salvo indicação explícita em cabeçalho de arquivo individual).
2. **Patches aplicados ao Mesa / PanVK (`patches/`):**
   - Seguem a licença upstream do **Mesa 3D Graphics Library (MIT)** para todos os arquivos de driver userspace.
3. **Headers UAPI do kernel Arm `mali_kbase` (`patches/02-kbase-uapi/` e headers UAPI em `tools/kbase-probe/`):**
   - Mantidos isolados sob a licença original da interface UAPI do kernel Linux/Arm: **`GPL-2.0 WITH Linux-syscall-note`**.
4. **Proibição de blobs proprietários:**
   - Este repositório não redistribui bibliotecas proprietárias de userspace da Arm ou da MediaTek. Toda comunicação com `/dev/mali0` ocorre exclusivamente via chamadas de sistema / `ioctl` documentadas na UAPI pública do kernel `mali_kbase`.

---

## MIT License (Arquivos Próprios do Projeto PANVK-G720)

Copyright (c) 2026 Kauanmaffeikraus e contribuidores do PANVK-G720

Permission is hereby granted, free of charge, to any person obtaining a copy
of this software and associated documentation files (the "Software"), to deal
in the Software without restriction, including without limitation the rights
to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
copies of the Software, and to permit persons to whom the Software is
furnished to do so, subject to the following conditions:

The above copyright notice and this permission notice shall be included in all
copies or substantial portions of the Software.

THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE
SOFTWARE.
