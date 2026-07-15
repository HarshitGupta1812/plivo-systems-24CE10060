/* sender.c — Production-quality real-time UDP sender
 *
 * Protocol: hybrid FEC (XOR parity every 4 frames) + NACK-based retransmission.
 *
 * Ports (all 127.0.0.1):
 *   bind 47010  <- harness source delivers frame i at t0 + i*20ms
 *                  (format: 4-byte big-endian seq + 160-byte payload = 164 B)
 *   send 47001  -> relay uplink (wire format below)
 *   bind 47004  <- NACKs from receiver, via the relay feedback channel
 *
 * Wire format — DATA packet (sender -> receiver):
 *   [0x01][seq_be32][payload_160]                = 165 bytes
 *
 * Wire format — FEC parity packet (sender -> receiver):
 *   [0x02][base_seq_be32][group_size_u8][xor_160] = 166 bytes
 *
 * Wire format — NACK (receiver -> sender, received on 47004):
 *   [0x10][seq_be32]                              = 5 bytes
 *
 * Env vars: T0, DURATION_S, DELAY_MS (set by harness, informational).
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
#include <unistd.h>

/* ------------------------------------------------------------------ */
/* Constants                                                           */
/* ------------------------------------------------------------------ */
#define PAYLOAD_SZ   160
#define HARNESS_HDR  4                          /* big-endian uint32 seq */
#define HARNESS_PKT  (HARNESS_HDR + PAYLOAD_SZ) /* 164 bytes            */
#define FEC_GROUP    2                          /* XOR parity every N    */
#define RETX_SLOTS   2048                       /* ring-buffer depth     */

/* Packet type tags (first byte on the wire) */
#define T_DATA  0x01
#define T_FEC   0x02
#define T_NACK  0x10

/* ------------------------------------------------------------------ */
/* Retransmission ring buffer                                          */
/* ------------------------------------------------------------------ */
static struct {
    uint32_t seq;
    uint8_t  payload[PAYLOAD_SZ];
    int      valid;                /* 0 = empty, 1 = populated */
} retx[RETX_SLOTS];

/* ------------------------------------------------------------------ */
/* FEC parity storage for retransmission on NACK                       */
/* ------------------------------------------------------------------ */
#define FEC_RETX_SLOTS 1024
static struct {
    uint32_t base;
    uint8_t  parity[PAYLOAD_SZ];
    uint8_t  gsz;
    int      valid;
} fec_store[FEC_RETX_SLOTS];

/* ------------------------------------------------------------------ */
/* FEC accumulator                                                     */
/* ------------------------------------------------------------------ */
static uint8_t  fec_acc[PAYLOAD_SZ]; /* running XOR of payloads       */
static int      fec_cnt;             /* frames accumulated so far     */
static uint32_t fec_base;            /* seq of first frame in group   */

/* ------------------------------------------------------------------ */
/* Helpers                                                             */
/* ------------------------------------------------------------------ */

/* Byte-wise XOR: dst[i] ^= src[i] for 0..len-1 */
static void xor_into(uint8_t *dst, const uint8_t *src, int len)
{
    for (int i = 0; i < len; i++)
        dst[i] ^= src[i];
}

/* Send a DATA packet: [T_DATA][seq_be32][payload_160]  = 165 bytes */
static void send_data(int fd, const struct sockaddr_in *dst,
                      uint32_t seq, const uint8_t *payload)
{
    uint8_t pkt[1 + 4 + PAYLOAD_SZ];           /* 165 bytes */
    pkt[0] = T_DATA;
    uint32_t ns = htonl(seq);
    memcpy(pkt + 1, &ns, 4);
    memcpy(pkt + 5, payload, PAYLOAD_SZ);
    sendto(fd, pkt, sizeof pkt, 0,
           (const struct sockaddr *)dst, sizeof *dst);
}

/* Send a FEC parity: [T_FEC][base_be32][gsz][xor_160]  = 166 bytes */
static void send_fec(int fd, const struct sockaddr_in *dst,
                     uint32_t base, uint8_t gsz, const uint8_t *par)
{
    uint8_t pkt[1 + 4 + 1 + PAYLOAD_SZ];       /* 166 bytes */
    pkt[0] = T_FEC;
    uint32_t nb = htonl(base);
    memcpy(pkt + 1, &nb, 4);
    pkt[5] = gsz;
    memcpy(pkt + 6, par, PAYLOAD_SZ);
    sendto(fd, pkt, sizeof pkt, 0,
           (const struct sockaddr *)dst, sizeof *dst);
}

