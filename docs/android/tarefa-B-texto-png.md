# Tarefa: texto (aviso e menu) e PNG no renderizador SDL3/Vulkan fora do Windows

## Contexto
- Arquivo: `runtime/src/rt/gpu_sdl3vk/sdl3vk.c`. No Windows o texto do aviso ("toast", funcao `label_render`)
  e do menu de configuracoes (`menu_render`) e desenhado com GDI num bitmap BGRA e copiado sobre a imagem
  da swapchain; PNG (`sdl3vk_png_save`, `sdl3vk_png_load`, e a captura de tela em `shot_record`/`shot_save`)
  usa GDI+. Tudo isso ja esta atras de `#ifdef _WIN32`, e no `#else` ha stubs que nao desenham nada
  (procure `TODO android`) e PNG que falha. Esta tarefa troca os stubs por implementacoes reais.
- Bibliotecas ja no repositorio (dominio publico): `runtime/third_party/stb/stb_truetype.h`, `stb_image.h`,
  `stb_image_write.h`. Defina `STB_TRUETYPE_IMPLEMENTATION`, `STB_IMAGE_IMPLEMENTATION` (com
  `STBI_ONLY_PNG`) e `STB_IMAGE_WRITE_IMPLEMENTATION` UMA vez, dentro do `#else` (nao no Windows).
  Inclua com caminho relativo: `#include "../../../third_party/stb/stb_truetype.h"` etc.
- Fonte: carregar UMA vez (lazy) o primeiro que existir de `/system/fonts/Roboto-Regular.ttf`,
  `/system/fonts/DroidSans.ttf`; negrito: `/system/fonts/DroidSans-Bold.ttf`, senao a mesma regular.
  Se nenhuma fonte abrir: logar uma vez no stderr e manter o comportamento atual dos stubs (nao desenhar).

## O que fazer
1. Leia o ramo `#ifdef _WIN32` de `label_render` e de `menu_render` inteiro. No `#else`, produza o MESMO
   resultado no mesmo buffer de destino que o ramo Windows preenche: mesmo tamanho calculado em pixels
   (`px` e a altura da fonte em pixels, como em `CreateFontA(-px, ...)`), mesma barra de fundo, mesmas
   margens (`pad`, `bar`), mesma cor de texto e de destaque (`accent`), mesmo formato de pixel (BGRA,
   alfa como o GDI deixa) e mesmo valor de retorno. A linha 0 do menu e em negrito e 6/5 do tamanho,
   como no Windows. Tabulacoes (`TabbedTextOutA` com `tabs`): alinhe nas mesmas posicoes de tab.
   Medida de largura com `stbtt_GetCodepointHMetrics` + kerning; rasterizacao com
   `stbtt_MakeCodepointBitmapSubpixel` (ou `stbtt_GetCodepointBitmap`) com antialias, misturando a
   cobertura com a cor do texto sobre a barra.
   Texto e ASCII/Latin-1 (`const char*`): trate bytes >= 0x80 como Latin-1 (codepoint = byte).
2. `sdl3vk_png_save(path, rgba, w, h)`: `stbi_write_png`, mesmo layout de pixel que a versao Windows espera
   (o comentario no arquivo diz "RGBA8 with R in the low byte"); retorno igual ao do ramo Windows
   (verifique o que ele devolve em sucesso e falha).
3. `sdl3vk_png_load(path, &w, &h)`: `stbi_load` com 4 canais; devolve buffer alocado no mesmo layout e com a
   mesma funcao de liberacao que os chamadores usam (confira os chamadores em `ge_gpu.c` / `texpack_ppsspp.c`:
   se eles chamam `free`, devolva memoria de `malloc`; copie do buffer do stb e chame `stbi_image_free`).
4. Captura de tela (`shot_record`/`shot_save`): se o ramo Windows so usa GDI+ para gravar o PNG, faca o
   ramo nao-Windows gravar com `sdl3vk_png_save` no mesmo caminho/nome que o Windows usa.

## Invariantes e caminhos de falha
- Build Windows identico: nada muda dentro de `#ifdef _WIN32`.
- Fonte ausente / arquivo ilegivel -> sem crash, sem desenho, um log.
- `stbi_load` falha (arquivo nao existe, PNG corrompido) -> devolve NULL e w/h intocados ou 0, como o Windows.
- `stbi_write_png` falha (pasta nao existe, disco cheio) -> devolve o codigo de falha do ramo Windows.
- Sem vazamento: todo buffer do stb liberado em todos os caminhos.
- Texto maior que o buffer: cortar (clip), nunca escrever fora.

## PROIBIDO
- Mexer em qualquer arquivo alem de `runtime/src/rt/gpu_sdl3vk/sdl3vk.c`.
- Mudar assinaturas, logica do renderizador, ou o ramo Windows. Instalar pacotes. Rede.

## Verificacao
- `bash scripts/android_syntax.sh runtime/src/rt/gpu_sdl3vk/sdl3vk.c` imprime `ok   runtime/src/rt/gpu_sdl3vk/sdl3vk.c`.
