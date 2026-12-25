/*
 * net_online.c  The rooms' link over the internet (net_link.h's net_link_online), on naoh-ac's plan (its netplay.c,
 * zlib, KiddRwxSsj): the rooms on a free public MQTT broker over TLS (net_mqtt.c), the two consoles' addresses
 * learnt by STUN and exchanged sealed, a UDP hole punched between them, and the broker relaying the packets when
 * no hole can be punched. No server of the port's own.
 *
 * To net_room.c it is a link like the others, so the rooms, the session's start and the session itself are the same
 * code over AdHoc, the Wi-Fi network and the internet:
 *
 *   a host's room   net_room broadcasts its BEACON while it waits: the beacon is published as the retained message
 *                   mvc2vita/v1/rooms/<id> (with this console's X25519 public key), refreshed, and cleared once the
 *                   beacons stop (or by the broker, the connection's will, if the console drops off)
 *   the rooms       each room retained on the broker is handed to net_room as a BEACON from an address of its own (a
 *                   slot: 'O', its number), so net_room lists it as it lists the rooms nearby
 *   a join          net_room's JOIN to a room's slot starts the pairing: a KNOCK to the host's inbox (mvc2vita/v1/
 *                   inbox/<id>), sealed for it (X25519, then XChaCha20-Poly1305 with a key hashed from the secret and
 *                   both public keys) with this console's public and local addresses; the host's sealed ANSWER with
 *                   its own. Both then send PUNCH datagrams to each other's addresses until each hears that the other
 *                   heard it (the hole is open both ways), PUNCH_US at most; failing that, the RELAY: the packets
 *                   sealed into the other's inbox. The JOIN held meanwhile goes out once a way is had.
 *   the packets     to a slot: by the hole (UDP), or sealed into the broker (the session's GekkoNet messages
 *                   bundled, one broker message a frame at most: none is dropped)
 *
 * The addresses only travel sealed, for the one console they are meant for. A console's id is its public key's hash, so
 * no one speaks under another's id (a room or a message whose id is not its key's is dropped). A pairing has an epoch
 * (the guest's token and a nonce of the host's, from the KNOCK and its ANSWER: a KNOCK sent again makes another);
 * every packet of it to the peer is numbered (one count for the relay's and the hole's) and one of another epoch or a
 * number already had is dropped (a replay); the hole's datagrams carry a keyed Blake2b tag of the epoch's key of their
 * own direction, so a datagram from the peer's address is taken only when the peer made it. The broker's client id is random (a client with another's would put it off).
 * Messages from unknown keys cost an X25519: taken only as a KNOCK while hosting, 8 a second at most. The broker's connection, its TLS and
 * its reads are on a thread of its own (the lobby's, core 2, low priority): net_room's thread and the game's only
 * queue for it, and never wait on the network.
 */

#include <pthread.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <psp2/kernel/processmgr.h>
#include <psp2/kernel/rng.h>
#include <psp2/kernel/threadmgr.h>
#include <psp2/net/net.h>
#include <psp2/net/netctl.h>
#include <psp2/sysmodule.h>

#include "monocypher.h"
#include "naomi_host.h"
#include "net_link.h"
#include "net_mqtt.h"
#include "net_proto.h"
#ifdef MVC2_PC_GUEST
#include "pc_guest.h"
#endif

#define ROOT "mvc2vita/v1"
#define ONLINE_MEMORY (512 * 1024)
#define PEERS 8
#define HELLO_MOST 160
#define DGRAM_MOST 1400
#define TAG_BYTES 16                /* a datagram by the hole: its number (8) and tag (8) after it */
#define PUNCH_BYTES (16 + TAG_BYTES)
#define DERIVES_A_SECOND 8
#define OUT_MOST 48
#define IN_MOST 64
#define KEEPALIVE_S 30
#define CONNECT_US 15000000ull      /* the broker's connection, the open's wait for it at most */
#define ROOM_REFRESH_US 25000000ull
#define ROOM_STALE_US 70000000ull
#define HOSTING_US 2000000ull       /* net_room's beacons stopped this long: the room cleared */
#define KNOCK_EVERY_US 1000000ull
#define KNOCK_MOST_US 10000000ull
#define PUNCH_EVERY_US 100000ull
#define PUNCH_US 6000000ull
#define RELAY_BUNDLE_US 16000ull    /* the session's GekkoNet messages through the broker: bundled, a frame apart */
#define BEACON_EVERY_US 250000ull
#define PEER_IDLE_US 30000000ull

static const struct {
    const char* host;
    unsigned short port;
} brokers[] = {
    { "test.mosquitto.org", 8883 },     /* first: emqx's public broker drops past ~10 messages a second (naoh-ac) */
    { "broker.emqx.io", 8883 },
};
#define NBROKERS (int)(sizeof brokers / sizeof brokers[0])

static const struct {
    const char* host;
    unsigned short port;
} stuns[] = {
    { "stun.cloudflare.com", 3478 },
    { "stun.l.google.com", 19302 },
};

enum { W_NONE, W_KNOCKING, W_PUNCHING, W_DIRECT, W_RELAY, W_REFUSED };
enum { M_KNOCK = 1, M_ANSWER, M_RELAY };

typedef struct {
    int used;
    int is_room;                    /* a room listed from the broker (this console a guest of it) */
    char id[25];                    /* the other console's id, hex */
    uint8_t pub[32], key[32];
    uint8_t tx_key[32], rx_key[32];   /* the directions' keys: this console's sending, the other's */
    uint8_t hnonce[8], epoch[8];    /* the pairing's: the host's nonce, the epoch (from the token and it) */
    int epoch_set;
    uint8_t old_tokens[4][8];       /* the host's: its guest's last pairings' tokens (a KNOCK replayed is not one) */
    int old_next;
    uint8_t tx_mac[32], rx_mac[32]; /* the epoch's tag keys, a direction each */
    uint64_t tx_ctr;                /* this console's packets to it, numbered from 1 (the relay's and the hole's) */
    uint64_t rx_top, rx_mask;       /* the highest number had from it and the 64 below it (bit 0: rx_top) */
    uint8_t hello[HELLO_MOST];      /* the room's BEACON, as its host's net_room made it */
    int hello_len;
    uint64_t seen;
    int way;                        /* W_* */
    uint8_t token[8];
    uint32_t pub_ip, lan_ip;        /* the other's addresses, network order */
    uint16_t pub_port, lan_port;
    uint32_t ip;                    /* the hole's, once punched */
    uint16_t port;
    int heard_us;                   /* its punch said it heard ours */
    uint64_t since, last_send, last_rx;
    uint8_t pending[DGRAM_MOST];    /* a datagram for it held until there is a way (the JOIN) */
    int pending_len;
    /* the session's GekkoNet messages for the relay, bundled ("MV2B", then each one's length in 2 bytes and its bytes):
       none of them can be dropped, and a message to the broker each costs far more than one with several */
    uint8_t bundle[DGRAM_MOST];
    int bundle_len;
    uint64_t bundle_at;
} PEER;

