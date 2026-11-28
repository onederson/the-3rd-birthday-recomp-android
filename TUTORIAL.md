# Como instalar The 3rd Birthday no seu Android (passo a passo, para quem nunca fez isso)

> English version: [TUTORIAL_EN.md](TUTORIAL_EN.md)

Este guia leva você do zero até o jogo rodando no celular. **Não precisa de computador**: você baixa o app, escolhe o arquivo do seu jogo e o próprio celular faz o resto.

---

## Como isso funciona (em 30 segundos)

O app **não traz o jogo**. Ele traz uma "cozinha": quando você escolhe o arquivo do seu jogo, o celular traduz o programa do PSP para o celular e monta o jogo **uma vez** (uns 10 minutos). Depois disso, é só abrir e jogar.

Pense numa receita de bolo: o app é a receita e o forno; os ingredientes (o jogo) têm que ser seus. Por isso **não compartilhe** o arquivo do jogo (`.iso`) com ninguém: ele pertence à Square Enix.

---

## 1. O que você precisa

| Item | Detalhe |
| :--- | :--- |
| Celular | Android 10 ou mais novo, "64 bits", com Vulkan (quase todo celular de 2019 para cá). Recomendado: 6 GB de RAM ou mais |
| Espaço livre | Uns **4,5 GB** livres na hora de montar o jogo. Depois de pronto, o jogo ocupa uns 1,5 GB |
| O jogo | Sua cópia de *The 3rd Birthday* em arquivo **`.iso`**, versão americana (código **ULUS10567**) |
| Tomada | Recomendado: deixar o celular carregando enquanto o jogo é montado |

**Que celular aguenta?** Um intermediário bom roda bem em resolução 1x ou 2x. Um topo de linha (como Snapdragon 888 ou melhor) chega a 3x/4x com até 144 quadros por segundo.

---

## 2. Conseguir o arquivo do jogo (`.iso`)

O arquivo `.iso` é uma "cópia digital" do disquinho (UMD) do PSP.

1. Você precisa do **UMD original** do jogo e de um **PSP desbloqueado** (com "custom firmware").
2. No PSP, use a opção de copiar o UMD para o cartão de memória (procure por "como fazer dump de UMD no PSP").
3. Passe o arquivo `.iso` para o celular (pelo cabo, pelo cartão de memória ou como preferir). A pasta **Download** do celular é um bom lugar.

Confira se é a versão certa: o código **ULUS10567** aparece na caixa do jogo.

**Quer o jogo em português?** Aplique a tradução de fã no seu `.iso` antes de escolher o arquivo no app (a tradução funciona normalmente aqui).

---

## 3. Baixar e instalar o app

1. No celular, abra a página: **https://github.com/onederson/the-3rd-birthday-recomp-android/releases/latest**
2. Em **Assets**, toque no arquivo **`the-3rd-birthday-android-v1.4.apk`** para baixar.
3. Toque no arquivo baixado (na notificação do download ou na pasta **Download**).
4. O Android vai avisar que o app vem de uma fonte desconhecida: toque em **Configurações**, ligue **Permitir desta fonte** e volte.
5. Toque em **Instalar**.

---

## 4. Montar o jogo (só na primeira vez, uns 10 minutos)

1. Abra o app **The 3rd Birthday**.
2. Se ele perguntar se pode enviar notificações, toque em **Permitir** (é por ali que ele mostra o progresso quando você sai do app).
3. Toque em **Escolher ISO** e escolha o seu arquivo `.iso` (se não aparecer, toque na lupa e procure pelo nome do arquivo).
4. Pronto: o celular começa a montar o jogo. A tela mostra a etapa, a porcentagem e **quanto tempo falta**.
5. Quando aparecer **"Pronto! O jogo foi montado."**, toque em **Jogar**.

Enquanto o jogo é montado:

