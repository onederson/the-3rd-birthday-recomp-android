# Tarefa: camada win_compat para compilar o runtime no Android (arm64)

## Contexto
Projeto: port Android do recomp de The 3rd Birthday. O runtime em `runtime/src/rt/` foi escrito para Windows
(MSYS2/MinGW). Queremos que os MESMOS arquivos compilem no Android NDK (clang, bionic, API 29) com o
menor diff possivel em cada arquivo original, para facilitar merges futuros do upstream.

Estrategia obrigatoria: criar `runtime/src/rt/platform/win_compat.h` e `runtime/src/rt/platform/win_compat.c`
que implementam, sobre POSIX, o subconjunto da API Win32 que o runtime usa. Nos arquivos originais, a unica
mudanca permitida e trocar `#include <windows.h>` (e `<direct.h>`, `<winsock2.h>`) por:

```c
#ifdef _WIN32
#include <windows.h>
#else
#include "win_compat.h"
#endif
```

(mantendo os outros includes Windows dentro do `#ifdef _WIN32`). Excecoes pontuais com `#ifdef _WIN32`
so onde nao der para emular (listadas abaixo).

Verificacao existente: `bash scripts/android_syntax.sh` compila cada arquivo para aarch64-linux-android29
com `-fsyntax-only` e imprime `ok`/`FAIL` por arquivo.

## O que fazer
1. `win_compat.h` (so ativo quando `!defined(_WIN32)`), com tipos e macros: `DWORD, BOOL, HANDLE, LONG,
   LONG64, UINT, WORD, BYTE, LPVOID, LPCSTR, SIZE_T, INT_PTR, ULONGLONG, LARGE_INTEGER (QuadPart),
   MAX_PATH (260), INVALID_HANDLE_VALUE, INVALID_FILE_ATTRIBUTES, FILE_ATTRIBUTE_DIRECTORY,
   FILE_ATTRIBUTE_NORMAL, TRUE/FALSE, WINAPI (vazio), WIN32_FIND_DATAA (campos cFileName[MAX_PATH],
   dwFileAttributes, nFileSizeLow, nFileSizeHigh, ftLastWriteTime com dwLowDateTime/dwHighDateTime),
   WIN32_FILE_ATTRIBUTE_DATA / GetFileExInfoStandard`, `MB_*`/`ID*` usados pelos arquivos.
   Inclua somente o que os arquivos realmente usam (descubra rodando o script de verificacao).
2. Funcoes em `win_compat.c`:
   - `FindFirstFileA(pattern, fd)` / `FindNextFileA` / `FindClose`: pattern e "dir/curinga" (ex.: `saves/*`,
     `mods/*.toml`, `textures\\*.png`); aceitar `/` e `\\` como separador; usar opendir/readdir + fnmatch;
     pular `.` e `..` SO se o original os pularia? NAO: Windows devolve `.` e `..` para `dir/*`; mantenha
     igual ao Windows (devolve-los) porque o codigo original ja trata isso. Preencher atributos via stat.
     Sem match: devolver INVALID_HANDLE_VALUE e liberar o DIR.
   - `CreateDirectoryA(path, NULL)` -> mkdir 0775, retorna TRUE se criou, FALSE se ja existia ou erro.
     `_mkdir(path)` -> mkdir 0775, retorna 0/-1.
   - `GetFileAttributesA`, `GetFileAttributesExA` (tamanho e mtime), `DeleteFileA`, `MoveFileExA`/`MoveFileA`,
     `CopyFileA` SE usados.
   - `Sleep(ms)` (nanosleep), `QueryPerformanceFrequency` (1e9) / `QueryPerformanceCounter`
     (clock_gettime CLOCK_MONOTONIC em ns), `GetTickCount64` (ms monotonic), `timeBeginPeriod`/`timeEndPeriod` no-op.
   - `CreateThread(NULL,0,fn,arg,0,NULL)` -> pthread_create detached; a assinatura do fn e
     `DWORD WINAPI fn(LPVOID)`; devolver HANDLE nao nulo em sucesso. `CloseHandle` no-op seguro.
   - `InterlockedIncrement`, `InterlockedIncrement64`, `InterlockedDecrement`, `InterlockedExchange`
     com `__atomic` builtins (seq_cst), assinaturas iguais as do Win32 (ponteiro volatile LONG*).
   - `MessageBoxA(hwnd, text, title, flags)`: escreve no stderr "[MessageBox] title: text" e chama um
     hook opcional `int (*g_win_compat_msgbox)(const char*, const char*, unsigned)` se nao nulo;
     sem hook devolve IDOK para MB_OK e IDNO para MB_YESNO.
   - `_putenv("K=V")` -> setenv. `_fseeki64`/`_ftelli64` -> fseeko/ftello (off64). `_stricmp`/`_strnicmp`
     -> strcasecmp, `_snprintf` -> snprintf se usados.
   - `GetModuleFileNameA(NULL, buf, n)` -> readlink /proc/self/exe.