typedef struct {
    char topic[96];
    uint8_t data[DGRAM_MOST + 160];
    int len, retain;
} OUT;

typedef struct {
    int slot;
    uint8_t data[DGRAM_MOST];
    int len;
} IN;

static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
static PEER peers[PEERS];
static uint8_t peer_gen[PEERS];     /* a slot's taking, in its address: a slot taken again is another console */
static uint64_t derive_window;
static int derive_count;
static OUT out_q[OUT_MOST];
static unsigned out_head, out_tail;
static IN in_q[IN_MOST];
static unsigned in_head, in_tail;

static char my_id[25];
static uint8_t my_sk[32], my_pub[32];
static int sock = -1, net_here, ctl_here;
static uint32_t my_lan_ip, my_pub_ip;
static uint16_t my_lan_port, my_pub_port;
static uint32_t stun_ip;
static uint16_t stun_port;
static uint8_t stun_tid[12];
static uint64_t stun_last;
static int stun_tries;
static uint8_t hosting_hello[HELLO_MOST];
static int hosting_len;
static uint64_t hosting_at, room_published_at;
static int room_published;
static uint64_t last_beacons;
static int beacon_next;
static SceUID lobby_thread = -1;
static volatile int lobby_quit, lobby_up, lobby_failed;
static char lobby_why[96];
static unsigned msgs_in, msgs_out, rooms_in;    /* the log's: the lobby's traffic, a report's */

static uint64_t now_us(void) {
    return sceKernelGetProcessTimeWide();
}

static void random_bytes(void* p, unsigned n) {
    uint8_t* b = p;
    while (n > 0) {
        unsigned k = n < 32 ? n : 32;
        sceKernelGetRandomNumber(b, k);
        b += k, n -= k;
    }
}

static void hex(const uint8_t* b, int n, char* out) {
    static const char d[] = "0123456789abcdef";
    int i;
    for (i = 0; i < n; i++) {
        out[2 * i] = d[b[i] >> 4], out[2 * i + 1] = d[b[i] & 15];
    }
    out[2 * n] = 0;
}

static void slot_addr(int slot, NET_ADDR* a) {
    memset(a, 0, sizeof *a);
    a->b[0] = 'O';
    a->b[1] = (uint8_t)slot;
    a->b[2] = slot < PEERS ? peer_gen[slot] : 0;
}

static int addr_slot(const NET_ADDR* a) {
    return a->b[0] == 'O' && a->b[1] < PEERS && a->b[2] == peer_gen[a->b[1]] ? a->b[1] : -1;
}

static int resolve(const char* host, uint32_t* out) {
    SceNetInAddr addr;
    int rid = sceNetResolverCreate("mvc2_online", NULL, 0), rc;
    if (rid < 0) {
        return 0;
    }
    rc = sceNetResolverStartNtoa(rid, host, &addr, 0, 0, 0);
    sceNetResolverDestroy(rid);
    if (rc < 0) {
        host_log("online: %s not found (%08X)", host, (unsigned)rc);
        return 0;
    }
    *out = addr.s_addr;
    return 1;
}

static void udp_to(uint32_t ip, uint16_t port, const void* data, int len) {
    SceNetSockaddrIn a;
    if (sock < 0 || ip == 0) {
        return;
    }
    memset(&a, 0, sizeof a);
    a.sin_len = sizeof a;
    a.sin_family = SCE_NET_AF_INET;
    a.sin_port = port;
    a.sin_addr.s_addr = ip;
    sceNetSendto(sock, data, (unsigned)len, 0, (SceNetSockaddr*)&a, sizeof a);
}

/* a console's id is the first 12 bytes of its public key's hash: no one can speak under another's id without its
   secret key (a message names its sender's id and carries its key; the two must agree) */
static void id_of(const uint8_t pub[32], char out[25]) {
    uint8_t h[12];
    crypto_blake2b(h, sizeof h, pub, 32);
    hex(h, sizeof h, out);
}

static int id_ok(const char* id, const uint8_t pub[32]) {
    char want[25];
    id_of(pub, want);
    return strcmp(id, want) == 0;
}

/* the hole's tag keys, one a direction: the lower public key's sending, the higher's */
static void hole_keys(PEER* p) {
    uint8_t m[33];
    int low = memcmp(my_pub, p->pub, 32) < 0;
    memcpy(m, p->key, 32);
    m[32] = low ? 1 : 2;
    crypto_blake2b(p->tx_key, 32, m, sizeof m);
    m[32] = low ? 2 : 1;
    crypto_blake2b(p->rx_key, 32, m, sizeof m);
    crypto_wipe(m, sizeof m);
}

static void put64(uint8_t* b, uint64_t v) {
    int i;
    for (i = 0; i < 8; i++) {
        b[i] = (uint8_t)(v >> (8 * i));
    }
}

static uint64_t get64(const uint8_t* b) {
    uint64_t v = 0;
    int i;
    for (i = 7; i >= 0; i--) {
        v = v << 8 | b[i];
    }
    return v;
}

/* a pairing's epoch from its token and the host's nonce: the numbers start again, the tag keys are the epoch's */
static void epoch_start(PEER* p) {
    uint8_t m[40];
    memcpy(m, p->token, 8);
    memcpy(m + 8, p->hnonce, 8);
    crypto_blake2b(p->epoch, 8, m, 16);
    memcpy(m, p->tx_key, 32);
    memcpy(m + 32, p->epoch, 8);
    crypto_blake2b(p->tx_mac, 32, m, 40);
    memcpy(m, p->rx_key, 32);
    crypto_blake2b(p->rx_mac, 32, m, 40);
    crypto_wipe(m, sizeof m);
    p->tx_ctr = 0, p->rx_top = 0, p->rx_mask = 0;
    p->epoch_set = 1;
}

/* a packet's number from the peer: 1 when new (noted), 0 when had already or too old (64 behind) */
static int rx_fresh(PEER* p, uint64_t c) {
    uint64_t d;
    if (c == 0) {
        return 0;
    }
    if (c > p->rx_top) {
        d = c - p->rx_top;
        p->rx_mask = (d >= 64 ? 0 : p->rx_mask << d) | 1;
        p->rx_top = c;
        return 1;
    }
    d = p->rx_top - c;
    if (d >= 64 || (p->rx_mask >> d & 1)) {
        return 0;
    }
    p->rx_mask |= 1ull << d;
    return 1;
}

