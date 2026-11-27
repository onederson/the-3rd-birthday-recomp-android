# Para desenvolvedores: compilar o APK no PC (Windows)

> English version: [BUILD_PC_EN.md](BUILD_PC_EN.md)

> **Jogadores não precisam disto.** Para jogar, baixe o APK pronto e siga o [TUTORIAL.md](../TUTORIAL.md): o próprio celular monta o jogo.
>
> Este guia é para quem quer compilar o app no PC. Há dois jeitos:
> - `scripts\android_build.ps1 -Publish`: gera o APK publicável, **sem nada do jogo** (o mesmo da página de Releases); não precisa da ISO no PC.
> - `scripts\android_build.ps1` (sem `-Publish`): gera um APK pessoal que já leva o jogo montado a partir da sua ISO (não compartilhe esse arquivo). É o caminho descrito abaixo.


Este guia leva você do zero até o jogo rodando no celular. Não precisa saber programar: é só seguir os passos na ordem, com calma. Na primeira vez leva de 1 a 2 horas (a maior parte é esperar downloads).

---

## Antes de começar: como isso funciona (em 30 segundos)

O app **não vem pronto para baixar**. Ele é **montado no seu computador a partir da sua própria cópia do jogo**. Pense numa receita de bolo: este projeto é a receita, mas os ingredientes (o jogo) têm que ser seus. Por isso:

- Você precisa de um **computador com Windows** para montar o app (só uma vez).
- Depois de pronto, o jogo roda **só no celular**, sem o computador.
- **Não compartilhe** o app (o arquivo `.apk`) nem o arquivo do jogo com ninguém: eles contêm o jogo, que é da Square Enix.

---

## 1. O que você precisa

| Item | Detalhe |
| :--- | :--- |
| Computador | Windows 10 ou 11, com uns **20 GB livres** e internet |
| Celular | Android 10 ou mais novo. Precisa ser "64 bits" e ter Vulkan (quase todo celular de 2019 para cá tem) |
| Cabo USB | Um cabo que **transfira dados** (alguns cabos baratos só carregam) |
| O jogo | Sua cópia de *The 3rd Birthday* em arquivo **`.iso`**, versão americana (código **ULUS10567**) |

**Que celular aguenta?** Um intermediário bom roda bem em resolução 1x ou 2x. Um topo de linha (como Snapdragon 888 ou melhor) chega a 3x/4x com até 144 quadros por segundo.

---

## 2. Conseguir o arquivo do jogo (`.iso`)

O arquivo `.iso` é uma "cópia digital" do disquinho (UMD) do PSP.

1. Você precisa do **UMD original** do jogo e de um **PSP desbloqueado** (com "custom firmware").
2. No PSP, use a opção de copiar o UMD para o cartão de memória (procure por "como fazer dump de UMD no PSP").
3. Passe o arquivo `.iso` do cartão de memória para o computador.

Confira se é a versão certa: o código **ULUS10567** aparece na caixa do jogo e no nome do arquivo de muitas cópias.

**Quer o jogo em português?** Aplique a tradução de fã no seu `.iso` antes de seguir (a tradução só altera um arquivo de textos, e funciona normalmente aqui).

---

## 3. Instalar os programas no computador (só na primeira vez)

São 4 programas gratuitos. Instale **na ordem**.

### 3.1. Baixar este projeto

1. Abra a página do projeto no GitHub: https://github.com/onederson/the-3rd-birthday-recomp-android
2. Clique no botão verde **Code** e depois em **Download ZIP**.
3. Clique com o botão direito no ZIP baixado e escolha **Extrair tudo...**
4. Extraia para uma pasta **curta e sem espaços**, por exemplo `C:\t3b`.
   - Depois disso, a pasta `C:\t3b` deve ter dentro dela pastas como `android`, `runtime` e `scripts`. Se aparecer uma pasta a mais no meio (ex.: `C:\t3b\the-3rd-birthday-recomp-android-main\...`), mova o conteúdo dela para `C:\t3b`.

### 3.2. Python

1. Baixe em https://www.python.org/downloads/ (botão amarelo "Download Python").
2. Abra o instalador e, **antes de clicar em Install**, marque a caixinha **"Add python.exe to PATH"** (fica embaixo). Isso é importante.
3. Clique em **Install Now** e espere terminar.

