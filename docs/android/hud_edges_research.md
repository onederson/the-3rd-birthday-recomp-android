# Pesquisa: Ancoragem de HUD nas Bordas em Widescreen (`hud_edges`)

Investigacao estatica sobre o binario `ULUS10567` (`image.bin`, base `0x08804000`) e o runtime em `runtime/src/rt/` para responder se e seguro ligar `g_ge_hud_edges` via hooks no codigo do jogo em vez de depender apenas de heuristicas geometricas em `ge.c`.

---

## 1. Funcoes do jogo que desenham o HUD de gameplay vs. dialogos e menus

### HUD de gameplay: funcao mestre `0x089e6688`
- **Funcao mestre de desenho do HUD:** **`0x089e6688`** (slot de vtable em `0x08c4bb58`). O objeto dono (tamanho `0x5150`, construtor **`0x089e5ce4`**, unico call site `0x08aa47f4`) e registrado uma unica vez no **bucket de tarefa `0xe` (14)** do task manager `*(0x08c3c578)` em `0x08aa4824` (via `0x08b375e4`).
- **Como reconhecer / gates de entrada em `0x089e6688`:**
  - `0x089e669c..0x089e66c4`: testa flags globais de visibilidade/ativo (`*(0x08c3c5ac)+0xc88` e `*(0x08c3c64c)+0xb2b4`); se 0, sai imediatamente.
  - `0x089e66cc..0x089e6728`: le `*(0x08c3c5ac)+0xd0`. Se `== 8`, retorna. Se `(d0 & 6) != 0` (overlay de pausa/menu), chama **somente** `0x0881db58(*(0x08c3c638), 2)` e **retorna sem desenhar o HUD**.
  - `0x089e6748..0x089e6758` / `0x089e67b8` / `0x089e695c` / `0x089e69f4`: ativa e limpa a flag `*(0x08c3c5a4)+0x38c = 1 -> 0` no gerenciador de fonte.
  - `0x089e6768..0x089e67cc`: modo Overdive (bit `0x800` via `*(0x08c3c64c)+0xaec0` / `0x0880f2f8`) desenha `0x089ee27c` ou `0x089ee7f4`, `0x089eafc0` e `0x089e36d4`.
  - `0x089e67d4..0x089e6a54`: combate normal (controlado pela bitmask `0x20($s0)`) chama as subfuncoes de widgets do HUD: `0x089ea8cc`, `0x089ee27c`/`0x089ee7f4`, `0x089e35b8`, `0x089dc69c`, `0x089dc6b8`, `0x089dda04`, `0x089eafc0`, `0x089eb16c`, `0x089e29dc`, `0x089ec620`, `0x089e2c5c`, `0x089e3798`, `0x089dc2f0`, `0x089e71fc`, `0x089e6a70`, `0x089e759c`, **`0x089e36d4`**, `0x089e3778`, `0x089d1ecc`, `0x089eecb4`, `0x089e3a60`, `0x089e37d4`.
  - *Nota de honestidade:* a identificacao visual exata de qual folha desenha HP vs. arma/municao vs. radar vs. mira central nao foi confirmada em execucao (os layouts `.lyt` vem de dados em disco lidos por `0x08b33300`), embora o modulo `0x089d1b1c..0x089efbb0` contenha leitura de HP (`0x089ecc5c`) e subfuncoes de `0x08b2d598` (`rect`: `0x089e6a70`, `0x089e759c`) e `0x08b33300` (`lyt_draw`).

### Sobreposicao critica dentro de `0x089e6688`: dialogos/mensagens em `0x089e36d4`
- Nos dois ramos (Overdive `0x089e67a8` e gameplay normal `0x089e6978`), `0x089e6688` chama **`0x089e36d4`**, que por sua vez invoca **`0x0881daf8(*(0x08c3c638))`** (todos os slots `0..2`) ou **`0x0881db58(*(0x08c3c638), 0/2)`** (slots especificos do gerenciador de dialogos/mensagens `0x08c3c638`).
- Logo, caixas de dialogo/radio exibidas durante o gameplay nao ficam totalmente fora de `0x089e6688`: elas sao disparadas **de dentro** dela via `0x089e36d4`. Alem disso, `0x089e6688` engloba elementos centralizados de gameplay (mira/reticula, avisos/timers).

