# mvc2_extract

Extrai no computador os arquivos do disco de Marvel vs. Capcom 2 (Dreamcast, USA), exatamente como o port faz no
console na primeira execução. Útil para não esperar a extração no Vita.

Uso:

    mvc2_extract IMAGEM_OU_PASTA [PASTA_DE_SAÍDA]

- `IMAGEM_OU_PASTA`: a imagem (`.chd`, `.gdi` com as trilhas, `.cue` com os `.bin`, `.iso` ou só a trilha 3) ou a
  pasta onde ela está.
- `PASTA_DE_SAÍDA`: onde os arquivos vão (padrão: uma pasta `disc` ao lado da imagem).

Depois copie todo o conteúdo da pasta de saída, com as subpastas, para `ux0:data/mvc_2/disc` no Vita. Os arquivos
ficam em 32 subpastas por um hash do nome (`disc/N/SELTEX.BIN`), como o console os extrai. A imagem original não é
alterada.

## Compilar

Linux / macOS:

    cmake -S ports/tools/extract -B build-extract -DCMAKE_BUILD_TYPE=Release
    cmake --build build-extract

Windows (MSYS2 MinGW 64-bit, gera um .exe estático):

    pacman -S mingw-w64-x86_64-gcc mingw-w64-x86_64-cmake
    cmake -S ports/tools/extract -B build-extract -G "MinGW Makefiles" -DCMAKE_BUILD_TYPE=Release
    cmake --build build-extract
