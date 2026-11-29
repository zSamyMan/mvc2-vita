# Multiplayer (PS Vita): desenho

Versus entre dois consoles: primeiro AdHoc (local, sem roteador), depois online. Este documento junta o estudo
das implementações de referência, os critérios do projeto e a arquitetura proposta. A etapa 1 está implementada (em teste).

## Critérios

1. Dois consoles só lutam entre si com o mesmo `PRESET` e o mesmo `ASPECT_RATIO`.
2. O Versus usa sempre os personagens (e cores, extras) desbloqueados pelo host.
3. Sincronia, baixa latência e desempenho são prioridade máxima.
4. Primeiro o AdHoc; em paralelo, o estudo e a estrutura do online.
5. Esquema de salas: um console cria a sala, o outro entra, e os dois jogam.
6. O menu de salas reaproveita os assets do jogo (como o menu de configurações: o mármore, as pílulas, o oval).

## O que as referências fazem

**vitaQuake** (`source/net_adhoc_psp2.c`, GPL-3.0) e **Crash Team Racing High Octane** (branch
`adhoc-multiplayer`, `platform/native_adhoc.c`, GPL-3.0) conectam do mesmo jeito:

- módulos `SCE_SYSMODULE_NET` e `SCE_SYSMODULE_PSPNET_ADHOC`; `sceNetInit` com 1 MB de memória, `sceNetCtlInit`,
  `sceNetAdhocInit`, `sceNetAdhocctlInit` com um ID de produto (`"CTRN00001"`, `"QUAK00001"`);
- o diálogo do sistema `sceNetCheckDialog` em modo `SCE_NETCHECK_DIALOG_MODE_PSP_ADHOC_CONN` põe o console no
  grupo AdHoc (nenhum dos dois chama `sceNetAdhocctlCreate/Join` direto);
- depois, um socket **PDP** (datagramas, como UDP) por `sceNetAdhocPdpCreate` numa porta fixa, sem bloqueio; o host
  e o convidado se acham por **broadcast** (MAC `FF:FF:FF:FF:FF:FF`).

O vitaQuake usa o protocolo do Quake (servidor com autoridade), que não serve para um jogo de luta. O CTR resolve o
mesmo problema que o nosso, e o modelo dele é o que adotamos:

- **lockstep com atraso de entrada**: 2 quadros de atraso; cada pacote leva as entradas dos últimos 6 quadros
  (redundância contra perda) e confirma o último quadro recebido do outro;
- **sessão**: o host anuncia (`HELLO`), o convidado responde, o host manda `WELCOME` com as configurações e os
  desbloqueios dele (o nosso critério 2), e um pacote de sessão com as sementes aleatórias;
- **dessincronia**: um hash do estado a cada 30 quadros; se diferirem, o host manda um **snapshot** do estado em
  blocos de 1 KB e os dois retomam dali;
- **queda**: batimentos a cada 0,5 s; sem notícias por 5 s, a sessão cai e os dois voltam ao menu.

## Por que lockstep (e não rollback)

Rollback (como GGPO) volta o jogo alguns quadros e o refaz a cada entrada atrasada: precisa salvar e restaurar o
estado inteiro várias vezes por quadro. O estado do MvC2 são os 32 MB de RAM do jogo (mais o do port); copiar isso
leva milissegundos e estouraria os 16,7 ms do quadro. No AdHoc a latência é de poucos milissegundos, e 2 quadros
de atraso (33 ms) quase não se sentem. Fica o lockstep, com o atraso ajustável.

## Arquitetura

```
 menu de salas (port, vita/net_menu.c)     jogo (programa)        port
        |                                      |                    |
  criar / entrar / lista        host_input() por quadro    vita/net_session.c: sessão, lockstep, hash, snapshot
        |                                      |                    |
        +-------------- net_link (vita/net_link_adhoc.c | depois net_link_udp.c) ---------------+
```

- **`net_link`**: o transporte, uma interface pequena (abrir, enviar a um par ou em broadcast, receber sem
  bloquear, fechar). Primeiro o AdHoc (PDP); depois o UDP da internet, com a mesma interface. O resto não sabe
  qual é.
