# Tarefa: decoder H.264 dos videos do jogo no Android (AMediaCodec do NDK)

## Contexto
- Projeto: port Android do recomp de The 3rd Birthday (PSP). Os videos (PMF = MPEG-PS com H.264) sao
  decodificados no Windows por `runtime/src/rt/h264_mf.c` (Media Foundation). Leia esse arquivo inteiro:
  ele e a referencia de comportamento.
- Hoje no Android existe `runtime/src/rt/platform/android/h264_android.c` com stubs (create devolve -1).
  Voce vai SUBSTITUIR o conteudo desse arquivo por uma implementacao real.
- API publica (chamada por `runtime/src/rt/mpeg.c`, NAO mude as assinaturas):
  `int sr_h264_create(void); void sr_h264_destroy(int id); void sr_h264_feed(int id, const uint8_t *data, uint32_t len);
   uint32_t sr_h264_pending_bytes(int id); int sr_h264_frame(int id, int eos, uint8_t *dst, int frameWidth, int pixelMode);`
  O significado de cada uma, de cada retorno, do `pixelMode` e do `frameWidth` e exatamente o de h264_mf.c.
- Partes PORTAVEIS de h264_mf.c que devem ser reaproveitadas (copiar a logica, mesmas regras): o buffer de ES
  (`buf_reserve`, `es_append`, `es_compact`), o parser de pacotes MPEG-PS (`ps_parse_one`, `next_aud`, PTS),
  e a conversao `convert_frame` / `clamp8` de YUV para os formatos de pixel do PSP (mesmos coeficientes e
  mesmo arredondamento). So a parte Media Foundation (`mf_up`, `negotiate_output`, `dec_open`, `feed_one`,
  `pump_out`) muda para AMediaCodec.

## O que fazer
1. Decoder via `<media/NdkMediaCodec.h>` e `<media/NdkMediaFormat.h>` (biblioteca `mediandk`, API 29+):
   `AMediaCodec_createDecoderByType("video/avc")`, formato com `AMEDIAFORMAT_KEY_MIME`, largura/altura
   (480x272 de partida; ajuste ao `AMEDIACODEC_INFO_OUTPUT_FORMAT_CHANGED`), sem surface (saida em buffer).
2. Entrada: para cada access unit (o mesmo recorte por AUD que `next_aud`/`feed_one` fazem), `dequeueInputBuffer`
   com timeout 0..2000 us, copiar, `queueInputBuffer` com o PTS em microssegundos.
3. Saida: `dequeueOutputBuffer`; tratar `AMEDIACODEC_INFO_TRY_AGAIN_LATER`, `..._OUTPUT_FORMAT_CHANGED`
   (ler `AMEDIAFORMAT_KEY_COLOR_FORMAT`, `"stride"`, `"slice-height"`, `KEY_WIDTH/HEIGHT`, e o crop
   `"crop-left/top/right/bottom"` se existir) e `..._OUTPUT_BUFFERS_CHANGED`. Suportar os color formats
   19 (COLOR_FormatYUV420Planar / I420) e 21 (COLOR_FormatYUV420SemiPlanar / NV12) e 0x7FA30C04
   (Qualcomm NV12 tiled? NAO: se vier formato desconhecido, logar uma vez no stderr e devolver "sem frame").
   Converter para o formato PSP com a mesma conversao de h264_mf.c (adaptada para ler I420 ou NV12 com stride).
4. `eos != 0` em `sr_h264_frame`: enviar `AMEDIACODEC_BUFFER_FLAG_END_OF_STREAM` uma vez e drenar.
5. Log opcional igual ao de h264_mf.c (variavel `SR_MPEGLOG`). `SR_NOH264` continua desligando o decoder.

## Invariantes e caminhos de falha
- `sr_h264_create` que falha em qualquer passo (sem codec, configure/start com erro) libera tudo o que
  abriu e devolve -1; mpeg.c ja trata -1 (video sem imagem, audio segue).
- `sr_h264_destroy` em id invalido ou ja destruido: nao faz nada. Em id valido: stop + delete do codec e
  free dos buffers; o slot volta a ficar livre.
- Nenhuma chamada bloqueia mais que ~5 ms (o jogo chama isto no ritmo dos quadros).
- Erro de `AMediaCodec_*` no meio do video: logar uma vez, marcar o decoder como quebrado e passar a
  devolver "sem frame" sem crash.
- Buffer de saida sempre devolvido com `releaseOutputBuffer(..., false)`, em todos os caminhos.
- `frameWidth`/`pixelMode` invalidos: nao escrever em `dst`.

## PROIBIDO
- Mexer em qualquer arquivo alem de `runtime/src/rt/platform/android/h264_android.c` (e criar
  `runtime/src/rt/platform/android/h264_android_test.c` se quiser um teste).
- Mudar `mpeg.c`, `h264_mf.c`, assinaturas publicas. Instalar pacotes. Rede.
- Usar Java/JNI (so NDK C).

## Verificacao
- `bash scripts/android_syntax.sh runtime/src/rt/platform/android/h264_android.c` imprime `ok`.
- Revisao: cada caminho de falha acima tem o tratamento escrito no codigo (comentario curto apontando).
