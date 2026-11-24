# Tarefa: controles por toque (camada Java sobre o jogo)

## Contexto
- App Android: `android/app/src/main/java/org/t3brecomp/port/GameActivity.java` (estende `org.libsdl.app.SDLActivity`).
  O SDL coloca a SurfaceView do jogo em `SDLActivity.mLayout` (ViewGroup estatico protegido, um RelativeLayout).
- O lado nativo JA EXISTE (nao mexa em C): `libmain.so` exporta
  `Java_org_t3brecomp_port_TouchControls_nativeTouch(JNIEnv*, jclass, jint buttons, jint lx, jint ly)`.
  Logo a classe Java deve ser `org.t3brecomp.port.TouchControls` com
  `static native void nativeTouch(int buttons, int lx, int ly);` (a lib ja e carregada pelo SDLActivity; nao chame loadLibrary).
- `buttons` = mascara de bits do PSP: SELECT 0x0001, START 0x0008, UP 0x0010, RIGHT 0x0020, DOWN 0x0040,
  LEFT 0x0080, L 0x0100, R 0x0200, TRIANGLE 0x1000, CIRCLE 0x2000, CROSS 0x4000, SQUARE 0x8000,
  e MENU 0x80000000 (abre/fecha o menu de configuracoes; com ele aberto, direcional/X/O navegam no menu).
- `lx, ly` = analogico esquerdo 0..255 (128 = centro, y cresce para baixo); `-1, -1` = analogico solto.

## O que fazer
1. Criar `android/app/src/main/java/org/t3brecomp/port/TouchControls.java`: `View` transparente, tela cheia,
   que desenha os controles com `Canvas` (sem bitmaps/recursos; formas e texto simples) e trata multitoque.
   Layout em paisagem (unidades em dp, escala pela menor dimensao da tela; margens para cantos arredondados):
   - Analogico esquerdo: metade esquerda inferior. Analogico "flutuante": o centro e onde o dedo encostou
     dentro da zona (terco inferior-esquerdo, ~45% da largura x 60% da altura, abaixo do direcional nao);
     raio ~60dp; desenha base (circulo) e pino. Valor = deslocamento/raio limitado a 1, convertido para
     0..255 (128 centro). Em repouso desenha a base num lugar padrao, mais transparente.
   - Direcional (UP/DOWN/LEFT/RIGHT): acima do analogico, lado esquerdo, cruz de 4 botoes ~44dp
     (no jogo o direcional controla a camera).
   - Botoes de face (lado direito inferior, em losango): TRIANGLE em cima, CROSS embaixo, SQUARE a esquerda,
     CIRCLE a direita; ~56dp cada; simbolos desenhados (triangulo, X, quadrado, circulo) nas cores PSP
     discretas.
   - L e R: retangulos arredondados nos cantos superiores esquerdo e direito (~90x44dp).
   - SELECT e START: pequenos (~64x30dp), centro-inferior, lado a lado.
   - MENU: botao pequeno (~40dp) no topo central com icone de 3 linhas.
   - Tudo semitransparente (preenchimento branco ~20% alfa, contorno ~45%; pressionado ~45%/80%).
2. Multitoque: rastrear cada ponteiro (`getPointerId`) em `onTouchEvent`
   (ACTION_DOWN/POINTER_DOWN/MOVE/UP/POINTER_UP/CANCEL). Um ponteiro que comeca na zona do analogico fica
   preso ao analogico ate soltar. Os demais pressionam o botao sob o dedo; arrastar para outro botao troca
   (permite deslizar entre X e O). Hitbox de cada botao ~20% maior que o desenho.
   A cada mudanca de estado calcular mascara + analogico e chamar `nativeTouch` (so quando mudar) e
   `invalidate()`. Em ACTION_CANCEL ou ao perder o foco: soltar tudo (`nativeTouch(0, -1, -1)`).
   Vibracao curta (`performHapticFeedback(HapticFeedbackConstants.VIRTUAL_KEY)`) ao pressionar um botao.
3. Esconder com controle fisico: em `GameActivity`, sobrescrever `dispatchKeyEvent` e `dispatchGenericMotionEvent`:
   se o evento vier de `InputDevice.SOURCE_GAMEPAD` ou `SOURCE_JOYSTICK` (ou de um teclado fisico
   alfabetico), esconder o overlay (`setVisibility(GONE)` + `nativeTouch(0,-1,-1)`); sempre chamar `super`.
   Voltar a mostrar no proximo toque na tela: sobrescrever `dispatchTouchEvent` na Activity e, se o overlay
   estiver escondido, torna-lo visivel (e deixar o evento seguir).
4. Em `GameActivity.onCreate` (depois de `super.onCreate`): se `mLayout != null`, criar o `TouchControls` e
   `mLayout.addView(view, new RelativeLayout.LayoutParams(MATCH_PARENT, MATCH_PARENT))` para ficar POR CIMA
   da SurfaceView. Manter o callback de Voltar que ja existe em `GameActivity` intacto.
5. Persistir nada por enquanto (sem configuracao de layout).

## Invariantes
- O overlay nunca bloqueia o jogo quando escondido (GONE).
- Nenhum toque deixa botao "preso": todo ponteiro que sobe/cancela libera o que segurava.
- `nativeTouch` so e chamado na thread de UI; nao chamar a cada MOVE se nada mudou.
- Nao alterar `SDLActivity`/arquivos do SDL (pasta `android/deps`), nem C, nem o manifest.

## PROIBIDO
- Mexer em arquivos fora de `android/app/src/main/java/org/t3brecomp/port/`.
- Adicionar dependencias (AndroidX etc.), recursos XML ou imagens. Rede.

## Verificacao
Compilar o Java do app: `"C:\Program Files\Git\bin\bash.exe" scripts/android_java_check.sh` deve terminar com exit 0.