- **Thread de rede própria**, em núcleo e prioridade que não disputem com o render: recebe os pacotes assim que
  chegam (sem esperar o quadro) e envia as entradas logo que o jogo as lê. Corta a latência de um quadro inteiro.
- **Entrada do jogo**: cada quadro, `host_input()` (o port) entrega ao jogo as entradas do quadro N: as locais
  lidas N−2 quadros antes e as remotas do quadro N. Se a remota ainda não chegou, o quadro espera (com limite);
  como as entradas viajam com 6 quadros de redundância, uma perda isolada não chega a parar o jogo.
- **Lados**: o host é o jogador 1, o convidado o jogador 2; cada console lê o seu controle como sendo o do seu
  lado.

### Início sincronizado

O lockstep só funciona se os dois consoles começarem **idênticos**. O estado está nos 32 MB de RAM do jogo, mais
algumas peças do port: o gerador `nlRand` da biblioteca, o contador de quadros que o timer do jogo lê
(`syTmrGenGetCount`), as configurações. Ao começar a partida (entrar no Versus pela sala):

1. o convidado manda ao host o `PRESET`, o `ASPECT_RATIO` e a versão do port; se não forem iguais, a entrada é
   recusada com a mensagem do motivo (critério 1);
2. o host congela no começo de um quadro e manda um **snapshot**: a RAM do jogo comprimida (a maior parte é zero
   ou repetida) e o estado do port; o convidado aplica e confirma. Como o snapshot é a RAM do host, os desbloqueios
   e as opções do Versus já vêm dele (critério 2); os do convidado voltam ao fim da sessão (o save dele nunca é
   tocado);
3. os dois começam o lockstep no mesmo quadro.

O snapshot leva alguns segundos no AdHoc (uma tela de "sincronizando"), uma vez por sala.

### Durante a luta

- a cada 30 quadros, um hash pequeno do estado que importa (`Sys`, `vs_sys_work`, os 6 `pl_work`, as sementes);
  diferente, ressincroniza por snapshot e anota no log o quadro e as estruturas que divergiram;
- o atraso de entrada fica em 2 quadros no AdHoc; se a rede piorar (entradas chegando tarde), sobe para 3;
- a pausa e os menus do jogo funcionam pelas entradas sincronizadas (não pelo toque, que fica de fora na sessão).

### Riscos

- **Determinismo**: o jogo é determinístico pelas entradas (arcade), mas qualquer coisa do port que o jogo leia e
  que dependa do tempo real quebra a sincronia. Já vistos: a leitura assíncrona do disco (`MVC2_GD_ASYNC`, fica
  desligada na sessão), o timer por quadros (sincronizado pelo snapshot), a CPU de som numa thread (as esperas do
  jogo por ela só seguram laços de carga, sem mudar estado; a medir com os hashes).
- **Memória**: o snapshot de 32 MB comprimido precisa de um buffer temporário; será feito em blocos.
- **Desempenho**: a thread de rede e a compressão não podem tocar o quadro do jogo; medido no overlay.

## Menu de salas

Uma tela no estilo do menu de configurações (a referência: "ONLINE VERSUS", "CREATE A ROOM", "JOIN A ROOM",
"BACK", a caixa de descrição, os ícones de X e O), com os mesmos assets do jogo e o toque direto:

- **ADHOC VERSUS**: criar sala (o host espera, mostrando o próprio nome), entrar numa sala (a lista das salas por
  perto, com o nome do host e se o `PRESET`/`ASPECT_RATIO` batem), voltar;
- a entrada pelo menu principal do jogo: **VERSUS** abre o menu de salas no PS Vita (o PS TV mantém o Versus local);
- o diálogo AdHoc do sistema aparece uma vez, ao entrar no menu de salas.

## Online (estudo)

A mesma sessão e o mesmo lockstep, com outro `net_link`:

- **transporte**: UDP pelos sockets da `SceNet` (o console no Wi-Fi comum);
- **servidor de salas (lobby)**: um serviço pequeno guarda as salas abertas e apresenta os dois consoles um ao
  outro; não passa o jogo por ele;
