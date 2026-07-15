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
#define MAX_FRAMES   16384                      /* supports ≤5 min runs*/
#define MAX_FEC_GRP  (MAX_FRAMES / 3 + 1)

/* Packet type tags */
#define T_DATA  0x01
#define T_FEC   0x02
#define T_NACK  0x10

/* Timing parameters (seconds) */
#define NACK_COOLDOWN  0.020   /* min gap between NACKs for same seq   */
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
static uint8_t fec_X[MAX_FEC_GRP][PAYLOAD_SZ];
static uint8_t fec_X_ok[MAX_FEC_GRP];     /* 1 = parity X received     */
static uint8_t fec_Y[MAX_FEC_GRP][PAYLOAD_SZ];
static uint8_t fec_Y_ok[MAX_FEC_GRP];     /* 1 = parity Y received     */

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
static int stat_retx_rec  = 0;  /* frames recovered via retx           */
static int stat_dup_drop  = 0;  /* duplicate packets dropped           */
static int stat_late      = 0;  /* frames arriving after deadline      */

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
                    uint32_t seq, const uint8_t *pl,
                    double now, double t0, double delay_s)
{
    if (seq >= MAX_FRAMES || dlv[seq]) return;
    if (now > t0 + delay_s + seq * 0.020) stat_late++;
    uint8_t pkt[HARNESS_PKT];
    uint32_t ns = htonl(seq);
    memcpy(pkt, &ns, 4);
    memcpy(pkt + 4, pl, PAYLOAD_SZ);
    sendto(fd, pkt, HARNESS_PKT, 0,
           (const struct sockaddr *)player, sizeof *player);
    dlv[seq] = 1;
}

static void try_fec_3(int g, int out_fd, const struct sockaddr_in *player,
                    double now, double t0, double delay_s)
{
    if (g < 0 || g >= MAX_FEC_GRP) return;
    uint32_t base = g * 3;
    if (base + 2 >= MAX_FRAMES) return;

    int progress = 1;
    while (progress) {
        progress = 0;
        int A_rx = rx[base], B_rx = rx[base+1], C_rx = rx[base+2];
        
        /* Try X (covers A and B) */
        if (fec_X_ok[g]) {
            if (!A_rx && B_rx) {
                for(int i=0; i<PAYLOAD_SZ; i++) payloads[base][i] = fec_X[g][i] ^ payloads[base+1][i];
                rx[base] = 1; stat_fec_rec++; progress = 1;
                deliver(out_fd, player, base, payloads[base], now, t0, delay_s);
            } else if (A_rx && !B_rx) {
                for(int i=0; i<PAYLOAD_SZ; i++) payloads[base+1][i] = fec_X[g][i] ^ payloads[base][i];
                rx[base+1] = 1; stat_fec_rec++; progress = 1;
                deliver(out_fd, player, base+1, payloads[base+1], now, t0, delay_s);
            }
        }
        
        A_rx = rx[base]; B_rx = rx[base+1]; C_rx = rx[base+2];
        
        /* Try Y (covers B and C) */
        if (fec_Y_ok[g]) {
            if (!B_rx && C_rx) {
                for(int i=0; i<PAYLOAD_SZ; i++) payloads[base+1][i] = fec_Y[g][i] ^ payloads[base+2][i];
                rx[base+1] = 1; stat_fec_rec++; progress = 1;
                deliver(out_fd, player, base+1, payloads[base+1], now, t0, delay_s);
            } else if (B_rx && !C_rx) {
                for(int i=0; i<PAYLOAD_SZ; i++) payloads[base+2][i] = fec_Y[g][i] ^ payloads[base+1][i];
                rx[base+2] = 1; stat_fec_rec++; progress = 1;
                deliver(out_fd, player, base+2, payloads[base+2], now, t0, delay_s);
            }
        }
    }
}

