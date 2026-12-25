/*
 * net_proto.h  The multiplayer's packets (ports/MULTIPLAYER.md): the rooms' (net_room.c) and the session's
 * (net_session.c), each after the same header.
 */

#ifndef NET_PROTO_H
#define NET_PROTO_H

#include <stdint.h>

#define NET_MAGIC 0x4e32564du      /* "MV2N" */
#define NET_VERSION 14      /* 14: ids from keys, numbered and tagged packets online; 13: the session carries the room's TIME LIMIT; 12: the rooms compare the mods and REMATCH; 11: the session's frames are GekkoNet's */

enum {
    P_BEACON = 1, P_JOIN, P_ACCEPT, P_REFUSE, P_PING, P_PONG, P_LEAVE,
    P_SESSION,      /* host: a session's settings, its memory card to follow */
    P_CARD,         /* host: a piece of its memory card */
    P_CARD_ACK,     /* guest: a piece had */
    P_READY,        /* guest: the card whole */
    P_GO,           /* host: both start (again until GO_ACK) */
    P_GO_ACK,
    P_GEKKO,        /* either: a GekkoNet message (net_gekko.c) after the header and the session */
};

typedef struct {
    uint32_t magic;
    uint16_t version;
    uint8_t type, pad;
    uint32_t seq;
} NET_HEAD;

#define NET_CARD_BYTES (128 * 1024)
#define NET_CARD_PIECE 1024
#define NET_CARD_PIECES (NET_CARD_BYTES / NET_CARD_PIECE)

typedef struct {
    NET_HEAD h;
    uint32_t session;
    uint32_t clock;     /* the host's time (seconds from 1970): the game's clock in the session, from it */
    uint8_t unlock;     /* the host's SECRET_FACTOR=UNLOCKED */
    uint8_t card;       /* a memory card follows (0: the host has none, a blank one) */
    uint8_t delay;      /* the frames between a control's reading and its frame (from the round trip) */
    uint8_t netcode;    /* the host's ONLINE boxes: bit 0 rollback; bits 4-6 its DELAY box + 1 (0: AUTO, the round trip's) */
    uint8_t fight_time; /* the host's TIME LIMIT box: the game's round_time_no + 1 (0: the card's GAME OPTION) */
    uint8_t pad2[3];
} NET_SESSION;

#define NET_DELAY_MIN 2
#define NET_DELAY_MAX 12

typedef struct {
    NET_HEAD h;
    uint32_t session;
    uint16_t piece, pad;
    uint8_t data[NET_CARD_PIECE];
} NET_CARD;

typedef struct {
    NET_HEAD h;
    uint32_t session;
    uint16_t piece, pad;
} NET_CARD_ACK;

typedef struct {
    NET_HEAD h;
    uint32_t session;
} NET_STEP;     /* P_READY, P_GO, P_GO_ACK */

#define NET_SUBS 16     /* net_session.c's check: a 64th of the game's statics in this many pieces */

typedef struct {
    NET_HEAD h;
    uint32_t session;
    /* GekkoNet's message follows */
} NET_GEKKO;

#define NET_GEKKO_MOST 1200     /* a GekkoNet message's bytes at most (more is dropped) */

#endif
