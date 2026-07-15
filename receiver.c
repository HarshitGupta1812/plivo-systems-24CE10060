/* receiver.c — Production-quality real-time UDP receiver
 *
 * Protocol: FEC recovery (XOR parity, group-of-4) + NACK retransmission
 *           requests sent back to the sender via the relay feedback channel.
 *
 * Ports (all 127.0.0.1):
 *   bind 47002  <- media from sender, via the hostile relay
 *   send 47020  -> harness player (must be: 4-byte BE seq + 160-byte payload)
 *   send 47003  -> NACKs to sender, via the relay feedback channel
 *
 * The player accepts frames in any order and checks each frame i against
 * its individual deadline t0 + DELAY_MS/1000 + i*0.020.  Therefore this
 * receiver delivers every frame to the player as soon as it is available
 * (no jitter-buffer reordering needed).
 *
 * Env vars: T0, DURATION_S, DELAY_MS (set by harness).
 * The harness kills this process when the run ends; a forever-loop is fine.
 *
 * Build: make          Run: python3 run.py --delay_ms 80
 */
#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>

/* ------------------------------------------------------------------ */
/* Constants                                                           */
/* ------------------------------------------------------------------ */
#define PAYLOAD_SZ   160
#define HARNESS_PKT  (4 + PAYLOAD_SZ)           /* 164 bytes           */
#define FEC_GROUP    2                           /* must match sender   */
#define MAX_FRAMES   16384                      /* supports ≤5 min runs*/
#define MAX_FEC_GRP  (MAX_FRAMES / FEC_GROUP + 1)

/* Packet type tags */
#define T_DATA  0x01
#define T_FEC   0x02
#define T_NACK  0x10

/* Timing parameters (seconds) */
#define NACK_COOLDOWN  0.050   /* min gap between NACKs for same seq   */
#define NACK_MARGIN    0.015   /* stop NACKing this close to deadline  */
#define NACK_SCAN_INT  0.010   /* scan for gaps every 10 ms            */

/* ------------------------------------------------------------------ */
/* Frame storage                                                       */
/* ------------------------------------------------------------------ */
static uint8_t payloads[MAX_FRAMES][PAYLOAD_SZ];
static uint8_t rx[MAX_FRAMES];            /* 1 = payload stored        */
static uint8_t dlv[MAX_FRAMES];           /* 1 = sent to player        */

/* ------------------------------------------------------------------ */
/* FEC parity storage                                                  */
/* ------------------------------------------------------------------ */
static uint8_t fec_par[MAX_FEC_GRP][PAYLOAD_SZ];
static uint8_t fec_ok[MAX_FEC_GRP];       /* 1 = parity received       */
static uint8_t fec_gsz[MAX_FEC_GRP];      /* group size                */
static uint32_t fec_bseq[MAX_FEC_GRP];    /* base seq of group         */

/* ------------------------------------------------------------------ */
/* NACK tracking                                                       */
/* ------------------------------------------------------------------ */
static double nack_ts[MAX_FRAMES];         /* last NACK time per seq   */

/* ------------------------------------------------------------------ */
/* Diagnostic counters                                                 */
/* ------------------------------------------------------------------ */
static int stat_direct    = 0;  /* frames received directly            */
static int stat_fec_rec   = 0;  /* frames recovered via FEC            */
static int stat_nack_sent = 0;  /* NACKs sent                          */

/* ------------------------------------------------------------------ */
/* Helpers                                                             */
/* ------------------------------------------------------------------ */

/* Wall-clock time in seconds (matches Python's time.time()) */
static double now_s(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_REALTIME, &ts);
    return ts.tv_sec + ts.tv_nsec * 1e-9;
}

/* Deliver a frame to the harness player (port 47020).
 * Format: [seq_be32][payload_160]  = 164 bytes.
 * Each frame is delivered at most once. */
static void deliver(int fd, const struct sockaddr_in *player,
                    uint32_t seq, const uint8_t *pl)
{
    if (seq >= MAX_FRAMES || dlv[seq]) return;
    uint8_t pkt[HARNESS_PKT];
    uint32_t ns = htonl(seq);
    memcpy(pkt, &ns, 4);
    memcpy(pkt + 4, pl, PAYLOAD_SZ);
    sendto(fd, pkt, HARNESS_PKT, 0,
           (const struct sockaddr *)player, sizeof *player);
    dlv[seq] = 1;
}