### Caixas de dialogo e Menus (separados do HUD)
- **Gerenciador de dialogos/mensagens `*(0x08c3c638)` (`3` slots):** atualizado no loop principal `0x08815558` em `0x088157f0` via **`0x0881d988`** (que chama `vtable+0x18` nos 3 slots, antes do loop de tasks `0x088157f8`). Populacao por `0x088201c0` (strings `"Dialog"`, `"MSC %03d"`, registra slot `2` em `0x088201fc` via `0x0881dc94`) e enfileiramento em `0x0881e2b4` (`0x08ae77ac..0x08ae7914`). O desenho (`vtable+0x20`) ocorre em `0x0881daf8` / `0x0881db58` (chamados por `0x089e36d4` e pelo ramo de pausa `0x089e6710`).
- **Menus (START / Pause / telas de UI):** rodam em **bucket de tarefa `0xf` (15)**, depois do bucket `0xe` do HUD, via registros `0x089fce84`, `0x08a017a0`, `0x08a01b90` (vtable `0x08c4c2d4`, draw `0x08a035bc`), `0x08a54dd4`, `0x08a5ecb8`, alem de `0x08a189a8` (`"PLAYING"`, vtable `0x08c4c9f0`, `lyt_draw` x5) e `0x08a1ad34` (Pause, strings `"GotoView"`, `"BackLoop"`). Nenhum desses menus passa pelo corpo de gameplay de `0x089e6688`.

---

## 2. Viabilidade de ponto de hook (flag de entrada/saida para o `ge.c`)

**Conclusao:** uma flag global simples ligada na entrada e desligada na saida de `0x089e6688` **nao funciona** neste jogo por **tres razoes arquiteturais concretas**:

1. **Toda a camada 2D usa uma fila diferida de pacotes (`0x08b2dea0` -> `0x08b2e2a0`):**
   - Durante `0x089e6688`, nenhum comando GE (`0x04 PRIM`) e escrito ainda.
   - Os tres caminhos 2D — layouts (`0x08b33300` -> `0x08b3210c` -> `0x08b2cf78`), retangulos (`0x08b2d598` -> `0x08b2c6fc`) e texto (`0x08b34d9c`/`0x08b3652c` -> `0x08b2c8cc`) — apenas alocam pacotes via **`0x08b2dea0`** em uma lista por bucket (`*(mgr+0x6c)`, indice `*(mgr+0x74)` ajustado por `0x08b2cc1c`; `0x08815714` coloca bucket `1` antes de `0x0881d988` e `0x088157f8`, entao dialogos, HUD e menus dividem os mesmos buckets `1`/`2`).
   - Os pacotes so viram comandos GE no inicio do frame seguinte em **`0x08b31104`** (chamada em `0x08815688`), que chama **`0x08b2e2a0`** (`0x08b3120c`, `0x08b31238`). `0x08b2e2a0` percorre cada pacote `$s0`, aponta `$s2 = $s0 + 0x10` (`0x08b2e504`) e chama `sceGuDrawArray` (`0x08c00958`, com `vtype 0x800102` texturizado ou `0x80019c` sem textura, ambos `through=1`; e caso `7` via `0x08b2d77c` / `vtype 0x19e` passando `*(pkt+0x40)`).
   - O `ge.c` so avalia `ws_decide` (`runtime/src/rt/ge.c:871`, chamada em `runtime/src/rt/ge.c:2068`) quando `ge_pump` executa `ge_run_ctx` (`runtime/src/rt/hle.c:1756`, `runtime/src/rt/ge.c:2643`) apos `sceGeListEnQueueHead` (`0x08bff970`). Nesse momento, `0x089e6688` ja retornou ha muito tempo; uma flag global `in_hud` lida em `ws_decide` seria sempre `0`.