/* the tag of b[0..n) (the packet and its number) */
static void tag_of(const uint8_t key[32], const uint8_t* b, int n, uint8_t tag[8]) {
    crypto_blake2b_keyed(tag, 8, key, 32, b, (size_t)n);
}

static int tag_same(const uint8_t a[8], const uint8_t b[8]) {
    unsigned d = 0;
    int i;
    for (i = 0; i < 8; i++) {
        d |= (unsigned)(a[i] ^ b[i]);
    }
    return d == 0;
}

/* a datagram to the peer by the hole: numbered and tagged */
static void hole_send(PEER* p, const void* data, int len) {
    uint8_t b[DGRAM_MOST + TAG_BYTES];
    if (len > DGRAM_MOST) {
        return;
    }
    memcpy(b, data, (size_t)len);
    if (!p->epoch_set) {
        return;
    }
    put64(b + len, ++p->tx_ctr);
    tag_of(p->tx_mac, b, len + 8, b + len + 8);
    udp_to(p->ip, p->port, b, len + TAG_BYTES);
}

/* a datagram by the hole: its own length when the peer's (tag right, number new), else 0 */
static int hole_take(PEER* p, const uint8_t* b, int n) {
    uint8_t tag[8];
    if (n < TAG_BYTES || !p->epoch_set) {
        return 0;
    }
    tag_of(p->rx_mac, b, n - 8, tag);
    if (!tag_same(tag, b + n - 8) || !rx_fresh(p, get64(b + n - TAG_BYTES))) {
        return 0;
    }
    return n - TAG_BYTES;
}

/* ---- the sealing ---- */

/* the two consoles' key: the X25519 secret hashed with both public keys, the lower first (the same on both) */
static void derive(const uint8_t their_pub[32], uint8_t key[32]) {
    uint8_t raw[32], m[96];
    int mine_low = memcmp(my_pub, their_pub, 32) < 0;
    crypto_x25519(raw, my_sk, their_pub);
    memcpy(m, raw, 32);
    memcpy(m + 32, mine_low ? my_pub : their_pub, 32);
    memcpy(m + 64, mine_low ? their_pub : my_pub, 32);
    crypto_blake2b(key, 32, m, sizeof m);
    crypto_wipe(raw, sizeof raw);
    crypto_wipe(m, sizeof m);
}

/* an inbox message: "MV2I", its type, 3 bytes; the sender's id (24) and public key; the nonce, the MAC, the sealed
   body. The header is the sealing's associated data */
#define MSG_HEAD (4 + 4 + 24 + 32)
#define MSG_SEAL (24 + 16)

static void inbox_topic(const char* id, char* out, int n) {
    snprintf(out, (size_t)n, ROOT "/inbox/%s", id);
}

static int seal(uint8_t* out, int type, const uint8_t key[32], const void* body, int len) {
    uint8_t* nonce = out + MSG_HEAD;
    memcpy(out, "MV2I", 4);
    out[4] = (uint8_t)type, out[5] = out[6] = out[7] = 0;
    memcpy(out + 8, my_id, 24);
    memcpy(out + 32, my_pub, 32);
    random_bytes(nonce, 24);
    crypto_aead_lock(out + MSG_HEAD + MSG_SEAL, nonce + 24, key, nonce, out, MSG_HEAD, body, (size_t)len);
    return MSG_HEAD + MSG_SEAL + len;
}

static void out_put(const char* topic, const void* data, int len, int retain);

/* a relayed packet (or bundle) into the peer's inbox: the epoch and its number first, sealed with them */
static void relay_put(PEER* p, const void* data, int len) {
    uint8_t body[16 + DGRAM_MOST], m[MSG_HEAD + MSG_SEAL + 16 + DGRAM_MOST];
    char t[96];
    if (len > DGRAM_MOST || !p->epoch_set) {
        return;
    }
    memcpy(body, p->epoch, 8);
    put64(body + 8, ++p->tx_ctr);
    memcpy(body + 16, data, (size_t)len);
    inbox_topic(p->id, t, sizeof t);
    out_put(t, m, seal(m, M_RELAY, p->key, body, 16 + len), 0);
    crypto_wipe(body, sizeof body);
}

/* ---- the queues (any thread, under lock) ---- */

static void out_put(const char* topic, const void* data, int len, int retain) {
    OUT* o;
    if (out_head - out_tail >= OUT_MOST || len > (int)sizeof o->data) {
        return;     /* the broker can't keep up: dropped (what matters is sent again) */
    }
    o = &out_q[out_head % OUT_MOST];
    snprintf(o->topic, sizeof o->topic, "%s", topic);
    memcpy(o->data, data, (size_t)len);
    o->len = len, o->retain = retain;
    out_head++;
}

static void in_put(int slot, const void* data, int len) {
    IN* q;
    if (in_head - in_tail >= IN_MOST || len > DGRAM_MOST) {
        return;
    }
    q = &in_q[in_head % IN_MOST];
    q->slot = slot;
    memcpy(q->data, data, (size_t)len);
    q->len = len;
    in_head++;
}


static void bundle_flush(PEER* p, uint64_t t);

/* a datagram for peer p by its way (under lock) */
static void deliver(int slot, const uint8_t* data, int len) {
    PEER* p = &peers[slot];
    if (p->way == W_DIRECT) {
        hole_send(p, data, len);
    } else if (p->way == W_RELAY) {
        /* the type read as a byte: the packet need not be aligned */
        if (len >= (int)sizeof(NET_HEAD) && data[offsetof(NET_HEAD, type)] == P_GEKKO && len + 6 <= DGRAM_MOST) {
            /* into the bundle the lobby's thread sends a frame apart (sent first when it would overflow) */
            if (p->bundle_len + 2 + len > DGRAM_MOST) {
                bundle_flush(p, now_us());
            }
            if (p->bundle_len == 0) {
                memcpy(p->bundle, "MV2B", 4);
                p->bundle_len = 4;
            }
            p->bundle[p->bundle_len] = (uint8_t)len, p->bundle[p->bundle_len + 1] = (uint8_t)(len >> 8);
            memcpy(p->bundle + p->bundle_len + 2, data, (size_t)len);
            p->bundle_len += 2 + len;
        } else {
            relay_put(p, data, len);
        }
    }
}

/* peer p's bundle sealed into its inbox (under lock) */
static void bundle_flush(PEER* p, uint64_t t) {
    if (p->bundle_len <= 4) {
        return;
    }
    relay_put(p, p->bundle, p->bundle_len);
    p->bundle_len = 0, p->bundle_at = t;
}

static void way_set(int slot, int way, const char* why) {
    PEER* p = &peers[slot];
    if (p->way == way) {
        return;
    }
    p->way = way;
    host_log("online: %s %.8s...: %s", way == W_DIRECT ? "a direct way to" : way == W_RELAY ? "the relay to" : "pairing with",
             p->id, why);
    if ((way == W_DIRECT || way == W_RELAY) && p->pending_len > 0) {
        deliver(slot, p->pending, p->pending_len);
        p->pending_len = 0;
    }
}

