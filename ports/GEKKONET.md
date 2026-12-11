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
3. **Adapter sobre o NET_LINK:** o tipo `NET_GEKKO`, a fila SPSC e o envio de qualquer thread. No relay MQTT, juntar
   os pacotes do GekkoNet de um quadro numa mensagem só (hoje o relay aceita um pacote por quadro). Os de
   sincronia e saúde não podem ser descartados.
   *Saída:* sessão conecta por AdHoc, Wi-Fi, buraco UDP e relay.
4. **`net_gekko.c` no lugar do núcleo do `net_session.c`:**
   - `vita_net_input` passa a pôr a entrada local e tratar os eventos (avanço, save, load);
   - `GekkoDesyncDetected` e `GekkoPlayerDisconnected` encerram com mensagem, usando a tela de CONNECTION LOST;
   - ritmo fixo de 60 Hz como o front do 3DS: segura um quadro quando o lado está à frente, nunca acelera.

   *Saída:* partidas completas por rollback, sem dessincronia, nos dois consoles.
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
   - log de páginas como o `state_undo.c`, com a proteção de memória pelo kubridge (exceções de escrita) no lugar do
     `mprotect`, ou o modo por comparação;
   - a lista mínima do `state_min.c` adaptada ao nosso programa DC.
8. **Limpeza e documentação:**
   - retirar o rollback antigo do `net_session.c`;
   - números do GekkoNet no HUD de quadros (ping, quadros de correção);
   - relatório no fim da partida;
   - atualizar o `MULTIPLAYER.md`.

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
