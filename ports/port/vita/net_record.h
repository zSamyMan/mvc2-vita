/* net_record.h  A session's record for the PC to look into (net_record.c, ports/PCGUEST.md) */
#ifndef NET_RECORD_H
#define NET_RECORD_H

#include <stdint.h>

#define REC_MAGIC 0x3152564Du       /* "MVR1" */

/* the file: REC_HEAD, its frames, its parts (frame, n, part_words words), the data, the bss, the card */
typedef struct {
    uint32_t magic, session, host, delay, clock, unlock;
    uint32_t first, frames;         /* the first frame kept, how many */
    uint32_t desync, here, there;   /* GekkoNet's: the frame, this side's sum and the other's (0 and 0: none seen) */
    uint32_t parts, part_words, data, bss, card;
} REC_HEAD;

typedef struct {
    uint32_t pads;                  /* player 1's, player 2's << 16 */
    uint32_t sum, part;             /* the rolling sum after the frame; the frame's 64th's own */
} REC_FRAME;

void net_rec_open(uint32_t session, int host, int delay);
void net_rec_frame(unsigned f, uint32_t pads, uint32_t sum, uint32_t part);
void net_rec_desync(unsigned f, uint32_t here, uint32_t there);
void net_rec_close(int bad);

/* net_session.c's */
void vita_net_params(uint32_t* clock, uint32_t* unlock);
const char* vita_net_card(void);
unsigned vita_net_part_words(unsigned k, uint32_t* out, unsigned most);
#endif
