/*
 * gekko_link_test.c  GekkoNet's link check (ports/GEKKONET.md, phase 1): not in the game. A stress session on a
 * counter for a state, so that every part the game's session will use (create, start, actors, update, save and load
 * events, destroy) is linked against the VitaSDK's newlib and libstdc++. Built with `ninja gekko_link_test`.
 */

#include <stdio.h>
#include <string.h>

#include "gekkonet.h"

static unsigned counter;

int main(void) {
    GekkoSession* s = NULL;
    GekkoConfig c;
    int frame, n, i, loads = 0;
    memset(&c, 0, sizeof c);
    c.num_players = 2;
    c.input_size = 2;
    c.state_size = sizeof counter;
    c.max_input_prediction_window = 4;
    c.check_distance = 4;
    c.desync_detection = true;
    if (!gekko_create(&s, GekkoStressSession)) {
        return 1;
    }
    gekko_start(s, &c);
    gekko_add_actor(s, GekkoLocalPlayer, NULL);
    gekko_add_actor(s, GekkoLocalPlayer, NULL);
    for (frame = 0; frame < 120; frame++) {
        unsigned char in[2] = { (unsigned char)frame, 0 };
        GekkoGameEvent** ev;
        gekko_add_local_input(s, 0, in);
        gekko_add_local_input(s, 1, in);
        ev = gekko_update_session(s, &n);
        for (i = 0; i < n; i++) {
            if (ev[i]->type == GekkoAdvanceEvent) {
                counter += ev[i]->data.adv.inputs[0];
            } else if (ev[i]->type == GekkoSaveEvent) {
                memcpy(ev[i]->data.save.state, &counter, sizeof counter);
                *ev[i]->data.save.state_len = sizeof counter;
                *ev[i]->data.save.checksum = counter;
            } else if (ev[i]->type == GekkoLoadEvent) {
                memcpy(&counter, ev[i]->data.load.state, sizeof counter);
                loads++;
            }
        }
        gekko_session_events(s, &n);
    }
    printf("gekko: %u after 120 frames, %d loads\n", counter, loads);
    gekko_destroy(&s);
    return 0;
}