### 3.3. MSYS2

1. Baixe em https://www.msys2.org (o link do instalador fica no passo 1 da página).
2. Instale com tudo no padrão (a pasta será `C:\msys64`).
3. No fim, ele abre uma janela preta. Se não abrir, procure no menu Iniciar por **"MSYS2 UCRT64"** e abra.
4. Nessa janela, digite (ou copie e cole com o botão direito) e aperte Enter:
   ```
   pacman -S --needed mingw-w64-ucrt-x86_64-gcc
   ```
5. Quando perguntar algo com `[Y/n]`, aperte **Enter**. Espere terminar e feche a janela.

### 3.4. Android Studio

1. Baixe em https://developer.android.com/studio e instale com tudo no padrão.
2. Abra o Android Studio uma vez. Ele mostra um assistente de configuração: clique **Next** em tudo, aceite as licenças ("Accept") e **espere ele baixar os componentes** (pode demorar).
3. Quando aparecer a tela "Welcome to Android Studio", pode fechar. Você não vai usar o Android Studio em si: ele só instala as ferramentas de Android que o projeto precisa.

---

## 4. Colocar o jogo na pasta do projeto

Copie o seu arquivo `.iso` para dentro da pasta `C:\t3b` (a mesma que tem `android`, `runtime`, `scripts`).

---

## 5. Montar o app (primeira vez: 10 a 40 minutos)

1. Abra a pasta `C:\t3b` no Explorador de Arquivos.
2. Clique na **barra de endereço** lá em cima (onde aparece o caminho da pasta), apague o que tem, digite `powershell` e aperte Enter. Abre uma janela azul ou preta já dentro da pasta certa.
3. Copie e cole este comando na janela e aperte Enter:
   ```
   powershell -ExecutionPolicy Bypass -File scripts\android_build.ps1
   ```
4. Espere. Vão aparecer muitas linhas de texto, isso é normal. Na primeira vez ele baixa mais algumas peças sozinho.
5. Deu certo quando a última linha for parecida com:
   ```
   APK: C:\t3b\android\app\build\outputs\apk\release\app-release.apk (162 MB)
   ```

Se aparecer texto vermelho e parar, veja a seção **Problemas comuns** no fim.

---

## 6. Preparar o celular

Para o computador conseguir instalar o app e mandar o jogo, ligue a "depuração USB" (uma permissão de desenvolvedor; pode desligar depois).

1. No celular, abra **Configurações > Sobre o telefone**.
2. Toque **7 vezes** em **Número da versão** (em alguns aparelhos fica em "Informações do software"). Vai aparecer "Agora você é um desenvolvedor".
3. Volte e abra **Configurações > Sistema > Opções do desenvolvedor** (o lugar muda um pouco de marca para marca; use a busca das Configurações e digite "desenvolvedor").
4. Ligue **Depuração USB**.
5. Ligue o celular no computador pelo cabo.
6. No celular, vai aparecer "Permitir depuração USB?". Marque **"Sempre permitir deste computador"** e toque em **Permitir**.

---

## 7. Instalar o app e mandar o jogo para o celular

Na mesma janela do passo 5 (ou abra de novo do mesmo jeito), cole e aperte Enter:

```
powershell -ExecutionPolicy Bypass -File scripts\android_build.ps1 -Install -PushIso
```

Isso faz três coisas: confere o app (rápido, já está montado), **instala** no celular e **copia o jogo** (1,4 GB) para o lugar certo. Espere aparecer `Success` e a cópia chegar a 100%.

Pronto! Pode desligar o cabo.

### Jeito alternativo (sem depuração USB)

Se não quiser ligar a depuração USB:

1. Copie o arquivo `app-release.apk` (caminho mostrado no fim do passo 5) para o celular e toque nele para instalar. O Android vai pedir para **permitir instalar apps desta fonte**: permita.
2. Abra o app uma vez e feche. Ele vai avisar que não achou o jogo (isso cria a pasta dele).
3. Ligue o celular no computador pelo cabo e, no celular, escolha o modo **Transferência de arquivos**.
4. No computador, abra o celular no Explorador de Arquivos e entre em: **Armazenamento interno > Android > data > org.t3brecomp.port > files**
5. Copie o seu `.iso` para dentro dessa pasta `files`.

