<div align="center">

# PORTHEON ARC FIX

### Fix for UFC 6 on Intel Arc GPUs. Tested on the Arc B580.
### Correção para o UFC 6 em placas Intel Arc. Testado na Arc B580.

![Windows](https://img.shields.io/badge/Windows-10%20%7C%2011-1f1f2e?style=flat-square)
![Vulkan](https://img.shields.io/badge/Vulkan-layer-1f1f2e?style=flat-square)
![GPU](https://img.shields.io/badge/GPU-Intel%20Arc-0071c5?style=flat-square)
![License](https://img.shields.io/badge/license-GPL--2.0-1f1f2e?style=flat-square)

⬇️ **[Download the fix](mods/ufc6-arc-fix/release/PORTHEON-arcfix-UFC6.zip)** · 📄 **[Technical details](mods/ufc6-arc-fix/README.md)** · 🇧🇷 [Português](#português)

</div>

---

## English

**PORTHEON ARC FIX** is a fork of [PORTHEON](https://github.com/XAndromedaXR/PORTHEON) by Marcelo Miyake (XAndromedaXR) that adds a fix for **UFC 6 on Intel Arc graphics cards**.

On Arc GPUs, UFC 6 running through PORTHEON shows vertical stripes and broken lighting on the fighters, the floor and the octagon. This fork adds a small Vulkan layer that corrects the game's lighting shaders as they load, so the image looks the way it does on AMD and NVIDIA cards. Nothing in the game or in PORTHEON is changed on disk.

### What you need

- PORTHEON 7.4 with UFC 6 (game version 01.005) already working
- An Intel Arc graphics card with an up-to-date driver
- Your own copy of the game. **No game files are included.**

### How to install

1. Download [`PORTHEON-arcfix-UFC6.zip`](mods/ufc6-arc-fix/release/PORTHEON-arcfix-UFC6.zip).
2. Extract it to `C:\PORTHEON\games\UFC6\mods\arc-fix`.
3. Right-click `instalar.ps1` and choose **Run with PowerShell**.
4. In `C:\PORTHEON\games\UFC6\UFC6.ini`, set:
   ```ini
   dlss=5
   upscaler=2
   render_scale=0
   ```
   This turns on PORTHEON's AMD FSR 3.1 upscaler, which works on Arc.
5. Start UFC 6 through PORTHEON as usual.

The first fights may stutter a little while the card compiles shaders. It gets better after a few matches.

To uninstall, run `desinstalar.ps1`.

### How it works

The game's lighting shader lets only one pixel out of every four read the lighting data, then passes the value to its neighbours with a cross-pixel GPU instruction. On Arc that hand-off fails, so only one column in four got the right lighting, which caused the stripes. The fix makes every pixel read its own data, which gives the same result without the hand-off. Full details are in the [technical README](mods/ufc6-arc-fix/README.md).

### Credits

- **PORTHEON** by Marcelo Miyake (XAndromedaXR), the launcher this fork is based on.
- **KytyPS5**, the PS5 emulator PORTHEON uses.
- Arc fix investigated and tested by Bruno on an Intel Arc B580.

This project is not affiliated with or endorsed by Electronic Arts, the UFC, Sony Interactive Entertainment or Intel. Game names and trademarks belong to their owners.

---

## Português

O **PORTHEON ARC FIX** é um fork do [PORTHEON](https://github.com/XAndromedaXR/PORTHEON), de Marcelo Miyake (XAndromedaXR), que adiciona uma correção para o **UFC 6 em placas Intel Arc**.

Nas placas Arc, o UFC 6 rodando pelo PORTHEON aparece com listras verticais e iluminação quebrada nos lutadores, no chão e no octógono. Este fork adiciona uma pequena camada Vulkan que corrige os shaders de iluminação do jogo na hora em que eles são carregados, e a imagem fica como nas placas AMD e NVIDIA. Nada do jogo nem do PORTHEON é alterado em disco.

### O que você precisa

- PORTHEON 7.4 com o UFC 6 (versão 01.005) já funcionando
- Uma placa Intel Arc com driver atualizado
- Sua própria cópia do jogo. **Nenhum arquivo do jogo está incluído.**

### Como instalar

1. Baixe o [`PORTHEON-arcfix-UFC6.zip`](mods/ufc6-arc-fix/release/PORTHEON-arcfix-UFC6.zip).
2. Extraia em `C:\PORTHEON\games\UFC6\mods\arc-fix`.
3. Clique com o botão direito em `instalar.ps1` e escolha **Executar com o PowerShell**.
4. No `C:\PORTHEON\games\UFC6\UFC6.ini`, coloque:
   ```ini
   dlss=5
   upscaler=2
   render_scale=0
   ```
   Isso liga o upscaler AMD FSR 3.1 do PORTHEON, que funciona na Arc.
5. Abra o UFC 6 pelo PORTHEON normalmente.

As primeiras lutas podem engasgar um pouco enquanto a placa compila os shaders. Melhora depois de algumas partidas.

Para desinstalar, execute o `desinstalar.ps1`.

### Como funciona

O shader de iluminação do jogo deixa só um pixel em cada quatro ler os dados de luz e depois repassa o valor aos vizinhos com uma instrução da GPU que troca dados entre pixels. Na Arc esse repasse falha, então só uma coluna em cada quatro recebia a iluminação certa, e daí vinham as listras. A correção faz cada pixel ler os próprios dados, o que dá o mesmo resultado sem depender do repasse. Os detalhes estão no [README técnico](mods/ufc6-arc-fix/README.md).

### Créditos

- **PORTHEON**, de Marcelo Miyake (XAndromedaXR), o launcher em que este fork se baseia.
- **KytyPS5**, o emulador de PS5 usado pelo PORTHEON.
- Correção para Arc investigada e testada por Bruno numa Intel Arc B580.

Este projeto não tem ligação nem aprovação da Electronic Arts, do UFC, da Sony Interactive Entertainment ou da Intel. Os nomes e marcas dos jogos pertencem aos seus donos.