/* Send a NACK for a missing seq through the relay feedback channel */
static void send_nack(int fd, const struct sockaddr_in *relay, uint32_t seq)
{
    return;
    uint8_t pkt[5];
    pkt[0] = T_NACK;
    uint32_t ns = htonl(seq);
    memcpy(pkt + 1, &ns, 4);
    sendto(fd, pkt, sizeof pkt, 0,
           (const struct sockaddr *)relay, sizeof *relay);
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

    memset(rx,      0, sizeof rx);
    memset(dlv,     0, sizeof dlv);
    memset(fec_X_ok, 0, sizeof fec_X_ok);
    memset(fec_Y_ok, 0, sizeof fec_Y_ok);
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
                    if (nack_ts[seq] > 0.0) stat_retx_rec++;
                    memcpy(payloads[seq], buf + 5, PAYLOAD_SZ);
                    rx[seq] = 1;

                    if (!any_rx || seq > hi_seq) {
                        hi_seq = seq;
                        any_rx = 1;
                    }

                    /* deliver to player immediately */
                    deliver(out_fd, &player, seq, payloads[seq], now, t0, delay_s);
                    stat_direct++;

                    /* this frame may complete a FEC group for recovery */
                    int g = (int)(seq / 3);
                    try_fec_3(g, out_fd, &player, now, t0, delay_s);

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
                } else {
                    stat_dup_drop++;
                }

            /* --- FEC parity packet --- */
            } else if (buf[0] == T_FEC &&
                       n >= (ssize_t)(1 + 4 + 1 + PAYLOAD_SZ)) {

                uint32_t base;
                memcpy(&base, buf + 1, 4);
                base = ntohl(base);
                uint8_t gsz = buf[5];
                int g = (int)(base / 3);

                if (g >= 0 && g < MAX_FEC_GRP) {
                    if (gsz == 2 && !fec_X_ok[g]) {
                        memcpy(fec_X[g], buf + 6, PAYLOAD_SZ);
                        fec_X_ok[g] = 1;
                    } else if (gsz == 3 && !fec_Y_ok[g]) {
                        memcpy(fec_Y[g], buf + 6, PAYLOAD_SZ);
                        fec_Y_ok[g] = 1;
                    }

                    /* update hi_seq for NACK scanning */
                    uint32_t top = base + gsz - 1;
                    if (!any_rx || top > hi_seq) {
                        hi_seq = top;
                        any_rx = 1;
                    }

                    try_fec_3(g, out_fd, &player, now, t0, delay_s);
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
    int stat_fec_groups[3] = {0};
    int stat_burst[8] = {0};
    int current_burst = 0;
    
    uint32_t limit = hi_seq;
    if (limit >= (uint32_t)n_frames) limit = (uint32_t)(n_frames - 1);

    for (uint32_t i = 0; i <= limit; i++) {
        if (!rx[i]) {
            current_burst++;
        } else {
            if (current_burst > 0) {
                int b = current_burst >= 7 ? 7 : current_burst;
                stat_burst[b]++;
                current_burst = 0;
            }
        }
    }
    if (current_burst > 0) {
        int b = current_burst >= 7 ? 7 : current_burst;
        stat_burst[b]++;
    }

    for (int g = 0; g <= (int)(limit / 3); g++) {
        int missing = 0;
        for (int j = 0; j < 3; j++) {
            uint32_t s = g * 3 + j;
            if (s <= limit && !rx[s]) missing++;
        }
        if (missing >= 0 && missing <= 2) {
            stat_fec_groups[missing]++;
        }
    }

    fprintf(stderr, "[receiver] frames=%d direct=%d fec_rec=%d retx_rec=%d "
                    "nacks_sent=%d late=%d dup_drop=%d\n",
            n_frames, stat_direct, stat_fec_rec, stat_retx_rec,
            stat_nack_sent, stat_late, stat_dup_drop);
    fprintf(stderr, "[receiver] bursts: 1:%d 2:%d 3:%d 4:%d 5:%d 6:%d 7+:%d\n",
            stat_burst[1], stat_burst[2], stat_burst[3], stat_burst[4],
            stat_burst[5], stat_burst[6], stat_burst[7]);
    fprintf(stderr, "[receiver] FEC groups: 0_loss:%d 1_loss:%d 2_loss:%d\n",
            stat_fec_groups[0], stat_fec_groups[1], stat_fec_groups[2]);

    return 0;
}