/* ---- the punches: "MV2P", the token, heard (the other's punch had) ---- */

static void punch_send(PEER* p) {
    uint8_t m[PUNCH_BYTES];
    memcpy(m, "MV2P", 4);
    memcpy(m + 4, p->token, 8);
    m[12] = (uint8_t)(p->ip != 0), m[13] = m[14] = m[15] = 0;
    if (!p->epoch_set) {
        return;
    }
    put64(m + 16, ++p->tx_ctr);
    tag_of(p->tx_mac, m, 24, m + 24);
    if (p->ip != 0) {
        udp_to(p->ip, p->port, m, sizeof m);
    } else {
        udp_to(p->pub_ip, p->pub_port, m, sizeof m);
        if (p->lan_ip != 0 && p->lan_ip != p->pub_ip) {
            udp_to(p->lan_ip, p->lan_port, m, sizeof m);    /* the same network: no hairpin needed */
        }
    }
}

static void punch_heard(const uint8_t* m, uint32_t ip, uint16_t port) {
    int i;
    for (i = 0; i < PEERS; i++) {
        PEER* p = &peers[i];
        if (p->used && (p->way == W_PUNCHING || p->way == W_DIRECT) && memcmp(p->token, m + 4, 8) == 0) {
            uint8_t tag[8];
            if (!p->epoch_set) {
                return;
            }
            tag_of(p->rx_mac, m, 24, tag);
            if (!tag_same(tag, m + 24) || !rx_fresh(p, get64(m + 16))) {
                return;     /* not the peer's (its token seen on the way and sent from elsewhere), or a replay */
            }
            if (p->ip == 0) {
                p->ip = ip, p->port = port;     /* where its packets come from: the hole's other end */
            }
            if (m[12]) {
                p->heard_us = 1;
            }
            p->last_rx = now_us();
            if (p->heard_us && p->way == W_PUNCHING) {
                way_set(i, W_DIRECT, "the hole is open both ways");
            }
            /* answered while punching, or when the other has not heard this console yet: two consoles past it would
               otherwise answer each other's answers without end */
            if (p->way == W_PUNCHING || !m[12]) {
                punch_send(p);
            }
            return;
        }
    }
}

/* ---- the lobby's messages (its thread, under lock) ---- */

static int peer_for(const char* id, const uint8_t pub[32]) {
    int i, free_slot = -1;
    for (i = 0; i < PEERS; i++) {
        if (peers[i].used && strcmp(peers[i].id, id) == 0) {
            return memcmp(peers[i].pub, pub, 32) == 0 ? i : -1;
        }
        if (!peers[i].used && free_slot < 0) {
            free_slot = i;
        }
    }
    if (free_slot >= 0) {
        PEER* p = &peers[free_slot];
        memset(p, 0, sizeof *p);
        p->used = 1;
        peer_gen[free_slot]++;
        snprintf(p->id, sizeof p->id, "%s", id);
        memcpy(p->pub, pub, 32);
        derive(pub, p->key);
        hole_keys(p);
    }
    return free_slot;
}

static void room_heard(const char* id, const uint8_t* m, unsigned len) {
    int i;
    if (strcmp(id, my_id) == 0) {
        return;
    }
    for (i = 0; i < PEERS; i++) {
        if (peers[i].used && peers[i].is_room && strcmp(peers[i].id, id) == 0) {
            break;
        }
    }
    if (len == 0) {     /* cleared: the room closed */
        if (i < PEERS && peers[i].way == W_NONE) {
            peers[i].used = 0;
            host_log("online: the room of %.8s... left the lobby", id);
        }
        return;
    }
    if (len < 8 + 32 || memcmp(m, "MV2R", 4) != 0 || m[4] != 1 || len - 40 > HELLO_MOST) {
        return;
    }
    if (!id_ok(id, m + 8) || (i < PEERS && memcmp(peers[i].pub, m + 8, 32) != 0)) {
        return;     /* a room under an id not its key's (someone else's room overwritten) */
    }
    if (i == PEERS) {
        int rooms = 0, k;
        for (k = 0; k < PEERS; k++) {
            rooms += peers[k].used && peers[k].is_room;
        }
        if (rooms >= PEERS - 2) {
            host_log("online: a room in the lobby (%.8s...), the list full", id);
            return;
        }
        i = peer_for(id, m + 8);
        if (i < 0) {
            host_log("online: a room in the lobby (%.8s...), no slot left for it", id);
            return;
        }
        peers[i].is_room = 1;
        host_log("online: a room in the lobby: %.8s..., \"%.31s\"", id,
                 len - 40 >= sizeof(NET_HEAD) + 72 ? (const char*)m + 40 + sizeof(NET_HEAD) + 56 : "");
    }
    rooms_in++;
    memcpy(peers[i].hello, m + 40, len - 40);
    peers[i].hello_len = (int)(len - 40);
    peers[i].seen = now_us();
}