/* Attempt FEC recovery for group index g.
 * Recovers the one missing frame if exactly one is absent. */
static void try_fec(int g, int out_fd, const struct sockaddr_in *player)
{
    if (g < 0 || g >= MAX_FEC_GRP || !fec_ok[g]) return;

    uint32_t base = fec_bseq[g];
    uint8_t  gsz  = fec_gsz[g];

    /* Count missing frames in this FEC group */
    int      miss = 0;
    uint32_t miss_seq = 0;
    for (uint8_t j = 0; j < gsz; j++) {
        uint32_t s = base + j;
        if (s < MAX_FRAMES && rx[s]) continue;   /* have it */
        miss++;
        miss_seq = s;
    }
    if (miss != 1 || miss_seq >= MAX_FRAMES) return;

    /* Recover by XOR: missing = parity XOR all-other-payloads */
    uint8_t rec[PAYLOAD_SZ];
    memcpy(rec, fec_par[g], PAYLOAD_SZ);
    for (uint8_t j = 0; j < gsz; j++) {
        uint32_t s = base + j;
        if (s != miss_seq && s < MAX_FRAMES) {
            for (int k = 0; k < PAYLOAD_SZ; k++)
                rec[k] ^= payloads[s][k];
        }
    }

    /* Store and deliver the recovered frame */
    memcpy(payloads[miss_seq], rec, PAYLOAD_SZ);
    rx[miss_seq] = 1;
    deliver(out_fd, player, miss_seq, rec);
    stat_fec_rec++;
}

/* Send a NACK for a missing seq through the relay feedback channel */
static void send_nack(int fd, const struct sockaddr_in *relay, uint32_t seq)
{
    uint8_t pkt[5];
    pkt[0] = T_NACK;
    uint32_t ns = htonl(seq);
    memcpy(pkt + 1, &ns, 4);
    sendto(fd, pkt, sizeof pkt, 0,
           (const struct sockaddr *)relay, sizeof *relay);
}

