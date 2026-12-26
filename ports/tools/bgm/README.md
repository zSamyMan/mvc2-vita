# mvc2_bgm

Converte no computador uma música no ADX que o port toca nos cenários adicionados por mods
(`ux0:data/mvc_2/mods/stages/<cenário>/bgm.adx`). O arquivo sai pronto:
- ADX de 4 bits com cabeçalho versão 3 e loop;
- abaixo de 8 MB, que é o limite do port para ler a música inteira de antemão;
- no volume médio das músicas de cenário do disco (-17 dB).

Uso:

    mvc2_bgm [opções] MÚSICA...

- `MÚSICA`: um ou mais arquivos WAV, MP3, FLAC ou OGG.
  - M4A/AAC, WMA e outros: no Windows, pelos decodificadores do próprio sistema (Media Foundation); no Linux e no
    macOS, pelo ffmpeg, se estiver instalado.
  - No Windows também dá para arrastar as músicas sobre o `.exe`.
- Cada uma vira `MÚSICA.adx` ao lado do original. Renomeie para `bgm.adx` e coloque na pasta do cenário.

Opções:

| Opção | O que faz |
|---|---|
| `-s`, `--start TEMPO` | início do loop (segundos ou `m:ss.sss`) |
| `-e`, `--end TEMPO` | fim do loop, que volta ao início (junto com `--start`) |
| `-w`, `--whole` | a música inteira em loop |
| `-o`, `--output CAMINHO` | o arquivo a gravar (uma música) ou a pasta de saída |
| `-g`, `--gain DB` | muda o volume em DB (padrão: o volume das músicas do disco) |
| `-r`, `--rate HZ` | a taxa de amostragem (padrão: a mais alta que mantém o arquivo abaixo de 8 MB) |
| `-p`, `--preview` | grava também `MÚSICA_seam.wav`: 8 s antes do fim do loop e 8 s depois da volta, para ouvir a emenda |

Exemplos:

    mvc2_bgm "Theme of Ryu.mp3"
    mvc2_bgm -p -o bgm.adx "Theme of Ryu.mp3"
    mvc2_bgm -s 0:14.118 -e 0:50.115 "The Tower.mp3"

## O loop

Sem `--start`/`--end`, o loop é encontrado sozinho, em duas etapas:

1. **O trecho que se repete:** o programa compara o espectro da música com ela mesma, a cada distância de 25 s para
   cima, sempre antes do fade-out. Fica com o loop mais longo que se repete quase tão bem quanto o melhor, e cujo
   fim ainda cabe nos 8 MB.
2. **O ponto da emenda:** o fim do loop é ajustado amostra por amostra pela forma de onda.

A emenda recebe um crossfade de 46 ms. Assim, mesmo um rip que não se repete amostra por amostra (um vídeo, por
exemplo) emenda sem estalo. Se nada se repete com clareza, a música inteira vira o loop e o programa avisa.

Para conferir a emenda, use `-p` e ouça o `_seam.wav`: a volta acontece aos 8 s.

## Qualidade

- **Taxa:** 44,1 kHz, ou a mais alta entre 40, 36, 32, 30, 28 e 24 kHz que mantém o arquivo abaixo de 8 MB. Só a
  parte até o fim do loop é gravada. Em estéreo a 24 kHz, isso dá cerca de 4 min 56 s até o fim do loop.
- **Codificação:** em cada bloco, os nibbles são escolhidos contra o histórico do próprio decodificador do port
  (`dc_adx.c`), e a escala é a de menor erro.
- **Conferência:** no fim, o programa decodifica o ADX como o port faz e mostra a relação sinal/ruído.

## Compilar

Linux / macOS:

    cmake -S ports/tools/bgm -B build-bgm -DCMAKE_BUILD_TYPE=Release
    cmake --build build-bgm

Windows a partir do Linux (mingw-w64-gcc):

    cmake -S ports/tools/bgm -B build-bgm-win -DCMAKE_TOOLCHAIN_FILE=ports/tools/extract/mingw64.cmake
    cmake --build build-bgm-win

Windows (MSYS2 MinGW 64-bit):

    pacman -S mingw-w64-x86_64-gcc mingw-w64-x86_64-cmake
    cmake -S ports/tools/bgm -B build-bgm -G "MinGW Makefiles" -DCMAKE_BUILD_TYPE=Release
    cmake --build build-bgm

## Bibliotecas

- `dr_libs/dr_mp3.h` e `dr_libs/dr_wav.h`: [dr_libs](https://github.com/mackron/dr_libs), de David Reid. Domínio
  público ou MIT-0; a versão está em `dr_libs/VERSION.txt`.
- `dr_flac.h`: a cópia que acompanha o libchdr (`port/ext/libchdr`), com a mesma licença.
- libogg e libvorbis: a cópia do port (`port/ext/vorbis`), BSD-3-Clause (`COPYING`).