static void on_message(const char* topic, const uint8_t* m, unsigned len) {
    char inbox[96];
    uint8_t body[DGRAM_MOST];
    char id[25];
    int slot, n;
    uint8_t key[32];
    pthread_mutex_lock(&lock);
    msgs_in++;
    if (strncmp(topic, ROOT "/rooms/", sizeof ROOT "/rooms/" - 1) == 0) {
        room_heard(topic + sizeof ROOT "/rooms/" - 1, m, len);
        pthread_mutex_unlock(&lock);
        return;
    }
    inbox_topic(my_id, inbox, sizeof inbox);
    if (strcmp(topic, inbox) != 0 || len < MSG_HEAD + MSG_SEAL || memcmp(m, "MV2I", 4) != 0 ||
        len - MSG_HEAD - MSG_SEAL > sizeof body) {
        pthread_mutex_unlock(&lock);
        return;
    }
    memcpy(id, m + 8, 24);
    id[24] = 0;
    if (!id_ok(id, m + 32)) {
        pthread_mutex_unlock(&lock);
        return;     /* an id not its key's: someone speaking for another console */
    }
    n = (int)(len - MSG_HEAD - MSG_SEAL);
    /* a known console's key as kept (an X25519 a message would cost the relay's dozens a second milliseconds each) */
    for (slot = 0; slot < PEERS; slot++) {
        if (peers[slot].used && strcmp(peers[slot].id, id) == 0 && memcmp(peers[slot].pub, m + 32, 32) == 0) {
            break;
        }
    }
    if (slot < PEERS) {
        memcpy(key, peers[slot].key, 32);
    } else {
        /* an unknown key: only a guest's KNOCK while hosting can be one, and an X25519 costs: a few a second */
        uint64_t t = now_us();
        if (m[4] != M_KNOCK || t - hosting_at >= HOSTING_US || strcmp(id, my_id) == 0) {
            pthread_mutex_unlock(&lock);
            return;
        }
        if (t - derive_window > 1000000ull) {
            derive_window = t, derive_count = 0;
        }
        if (++derive_count > DERIVES_A_SECOND) {
            pthread_mutex_unlock(&lock);
            return;
        }
        derive(m + 32, key);
    }
    if (crypto_aead_unlock(body, m + MSG_HEAD + 24, key, m + MSG_HEAD, m, MSG_HEAD, m + MSG_HEAD + MSG_SEAL, (size_t)n)) {
        pthread_mutex_unlock(&lock);
        return;     /* not sealed for this console, or altered */
    }
    switch (m[4]) {
    case M_KNOCK:   /* a guest: its addresses and token (accepted while hosting; net_room says no if it must) */
        if (n >= 20 && now_us() - hosting_at < HOSTING_US && (slot = peer_for(id, m + 32)) < 0) {
            /* no slot: the guest heard from longest ago gives its up (knocks from made-up keys must not keep a
               real guest out), only one quiet for 5 s */
            int k, old = -1;
            uint64_t t = now_us();
            for (k = 0; k < PEERS; k++) {
                PEER* q = &peers[k];
                uint64_t a = q->last_rx > q->since ? q->last_rx : q->since;
                if (q->used && !q->is_room && strcmp(q->id, id) != 0 && t - a > 5000000ull &&
                    (old < 0 || a < (peers[old].last_rx > peers[old].since ? peers[old].last_rx : peers[old].since))) {
                    old = k;
                }
            }
            if (old >= 0) {
                host_log("online: %.8s... gave its slot up to a guest knocking", peers[old].id);
                peers[old].used = 0;
                slot = peer_for(id, m + 32);
            }
        }
        if (n >= 20 && now_us() - hosting_at < HOSTING_US && slot >= 0) {
            PEER* p = &peers[slot];
            uint8_t a[28];
            char t[96];
            uint8_t msg[MSG_HEAD + MSG_SEAL + 28];
            int k, replayed = 0;
            for (k = 0; k < 4; k++) {
                replayed |= p->epoch_set && memcmp(p->old_tokens[k], body + 12, 8) == 0;
            }
            if (replayed) {
                break;      /* an old pairing's KNOCK again (seen sealed on the broker, sent anew): not taken */
            }
            memcpy(&p->pub_ip, body, 4), memcpy(&p->pub_port, body + 4, 2);
            memcpy(&p->lan_ip, body + 6, 4), memcpy(&p->lan_port, body + 10, 2);
            if (!p->epoch_set || memcmp(p->token, body + 12, 8) != 0) {
                if (p->epoch_set) {
                    memcpy(p->old_tokens[p->old_next++ & 3], p->token, 8);
                }
                /* a new pairing: a new epoch, the old one's packets no more taken */
                memcpy(p->token, body + 12, 8);
                random_bytes(p->hnonce, 8);
                epoch_start(p);
                if (p->way == W_DIRECT || p->way == W_RELAY) {
                    p->way = W_NONE;    /* paired again from the start below */
                }
            }
            memcpy(a, &my_pub_ip, 4), memcpy(a + 4, &my_pub_port, 2);
            memcpy(a + 6, &my_lan_ip, 4), memcpy(a + 10, &my_lan_port, 2);
            memcpy(a + 12, p->token, 8);
            memcpy(a + 20, p->hnonce, 8);
            inbox_topic(p->id, t, sizeof t);
            out_put(t, msg, seal(msg, M_ANSWER, p->key, a, sizeof a), 0);
            if (p->way == W_NONE || p->way == W_REFUSED) {
                p->ip = 0, p->heard_us = 0;
                p->since = now_us(), p->last_send = 0;
                way_set(slot, W_PUNCHING, "a guest knocked");
            }
        }
        break;
    case M_ANSWER:  /* the host's addresses */
        for (slot = 0; slot < PEERS; slot++) {
            PEER* p = &peers[slot];
            if (p->used && strcmp(p->id, id) == 0 && memcmp(p->pub, m + 32, 32) == 0 && p->way == W_KNOCKING && n >= 28 && memcmp(body + 12, p->token, 8) == 0) {
                memcpy(&p->pub_ip, body, 4), memcpy(&p->pub_port, body + 4, 2);
                memcpy(&p->lan_ip, body + 6, 4), memcpy(&p->lan_port, body + 10, 2);
                memcpy(p->hnonce, body + 20, 8);
                epoch_start(p);
#ifdef MVC2_PC_GUEST
                /* the lobby is public: only the rooms pc_rooms.txt names (pc_guest.c chooses by name), else only a
                   console on this PC's own network */
                if (pc_guest_room_names() == 0 && (p->lan_ip == 0 || ((p->lan_ip ^ my_lan_ip) & 0x00FFFFFFu) != 0 ||
                    (my_pub_ip != 0 && p->pub_ip != 0 && p->pub_ip != my_pub_ip))) {
                    way_set(slot, W_REFUSED, "a room of another network: not joined");
                    p->pending_len = 0;
                    break;
                }
#endif
                p->since = now_us(), p->last_send = 0;
                way_set(slot, W_PUNCHING, "the host answered");
                break;
            }
        }
        break;
    case M_RELAY:
        for (slot = 0; slot < PEERS; slot++) {
            if (peers[slot].used && strcmp(peers[slot].id, id) == 0 && memcmp(peers[slot].pub, m + 32, 32) == 0) {
                if (n < 16 || !peers[slot].epoch_set || memcmp(body, peers[slot].epoch, 8) != 0 ||
                    !rx_fresh(&peers[slot], get64(body + 8))) {
                    break;  /* another pairing's, or a replay (the broker's subscribers see every sealed message) */
                }
                memmove(body, body + 16, (size_t)(n - 16));
                n -= 16;
                if (peers[slot].way == W_PUNCHING
#ifndef MVC2_PC_GUEST
                    || peers[slot].way == W_KNOCKING
#endif
                ) {
                    way_set(slot, W_RELAY, "its packets came by the relay");
                }
                peers[slot].last_rx = now_us();
                if (n >= 4 && memcmp(body, "MV2B", 4) == 0) {
                    /* a bundle: each of its messages handed on as a datagram of its own */
                    int at = 4;
                    while (at + 2 <= n) {
                        int k = body[at] | body[at + 1] << 8;
                        if (k <= 0 || at + 2 + k > n) {
                            break;
                        }
                        in_put(slot, body + at + 2, k);
                        at += 2 + k;
                    }
                } else {
                    in_put(slot, body, n);
                }
                break;
            }
        }
        break;
    }
    pthread_mutex_unlock(&lock);
}