2. **Hooks atuais sao apenas de entrada (`entry-only`) e exigem reconstruir `game.dll`:**
   - `runtime/tools/codegen.py:723-724` emite `if (sr_func_hook(s, 0x...u)) return;` somente na entrada da funcao (`sr_func_hook` em `runtime/src/rt/twinstick.c:719`).
   - Nao ha hook automatico na saida (`jr $ra`) para limpar estado ao sair de `0x089e6688` ou restaurar estado ao retornar de `0x089e36d4`. Além disso, alterar `[hooks]` em `versions/ULUS10567.toml` muda `hooks.txt` e o `kit_id` (`PLAN.md:161,185`), forcando re-prepare do `game.dll` dos usuarios.

3. **`0x089e6688` mistura bordas, centro e dialogos:**
   - Mesmo isolando `0x089e6688` via tags por pacote, ela contem `0x089e36d4` (dialogos/mensagens via `0x08c3c638`) e widgets centrais (mira/reticula). Marcar "toda `0x089e6688` = ancorar na borda mais proxima" deslocaria elementos centrais e dialogos se nao houver exclusao de `0x089e36d4` e filtro de posicao/centro.

**Caminho tecnico caso se use hooks:** e possivel propagar contexto ate `ge.c` explorando que `0x08b2e2a0` passa `vbase = pkt + 0x10` diretamente para `0x08c00958` (para os casos principais `0x800102`/`0x80019c`, e `*(pkt+0x40)` em `0x08b2d77c`), ou injetando comandos GE `NOP` (`0x00`) / marcadores na lista durante `0x08b2e2a0` com base em uma tabela de ponteiros `pkt_addr -> hud_group` gravada durante a execucao de `0x089e6688`.

---

## 3. Alternativa sem hooks: agrupamento por `ge.tex_addr` ou mudancas de estado GE

O comportamento atual em `runtime/src/rt/ge.c:837-923` (desligado por padrao em `runtime/src/rt/gui.c:915` porque *"pieces of one text box / menu could tear apart"*) usa apenas geometria de tela em `ws_hud_anchor` (`ge.c:849-869`): guarda ate `128` caixas de borda (`lx < 24` -> `0.0f`; `hx > 456` -> `480.0f`, largura `<= 240.0f`) e herda a ancora se o centro de um draw posterior cair dentro da caixa.

Avaliando agrupar no `ge.c` sem hooks por **`ge.tex_addr`** ou por **sequencia entre mudancas de estado GE**:

| Criterio | Agrupar por `ge.tex_addr` / estado GE (sem hooks) |
| :--- | :--- |
| **Pros** | - Nao toca em `versions/ULUS10567.toml`, `codegen.py`, `hooks.txt` nem `game.dll` (`kit_id` intacto).<br>- Independe de enderecos da versao USA (`ULUS10567`) vs. EU/JP.<br>- Iteracao imediata apenas em `runtime/src/rt/ge.c` usando `SR_DRAWLOG`. |
| **Contras** | - **Atlas de fonte compartilhado (`ge.tex_addr` unico):** fonte e icones de botoes ficam no mesmo atlas `512x256` (`PLAN.md:187`, `0x08c3c5a4`). Texto do HUD esquerdo, texto do HUD direito, dialogos (`0x088201c0`) e menus (`0x08a189a8`) tem o **mesmo `ge.tex_addr`**. Agrupar por textura juntaria HUD inteiro + dialogos.<br>- **Paineis sem textura (`ge.tex_enable == 0`):** `rect_08b2d598` emite `vtype 0x80019c` (`tex=0`); nessas chamadas `ge.tex_addr` e lixo/zero.<br>- **Fila ordena por bucket e estado, nao por widget:** `0x08b2e2a0` ordena/agrupa pela ordem nos buckets (`1`,`2`,...) e byte de estado `pkt+1` (`0x08b2e4fc..0x08b2e52c`), nao por "caixa logica". O fundo de uma caixa de dialogo e o texto dela podem estar separados no stream GE por draws de outro estado/textura.<br>- **Sem contexto de modo de jogo:** no `ge.c` puro, uma caixa de dialogo larga ou menu que encoste perto de `x < 24` ainda precisa de heuristica geometrica (ex.: testar largura total unida ou rejeitar grupos centralizados) para nao se ancorar na borda. |

