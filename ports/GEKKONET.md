# Netplay com GekkoNet (PS Vita): plano

Substituir o motor de rollback próprio (`vita/net_session.c`) pelo [GekkoNet](https://github.com/HeatXD/GekkoNet)
(BSD-2), do mesmo jeito que o upstream ([gibletto/mvc2-naomi-dc](https://github.com/gibletto/mvc2-naomi-dc),
`ports/port/net/net_play.c`) já faz no PC, Linux, MiSTer e New 3DS. Os menus, as salas, o STUN, o hole punching e o
relay por MQTT continuam os nossos.

## Onde estamos e o que o upstream tem

| Peça | Nosso port (`ports/port/vita`) | Upstream |
|---|---|---|
| Menus e salas | `net_menu.c`, `net_room.c` (salas, START VERSUS, cartão do host, PRESET/ASPECT/build iguais) | `ctr_netmenu.c`, `netmenu_sdl.c` (código de sala) |
| Achar o outro | `net_online.c`: salas num broker MQTT público (TLS), STUN, hole punching, relay pelo broker; `net_adhoc.c` | `net_code.c` (STUN, códigos), `net_relay.c` + `mvc2_relay` (servidor próprio) |
| Sessão | `net_session.c`: anel de entradas, atraso negociado, rollback próprio (`rb_check`, `rb_base`, ROLL_MAX 8), hash próprio | `net_play.c` sobre o GekkoNet: sincronia de tempo, filas de entrada com ack, predição, rollback, checagem de dessincronia |
| Estado | `net_state.c`: data/bss do programa, blocos da RAM aprendidos, registradores e pilha da thread do jogo | `naomi_state.c` + `state_min.c` (lista mínima por trace) + `state_undo.c` (log de páginas com proteção de memória) |
| Quadro dirigido pelo front | `naomi_run_frame()` (já existe) | o mesmo `naomi_run_frame()`, chamado a cada `GekkoAdvanceEvent` |

O upstream mantém uma cópia do GekkoNet `236f9fd` com correções contra pares hostis, o campo `predicted` no evento
de avanço (para salvar só os quadros que podem ser desfeitos), `gekko_newest_input` e a correção do atraso que
cresce (`ext/gekkonet/VERSION.txt`). Vamos usar essa cópia, não a do HeatXD direto.

## O que o GekkoNet resolve

Os bugs que tivemos no rollback próprio vêm de coisas que o GekkoNet já faz e testa:

- **Saves e o ponto de volta:** quais quadros salvar e para qual voltar. O bug do `rb_base` sumia com saves.
- **Sincronia de tempo entre os lados:** `gekko_frames_ahead`, cada lado com o seu atraso contado.
- **Entradas redundantes com ack:** uma perda não para o jogo, e um pacote velho não é aplicado.
- **Atraso por lado:** `gekko_set_local_delay`, trocado só no começo de cada luta, sem a oscilação 3↔4 nos menus.
- **Dessincronia detectada:** `GekkoDesyncDetected`, com a soma de cada lado a cada N quadros.
- **Pacotes forjados ou malformados descartados** (correções do upstream).
- **Teste de estresse num console só:** `GekkoStressSession` volta N quadros a cada quadro e compara as somas. É
  o teste de determinismo que hoje não temos sem dois consoles.

## Arquitetura alvo

```
 net_menu.c (salas, ONLINE: NETCODE/DELAY)        jogo (programa DC)
        |                                                ^
 net_room.c (salas, START VERSUS, cartão)                | naomi_run_frame() por GekkoAdvanceEvent
        |                                                |
 NET_LINK: net_adhoc.c | net_online.c (UDP/punch | relay MQTT)
        |        ^                                       |
        |        | fila (thread das salas -> jogo)       |
        v        |                                       |
 vita/net_gekko.c: GekkoNetAdapter + sessão GekkoNet + eventos  ----> vita/net_state.c (save/load por ficha)
```

- **Adapter:** `send_data` vai para `net_room_send`, com um tipo novo `NET_GEKKO` no `net_proto.h`.
  `receive_data` esvazia uma fila SPSC que a thread das salas enche, porque o adapter é chamado na thread do jogo.
- **Estado:** o GekkoNet guarda `state_size` bytes por quadro salvo. Ali vai só uma ficha de 8 bytes (quadro e
  posição no anel). O estado de verdade fica no anel do `net_state.c`, com `window + 2` posições, sem duplicar
  megabytes no heap.
- **Início:** igual ao de hoje. O host manda as configurações e o cartão, e os dois reiniciam o programa dos mesmos
  padrões. A sessão GekkoNet começa no primeiro quadro depois disso.

## Fases

Cada fase termina com uma build testável e um critério de saída medido no log.

1. **Importar o GekkoNet** (`ports/port/ext/gekkonet`, cópia do upstream com `VERSION.txt` e licença; `NOTICE.md`).
   Ele é compilado como biblioteca C++20 (o GCC 15.2 do VitaSDK serve) com `GEKKONET_NO_ASIO` e `NDEBUG`.
   Ver se precisa de exceções e RTTI e quanto o executável cresce.
   *Saída:* compila e linka, sem mudar o comportamento.

   **Feita (2026-12-10).**
   - Cópia do upstream no commit `8f90e6b`, com o GekkoNet `236f9fd` mais as correções.
   - Alvo `mvc2_gekkonet` no `CMakeLists.txt`: C++20, `-O2`, `-ffp-contract=off`, com os enums do front.
   - `ninja gekko_link_test` (`vita/gekko_link_test.c`) roda uma sessão de estresse sobre um contador e linka com o
     newlib e a libstdc++ do VitaSDK, sem erros.
   - Custo: 81 KB de código do GekkoNet. Com a libstdc++ que ele puxa, o teste fica uns 216 KB maior que um
     executável vazio; no jogo será menos, porque o `mvc2dc` já linka a `stdc++`. Nada de data/bss próprio, e o
     iostream não entra.
   - O `std::random_device` está num `try/catch`: se falhar no Vita, a semente sai só do relógio.
   - O `mvc2dc` ainda não linka a biblioteca, e os spans não mudaram.
2. **Estresse local:** um modo de debug "ROLLBACK STRESS N" com `GekkoStressSession`, eventos de save/load ligados
   ao `net_state.c` por ficha, voltando N = 1..6 quadros a cada quadro, em luta e nos menus.
   *Saída:* nenhuma dessincronia em lutas longas, com hypers e nos 3 cenários pesados; save, load e resimulação
   medidos (ms médio e pior).

   **Construída (2026-12-11), aguardando teste no console.**
   - `vita/net_gekko.c`: a linha ROLLBACK STRESS `< N >` do menu de debug, com N de 1 a 8 (o anel guarda 10
     saves). O `vita_state_frame` do `net_state.c` chama o teste enquanto ele está ligado.
   - Etapas:
     1. espera uma luta (as barras desenhadas);
     2. liga o anel e passa 2 s aprendendo os blocos de RAM da luta;
     3. roda a sessão de estresse.

     Quando o conjunto de RAM cresce, a sessão é refeita depois que os blocos novos entram. O teste termina pelo
     menu ou 3 s depois que as barras somem (fim da luta ou pausa).
   - Cada slot do GekkoNet guarda só o número do quadro; o save fica no anel do `net_state.c`. A soma de cada save
     é feita por pedaço (`vita_state_live_sums`: partes de data/bss, estáticos do port, trechos da RAM). Um quadro
     refeito que sai diferente tem os pedaços que diferem nomeados no log.
   - Log: linhas `stress:` a cada 10 s e no fim, com as dessincronias (contadas pelo GekkoNet e pelos pedaços) e
     o custo médio e pior de save, soma, load, quadro refeito e trabalho total do quadro.
   - Removidos do menu os testes antigos: MEASURE GAME STATE (`vita_measure.c`), ROLLBACK TEST, NET TEST STUN/NAT
     (`net_stun.c`) e RESTART THE GAME.
   - `sets_grow` agora aumenta os buffers dos saves antes de mudar a lista de trechos da RAM. Antes, se o
     `realloc` falhasse, um save podia copiar além do buffer.

   **Primeiro teste (2026-12-11).** 8 testes com N = 2, 4 e 6: cerca de 11.900 quadros mostrados e 19.900 refeitos.
   - **Determinismo:** nenhuma dessincronia durante a luta.
   - **Uma exceção, no KO:** quadros 1137 e 1139 diferiram no bss `+EA1D4..+F1AA0`, que guarda o estado do
     carregamento do jogo (`load_*`, `dma_ctrl`, `snd_ctrl`, `gd_drv_req`). Foi no mesmo instante em que os
     arquivos da tela de vitória eram lidos do disco. O teste roda fora de sessão, com as leituras assíncronas
     normais, e não no modo de quadro fixo do `dc_gd.c` (`NET_READ_FRAMES`).
   - **Custos:**

     | Operação | Média | Pior |
     |---|---|---|
     | Save | 2,0 ms | 3 ms |
     | Load | 3,3 ms (N=2), 5,3 ms (N=4), 6,1 ms (N=6) | 8,4 ms |
     | Quadro refeito | 2,6–3,3 ms | 5–7,8 ms |
     | Somas por pedaço | 3,65 ms | — |

     O load cresce com N; a suspeita é o `tex_undo`, que recarrega cada textura uma vez por quadro desfeito. As
     somas por pedaço servem só ao teste.
3. **Adapter sobre o NET_LINK:** o tipo `NET_GEKKO`, a fila SPSC e o envio de qualquer thread. No relay MQTT, juntar
   os pacotes do GekkoNet de um quadro numa mensagem só (hoje o relay aceita um pacote por quadro). Os de
   sincronia e saúde não podem ser descartados.
   *Saída:* sessão conecta por AdHoc, Wi-Fi, buraco UDP e relay.
4. **`net_gekko.c` no lugar do núcleo do `net_session.c`:**
   - `vita_net_input` passa a pôr a entrada local e tratar os eventos (avanço, save, load);
   - `GekkoDesyncDetected` e `GekkoPlayerDisconnected` encerram com mensagem, usando a tela de CONNECTION LOST;
   - ritmo fixo de 60 Hz como o front do 3DS: segura um quadro quando o lado está à frente, nunca acelera.

   *Saída:* partidas completas por rollback, sem dessincronia, nos dois consoles.
   **Fases 3 e 4 construídas no modo por atraso (2026-12-11), aguardando teste com dois consoles.**
   - `net_proto.h`: versão 11, com o pacote `P_GEKKO` no lugar do `P_INPUT`. O `net_room.c` entrega esses
     pacotes ao `net_gekko_packet`.
   - `net_gekko.c`, a sessão:
     - adapter sobre o `net_room_send`, com uma fila (um escritor, um leitor) da thread das salas para a do jogo;
     - janela de predição 0, `limited_saving`, slot de 16 bytes, timeout de desconexão de 5 s;
     - atraso do host, igual nos dois lados;
     - soma rolante: 1/64 do data/bss do jogo por quadro (`vita_net_sum_part`, os mesmos intervalos excluídos de
       antes), comparada pelas checagens de saúde do GekkoNet;
     - ritmo pela regra do `net_step`: segura um quadro quando o lado está adiantado em quase todo o atraso;
     - log `netplay:` a cada 10 s e no fim da sessão.
   - `net_session.c`: ficou só o ciclo de vida (início, fim, reinício, cartão, relógio, CONNECTION LOST, HUD
     "PING/DELAY"). Saíram o anel de entradas, o reenvio, a espera, a sincronia de tempo, o rollback próprio e a
     comparação de hash por pedaço. A caixa NETCODE em ROLLBACK joga por atraso por enquanto.
   - `net_online.c`: no relay, os pacotes do GekkoNet de um quadro vão numa mensagem selada ("MV2B"); o receptor
     os separa de novo.
   - Teste de estresse:
     - usa o modo de leitura de quadro fixo;
     - qualquer operação de disco (abrir, ler, fechar, iniciar ou parar música) vira barreira: a sessão de estresse
       é refeita depois dela;
     - o log separa a cópia do load e o `tex_undo`;
     - o `tex_undo` recarrega cada textura uma vez por load.

   **NET LOOPBACK TEST (2026-12-11), para testar a sessão com um console só.**
   - Linha `NET LOOPBACK < ping >` no menu de debug, com ping de 0, 20, 60, 120 ou 200 ms.
   - Ele reinicia o programa numa sessão como host. O outro lado é uma segunda sessão GekkoNet (o convidado) numa
     thread no núcleo 2, a 60 Hz, que não roda o jogo e joga o jogador 2 como o jogador 1 jogou 8 quadros antes.
   - Rede simulada: metade do ping mais até 1/5 dele, fora de ordem, com 2% de perda.
   - As checagens de saúde do lado simulado usam as somas que o jogo calculou. Se a soma de um quadro ainda não
     existe, ele espera só lendo e enviando.
   - Com o teste rodando, X corta o enlace: a sessão cai como se o outro console tivesse sumido, e aparece a tela
     CONNECTION LOST.
   - Não cobre o determinismo entre dois jogos nem o rádio real.

   **Testes de 2026-12-11 e ajustes.**
   - Loopback a 60, 120 e 200 ms: a sessão funciona, sem travar, e o corte do enlace leva à tela CONNECTION LOST.
     Faltava margem para a variação da rede: a 200 ms o jogo ficou em 55–57 fps.
     - Agora as salas guardam também as idas e voltas lentas: em cada segundo a penúltima mais lenta, e a pior dos
       últimos 3 s.
     - O atraso passa a ser `ceil((lenta/2 + 12 ms) / 16,7)`, de 2 a 12 quadros (`net_room_delay_for`), como a
       margem de Wi-Fi do 3DS.
     - O menu mostra "Ping: N ms (slow ones M)".
   - Estresse N=4: a divergência do KO sumiu, e o load caiu de 5,3 para 4,4 ms. Apareceram duas rajadas de ~35
     quadros em que toda a área de luta do bss diverge, com a suspeita de RAM fora do conjunto salvo.
     - O diagnóstico novo, na primeira divergência, faz o hash da RAM inteira quando um quadro roda pela primeira vez
       e de novo quando ele é refeito.
     - Os blocos de fora do conjunto que diferem aparecem no log e entram no conjunto (a sessão é refeita).
     - Até 8 olhadas por teste.
   - O conjunto de RAM estava limitado a 64 trechos, e os blocos além disso ficavam sem ser salvos, sem nenhum aviso.
     Agora são 256, com aviso no log quando passar.

5. **Atraso e janela:**
   - atraso de cada lado escolhido do ping no começo de cada luta, como o `net_delay = auto` do upstream;
   - janela de predição limitada pelo orçamento de CPU (ver riscos), começando em 6;
   - `limited_saving` com o campo `predicted`;
   - modo DELAY (janela 0) mantido como opção da caixa NETCODE.
6. **Determinismo, com o que o upstream aprendeu:**
   - leituras de disco terminando no quadro em que foram pedidas durante a sessão: a thread do `dc_gd.c` e o
     cache precisam de um modo síncrono, e um quadro com leitura assíncrona vira barreira;
   - timers do jogo pela taxa combinada;
   - flush-to-zero no FPSCR;
   - `-ffp-contract=off`;
   - ponteiros normalizados na soma, como o nosso `same_word` e o `state_peer_image`;
   - som acertado depois do rollback (`snd_state`, `s3l_settle` e `dc_adx_settle` do upstream).
7. **Desempenho do save:**
   - **Sonda de páginas (2026-12-11, retirada):**
     - Pelo kubridge, a proteção em páginas de 4 KB funciona no heap, em blocos dele e no ELF: ~8,5 µs para
       proteger e ~14 µs por falta, e o handler de abort vale para o processo inteiro.
     - Porém dividir as páginas do segmento do executável (onde ficam o data e o bss do jogo) levou a crash da
       aplicação e a um reinício do sistema.
     - Não usar proteção de memória ali.
   - **Lista mínima (2026-12-11):**
     - `port/tools/state_min_vita.py` acha na build (`all.o`, `objects.rsp`) as variáveis do `state_min.c` do
       upstream (`port/tools/state_min_upstream.txt`), pelo id FNV "tipo:módulo:nome#n" do `state_syms.py` dele.
     - Gera `gen/dc/state_min_vita.c`: 159 nomes, 36 trechos, ~145 KB, contra 530 KB do save completo. 27 ids
       pequenos (586 bytes) não casam. O `work_buff` vem por um alias de tamanho.
     - No `net_state.c`, o save e o load ao vivo usam esses trechos. A linha ROLLBACK SAVE do menu escolhe entre
       a lista mínima e o save completo.
     - A checagem do estresse soma o estado completo da memória viva em blocos de 1 KB. Um bloco que diverge
       aparece como `data/bss +offset` e é marcado "NOT IN THE SAVE" quando fica fora da lista; o
       `gen/dc/state_min_vita.txt` dá o nome da variável.
     - O relatório divide o custo do save (pilha e regiões, partes, RAM).
     - **Primeiro teste:** divergiu desde o 2º quadro e crashou em `work_list_move` (rotina nula). A lista do
       upstream não cobre a nossa build: ficam de fora `scr:spd/dx/dy/dz/*_ang`, `select:*`,
       `work:col_send_buff`, `work:sys_work`, `sprite:tile_buff`. O padrão voltou a ser FULL.
     - **SAVE PROFILE (menu de debug):** marca os blocos de 1 KB das partes do save completo que cada quadro
       escreve. As marcas se acumulam entre execuções em `ux0:data/mvc_2/saveprofile.txt`. Copiado para
       `port/tools/state_profile_vita.txt` (depois rodar `cmake .`), o gerador soma esses blocos à lista. O
       arquivo só vale para spans do mesmo tamanho.
     - **Primeiro perfil (2026-12-11, uma partida inteira de arcade):**
       - Marcou 158 KB nos primeiros 40 s; depois, só mais 7 KB em ~25 min, total 165 blocos.
       - Com a lista do upstream, o save fica em 22 trechos, 171 KB (contra 530 KB do completo).
       - **Validação (2 lutas, ~14 mil quadros, N=4):**
         - Nenhum bloco `NOT IN THE SAVE`.
         - Luta 1: 0 desyncs.
         - Luta 2: 5 surtos (52 desyncs, um de 36 quadros), todos em blocos que o save guarda: o pool
           `work_buff` (slots ~26 e ~229, efeitos). É o mesmo padrão dos surtos já vistos com o save FULL, então
           não vem da lista.
       - **Custos:** save 2,3 → 0,58 ms; cópias do load 3,1 → 1,0 ms; load total 4,9 → 2,8 ms. A recarga de
         texturas (1,8 ms) passou a ser o maior custo do load.
       - **2026-12-11:** a lista mínima virou o padrão do rollback, nas sessões e no estresse. FULL fica no menu.
     - **Diagnóstico dos surtos:** a checagem do estresse guarda uma cópia das partes no primeiro run dos últimos 6
       quadros (3,2 MB, só no teste). Para os 12 primeiros surtos, o log traz:
       - as primeiras palavras que divergem (valor antes e depois);
       - para o pool `work_buff`: o slot, a lista (`work_kind`) e a rotina (`work_func`, relativa a
         `naomi_run_frame`);
       - quais blocos de 4 KB dos buffers do `bss_skip` (não salvos, amostrados) também mudaram.
   - log de páginas como o `state_undo.c`, com a proteção de memória pelo kubridge (exceções de escrita) no lugar do
     `mprotect`, ou o modo por comparação;
   - a lista mínima do `state_min.c` adaptada ao nosso programa DC.
8. **Limpeza e documentação:**
   - retirar o rollback antigo do `net_session.c`;
   - números do GekkoNet no HUD de quadros (ping, quadros de correção);
   - relatório no fim da partida;
   - atualizar o `MULTIPLAYER.md`.

## Situação em 2026-12-12

- **Fases 1 e 2:** feitas. O último estresse (N=4, 7.907 quadros mostrados, 23.661 refeitos) deu 0 dessincronias.
- **Fases 3 e 4:** prontas no modo por atraso e testadas só no loopback. Falta o teste com dois consoles. A sessão
  real ainda usa janela 0: a opção ROLLBACK do menu joga por atraso.
- **Fase 7:** feita para uma janela curta. Load 1,06 ms, quadro refeito 1,88 ms, save 0,73 ms (eram 3,3–6,1, 2,6–3,3
  e 2,0 ms). Cortes nos quadros refeitos: `vita/net_tiles.c`.
- **Próxima, fase 5:** rollback de até 2 quadros na sessão real, com atraso local, testado no loopback:
  - adapter com save/load do `net_state.c` (hoje só a soma) e disco como barreira;
  - correção só quando o palpite erra; `limited_saving`;
  - custo médio da correção: cerca de 1,1 + 2,6 ms por quadro; 3 quadros já encostam nos 16,7 ms.
- **Depois:** fase 6 nos dois consoles (só o estresse local foi validado) e fase 8.

## Situação em 2026-12-14: rollback de até 2 quadros na sessão real (fase 5)

- **Escolha do host:** NETCODE em ROLLBACK. O `delay` do NET_SESSION continua sendo o atraso inteiro pedido pelo ping
  (`net_room_delay_for`). Na luta, cada lado usa esse atraso menos 2 quadros, no mínimo 1 em AUTO; a caixa DELAY
  (0–3) fixa outro valor, mas nunca abaixo desse piso. Fora da luta (menus, carregamentos) o jogo roda por atraso,
  com o atraso inteiro. Cada lado troca o próprio atraso e a janela de predição quando quer
  (`gekko_set_local_delay`, `gekko_set_input_prediction_window`).
- **Na luta:** 120 quadros com o anel ligado para aprender a RAM, depois janela 2. O save só acontece antes de um
  quadro rodado com palpite. Quando os controles chegam diferentes do palpite, o load volta ao quadro anterior ao
  primeiro errado, e os quadros seguintes rodam de novo sem desenho. O anel desliga 60 quadros depois que as barras
  somem.
- **Disco:** um quadro com palpite que vai abrir, ler ou fechar um arquivo, ou iniciar ou parar uma música, espera
  ali pelos controles (`vita_gekko_disc_op`, chamada por `dc_disc_op`). Se o palpite estava certo, segue; se estava
  errado, o quadro é abandonado na hora (`board_frame_drop`) e roda de novo depois do load. Com uma leitura pendente
  não há palpite, e nos 20 quadros depois do disco volta o atraso inteiro.
- **Somas:** as partes da soma rolante voltam com o load, e o registro reescreve os quadros refeitos. O GekkoNet,
  sem `limited_saving`, manda a checagem de saúde de 1 quadro em 16 (antes era todo quadro) e só de quadros
  confirmados. Novo `gekko_incorrect_frame`.
- **Ritmo:** com palpites, segura um quadro a partir de 0,5 quadro à frente, e solta um quadro inteiro depois de 3
  esperas seguidas.
- **Caixa ROLLBACK (2026-12-14, noite):** de 2F a 8F, o máximo de quadros com palpite. Vai nos bits 1–3 do
  `netcode` do NET_SESSION (valor − 2); vale a do host. O atraso na luta é o atraso inteiro menos essa janela.
- **HUD:** "PING Nms  DELAY d  Rollback:XF", em que X é quantos quadros a última correção refez (0 depois de meio
  segundo sem correção). Os apelidos dos dois jogadores aparecem embaixo da barra de vida e das barras dos parceiros
  de cada lado (`vita_net_hud_names`, desenhados em `rd_vgl.c`).
- **Música acelerada (corrigida, build 23:20:02):** o laço principal fazia um quadro de som a cada volta, inclusive
  nas voltas em que a sessão só segurava o ritmo (`ng_hold`, "held to keep level"). Nas lutas com rollback o Vita
  segurava ~100 voltas a cada 10 s: 700 quadros de música para 600 do jogo, a fila cheia descartando ~100. Os holds
  e os descartes batiam um a um no log. Agora `vita_gekko_take_held()` diz ao laço que a volta não rodou quadro, e
  nenhum som é feito nela. A linha "the sound:" segue nos relatórios.
- **Teste no PC:** `pc-guest/rollback.sh` e `rollbacks.sh` (ver PCGUEST.md). Em 6 sessões de convidado contra
  convidado, com 8 a 70 ms (+ variação), botões aleatórios e operações de disco falsas, houve 0 dessincronias. A
  repetição sem rollback dos controles gravados deu 0 quadros diferentes. Numa sessão de 15.000 quadros: 2.888
  quadros com palpite, 296 voltas e 44 quadros abandonados no disco. No emulador, o load leva cerca de 0,06 ms e o
  quadro refeito cerca de 2,3 ms. Falta o teste com o Vita.

## O que o 3DS do upstream ensina (2026-12-11)

O 3DS **não faz rollback**. O `ctr_net.c` declara `lockstep = 1` e o `3DS.md` diz: "rollback costs more than a
frame here". Ele joga só por atraso (janela de predição 0, nada é refeito) e exige um New 3DS. Se o outro lado
pedir rollback, os dois jogam por atraso. O que o faz caber em 60 FPS:

- **Nenhum save:** com `state_sums_only`, o slot do GekkoNet tem 16 bytes e a checagem de saúde pede só a soma.
- **Soma rolante barata:** `state_sum_rolling` soma 1/256 da RAM e das variáveis do jogo a cada quadro. O GekkoNet
  compara essa soma, e uma dessincronia encerra a partida com mensagem; não há ressincronização.
- **Atraso pelo ping:** meia ida e volta + 4 ms + 8 ms de folga para pacotes do Wi-Fi que chegam atrasados, de 1 a
  10 quadros. É o maior dos dois lados, decidido uma vez no começo da partida e mantido.
- **Ritmo fixo:** a tela roda a 59,83 Hz. O lado mais rápido segura um quadro de vez em quando, distribuído por
  igual, para seguir a taxa combinada, e nunca pula nem acelera quadros (`catches_up = 0`).
- **A rede fora do quadro:** o socket roda numa thread no núcleo 2, e o `net_poll` lê os pacotes enquanto um
  quadro é segurado ou espera a entrada do outro lado.

O rollback do upstream existe só no PC, no Linux e no MiSTer. Ele ficou barato com o log de páginas
(`state_undo.c`, com `mprotect`, cerca de 30 páginas de 4 KB escritas por quadro) e com a lista mínima de variáveis
(`state_min.c`), e não copiando o estado inteiro.

## Riscos

- **CPU da resimulação.** A lógica do jogo leva 1–3,5 ms por quadro (pior com hypers), sem desenho. Uma volta de 4
  quadros custa até cerca de 14 ms no quadro da correção. Mitigação:
  - atraso local de 1–2 para manter as correções curtas;
  - janela limitada;
  - resimulação sem desenho nem som (já é assim);
  - medir na fase 2 antes de fixar os limites.
- **Memória.** O heap tem cerca de 5 MB livres em luta. O anel de estados não pode crescer com a janela sem
  checagem: se for preciso, usar fichas com saves incrementais (fase 7).
- **Leituras de disco e o cache de 688 arquivos.** É o ponto mais provável de dessincronia, então a fase 6 é
  obrigatória antes de liberar.
- **Relay MQTT.** A latência do broker (centenas de ms) não serve para rollback. Pelo relay, usar DELAY com atraso
  alto, ou avisar o jogador.
- **Cross-play com o upstream (PC/3DS) não é objetivo.** O programa, o estado e o aperto de mão são outros.