/* ---- the lobby's thread ---- */

#ifdef MVC2_PC_GUEST
int net_online_first;   /* pc_guest.c: the broker tried first (a room is only on its host's) */
#endif

static int lobby_connect(void) {
    char will[96], filter[96], client_id[25];
    int k, i;
    for (k = 0; k < NBROKERS && !lobby_quit; k++) {
        uint32_t ip;
#ifdef MVC2_PC_GUEST
        i = (k + net_online_first) % NBROKERS;
#else
        i = k;
#endif
        if (!resolve(brokers[i].host, &ip)) {
            continue;
        }
        snprintf(will, sizeof will, ROOT "/rooms/%s", my_id);
        {
            /* the broker's client id: random, apart from the id (a client with another's id puts it off the broker) */
            uint8_t cb[12];
            random_bytes(cb, sizeof cb);
            hex(cb, sizeof cb, client_id);
        }
        if (!mqtt_open(brokers[i].host, ip, brokers[i].port, client_id, will, KEEPALIVE_S)) {
            host_log("online: %s: %s", brokers[i].host, mqtt_error());
            snprintf(lobby_why, sizeof lobby_why, "The lobby could not be reached: %.60s.", mqtt_error());
            continue;
        }
        snprintf(filter, sizeof filter, ROOT "/rooms/+");
        mqtt_subscribe(filter);
        inbox_topic(my_id, filter, sizeof filter);
        mqtt_subscribe(filter);
        host_log("online: in the lobby on %s", brokers[i].host);
        return 1;
    }
    return 0;
}

static int lobby_main(SceSize args, void* argp) {
    uint64_t next_try = 0;
    (void)args, (void)argp;
    while (!lobby_quit) {
        uint64_t t = now_us();
        int i;
        if (!mqtt_is_open()) {
            lobby_up = 0;
            room_published = 0;
            if (t >= next_try) {
                if (lobby_connect()) {
                    lobby_up = 1;
                } else {
                    lobby_failed = 1;
                    next_try = t + 5000000;
                }
            }
            sceKernelDelayThread(20000);
            continue;
        }
        pthread_mutex_lock(&lock);
        t = now_us();   /* under the lock, as the beacons' stamp is made: an earlier t would wrap t - hosting_at */
        /* the host's room: published while net_room beacons, refreshed, cleared once they stop */
        if (hosting_len > 0 && t - hosting_at < HOSTING_US && (!room_published || t - room_published_at > ROOM_REFRESH_US)) {
            uint8_t m[8 + 32 + HELLO_MOST];
            char topic[96];
            memcpy(m, "MV2R", 4);
            m[4] = 1, m[5] = m[6] = m[7] = 0;
            memcpy(m + 8, my_pub, 32);
            memcpy(m + 40, hosting_hello, (size_t)hosting_len);
            snprintf(topic, sizeof topic, ROOT "/rooms/%s", my_id);
            out_put(topic, m, 40 + hosting_len, 1);
            if (!room_published) {
                host_log("online: this console's room put in the lobby (%s)", topic);
            }
            room_published = 1, room_published_at = t;
        } else if (room_published && t - hosting_at >= HOSTING_US) {
            char topic[96];
            snprintf(topic, sizeof topic, ROOT "/rooms/%s", my_id);
            out_put(topic, "", 0, 1);
            room_published = 0;
            host_log("online: this console's room taken out of the lobby");
        }
        /* the session's GekkoNet messages through the relay, bundled a frame apart */
        for (i = 0; i < PEERS; i++) {
            PEER* p = &peers[i];
            if (p->used && p->way == W_RELAY && p->bundle_len > 4 && t - p->bundle_at >= RELAY_BUNDLE_US) {
                bundle_flush(p, t);
            }
        }
        pthread_mutex_unlock(&lock);
        /* the queue out, then the broker's messages in */
        for (;;) {
            OUT o;
            pthread_mutex_lock(&lock);
            if (out_tail == out_head) {
                pthread_mutex_unlock(&lock);
                break;
            }
            o = out_q[out_tail % OUT_MOST];
            out_tail++;
            pthread_mutex_unlock(&lock);
            if (!mqtt_publish(o.topic, o.data, (unsigned)o.len, o.retain != 0)) {
                host_log("online: a message to the lobby not sent: %s", mqtt_error());
                break;
            }
            msgs_out++;
        }
        if (!mqtt_poll(on_message)) {
            host_log("online: the lobby's connection lost: %s", mqtt_error());
        }
        {
            static uint64_t report_at;
            if (t - report_at > 10000000ull) {
                int listed = 0;
                pthread_mutex_lock(&lock);
                for (i = 0; i < PEERS; i++) {
                    listed += peers[i].used && peers[i].is_room;
                }
                host_log("online: lobby: %u messages in (%u of rooms), %u out in 10 s; %d rooms listed%s", msgs_in,
                         rooms_in, msgs_out, listed, room_published ? "; this console's room in it" : "");
                msgs_in = msgs_out = rooms_in = 0;
                pthread_mutex_unlock(&lock);
                report_at = t;
            }
        }
        sceKernelDelayThread(4000);
    }
    if (mqtt_is_open()) {
        if (room_published) {
            char topic[96];
            snprintf(topic, sizeof topic, ROOT "/rooms/%s", my_id);
            mqtt_publish(topic, "", 0, 1);
        }
        mqtt_close();
    }
    lobby_up = 0;
    return 0;
}

/* ---- the link ---- */

static void stun_send(void) {
    uint8_t req[20];
    memset(req, 0, sizeof req);
    req[1] = 0x01;
    req[4] = 0x21, req[5] = 0x12, req[6] = 0xA4, req[7] = 0x42;
    memcpy(req + 8, stun_tid, 12);
    udp_to(stun_ip, stun_port, req, sizeof req);
    stun_last = now_us();
    stun_tries++;
}