3. `__declspec(dllexport)` em `game_glue.c`: em `recomp.h` NAO mexer; em `win_compat.h` definir
   `#define __declspec(x) __attribute__((visibility("default")))`.
4. Fibers (`ConvertThreadToFiber`, `CreateFiberEx`, `SwitchToFiber`, `DeleteFiber`, `LPFIBER_START_ROUTINE`,
   `GetCurrentFiber` se usado): APENAS declare os prototipos em win_compat.h com tipos Win32
   (`LPVOID ConvertThreadToFiber(LPVOID); LPVOID CreateFiberEx(SIZE_T, SIZE_T, DWORD, LPFIBER_START_ROUTINE, LPVOID);
   void SwitchToFiber(LPVOID); void DeleteFiber(LPVOID);`, com `typedef void (WINAPI *LPFIBER_START_ROUTINE)(LPVOID);`).
   NAO implemente: outro arquivo (fiber_posix.c) fara isso.
5. Excecoes com `#ifdef _WIN32` no arquivo original (nada de emular):
   - `gui.c`: o caminho GDI/Win32 de janela (wndproc, DIB etc.) fica todo dentro de `#ifdef _WIN32`;
     no Android so o caminho SR_SDL3VK existe. Se gui_init sem SDL3 cair no GDI, no Android deve
     falhar com mensagem no stderr.
   - `gpu_sdl3vk/sdl3vk.c`: o texto com GDI (toast e menu, CreateFontA/TextOutA/CreateDIBSection etc.)
     e o PNG com GDI+: envolva SO esses blocos/funcoes em `#ifdef _WIN32` e, no `#else`, deixe stubs que
     nao desenham nada (`/* TODO android: text via stb_truetype */`) e PNG que retorna falha. Nao mude a
     assinatura de nenhuma funcao.
   - `ctrl_server.c`: e um canal de teste por socket; no Android `ctrlsrv_start()` vira no-op
     (envolver o corpo em `#ifdef _WIN32`), mas exporta as mesmas funcoes.
6. Ajuste `scripts/android_syntax.sh` so se precisar adicionar flags (nao remova arquivos da lista).

## Invariantes e caminhos de falha
- O build Windows (MinGW) tem de continuar identico: com `_WIN32` definido, nenhum arquivo muda de
  comportamento. Toda mudanca nos originais fica atras de `#ifdef _WIN32`/`#else`.
- FindFirstFileA: diretorio inexistente ou sem match -> INVALID_HANDLE_VALUE, sem vazar DIR*.
  FindNextFileA no fim -> FALSE. FindClose em handle valido libera tudo.
- Caminhos com `\\` vindos do codigo original devem funcionar (converter para `/` internamente).
- CreateThread que falha -> NULL.
- Nada de alocacao sem free nos caminhos de erro.

## PROIBIDO
- Mexer em `runtime/tools/`, `tools/`, `scripts/build.sh`, codigo gerado, `recomp.h`, `driver.c`,
  `h264_mf.c`, `osk_win.c`, `update.c`, `sched.c` alem do include (o scheduler fica para outra tarefa).
- Implementar fibers. Instalar pacotes. Rede. Arquivos novos alem de platform/win_compat.{h,c} e platform/win_compat_test.c.
- Mudar logica do jogo ou do renderizador.

## Verificacao
- `bash scripts/android_syntax.sh` -> todos `ok` EXCETO, aceitavel, `twinstick.c` e `cheats.c` se a unica
  falha for `'game_addrs.h' file not found` (arquivo gerado pelo build, fora do escopo).
- Teste do caminho de erro do FindFirstFileA: crie `runtime/src/rt/platform/win_compat_test.c` (main que
  testa: dir inexistente -> INVALID_HANDLE_VALUE; `dir/*.txt` com 2 arquivos .txt e 1 .bin -> 2 matches;
  `CreateDirectoryA` duas vezes -> TRUE depois FALSE; QueryPerformanceCounter monotono) e compile-o
  com a mesma clang para aarch64 com `-c` (sem rodar).
