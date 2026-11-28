# the-3rd-birthday-recomp-android

[English](README.md) | **Português**

[![Release](https://img.shields.io/github/v/release/onederson/the-3rd-birthday-recomp-android?label=Vers%C3%A3o&color=2EA043)](https://github.com/onederson/the-3rd-birthday-recomp-android/releases/latest)
[![Platform](https://img.shields.io/badge/Plataforma-Android%2010%2B%20(arm64--v8a)-3DDC84?logo=android&logoColor=white)](#requisitos)
[![Graphics](https://img.shields.io/badge/Gr%C3%A1ficos-Vulkan-AC162C?logo=vulkan&logoColor=white)](#renderizador-vulkan-e-otimiza%C3%A7%C3%B5es-para-gpu-mobile)
[![License](https://img.shields.io/badge/Licen%C3%A7a-GPL--2.0--or--later-blue)](runtime/LICENSE)

Port nativo para Android (`arm64-v8a`) de *The 3rd Birthday* (`ULUS10567`) feito por **recompilação estática**, com renderizador Vulkan ajustado para celulares.

**Isto não é emulação de PSP:** o programa do jogo (`EBOOT.BIN`) é descriptografado, traduzido estaticamente para código C e compilado como código nativo ARM64 (`libgame.so`) **no próprio celular** — sem precisar de computador.

Baseado no recompilador estático original de **[BasedYuki](https://github.com/BasedYuki/the-3rd-birthday-recomp)**.

> [!NOTE]
> **Nenhum arquivo, asset ou código da Square Enix está incluído.** Você precisa fornecer a sua própria cópia legal (`.iso` da versão `ULUS10567`). Traduções de fãs (como a tradução PT-BR, que altera apenas o `3rd.pkg`) funcionam normalmente com a sua ISO traduzida.

> [!IMPORTANT]
> **Não precisa de computador:** instale o APK, toque em **Escolher ISO** e selecione o seu arquivo `.iso`. O celular monta o jogo uma única vez (cerca de 10 minutos no Moto G200), continua o processo mesmo se você minimizar o app e mantém o jogo pronto quando você atualizar o aplicativo.

---

## Baixar e Instalar

**[⬇ Baixar o APK mais recente](https://github.com/onederson/the-3rd-birthday-recomp-android/releases/latest)**

Guias passo a passo: **[Como instalar (Português)](TUTORIAL.md)** · **[How to install (English)](TUTORIAL_EN.md)**

1. Baixe e instale o APK no seu celular (Android 10+, `arm64-v8a`, Vulkan).
2. Abra o **The 3rd Birthday**, toque em **Escolher ISO** e escolha o seu arquivo `.iso` (`ULUS10567`).
3. Aguarde a montagem única no próprio aparelho (~10 minutos em um Snapdragon 888) e toque em **Jogar**.

---

## O que foi feito (Port Android)

Este projeto adapta *The 3rd Birthday* para rodar de forma nativa e independente no Android, cobrindo desde a leitura da ISO até otimizações específicas para GPUs de celular:

### Recompilador e Compilação no Próprio Celular (Sem PC)
- **Leitura da ISO e Descriptografia**: Lê o arquivo `.iso` e descriptografa o `EBOOT.BIN` diretamente no celular via JNI.
- **Port em Java do Recompilador Estático**: Tradução completa das etapas `prxload`, `imports`, `entry`, `analyze`, `codegen` e `split` para rodar no Android.
- **Compilador Zig Embutido**: Compila o código C gerado em `libgame.so` (`-O2`, sem ganchos de rastreamento por instrução), usando até 8 partes em paralelo conforme a memória RAM livre.
- **Resistente a Minimizar e Atualizações**: Continua compilando em segundo plano com estimativa de tempo restante, retoma de onde parou se o Android fechar o app e preserva o `libgame.so` ao atualizar o APK.

### Renderizador Vulkan e Otimizações para GPU Mobile
- **Escala de Resolução ao Vivo (`1x` – `4x`)**: Altera a resolução interna em tempo real pelo menu, sem reiniciar o jogo.
- **Alta Taxa de Atualização (`30` / `60` / `90` / `120` / `144` FPS)**: Gera quadros intermediários com uma thread dedicada para apresentação na tela e redução gradual automática se alguma cena pesar.
- **Shaders e Pipelines Especializados**: Compila pipelines exatos para as flags de desenho e função de textura em uso, removendo caminhos não utilizados do shader de fragmentos.
- **Cache de Pipelines em Disco (`pipelines.bin`)**: Guarda os pipelines Vulkan compilados entre sessões para evitar engasgos ao jogar novamente.
- **Redução de Banda e Passes na GPU**:
  - Buffer de brilho (*glow*) resolvido em passe único por quadro (uma leitura de paleta por bloco `1x`).
  - Área de renderização limitada por *scissor* apenas à região desenhada.
  - Passes de profundidade *no-load/no-store* em replays e sprites opacos em tela cheia.
  - Cópias parciais de *feedback* copiando apenas a área realmente lida do alvo.
  - Recriação automática da superfície e *swapchain* Vulkan ao voltar do segundo plano.

### Controles, Áudio e Integração com o Android
- **Controles por Toque e Editor de Layout**: Deslize o lado direito da tela para girar a câmera, toque duplo para `R3`, direcional de 8 direções, zona morta analógica e editor visual de layout (arraste botões, ajuste o tamanho individualmente ou restaure o padrão).
- **Controle Físico**: Suporte a joysticks/gamepads com remapeamento de botões.
- **Menu Nativo de Ajustes**: Pressione o botão **Voltar** do Android (ou gesto de voltar) a qualquer momento para abrir o painel com abas **Gráficos**, **Câmera**, **Controles**, **Cheats** e **Sistema**, contador de FPS ao vivo, dicas por aparelho e ajuste do tamanho do texto.
- **Teclado Nativo do Sistema**: Integração com o teclado do Android (`sceUtilityOsk`) com suporte completo a UTF-8 e acentuação.
- **Áudio nativo AAudio**: O som vai direto para o AAudio do Android (baixa latência, buffer do tamanho certo para cada celular), se reabre sozinho quando a saída muda (fone, Bluetooth) e pausa em segundo plano; o áudio do SDL3 fica como reserva.
- **Vídeos lisos**: As cenas em vídeo são decodificadas pelo chip de vídeo do celular numa thread própria, alguns quadros adiantados, e convertidas com NEON; ficam sincronizadas com o som e nunca voltam um quadro.
- **Acabamento e Diagnóstico**: Tela cheia imersiva, ícone adaptativo e monocromático próprio, compatibilidade com separadores de caminho do Windows para saves (`memstick/`) e relatório de falhas indicando o PC e o chamador (`biblioteca + offset`).

---

## Desempenho

Testado em um **Moto G200** (Snapdragon 888 / Adreno 660, tela de 144 Hz, GPU a 840 MHz):

| Resolução | FPS Alvo | Resultado |
| :--- | :--- | :--- |
| `3x` | `144 FPS` | Atinge o alvo (`144 FPS`) |
| `4x` | `120 FPS` | Atinge o alvo (`120 FPS`) |
| `4x` | `144 FPS` | Quase no alvo (`733–744` de `750` quadros) |

Também testado em velocidade total (jogo a 30, imagem a 60 FPS com quadros intermediários, som em tempo real) na v1.4:

| Celular | Chip | Configuração | Resultado |
| :--- | :--- | :--- | :--- |
| Galaxy A71 | Snapdragon 730 / Adreno 618 | `1x`, 60 FPS (automático) | 59–60 FPS, som 100% |
| Galaxy S10+ | Exynos 9820 / Mali-G76 | `4x`, xBRZ `4x`, 60 FPS | 58–60 FPS, som 98–100% |

A compilação inicial no aparelho leva **~10 minutos** no Moto G200 (mais em celulares intermediários).

---

## Requisitos

- **Sistema e Arquitetura**: Android 10 ou superior (`minSdk = 29`), `arm64-v8a`, GPU com suporte a Vulkan.
- **Espaço Livre**: ~4,5 GB livres durante a compilação única (~1,5 GB após concluir).
- **Memória RAM**: 6 GB ou mais recomendados (aparelhos com menos RAM também funcionam, com menos tarefas paralelas na compilação).

---

## Uso e Arquivos

- **Menu de Ajustes**: Pressione o botão **Voltar** do Android durante o jogo para abrir o painel nativo.
- **Dados e Saves**: A cópia da sua ISO e seus saves (`memstick/`) ficam em `Android/data/org.t3brecomp.port/files/`. Desinstalar o app apaga esses arquivos.
- **Opções de Depuração (`env.cfg`)**:
  - `SR_CTRL`: Ativa o canal de controle `@t3bctrl` para testes automatizados.
  - `SR_GPUTIME=1`: Exibe os tempos de GPU por passe em torno dos *command buffers*.

---

## Status e Problemas Conhecidos

- **Bordas do HUD**: Desativadas por padrão no Android (detalhes em [docs/android/hud_edges_research.md](docs/android/hud_edges_research.md)).
- **Áudio em `4x` / `144 FPS`**: Na resolução e taxa máximas, a thread do jogo pode ocasionalmente esperar a GPU o suficiente para perder um bloco curto de áudio (medido no Moto G200: 0–6 a cada 5 s em `4x/144`; nenhum em `3x/144` ou abaixo). Raros estalos podem ocorrer em `4x/144`.

---

## Compilar pelo Código-Fonte (Desenvolvedores)

Veja os guias completos para PC: **[docs/BUILD_PC.md](docs/BUILD_PC.md)** · **[docs/BUILD_PC_EN.md](docs/BUILD_PC_EN.md)**.

Em resumo, no Windows (PowerShell):

```powershell
.\scripts\android_build.ps1 -Publish            # APK de lançamento (sem código do jogo e sem precisar de ISO)
.\scripts\android_build.ps1 [-Iso <caminho.iso>] # APK pessoal já com o jogo compilado da sua ISO (não compartilhe)
```

Adicione `-Install` para instalar direto via `adb`.

---

## Créditos e Licença

- **Port Android**: [onederson](https://github.com/onederson)
- **Recompilador Estático Original**: [BasedYuki](https://github.com/BasedYuki/the-3rd-birthday-recomp) — licença **GPL-2.0-or-later** (veja [runtime/LICENSE](runtime/LICENSE)).
- **Ferramentas e Bibliotecas Embutidas**: [Zig](https://ziglang.org) (MIT, usado na compilação no celular), [SDL3](https://libsdl.org) (zlib), [stb](https://github.com/nothings/stb) (`stb_truetype` / `stb_image`, MIT / Domínio Público).

*The 3rd Birthday* e todas as marcas relacionadas pertencem à Square Enix. Este projeto não tem afiliação nem endosso da Square Enix.