---

## 8. Jogar

Abra o app **The 3rd Birthday** no celular. Na primeira vez a abertura pode demorar alguns segundos a mais.

- **Controles na tela**: analógico à esquerda para andar, botões à direita, direcional em cima à esquerda (no jogo original o direcional mexe a câmera).
- **Virar a câmera**: deslize o dedo em qualquer lugar vazio do **lado direito** da tela.
- **Câmera atrás da Aya**: dois toques rápidos no lado direito da tela.
- **Controle físico** (Bluetooth ou USB): funciona direto. Os botões na tela somem sozinhos quando você usa o controle.
- **Menu de configurações**: botão **Voltar** do celular (ou o gesto de voltar, ou o botão ☰ no topo da tela). O jogo pausa enquanto o menu está aberto.

### O que tem no menu

| Aba | Para que serve |
| :--- | :--- |
| **Gráficos** | Resolução (1x a 4x: mais alto = mais bonito e mais pesado), quadros por segundo (30 a 144), preencher a tela, efeitos |
| **Câmera** | Estilo da câmera, velocidade, inverter eixos |
| **Controles** | **Editar layout** dos botões na tela (arrastar, mudar tamanho), mapear o controle físico |
| **Trapaças** | Munição infinita e outras |
| **Sistema** | **Tamanho do texto** (Pequeno, Médio, Grande) e outras opções |

### Configuração recomendada para começar

1. Comece com **Resolução 2x** e **60 quadros por segundo**.
2. Se ficar liso, suba aos poucos (3x, 90/120/144). Se engasgar ou o som falhar, desça.
3. O jogo baixa a qualidade sozinho por um tempo se o celular não aguentar, e volta quando der.
4. Celular **quente** ou **carregando** fica mais lento: isso é normal em qualquer jogo pesado.

---

## 9. Seus saves (jogos salvos)

O jogo salva sozinho em certos pontos, como no PSP. Os saves ficam em **Android > data > org.t3brecomp.port > files > memstick**.

> **Atenção:** se você **desinstalar** o app, o Android apaga essa pasta inteira, **com os saves e o jogo**. Antes de desinstalar, copie a pasta `memstick` para o computador (pelo cabo, como no jeito alternativo do passo 7).

Para **atualizar** o app para uma versão nova, faça os passos 3.1 (baixe o ZIP novo para a mesma pasta), 5 e 7 de novo. Atualizar **não** apaga os saves.

---

## 10. Problemas comuns

| O que aparece | O que fazer |
| :--- | :--- |
| `No disc image (*.iso) found` | O `.iso` não está na pasta `C:\t3b`. Volte ao passo 4. |
| `MSYS2 not found` | Faça o passo 3.3 de novo (instale no padrão `C:\msys64` e rode o comando `pacman`). |
| `python` não é reconhecido | Reinstale o Python marcando **"Add python.exe to PATH"** (passo 3.2). Depois feche e abra a janela do PowerShell. |
| `could not decrypt the game program` | O `.iso` não é da versão ULUS10567 ou está corrompido. Faça a cópia do UMD de novo. |
| Erro falando de `JAVA_HOME`, `SDK` ou `NDK` | Abra o Android Studio de novo e deixe o assistente terminar de baixar tudo (passo 3.4). Se continuar, no Android Studio vá em **More Actions > SDK Manager > SDK Tools**, marque **NDK (Side by side)** e **CMake** e clique OK. |
| `adb` não encontrado ou `no devices` | Confira o passo 6: cabo de dados, depuração USB ligada e "Permitir" aceito no celular. Tire e coloque o cabo de novo. |
| No celular: "Your disc image of the game (.iso) was not found" | O jogo não chegou ao celular. Use o passo 7 (ou o jeito alternativo) e confira a pasta `Android > data > org.t3brecomp.port > files`. |
| O app fecha logo ao abrir | Seu celular pode não ter Vulkan ou não ser 64 bits. |
| Jogo lento ou som falhando | Abaixe a resolução e/ou os quadros por segundo no menu **Gráficos**. |

Ainda com problema? Abra um pedido de ajuda na aba **Issues** da página do projeto no GitHub, dizendo o modelo do celular e copiando o texto do erro.
