/*
 * net_proto.h  The multiplayer's packets (ports/MULTIPLAYER.md): the rooms' (net_room.c) and the session's
 * (net_session.c), each after the same header.
 */

#ifndef NET_PROTO_H
#define NET_PROTO_H

#include <stdint.h>

#define NET_MAGIC 0x4e32564du      /* "MV2N" */
#define NET_VERSION 10

enum {
    P_BEACON = 1, P_JOIN, P_ACCEPT, P_REFUSE, P_PING, P_PONG, P_LEAVE,
    P_SESSION,      /* host: a session's settings, its memory card to follow */
    P_CARD,         /* host: a piece of its memory card */
    P_CARD_ACK,     /* guest: a piece had */
    P_READY,        /* guest: the card whole */
    P_GO,           /* host: both start (again until GO_ACK) */
    P_GO_ACK,
    P_INPUT,        /* either: its controls for the frames up to one, and a hash of its game's state */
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

#define NET_SUBS 16
#define NET_INPUTS 32   /* each input packet's frames: half a second, so a burst of losses costs nothing */

typedef struct {
    NET_HEAD h;
    uint32_t session;
    uint32_t frame;                 /* in[NET_INPUTS - 1]'s; in[i] is frame - (NET_INPUTS - 1) + i's */
    uint16_t in[NET_INPUTS];        /* the JVS switches */
    uint32_t hash_frame, hash;      /* the state's hash at a frame's start (hash_frame ~0: none yet) */
    uint32_t sub[NET_SUBS];         /* that hash's part of the game's data and bss in NET_SUBS pieces, each hashed:
                                       a desync's log names the pieces that differ */
    uint32_t t_send;                /* the sender's clock as it sent this (microseconds, wrapping) */
    uint32_t t_echo, t_hold;        /* the other's last t_send had, and how long ago (the round trip: now - t_echo -
                                       t_hold; 0, 0 before one) */
    int16_t ahead_q8;               /* how far ahead of the other the sender sees itself, in 256ths of a frame */
    uint8_t cur_delay;              /* the sender's delay now */
    uint8_t ask_delay;              /* out of a fight, the delay the sender asks of the other (its controls came that
                                       late lately): 0 for none */
    uint32_t now_frame;             /* the frame the sender was at (its delay may change: frame is not that + delay) */
} NET_INPUT;

#endif