---

## 4. Recomendacao final

**Veredito: `(b)` Nao e viavel de forma segura com um hook simples de entrada/saida em uma funcao de HUD, porque o pipeline 2D do jogo e totalmente diferido (`0x08b2dea0` -> `0x08b2e2a0`) e `0x089e6688` tambem despacha dialogos via `0x089e36d4`.**

Se ainda assim o objetivo for viabilizar `hud_edges` com garantia zero de quebrar dialogos e o menu START, existem dois caminhos concretos — recomendando tentar o **Caminho 1 (sem hooks)** primeiro e so partir para o **Caminho 2 (hooks + tagging diferido)** se a heuristica pura falhar em caixas de dialogo especificas:

1. **Caminho 1 (preferido antes de mexer no `kit_id`): melhorar `ge.c` sem hooks usando `SR_DRAWLOG` em cenas reais**
   - Em `runtime/src/rt/ge.c:849-869` (`ws_hud_anchor`) e `runtime/src/rt/gui.c:914`: em vez de ancorar on-the-fly na ordem do stream GE (onde texto antes/depois de fundo ou quad parcial quebra), investigar via `SR_DRAWLOG=1` os envelopes exatos (`lx..hx`, `ly..hy`, `tex_addr`) de HUD vs. dialogo vs. menu START, e proteger caixas cujo bbox composto atravesse o centro (`lx < 200 && hx > 280`) ou toque `FINISH/END` (`ge.c:2982-2985`: *"The 3rd Birthday draws its whole HUD after such a FINISH/END pair"* — validar primeiro via `SR_DRAWLOG` se dialogos/menus aparecem antes ou depois desse `FINISH/END`!).
2. **Caminho 2 (viavel com hooks, maior custo de manutencao): `codegen.py` post-hook + tabela `pkt -> tag`**
   - Arquivos a alterar:
     1. `runtime/tools/codegen.py` (linha ~724): adicionar suporte a wrapper/post-hook (ou hook no call site de `0x08c4bb58` em `0x08b37b7c` + retorno) para detectar entrada **e** saida.
     2. `versions/ULUS10567.toml`: adicionar hooks para `0x089e6688` (HUD draw), `0x089e36d4` (suprimir tag durante dialogos internos ao HUD), `0x08b2dea0` (ou `0x08b2cf78` / `0x08b2c6fc` / `0x08b2c8cc` para capturar o endereco do pacote alocado) e `0x08b2e2a0` / `0x08c00958` (ou propagar via tabela `vbase`).
     3. `runtime/src/rt/` (novo modulo ou `twinstick.c`) + `runtime/src/rt/ge.c`: gravar `(pkt_addr + 0x10)` / `vaddr` em tabela por frame quando `in_gameplay_hud && !in_dialog`, e em `ws_hud_anchor` (`ge.c:849`) **so** permitir deslocamento para `0.0f`/`480.0f` se `ge.vaddr` pertencer a essa tabela (mantendo ancora `240.0f` para todos os draws de menus e dialogos).
     4. Validacao obrigatoria em runtime antes de ativar por padrao: capturar comparativos com `SR_DRAWLOG` / screenshots no gameplay, durante radio/dialogo em combate (`0x089e36d4`), no menu START (`0x08a189a8` / `0x08a1ad34`) e em Overdive para confirmar que a mira central e sub-widgets sem `pkt + 0x10` (ex.: `0x08b2d77c`) ficaram corretos.
