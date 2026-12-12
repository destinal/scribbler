/*
 * The access points the emulated Wi-Fi chips find: what they announce, and the far side of
 * the WPA2 key agreement for the one with a password.
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#ifndef SCRIBBLER_WIFI_AP_H
#define SCRIBBLER_WIFI_AP_H

#define SCRIBBLER_AP_COUNT  2

typedef struct ScribblerAP {
    const char *ssid;
    const char *password;           /* NULL: an open network */
    uint8_t bssid[6];
    uint8_t channel;                /* 2.4 GHz */
    int8_t rssi;
    uint8_t pmk[32];
} ScribblerAP;

/* a client's key agreement with one of them */
typedef struct ScribblerAPLink {
    const ScribblerAP *ap;
    uint8_t sta[6];
    uint8_t anonce[32], ptk[48];    /* ptk: KCK 16, KEK 16, TK 16 */
    uint8_t gtk[16];
    uint64_t replay;
    int state;                      /* 0 none, 1 first message sent, 2 third sent, 3 done, -1 refused */
    void (*send)(void *opaque, const uint8_t *eapol, size_t len);
    void *opaque;
    uint64_t pn[2];                 /* packet numbers of protected frames sent: to the client alone, to all */
    /* the message waiting for its answer, sent again while none comes (as hostapd does: 100 ms after the first
       message, then every second, four times in all) */
    QEMUTimer *resend;
    int sends;
    uint16_t last_info;
    uint8_t last_data[128];
    size_t last_len;
} ScribblerAPLink;

const ScribblerAP *scribbler_ap(int n);
/* by address or name: only one on the air (NULL for one that is gone: it answers nothing) */
const ScribblerAP *scribbler_ap_by_bssid(const uint8_t *bssid);
const ScribblerAP *scribbler_ap_by_ssid(const uint8_t *ssid, size_t len);

/*
 * An access point on the air, or gone (a fault: its router switched off or out of range).  One
 * that is gone sends no beacons, answers no probe, authentication or association, and passes no
 * frame either way; the chips find out as theirs do - a full-MAC chip's firmware by its beacons
 * stopping (SCRIBBLER_AP_LOST_MS, then it tells its driver the link is lost), a soft-MAC chip's
 * driver by hearing nothing more.  The machine's property "wifi-aps" sets them ("all=off",
 * "scribbler=on", ...) and says {"aps": {SSID: on, ...}, "chip", "joined": SSID or null}.
 */
#define SCRIBBLER_AP_LOST_MS    4000    /* beacons missed before a full-MAC chip gives up: chosen, a typical firmware's */
/*
 * How long a full-MAC chip takes to join, from the driver's request to the chip's report of the outcome:
 * its firmware first finds the network on its channel and exchanges authentication and association
 * with it.  The chips' models answer the request at once and report the join this much later, never
 * right behind the answer: Cypress's dhd 101.10 (the K1C's CFS-C line) drops the join's events when
 * they come before its request has returned.  Not measured on a real chip; tens to hundreds of
 * milliseconds is usual.  (A soft-MAC chip's driver exchanges those frames itself.)
 */
#define SCRIBBLER_AP_JOIN_MS    100
bool scribbler_ap_on(const ScribblerAP *ap);
/*
 * A Wi-Fi chip tells which network it has joined (JOINED: NULL for none) and is told when an
 * access point comes or goes (CHANGED, may be NULL).  One chip per board.
 */
void scribbler_ap_client(const char *chip, const ScribblerAP *(*joined)(void *opaque), void (*changed)(void *opaque),
                         void *opaque);

/* capability field of beacons; the information elements (SSID, rates, channel, RSN) */
uint16_t scribbler_ap_capability(const ScribblerAP *ap);
size_t scribbler_ap_ies(const ScribblerAP *ap, uint8_t *out);
/* a whole beacon as sent on the air: 24 bytes of header, 12 of fixed fields, the elements */
size_t scribbler_ap_beacon(const ScribblerAP *ap, uint8_t *out);

/*
 * After the client has associated: for a network with a password the access point sends the
 * first message of four (through SEND: the EAPOL packet, what follows the type 0x888e in a
 * frame).  scribbler_ap_eapol() takes the client's packets: 0 goes on, 1 the keys are agreed,
 * -1 refused (a wrong password shows in the second message's check sum).
 */
void scribbler_ap_link_start(ScribblerAPLink *l, const ScribblerAP *ap, const uint8_t *sta,
                         void (*send)(void *opaque, const uint8_t *eapol, size_t len), void *opaque);
int scribbler_ap_eapol(ScribblerAPLink *l, const uint8_t *eapol, size_t len);

/*
 * For chips that leave the 802.11 frames to the system ("soft MAC"): the access point's frames
 * as they are on the air, without the check sum at the end.  Each returns the frame's length;
 * the sequence number in bytes 22, 23 is left 0 for the sender to count.
 */
#define SCRIBBLER_AP_MGMT_MAX   160     /* room for any of the management frames, the beacon too */
size_t scribbler_ap_probe_response(const ScribblerAP *ap, const uint8_t *sta, uint8_t *out);
size_t scribbler_ap_auth_response(const ScribblerAP *ap, const uint8_t *sta, uint16_t algorithm, uint16_t status, uint8_t *out);
size_t scribbler_ap_assoc_response(const ScribblerAP *ap, const uint8_t *sta, bool reassoc, uint16_t status, uint8_t *out);
size_t scribbler_ap_deauth(const ScribblerAP *ap, const uint8_t *sta, uint16_t reason, uint8_t *out);

/*
 * A network packet (Ethernet: to, from, type, payload) as a data frame from the access point:
 * header, LLC/SNAP, payload.  PROTECT: with a CCMP header and the 8 bytes of its check sum
 * (the pairwise key for a packet to the client alone, the group key - number 1 - for one to
 * all); CLEAR: the payload between them is left unencrypted, as a chip that decrypts by itself
 * hands a frame on.  OUT needs SIZE + SCRIBBLER_AP_DATA_ROOM bytes.
 */
#define SCRIBBLER_AP_DATA_ROOM  40
size_t scribbler_ap_data_frame(ScribblerAPLink *l, const uint8_t *eth, size_t size, bool protect, bool clear, uint8_t *out);
/*
 * A data frame from the client to the access point, made a network packet: the length, or 0
 * (not a data frame with a payload, not for this access point, or its check sum is wrong).
 * A protected frame is decrypted with the pairwise key when ENCRYPTED; otherwise its payload
 * is taken to be in clear with no check sum after it (a chip that was to encrypt it itself).
 * ETH needs LEN bytes.
 */
size_t scribbler_ap_data_to_eth(const ScribblerAPLink *l, const uint8_t *frame, size_t len, bool encrypted, uint8_t *eth);

#endif