/* ------------------------------------------------------------------ */
/* Main                                                                */
/* ------------------------------------------------------------------ */
int main(void)
{
    /* ---- read environment variables from harness ---- */
    const char *s;
    double t0      = (s = getenv("T0"))         ? atof(s) : 0.0;
    double delay_s = (s = getenv("DELAY_MS"))   ? atof(s) / 1000.0 : 0.060;
    double dur     = (s = getenv("DURATION_S")) ? atof(s) : 30.0;
    int    n_frames = (int)(dur * 1000.0 / 20.0);

    /* ---- socket: receive media from relay (port 47002) ---- */
    int in_fd = socket(AF_INET, SOCK_DGRAM, 0);
    struct sockaddr_in addr = {0};
    addr.sin_family      = AF_INET;
    addr.sin_addr.s_addr = inet_addr("127.0.0.1");
    addr.sin_port        = htons(47002);
    if (bind(in_fd, (struct sockaddr *)&addr, sizeof addr) < 0) {
        perror("bind 47002"); return 1;
    }

    /* ---- socket: deliver frames to harness player (port 47020) ---- */
    int out_fd = socket(AF_INET, SOCK_DGRAM, 0);
    struct sockaddr_in player = {0};
    player.sin_family      = AF_INET;
    player.sin_port        = htons(47020);
    player.sin_addr.s_addr = inet_addr("127.0.0.1");

    /* ---- socket: send NACKs to sender via relay (port 47003) ---- */
    int fb_fd = socket(AF_INET, SOCK_DGRAM, 0);
    struct sockaddr_in relay_fb = {0};
    relay_fb.sin_family      = AF_INET;
    relay_fb.sin_port        = htons(47003);
    relay_fb.sin_addr.s_addr = inet_addr("127.0.0.1");

    /* Non-blocking for drain loop */
    fcntl(in_fd, F_SETFL, fcntl(in_fd, F_GETFL, 0) | O_NONBLOCK);

    /* ---- initialise state ---- */
    memset(rx,      0, sizeof rx);
    memset(dlv,     0, sizeof dlv);
    memset(fec_ok,  0, sizeof fec_ok);
    memset(nack_ts, 0, sizeof nack_ts);

    uint32_t hi_seq    = 0;         /* highest seq number seen         */
    int      any_rx    = 0;         /* have we received anything yet?  */
    double   last_scan = 0.0;       /* last NACK scan timestamp        */

    struct pollfd pf;
    pf.fd     = in_fd;
    pf.events = POLLIN;

    uint8_t buf[2048];
    double  end_time = t0 + dur + delay_s + 1.0;

    /* ---- main loop ---- */
    for (;;) {
        double now = now_s();
        if (now > end_time) break;

        /* Wait for data with a short timeout (2 ms) so we can
         * run the NACK scanner frequently even when traffic is sparse. */
        poll(&pf, 1, 1);

        /* ---- drain all available packets ---- */
        ssize_t n;
        while ((n = recvfrom(in_fd, buf, sizeof buf, 0,
                             NULL, NULL)) > 0) {
            if (n < 1) continue;

            /* --- DATA packet --- */
            if (buf[0] == T_DATA &&
                n >= (ssize_t)(1 + 4 + PAYLOAD_SZ)) {

                uint32_t seq;
                memcpy(&seq, buf + 1, 4);
                seq = ntohl(seq);
                if (seq >= MAX_FRAMES) continue;

                if (!rx[seq]) {
                    memcpy(payloads[seq], buf + 5, PAYLOAD_SZ);
                    rx[seq] = 1;

                    if (!any_rx || seq > hi_seq) {
                        hi_seq = seq;
                        any_rx = 1;
                    }

                    /* deliver to player immediately */
                    deliver(out_fd, &player, seq, payloads[seq]);
                    stat_direct++;

                    /* this frame may complete a FEC group for recovery */
                    int g = (int)(seq / FEC_GROUP);
                    try_fec(g, out_fd, &player);

                    /* immediate NACK for gaps just behind this frame */
                    {
                        double cur = now_s();
                        for (int back = 1; back <= 2 && seq >= (uint32_t)back; back++) {
                            uint32_t ms = seq - back;
                            if (ms < MAX_FRAMES && !rx[ms]) {
                                double dl = t0 + delay_s + ms * 0.020;
                                if (cur < dl - NACK_MARGIN &&
                                    cur - nack_ts[ms] >= NACK_COOLDOWN) {
                                    send_nack(fb_fd, &relay_fb, ms);
                                    nack_ts[ms] = cur;
                                    stat_nack_sent++;
                                }
                            }
                        }
                    }
                }

            /* --- FEC parity packet --- */
            } else if (buf[0] == T_FEC &&
                       n >= (ssize_t)(1 + 4 + 1 + PAYLOAD_SZ)) {

                uint32_t base;
                memcpy(&base, buf + 1, 4);
                base = ntohl(base);
                uint8_t gsz = buf[5];
                int g = (int)(base / FEC_GROUP);

                if (g >= 0 && g < MAX_FEC_GRP && !fec_ok[g]) {
                    memcpy(fec_par[g], buf + 6, PAYLOAD_SZ);
                    fec_ok[g]   = 1;
                    fec_gsz[g]  = gsz;
                    fec_bseq[g] = base;

                    /* update hi_seq for NACK scanning */
                    uint32_t top = base + gsz - 1;
                    if (!any_rx || top > hi_seq) {
                        hi_seq = top;
                        any_rx = 1;
                    }

                    try_fec(g, out_fd, &player);
                }
            }
            /* unknown type → silently ignore */
        }

        /* ---- periodic NACK scan for missing frames ---- */
        now = now_s();
        if (any_rx && now - last_scan >= NACK_SCAN_INT) {
            last_scan = now;
            uint32_t limit = hi_seq;
            if (limit >= (uint32_t)n_frames)
                limit = (uint32_t)(n_frames - 1);

            for (uint32_t i = 0; i <= limit; i++) {
                if (rx[i]) continue;                        /* already got it */
                double deadline = t0 + delay_s + i * 0.020;
                if (now >= deadline - NACK_MARGIN)  continue; /* too late     */
                if (now - nack_ts[i] < NACK_COOLDOWN) continue; /* cooldown   */
                send_nack(fb_fd, &relay_fb, i);
                nack_ts[i] = now;
                stat_nack_sent++;
            }
        }
    }

    /* ---- exit diagnostics ---- */
    fprintf(stderr, "[receiver] frames=%d direct=%d fec_recovered=%d "
                    "nacks_sent=%d\n",
            n_frames, stat_direct, stat_fec_rec, stat_nack_sent);

    return 0;
}