/* ------------------------------------------------------------------ */
/* Main                                                                */
/* ------------------------------------------------------------------ */
int main(void)
{
    /* ---- socket: receive frames from harness source (port 47010) ---- */
    int in_fd = socket(AF_INET, SOCK_DGRAM, 0);
    struct sockaddr_in addr = {0};
    addr.sin_family      = AF_INET;
    addr.sin_addr.s_addr = inet_addr("127.0.0.1");
    addr.sin_port        = htons(47010);
    if (bind(in_fd, (struct sockaddr *)&addr, sizeof addr) < 0) {
        perror("bind 47010"); return 1;
    }

    /* ---- socket: receive NACKs from receiver via relay (port 47004) ---- */
    int fb_fd = socket(AF_INET, SOCK_DGRAM, 0);
    addr.sin_port = htons(47004);
    if (bind(fb_fd, (struct sockaddr *)&addr, sizeof addr) < 0) {
        perror("bind 47004"); return 1;
    }

    /* ---- socket: send to relay uplink (port 47001) ---- */
    int out_fd = socket(AF_INET, SOCK_DGRAM, 0);
    struct sockaddr_in relay = {0};
    relay.sin_family      = AF_INET;
    relay.sin_port        = htons(47001);
    relay.sin_addr.s_addr = inet_addr("127.0.0.1");

    /* Make input sockets non-blocking so we can drain in tight loops */
    fcntl(in_fd, F_SETFL, fcntl(in_fd, F_GETFL, 0) | O_NONBLOCK);
    fcntl(fb_fd, F_SETFL, fcntl(fb_fd, F_GETFL, 0) | O_NONBLOCK);

    /* Initialise state */
    memset(retx, 0, sizeof retx);
    memset(fec_acc, 0, sizeof fec_acc);
    fec_cnt = 0;

    /* poll descriptors: [0] = harness frames, [1] = feedback/NACKs */
    struct pollfd pf[2];
    pf[0].fd = in_fd;  pf[0].events = POLLIN;
    pf[1].fd = fb_fd;  pf[1].events = POLLIN;

    uint8_t buf[2048];

    /* ---- main loop (runs until harness kills us) ---- */
    for (;;) {
        poll(pf, 2, 20);  /* block at most 20 ms (one frame interval) */

        /* ---- drain harness frames ---- */
        if (pf[0].revents & POLLIN) {
            ssize_t n;
            while ((n = recvfrom(in_fd, buf, sizeof buf, 0,
                                 NULL, NULL)) > 0) {
                if (n != HARNESS_PKT) continue;

                /* parse harness header */
                uint32_t seq;
                memcpy(&seq, buf, 4);
                seq = ntohl(seq);
                const uint8_t *payload = buf + HARNESS_HDR;

                /* store in retransmission ring buffer */
                int slot = seq % RETX_SLOTS;
                retx[slot].seq   = seq;
                memcpy(retx[slot].payload, payload, PAYLOAD_SZ);
                retx[slot].valid = 1;

                /* send DATA packet through relay */
                send_data(out_fd, &relay, seq, payload);

                /* accumulate FEC parity (XOR over the group) */
                if (fec_cnt == 0) {
                    fec_base = seq;
                    memcpy(fec_acc, payload, PAYLOAD_SZ);
                } else {
                    xor_into(fec_acc, payload, PAYLOAD_SZ);
                }
                if (++fec_cnt >= FEC_GROUP) {
                    send_fec(out_fd, &relay, fec_base,
                             (uint8_t)fec_cnt, fec_acc);
                    /* store parity for NACK-triggered resend */
                    int fs = (fec_base / FEC_GROUP) % FEC_RETX_SLOTS;
                    fec_store[fs].base  = fec_base;
                    fec_store[fs].gsz   = (uint8_t)fec_cnt;
                    memcpy(fec_store[fs].parity, fec_acc, PAYLOAD_SZ);
                    fec_store[fs].valid = 1;
                    fec_cnt = 0;
                    memset(fec_acc, 0, PAYLOAD_SZ);
                }
            }
        }

        /* ---- drain NACKs and retransmit ---- */
        if (pf[1].revents & POLLIN) {
            ssize_t n;
            while ((n = recvfrom(fb_fd, buf, sizeof buf, 0,
                                 NULL, NULL)) > 0) {
                if (n < 5 || buf[0] != T_NACK) continue;

                uint32_t nseq;
                memcpy(&nseq, buf + 1, 4);
                nseq = ntohl(nseq);

                int slot = nseq % RETX_SLOTS;
                if (retx[slot].valid && retx[slot].seq == nseq)
                    send_data(out_fd, &relay, nseq, retx[slot].payload);
            }
        }
    }
    return 0;
}
