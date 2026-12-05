# PORTHEON Arc fix: UFC 6 em placas Intel Arc

Camada Vulkan que corrige a imagem do UFC 6 rodando no PORTHEON (emulador baseado no KytyPS5) em placas **Intel Arc**. Sem ela, a luta aparece com listras verticais, blocos e iluminação quebrada nos lutadores, no chão e no octógono. Com ela, a imagem fica limpa.

Testado na **Intel Arc B580** (driver 32.0.101.9175), PORTHEON 7.4, UFC 6 versão 01.005.

> Este repositório não contém nenhum arquivo do jogo nem do emulador. Você precisa ter a sua própria cópia do jogo, extraída legalmente do seu console.

## O problema

Na Arc, a iluminação do jogo saía com um padrão fixo: de cada 4 colunas de pixels, 3 ficavam iguais e a 4ª diferente. Isso gerava listras verticais por toda a cena 3D. Em placas AMD e NVIDIA a mesma cena aparece normal.

## A causa

O shader de iluminação do jogo guarda, para cada pixel, um byte dizendo quais luzes o afetam. Para economizar leituras de memória, ele lê 4 bytes de uma vez (os 4 pixels vizinhos), mas só o 4º pixel de cada grupo faz essa leitura. Depois ele repassa o valor aos outros 3 com uma instrução do PS5 que troca dados entre pixels vizinhos (DPP `quad_perm`), que o emulador traduz para `subgroupShuffle` no Vulkan.

Na Arc, esse repasse não chega aos 3 vizinhos. Só o 4º pixel recebe a iluminação certa, e daí sai uma coluna diferente a cada 4. O padrão aparece em 48 shaders do jogo.

Como foi encontrado:
1. Captura das imagens intermediárias de cada etapa do frame, para achar o passe em que as listras surgem (o de iluminação).
2. Limpeza do histórico do anti-aliasing temporal a cada frame, provando que as listras nascem dentro do frame e não no acúmulo entre frames.
3. Leitura do SPIR-V do shader de iluminação, onde a leitura só pelo pixel `índice & 3 == 3` casa exatamente com a assinatura das listras.

## A correção

A camada intercepta `vkCreateShaderModule` e reescreve o SPIR-V antes de ele chegar ao driver. Ela procura a condição "só o 4º pixel lê" (`NOT(3 != (idx & 3))`) e troca por `true`, para que todo pixel faça a leitura sozinho. Os 4 pixels do grupo leem os mesmos 4 bytes, então o resultado é idêntico ao original, só que sem depender do repasse entre pixels.

- Nada do jogo ou do emulador é alterado em disco: a troca acontece na memória, toda vez que o jogo inicia.
- Os 48 shaders reescritos passam no `spirv-val`.
- A camada só age em processos chamados `UFC 6*.exe`. Outros jogos não são afetados.

## Instalação

1. Extraia os arquivos para `C:\PORTHEON\games\UFC6\mods\arc-fix`. Os arquivos precisam ficar juntos, porque o `arcfix.ini` é lido ao lado da DLL.
2. Clique com o botão direito em `instalar.ps1` e escolha "Executar com o PowerShell". Ele só registra a camada Vulkan para o seu usuário (não precisa de administrador). Se o Windows bloquear o script:
   ```powershell
   powershell -ExecutionPolicy Bypass -File .\instalar.ps1
   ```
3. Recomendado: no `C:\PORTHEON\games\UFC6\UFC6.ini`, use o motor novo do PORTHEON com AMD FSR 3.1, que funciona na Arc:
   ```ini
   dlss=5
   upscaler=2
   render_scale=0
   ```
4. Abra o jogo pelo PORTHEON. Um `arcfix.log` aparece na pasta quando a camada carrega.

As primeiras lutas podem engasgar enquanto a placa compila os shaders. Isso melhora nas partidas seguintes.

## Desinstalar

Execute `desinstalar.ps1`, ou coloque `enabled=0` no `arcfix.ini`. Também dá para desligar com a variável de ambiente `DISABLE_PORTHEON_ARC_FIX=1`.

## Opções principais do `arcfix.ini`

| Opção | O que faz |
|---|---|
| `l3fix=1` | A correção das listras descrita acima |
| `serialize=1` | Compila os pipelines um por vez (evita travamentos do driver em shaders gigantes) |
| `no_cache=1` | Não usa o cache de pipelines do emulador |
| `skip_fnv=0a6e2ad3` | Pula um shader de menu que deixava os menus lentos |
| `enabled=0` | Desliga a camada inteira |

## Limitações

- Só testado na Arc B580. Outras Arc (A750, A770 etc.) devem se beneficiar, porque o defeito é o mesmo, mas não foram testadas.
- Ainda não se sabe se a falha do repasse está no driver da Intel ou na tradução do emulador. A correção contorna o problema sem depender disso.
- Feito para a versão 01.005 do jogo. Outras versões podem ter shaders diferentes.

## Compilar

Precisa de um compilador MinGW-w64 (clang ou gcc) e dos headers do Vulkan (Vulkan-Headers ou Vulkan SDK):

```
clang -O2 -Wall -shared -o portheon_arcfix.dll src/arcfix_layer.c src/arcfix_layer.def -I <caminho>/Vulkan-Headers/include -static-libgcc -Wl,--kill-at -luser32
```

A DLL pronta fica nas Releases do repositório.

## Licença

GPL-2.0, a mesma do PORTHEON (veja o `LICENSE` na raiz do repositório).
