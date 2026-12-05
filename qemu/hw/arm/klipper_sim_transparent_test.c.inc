/*
 * Creality's pass-through to the K2's extruder drive (klipper_sim_transparent.c.inc) in the
 * engine's stand-alone test, with a made-up board on the second serial port.  Included by
 * klipper_sim_test.c.inc (after klipper_sim_zalign_test.c.inc, whose chip it uses).
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */

/* what the board on the second serial port was sent last */
static struct {
    uint8_t wire[64];
    int nwire;
} TW;

/* what is on the second serial port: a frame to address 0x81 is answered with its own bytes and one more (the length raised to match);
 * to another address: nothing; a frame whose fourth byte is 0xee: an answer that is cut short */
static int tw_behind(void *o, const uint8_t *out, int outlen, uint8_t *in, int inmax)
{
    memcpy(TW.wire, out, MIN(outlen, 64));
    TW.nwire = outlen;
    if (outlen < 4 || out[1] != 0x81 || outlen + 1 > inmax) {
        return 0;
    }
    memcpy(in, out, outlen);
    in[2]++;
    in[outlen] = 0x55;
    if (out[3] == 0xfd) {
        in[2] = 0xff;                   /* a length byte that the firmware's one-byte sum makes 2 */
    }
    return out[3] == 0xee ? outlen - 1 : outlen + 1;
}

static void test_transparent(void)
{
    static const uint8_t ask[7] = { 0xf7, 0x81, 0x04, 0x00, 0x0e, 0x02, 0x80 }, all[7] = { 0xf7, 0xff, 0x04, 0x00, 0x0e, 0x01, 0x89 };
    static const uint8_t cut[7] = { 0xf7, 0x81, 0x04, 0xee, 0x0e, 0x02, 0x80 };
    TMsg *m;

    tz_new(true);
    memset(&TW, 0, sizeof(TW));
    T.k->hw.behind = tw_behind;
    t_configure(4);
    CMD(110, "config_transparent", L(1));
    CMD(120, "finalize_config", L(1));
    /* a frame the drive answers: out 0.2 ms after the command, 7 bytes of 43.4 us, the turn, the answer's 8 bytes */
    t_cmd_data(1000, "transparent_send", ask, 7, 1, 3, L(1), L(7), L(50));
    t_run(1000 + 200 + 304 - 2);
    CHECK(TW.nwire == 0 && t_count(KR_TRANSPARENT) == 0);
    t_run(1000 + 200 + 304 + 200 + 347 - 2);
    CHECK(TW.nwire == 7 && !memcmp(TW.wire, ask, 7) && t_count(KR_TRANSPARENT) == 0);
    t_run(1000 + 200 + 304 + 200 + 347 + 2);
    m = t_last(KR_TRANSPARENT);
    CHECK(t_count(KR_TRANSPARENT) == 1 && m->v[0] == 1 && m->dlen == 8 && !memcmp(m->data, ask, 2) && m->data[2] == 5 && m->data[7] == 0x55);
    /* nobody answers: an empty answer when the time is up, counted from the last byte sent */
    t_cmd_data(10000, "transparent_send", all, 7, 1, 3, L(1), L(7), L(2000));
    /* (one sent meanwhile is dropped) */
    t_cmd_data(20000, "transparent_send", ask, 7, 1, 3, L(1), L(7), L(50));
    t_run(10000 + 504 + 2000000 - 2);
    CHECK(t_count(KR_TRANSPARENT) == 1 && !memcmp(TW.wire, all, 7));
    t_run(10000 + 504 + 2000000 + 2);
    CHECK(t_count(KR_TRANSPARENT) == 2 && t_last(KR_TRANSPARENT)->dlen == 0);
    /* an answer cut short: empty too, the time counted from its last byte */
    t_cmd_data(3000000, "transparent_send", cut, 7, 1, 3, L(1), L(7), L(50));
    t_run(3000000 + 504 + 200 + 260 + 50000 - 2);
    CHECK(t_count(KR_TRANSPARENT) == 2);
    t_run(3000000 + 504 + 200 + 260 + 50000 + 2);
    CHECK(t_count(KR_TRANSPARENT) == 3 && t_last(KR_TRANSPARENT)->dlen == 0 && !T.k->shutdown);
    /* a length byte of 255: the firmware takes the frame for two bytes long, and sends those once the third is in */
    {
        static const uint8_t odd[7] = { 0xf7, 0x81, 0x04, 0xfd, 0x0e, 0x02, 0x80 };

        t_cmd_data(4000000, "transparent_send", odd, 7, 1, 3, L(1), L(7), L(50));
        t_run(4000000 + 504 + 200 + 130 + 2);
        m = t_last(KR_TRANSPARENT);
        CHECK(t_count(KR_TRANSPARENT) == 4 && m->dlen == 2 && m->data[0] == 0xf7 && m->data[1] == 0x81);
    }
    /* (more than 60 bytes, "data is too long", cannot be tried: a block of the line holds fewer) */

    /* a board with nothing there: the time runs out */
    tz_new(true);
    t_configure(4);
    CMD(110, "config_transparent", L(1));
    CMD(120, "finalize_config", L(1));
    t_cmd_data(1000, "transparent_send", ask, 7, 1, 3, L(1), L(7), L(50));
    t_run(1000 + 504 + 50000 + 2);
    CHECK(t_count(KR_TRANSPARENT) == 1 && t_last(KR_TRANSPARENT)->dlen == 0);
}
