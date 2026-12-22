/*
 * net_room.h  The AdHoc rooms (net_room.c): a console creates a room, the others nearby see it and one joins.
 * A thread of its own does the link; the menu (net_menu.c) asks and reads a view of it.
 */

#ifndef NET_ROOM_H
#define NET_ROOM_H

#include "net_link.h"

/* NR_SYNC: the session's start under way (the host's card to the guest); NR_GO: the session on */
enum { NR_OFF, NR_DIALOG, NR_IDLE, NR_HOSTING, NR_JOINING, NR_PAIRED, NR_FAILED, NR_SYNC, NR_GO };
enum { NR_ROOMS = 6 };

typedef struct {
    char name[32];
    char why[48];       /* why it can't be joined ("" when it can): PRESET, ASPECT_RATIO, the build, full */
} NR_ROOM;

typedef struct {
    int state;          /* NR_* */
    int host;           /* NR_PAIRED: 1 when this console made the room */
    int rooms;
    NR_ROOM room[NR_ROOMS];
    char self[32], peer[32];
    int ping_ms;        /* NR_PAIRED: the last second's round trip, -1 before one */
    int ping_worst_ms;  /* NR_PAIRED: the last 3 s's slow round trips (each second's next to slowest, the slowest of
                           them: one stray left out), -1 before one */
    char note[128];     /* the last thing that went wrong, for the menu to show ("" for none; 64 cut the online
                           lobby's longer ones short) */
    int progress;       /* NR_SYNC: the card's share had, 0 to 100 */
    unsigned note_no;   /* the note's number, a new one each time one is set (the menu's window shows it once) */
} NR_VIEW;

void net_room_open(const NET_LINK* link);  /* the link up (AdHoc: the system's dialog), then NR_IDLE (or NR_FAILED) */
void net_room_close(void);      /* the room left, AdHoc closed; returns once the thread is done */
void net_room_host(void);       /* NR_IDLE: a room made, NR_HOSTING until a guest is in */
void net_room_join(int i);      /* NR_IDLE: the view's room i asked for, NR_JOINING until answered */
void net_room_leave(void);      /* back to NR_IDLE, the other told */
void net_room_view(NR_VIEW* v);
void net_room_start(void);      /* NR_PAIRED, the host: START VERSUS (NR_SYNC, then NR_GO) */
int net_room_send(const void* data, int len);   /* NR_GO: a packet to the other console, from any thread */
int net_room_delay_for(int worst_ms);           /* the frames of delay for a slow round trip of worst_ms */

#endif