static int stun_take(const uint8_t* p, int n) {
    static const uint8_t cookie[4] = { 0x21, 0x12, 0xA4, 0x42 };
    int pos = 20, end;
    if (n < 20 || p[0] != 0x01 || p[1] != 0x01 || memcmp(p + 4, cookie, 4) != 0 || memcmp(p + 8, stun_tid, 12) != 0) {
        return 0;
    }
    end = 20 + (p[2] << 8 | p[3]);
    end = end > n ? n : end;
    while (pos + 4 <= end) {
        unsigned type = (unsigned)(p[pos] << 8 | p[pos + 1]), len = (unsigned)(p[pos + 2] << 8 | p[pos + 3]);
        const uint8_t* v = p + pos + 4;
        if ((type == 0x0020 || type == 0x0001) && len >= 8 && pos + 12 <= end && v[1] == 0x01) {
            uint8_t pt[2] = { v[2], v[3] }, ad[4] = { v[4], v[5], v[6], v[7] };
            int j;
            if (type == 0x0020) {
                for (j = 0; j < 2; j++) {
                    pt[j] ^= cookie[j];
                }
                for (j = 0; j < 4; j++) {
                    ad[j] ^= cookie[j];
                }
            }
            memcpy(&my_pub_port, pt, 2);
            memcpy(&my_pub_ip, ad, 4);
            host_log("online: seen from outside as %u.%u.%u.*:%u", ad[0], ad[1], ad[2], (unsigned)sceNetNtohs(my_pub_port));
            return 1;
        }
        pos += 4 + (int)((len + 3) & ~3u);
    }
    return 1;
}

static void online_close(void) {
    if (lobby_thread >= 0) {
        lobby_quit = 1;
        mqtt_abort();
        sceKernelWaitThreadEnd(lobby_thread, NULL, NULL);
        sceKernelDeleteThread(lobby_thread);
        lobby_thread = -1;
    }
    if (sock >= 0) {
        sceNetSocketClose(sock);
        sock = -1;
    }
    if (ctl_here) {
        sceNetCtlTerm();
        ctl_here = 0;
    }
    if (net_here) {
        sceNetTerm();
        net_here = 0;
    }
    host_log("online: closed");
}

static int parse_ip(const char* s, uint32_t* out) {
    unsigned b[4];
    if (sscanf(s, "%u.%u.%u.%u", &b[0], &b[1], &b[2], &b[3]) != 4) {
        return 0;
    }
    *out = (uint32_t)(b[0] | b[1] << 8 | b[2] << 16 | b[3] << 24);
    return 1;
}

static int online_open(const char** why) {
    static void* memory;
    SceNetInitParam ni;
    SceNetCtlInfo info;
    SceNetSockaddrIn a;
    unsigned len;
    int state = 0, on = 1, rc, i;
    uint64_t t0;
    if (sceSysmoduleIsLoaded(SCE_SYSMODULE_NET) != SCE_SYSMODULE_LOADED && sceSysmoduleLoadModule(SCE_SYSMODULE_NET) < 0) {
        *why = "The network could not be started.";
        return 0;
    }
    memory = memory != NULL ? memory : malloc(ONLINE_MEMORY);
    memset(&ni, 0, sizeof ni);
    ni.memory = memory, ni.size = ONLINE_MEMORY, ni.flags = 0;
    rc = sceNetInit(&ni);
    net_here = rc >= 0;
    rc = sceNetCtlInit();
    ctl_here = rc >= 0;
    if (sceNetCtlInetGetState(&state) < 0 || state != SCE_NETCTL_STATE_CONNECTED) {
        *why = "Not connected: connect the PS Vita to a Wi-Fi network with internet access in Settings first.";
        online_close();
        return 0;
    }
    memset(&info, 0, sizeof info);
    sceNetCtlInetGetInfo(SCE_NETCTL_INFO_GET_IP_ADDRESS, &info);
    parse_ip(info.ip_address, &my_lan_ip);
    /* this run's identity: an X25519 key pair and the id its hash (nothing kept between runs) */
    random_bytes(my_sk, sizeof my_sk);
    crypto_x25519_public_key(my_pub, my_sk);
    id_of(my_pub, my_id);
    memset(peers, 0, sizeof peers);
    out_head = out_tail = in_head = in_tail = 0;
    hosting_len = 0, hosting_at = 0, room_published = 0;
    my_pub_ip = 0, my_pub_port = 0, stun_tries = 0;
    /* the UDP socket: the system's port, never blocking */
    sock = sceNetSocket("mvc2_online", SCE_NET_AF_INET, SCE_NET_SOCK_DGRAM, SCE_NET_IPPROTO_UDP);
    if (sock < 0) {
        sock = -1;
        *why = "The network could not be started.";
        online_close();
        return 0;
    }
    sceNetSetsockopt(sock, SCE_NET_SOL_SOCKET, SCE_NET_SO_NBIO, &on, sizeof on);
    memset(&a, 0, sizeof a);
    a.sin_len = sizeof a;
    a.sin_family = SCE_NET_AF_INET;
    sceNetBind(sock, (SceNetSockaddr*)&a, sizeof a);
    len = sizeof a;
    sceNetGetsockname(sock, (SceNetSockaddr*)&a, &len);
    my_lan_port = a.sin_port;
    /* STUN: this socket's address from outside (sent again from the link's receive until answered) */
    for (i = 0; i < (int)(sizeof stuns / sizeof stuns[0]) && stun_ip == 0; i++) {
        if (resolve(stuns[i].host, &stun_ip)) {
            stun_port = sceNetHtons(stuns[i].port);
        }
    }
    random_bytes(stun_tid, sizeof stun_tid);
    stun_send();
    /* the lobby: its thread connects; the open waits for it (the menu shows "Connecting...") */
    lobby_quit = 0, lobby_up = 0, lobby_failed = 0;
    snprintf(lobby_why, sizeof lobby_why, "The lobby could not be reached.");
    lobby_thread = sceKernelCreateThread("mvc2_lobby", lobby_main, 0x10000100 + 20, 256 * 1024, 0,
                                         SCE_KERNEL_CPU_MASK_USER_2, NULL);
    if (lobby_thread < 0 || sceKernelStartThread(lobby_thread, 0, NULL) < 0) {
        lobby_thread = -1;
        *why = "The network could not be started.";
        online_close();
        return 0;
    }
    t0 = now_us();
    while (!lobby_up && !lobby_failed && now_us() - t0 < CONNECT_US) {
        sceKernelDelayThread(50000);
    }
    if (!lobby_up) {
        *why = lobby_why;
        online_close();
        return 0;
    }
    host_log("online: this console %.8s..., on the network as %s", my_id, info.ip_address);
    return 1;
}