- **Pode sair do app e usar o celular.** A montagem continua; a notificação mostra o progresso, e no fim avisa "Jogo pronto! Toque para jogar".
- **Só para se você tocar em Cancelar** (na tela ou na notificação).
- Se o Android fechar o app no meio, é só abrir de novo: ele **continua de onde parou**.
- O celular trabalha no máximo e esquenta: é normal. Na tomada fica mais rápido.
- No Moto G200 levou uns 10 minutos. Celulares mais simples podem levar mais.

Depois de montado, você pode apagar o `.iso` da pasta Download: o app guardou uma cópia dele.

---

## 5. Jogar

Das próximas vezes, o app abre direto no jogo.

- **Controles na tela**: analógico à esquerda para andar, botões à direita, direcional em cima à esquerda (no jogo original o direcional mexe a câmera; aceita diagonais).
- **Virar a câmera**: deslize o dedo em qualquer lugar vazio do **lado direito** da tela.
- **Câmera atrás da Aya**: dois toques rápidos no lado direito da tela.
- **Controle físico** (Bluetooth ou USB): funciona direto. Os botões da tela somem sozinhos quando você usa o controle.
- **Menu de configurações**: botão **Voltar** do celular, o gesto de voltar ou o botão ☰ no topo da tela. O jogo pausa enquanto o menu está aberto.

### O que tem no menu

| Aba | Para que serve |
| :--- | :--- |
| **Gráficos** | Resolução (1x a 4x: mais alto = mais bonito e mais pesado), quadros por segundo (30 a 144), preencher a tela, efeitos |
| **Câmera** | Estilo da câmera, velocidade, inverter eixos |
| **Controles** | **Editar layout** dos botões na tela (arrastar, mudar tamanho), mapear o controle físico |
| **Trapaças** | Munição infinita e outras |
| **Sistema** | **Tamanho do texto** (Pequeno, Médio, Grande) e outras opções |

### Configuração recomendada para começar

1. Comece com **resolução 2x** e **60 quadros por segundo**.
2. Se ficar liso, suba aos poucos (3x, 90/120/144). Se engasgar ou o som falhar, desça.
3. O jogo baixa a qualidade sozinho por um tempo se o celular não aguentar, e volta quando der.

---

## 6. Saves e atualizações

- O jogo salva sozinho em certos pontos, como no PSP. Os saves ficam em **Android > data > org.t3brecomp.port > files > memstick**.
- **Para atualizar o app**: baixe o APK novo da mesma página e instale **por cima**. Seus saves e o jogo continuam lá. Se a atualização mudar algo no jogo, o app mostra **"Atualizar o jogo"**: toque e espere (ele usa a cópia da ISO que já tem, não precisa escolher de novo).

> **Atenção:** se você **desinstalar** o app, o Android apaga a pasta dele inteira, **com os saves e a cópia do jogo**. Antes de desinstalar, copie a pasta `memstick` para outro lugar (pelo cabo, no computador, ela aparece em Armazenamento interno > Android > data > org.t3brecomp.port > files).

---

## 7. Problemas comuns

| O que aparece | O que fazer |
| :--- | :--- |
| "Esta ISO não é do The 3rd Birthday (ULUS10567) ou está danificada" | O arquivo é de outra versão (ex.: europeia ou japonesa) ou está corrompido. Use a versão americana; se for ela, faça a cópia do UMD de novo. |
| Aviso de pouco espaço | Libere espaço (uns 4,5 GB) e toque em **Escolher ISO** de novo. |
| A montagem parou | Abra o app: ele mostra **Continuar** e segue de onde parou. |
| Deu erro na montagem | Toque em **Tentar de novo**. Se repetir, reinicie o celular e tente outra vez. |
| O app fecha logo ao abrir | Seu celular pode não ter Vulkan ou não ser 64 bits. |
| Jogo lento ou som falhando | Abaixe a resolução e/ou os quadros por segundo no menu **Gráficos**. Celular quente ou carregando fica mais lento. |

Ainda com problema? Abra um pedido de ajuda na aba **Issues** da página do projeto no GitHub, dizendo o modelo do celular e o que apareceu na tela.

---

Quer compilar o app no computador? Veja [docs/BUILD_PC.md](docs/BUILD_PC.md).