- **NAT**: os consoles trocam pacotes direto por *UDP hole punching* (o lobby diz a cada um o endereço público do
  outro); quando o NAT não deixa, um **relay** repassa os pacotes (mais latência);
- **atraso adaptativo**: medido pelo ping na entrada da sala; `atraso = ceil(ping/2 / 16,7 ms) + 1` quadros
  (≈ 3 a 5 quadros para pings de 50 a 100 ms);
- **o que fica igual**: o snapshot inicial, os hashes, a ressincronização, os critérios 1 e 2;
- **a decidir**: onde hospedar o lobby e o relay, e o custo; a imagem de referência ("Server ping", "Players
  online") já prevê isso na tela.

Rollback no online seria o próximo passo de qualidade, mas exige reduzir o estado salvo a cada quadro (só as
estruturas que mudam); fica para depois de o lockstep estar estável.

## Etapas

1. **`net_link` AdHoc**: os módulos, o diálogo do sistema, o socket PDP, o broadcast; um teste de eco entre dois
   consoles, com a latência medida. **Feito** (`vita/net_adhoc.c`, `vita/net_echo.c`): menu de debug, linhas
   `ADHOC: CREATE ROOM (HOST)` / `ADHOC: JOIN ROOM (GUEST)`; o status (sala, recusa por PRESET/ASPECT/build, RTT
   mín/méd/máx e perdas) na terceira linha do menu e no log (`net:`). Produto/NP id AdHoc `MVC200002`, porta PDP
   31902, thread `net_echo` prioridade 96 no núcleo 0.
   Medido em 2026-11-28 (dois PS Vita, ~4 min): RTT mín 2,5 / méd 4,5 / máx 24,3 ms, nenhuma perda (2427 pings
   respondidos de 2427 a 10/s), 60 FPS sem mudança. Lições: o recebimento bloqueante com timeout do PDP travava a
   thread (agora sem bloqueio + 1 ms de sono); `sceNetAdhocPdpSend` devolve 0 no sucesso, não os bytes.
2. **Menu de salas**: criar, listar, entrar; a checagem de `PRESET`/`ASPECT_RATIO`. **Feito (em teste)**: VERSUS no
   menu principal abre o menu (só no PS Vita; o PS TV mantém o Versus local com dois controles), pelo gancho
   `host_net_versus()` em `home_menu_decide` (`net_hooks.h`, `naomi/host_net.c` → `vita/net_menu.c`). O jogo espera
   na sua thread enquanto o menu roda (o som segue por `sdl_audio_frame` a cada vblank); o desenho reaproveita o do
   menu de configurações (`vita/menu_gfx.h`). A rede: `vita/net_room.c` (BEACON/JOIN/ACCEPT/REFUSE/PING/LEAVE). O
   teste de eco do menu de debug saiu.
3. **Início sincronizado** (em teste; mudou do snapshot): em vez de 32 MB de RAM e das tabelas do port (texturas
   registradas, arquivos abertos, a pilha do jogo), o host manda ao convidado o cartão de memória (128 KB, em peças
   de 1 KB com ack), `SECRET_FACTOR` e o relógio; os dois reiniciam só o programa do jogo (`game_restart`: board_stop,
   RAM zerada, dados do programa de volta, quadros do 0, `nlRand` = 1) e rodam do quadro 0. Na sessão: leituras do
   disco síncronas, relógio = o do host + quadros/60, toque, debug e troféus do convidado desligados; o cartão do
   convidado nunca é tocado (`net_vmu_A1.bin`). `vita/net_session.c`, protocolo em `vita/net_proto.h`.
4. **Lockstep** (em teste): atraso 2, 8 quadros por pacote, espera até 5 s; host = P1, convidado = P2; START
   injetado para o P1 a cada 20 quadros até o jogo escolher VERSUS sozinho (`home_menu.c`); ao voltar ao menu
   principal depois do Versus, a sessão acaba e os dois reiniciam com o próprio cartão. Um hash de 1/64 dos dados do
   programa por quadro vai junto das entradas; diferença → `net: DESYNC` no log com o endereço.
5. **Hashes e ressincronização**, queda de conexão, volta ao menu.
6. **Online**: o `net_link` UDP, o lobby, o hole punching e o relay.