/* the pairing's steps for every peer, called from the receive (net_room's thread, about each millisecond) */
static void tick(uint64_t t) {
    int i;
    if (my_pub_ip == 0 && stun_tries < 10 && t - stun_last > 500000) {
        stun_send();
    }
    for (i = 0; i < PEERS; i++) {
        PEER* p = &peers[i];
        if (!p->used) {
            continue;
        }
        if (p->is_room && p->way == W_NONE && t - p->seen > ROOM_STALE_US) {
            p->used = 0;
            continue;
        }
        /* a pairing over (the session ended, the other gone): nothing from it for PEER_IDLE_US. A room's back to one
           that can be knocked on again, a guest's slot freed */
        if ((p->way == W_DIRECT || p->way == W_RELAY || p->way == W_REFUSED) && t - p->since > PEER_IDLE_US &&
            t - p->last_rx > PEER_IDLE_US) {
            if (p->is_room) {
                p->way = W_NONE, p->ip = 0, p->pending_len = 0, p->bundle_len = 0;
            } else {
                p->used = 0;
            }
            continue;
        }
        if (p->way == W_KNOCKING && t - p->last_send > KNOCK_EVERY_US) {
            uint8_t body[20], m[MSG_HEAD + MSG_SEAL + 20];
            char topic[96];
            if (t - p->since > KNOCK_MOST_US) {
                way_set(i, W_REFUSED, "the host did not answer");
                p->pending_len = 0;
                continue;
            }
            memcpy(body, &my_pub_ip, 4), memcpy(body + 4, &my_pub_port, 2);
            memcpy(body + 6, &my_lan_ip, 4), memcpy(body + 10, &my_lan_port, 2);
            memcpy(body + 12, p->token, 8);
            inbox_topic(p->id, topic, sizeof topic);
            out_put(topic, m, seal(m, M_KNOCK, p->key, body, sizeof body), 0);
            p->last_send = t;
        }
        if (p->way == W_PUNCHING) {
            if (t - p->since > PUNCH_US) {
                way_set(i, W_RELAY, "no hole could be punched");
            } else if (t - p->last_send > PUNCH_EVERY_US) {
                punch_send(p);
                p->last_send = t;
            }
        }
    }
}

static int online_send(const NET_ADDR* to, const void* data, int len) {
    const uint8_t* h = data;    /* its type read as a byte: the packet need not be aligned */
    int slot;
    if (len > DGRAM_MOST) {
        return -1;
    }
    pthread_mutex_lock(&lock);
    if (to == NULL) {
        /* net_room's broadcast: its BEACON while it hosts is the room published */
        if (len >= (int)sizeof(NET_HEAD) && h[offsetof(NET_HEAD, type)] == P_BEACON && len <= HELLO_MOST) {
            memcpy(hosting_hello, data, (size_t)len);
            hosting_len = len;
            hosting_at = now_us();
        }
        pthread_mutex_unlock(&lock);
        return len;
    }
    slot = addr_slot(to);
    if (slot < 0 || !peers[slot].used) {
        pthread_mutex_unlock(&lock);
        return -1;
    }
    {
        PEER* p = &peers[slot];
        if (p->way == W_NONE || p->way == W_REFUSED) {
            /* the first packet to a room (the JOIN): the pairing starts, the packet held for its way */
            random_bytes(p->token, sizeof p->token);
            p->epoch_set = 0;
            p->ip = 0, p->heard_us = 0;
            p->since = now_us(), p->last_send = 0;
            way_set(slot, W_KNOCKING, "knocking");
        }
        if (p->way == W_KNOCKING || p->way == W_PUNCHING) {
            memcpy(p->pending, data, (size_t)len);
            p->pending_len = len;
        } else {
            deliver(slot, data, len);
        }
    }
    pthread_mutex_unlock(&lock);
    return len;
}

static int online_recv(NET_ADDR* from, void* buf, int max) {
    uint8_t pkt[DGRAM_MOST + TAG_BYTES];
    SceNetSockaddrIn a;
    unsigned alen;
    uint64_t t;
    int n, i;
    pthread_mutex_lock(&lock);
    /* the time read under the lock: the lobby's thread stamps a room's seen (and a peer's times) under it, and a
       stamp later than t made t - seen wrap round to a huge age, every room dropped as stale the moment it came */
    t = now_us();
    tick(t);
    /* the relay's packets */
    if (in_tail != in_head) {
        IN* q = &in_q[in_tail % IN_MOST];
        n = q->len <= max ? q->len : max;
        memcpy(buf, q->data, (size_t)n);
        slot_addr(q->slot, from);
        in_tail++;
        pthread_mutex_unlock(&lock);
        return n;
    }
    /* the socket's: STUN's answer, punches, and the packets by the hole */
    for (;;) {
        alen = sizeof a;
        n = sceNetRecvfrom(sock, pkt, sizeof pkt, SCE_NET_MSG_DONTWAIT, (SceNetSockaddr*)&a, &alen);
        if (n <= 0) {
            break;
        }
        if (n >= 20 && pkt[0] == 0x01 && pkt[1] == 0x01) {
            stun_take(pkt, n);
            continue;
        }
        if (n == PUNCH_BYTES && memcmp(pkt, "MV2P", 4) == 0) {
            punch_heard(pkt, a.sin_addr.s_addr, a.sin_port);
            continue;
        }
        for (i = 0; i < PEERS; i++) {
            PEER* p = &peers[i];
            if (p->used && p->ip == a.sin_addr.s_addr && p->port == a.sin_port &&
                (p->way == W_DIRECT || p->way == W_PUNCHING || p->way == W_RELAY)) {
                if ((n = hole_take(p, pkt, n)) <= 0) {
                    break;  /* from its address but not its: dropped */
                }
                if (p->way != W_DIRECT) {
                    way_set(i, W_DIRECT, "its packets came by the hole");
                }
                p->last_rx = t;
                n = n <= max ? n : max;
                memcpy(buf, pkt, (size_t)n);
                slot_addr(i, from);
                pthread_mutex_unlock(&lock);
                return n;
            }
        }
    }
    /* the rooms listed, as their hosts' BEACONs, a few times a second */
    if (t - last_beacons > BEACON_EVERY_US / PEERS) {
        for (i = 0; i < PEERS; i++) {
            PEER* p = &peers[(beacon_next + i) % PEERS];
            if (p->used && p->is_room && p->hello_len > 0) {
                int slot = (beacon_next + i) % PEERS;
                n = p->hello_len <= max ? p->hello_len : max;
                memcpy(buf, p->hello, (size_t)n);
                slot_addr(slot, from);
                beacon_next = slot + 1;
                last_beacons = t;
                pthread_mutex_unlock(&lock);
                return n;
            }
        }
        last_beacons = t;
    }
    pthread_mutex_unlock(&lock);
    return 0;
}

static const NET_ADDR* online_self(void) {
    static NET_ADDR a;
    slot_addr(0xFF, &a);
    return &a;
}

static void online_format(const NET_ADDR* a, char* out, int n) {
    int slot = addr_slot(a);
    if (slot >= 0 && peers[slot].used) {
        snprintf(out, (size_t)n, "online %.8s... (%s)", peers[slot].id,
                 peers[slot].way == W_DIRECT ? "direct" : peers[slot].way == W_RELAY ? "relay" : "pairing");
    } else {
        snprintf(out, (size_t)n, "online slot %d", slot);
    }
}

const NET_LINK net_link_online = { "Online", online_open, online_close, online_send, online_recv, online_self,
                                   online_format, 15000000 };
