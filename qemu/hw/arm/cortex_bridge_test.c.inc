/*
 * The Cortex Bridge's mux and its AMS units without QEMU: a made-up host that speaks the runtime mux
 * as OpenAMS's relay does (cortexd.py) and Klipper's protocol to each unit, as Klipper and OpenAMS's
 * installer do (identify.py).
 *     cc -DCORTEX_BRIDGE_TEST -x c -o t cortex_bridge.c.inc -lz -lm && ./t
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */

static int t_failed, t_checks;

#define CHECK(cond) do { \
    t_checks++; \
    if (!(cond)) { \
        t_failed++; \
        printf("FAILED %s:%d: %s\n", __func__, __LINE__, #cond); \
    } \
} while (0)

static CbMux M;
static int64_t T_wake[CB_NODES];
static uint8_t T_in[1 << 16];           /* what the bridge sent, not yet looked at */
static int T_len;
static int T_credits[CB_NODES];         /* the host's credits per unit */
static uint8_t T_seq[CB_NODES];

static void t_send(void *o, const uint8_t *b, int len)
{
    memcpy(T_in + T_len, b, len);
    T_len += len;
}

static void t_wake(void *o, int node, int64_t at)
{
    T_wake[node] = at;
}

static void t_note(void *o, const char *text)
{
}

static const uint8_t T_UID[3][6] = { { 0x3f, 0x09, 0xd2, 0xc4, 0x17, 0x01 }, { 0x3f, 0x09, 0xd2, 0xc4, 0x17, 0x02 },
                                     { 0x3f, 0x09, 0xd2, 0xc4, 0x17, 0x03 } };

/* everything due up to `now`: the units' engines and the bridge's own timer */
static void t_run(int64_t now)
{
    int i;
    bool again = true;

    while (again) {
        int64_t first = now + 1;
        int at = -1;

        for (i = 0; i < M.n; i++) {
            if (T_wake[i] <= now && T_wake[i] < first) {
                first = T_wake[i];
                at = i;
            }
        }
        again = at >= 0;
        if (again) {
            T_wake[at] = INT64_MAX;
            cb_node_run(&M.node[at], first);
        }
    }
    cb_world(&M, now);
    cb_tick(&M, now);
}

static void t_new(int units)
{
    static const char *const models[3] = { "ams2", "ams_ht", "ams1" };
    uint8_t identity[12] = { 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12 };
    int i;

    for (i = 0; i < M.n; i++) {
        ksim_free(M.node[i].k);
        free(M.node[i].blob);
    }
    memset(&M, 0, sizeof(M));
    cb_init(&M);
    M.send = t_send;
    M.wake = t_wake;
    M.note = t_note;
    for (i = 0; i < CB_NODES; i++) {
        T_wake[i] = INT64_MAX;
        T_credits[i] = 0;
        T_seq[i] = 0;
    }
    for (i = 0; i < units; i++) {
        identity[0] = i;
        CHECK(cb_node_make(&M, i, models[i], T_UID[i], identity));
    }
    cb_start(&M, 0);
    T_len = 0;
}

/* the next whole message from the bridge: its type (0: none), payload */
static int t_next(uint8_t *payload, int *plen)
{
    int len;

    if (T_len < CB_HEADER) {
        return 0;
    }
    len = T_in[2] << 8 | T_in[3];
    CHECK(T_in[0] == CB_VERSION);
    if (T_len < CB_HEADER + len) {
        return 0;
    }
    int type = T_in[1];

    memcpy(payload, T_in + CB_HEADER, len);
    *plen = len;
    memmove(T_in, T_in + CB_HEADER + len, T_len - CB_HEADER - len);
    T_len -= CB_HEADER + len;
    return type;
}

/* a message of the host's */
static void t_host(int64_t now, int type, const uint8_t *payload, int len)
{
    uint8_t b[600];

    b[0] = CB_VERSION;
    b[1] = type;
    b[2] = len >> 8;
    b[3] = len;
    memcpy(b + CB_HEADER, payload, len);
    cb_rx(&M, b, CB_HEADER + len, now);
}

static int t_vlq(uint8_t *p, int64_t v)
{
    return ks_put_vlq(p, v);
}

/* one Klipper command to unit `u` in a HOST_DATA, as the relay frames it: its numbers after its id */
static void t_klipper(int64_t now, int u, int id, int n, const int64_t *v)
{
    uint8_t p[CB_UID + 64], *f = p + CB_UID;
    int len = 2, i;
    uint16_t crc;

    memcpy(p, M.node[u].uid, CB_UID);
    len += t_vlq(f + len, id);
    for (i = 0; i < n; i++) {
        len += t_vlq(f + len, v[i]);
    }
    f[0] = len + 3;
    f[1] = 0x10 | (T_seq[u]++ & 0xf);
    crc = ks_crc16(f, len);
    f[len++] = crc >> 8;
    f[len++] = crc & 0xff;
    f[len++] = 0x7e;
    CHECK(T_credits[u] > 0);
    T_credits[u]--;
    t_host(now, CB_HOST_DATA, p, CB_UID + len);
}

/* the command and response numbers of a unit of this model, from its own dictionary */
static int t_id(const char *model, const char *format)
{
    char *d = ks_oams_dictionary(model, "t"), want[400], *at;
    int id = -1000;

    snprintf(want, sizeof(want), "\"%s\":", format);
    at = strstr(d, want);
    if (at) {
        id = atoi(at + strlen(want));
    }
    free(d);
    return id;
}

/*
 * What came from the bridge for unit `u` since: every NODE_DATA's credits counted back, every frame's
 * messages parsed - the count of messages with this id (any: -1000) and the last one's numbers (`v`).
 * Rosters are counted in `rosters`, their last one in `roster`.
 */
static uint8_t T_roster[64];
static int T_roster_len, T_rosters;

static int t_drain(int u, int id, int64_t *v, int nv, uint8_t *bytes, int *nbytes)
{
    uint8_t p[600];
    int plen, type, found = 0;

    while ((type = t_next(p, &plen))) {
        if (type == CB_ROSTER) {
            memcpy(T_roster, p, plen);
            T_roster_len = plen;
            T_rosters++;
            continue;
        }
        CHECK(type == CB_NODE_DATA);
        if (type != CB_NODE_DATA) {
            continue;
        }
        int node = -1, i, at = CB_UID + 1;

        for (i = 0; i < M.n; i++) {
            if (!memcmp(p, M.node[i].uid, CB_UID)) {
                node = i;
            }
        }
        CHECK(node >= 0);
        CHECK(p[CB_UID] <= CB_CREDITS);
        T_credits[node] += p[CB_UID];
        CHECK(T_credits[node] <= CB_CREDITS);
        CHECK(plen - CB_UID - 1 <= CB_SERIAL_MAX);
        while (at < plen) {
            int flen = p[at], j = at + 2;

            CHECK(flen >= 5 && at + flen <= plen && p[at + flen - 1] == 0x7e);
            if (flen < 5 || at + flen > plen) {
                break;
            }
            while (j < at + flen - 3) {
                int64_t mid, x;
                int k = 0;

                ks_get_vlq(p, at + flen - 3, &j, &mid);
                if (node == u && (mid == id || id == -1000)) {
                    found++;
                    if (mid == 0 && bytes) {        /* identify_response offset data */
                        ks_get_vlq(p, at + flen - 3, &j, &x);
                        v[0] = x;
                        *nbytes = p[j];
                        memcpy(bytes, p + j + 1, p[j]);
                        j += 1 + p[j];
                        continue;
                    }
                    while (j < at + flen - 3 && k < nv) {
                        ks_get_vlq(p, at + flen - 3, &j, &x);
                        v[k++] = x;
                    }
                }
                j = at + flen - 3;  /* (one message a frame in what is looked at here) */
            }
            at += flen;
        }
    }
    return found;
}

static void test_roster(void)
{
    t_new(2);
    cb_dtr(&M, true, 1000);
    t_drain(0, -1, NULL, 0, NULL, NULL);
    CHECK(T_rosters == 1);
    CHECK(T_roster_len == 5 + 2 * 7);
    CHECK(T_roster[4] == 2);
    CHECK(!memcmp(T_roster + 5, T_UID[0], 6) && T_roster[11] == 1);
    CHECK(!memcmp(T_roster + 12, T_UID[1], 6) && T_roster[18] == 1);
    /* again every second until the host speaks; the same generation */
    t_run(1000 + 999000000LL);
    t_drain(0, -1, NULL, 0, NULL, NULL);
    CHECK(T_rosters == 1);
    t_run(1000 + 1000000000LL);
    t_drain(0, -1, NULL, 0, NULL, NULL);
    CHECK(T_rosters == 2);
    t_run(1000 + 3000000000LL);
    t_drain(0, -1, NULL, 0, NULL, NULL);
    CHECK(T_rosters == 3);
    /* the host speaks: no more repeats */
    T_credits[0] = 4;
    t_klipper(3100000000LL, 0, t_id("ams2", "get_clock"), 0, NULL);
    t_run(6000000000LL);
    T_rosters = 0;
    t_drain(0, -1, NULL, 0, NULL, NULL);
    CHECK(T_rosters == 0);
    /* DTR low: nothing more; a production message is dropped, not answered */
    cb_dtr(&M, false, 6000000000LL);
    t_run(8000000000LL);
    CHECK(T_len == 0);
    cb_dtr(&M, true, 8000000000LL);
    t_drain(0, -1, NULL, 0, NULL, NULL);
    CHECK(T_rosters == 1);
    {
        uint8_t token[4] = { 1, 2, 3, 4 };

        t_host(8000001000LL, 4, token, 4);
        CHECK(M.refused == 1 && T_len == 0);
    }
}

static void test_identify(void)
{
    uint8_t blob[8192], bytes[64];
    int64_t v[4];
    int have = 0, n, i;
    uLongf len = 1 << 16;
    char *json = malloc(len + 1);

    t_new(2);
    cb_dtr(&M, true, 1000);
    t_drain(0, -1, NULL, 0, NULL, NULL);
    T_credits[0] = T_credits[1] = 4;
    for (i = 0; i < 400; i++) {
        int nb = 0;

        /* identify offset=%u count=%c: number 1, as OpenAMS's installer has it (identify.py) */
        t_klipper(2000 + i * 1000000LL, 0, 1, 2, (int64_t[]){ have, 40 });
        n = t_drain(0, 0, v, 1, bytes, &nb);
        CHECK(n == 1);
        CHECK(v[0] == have);
        if (!nb) {
            break;
        }
        memcpy(blob + have, bytes, nb);
        have += nb;
    }
    CHECK(have == (int)M.node[0].blob_len);
    /* every response of the family is bound with all its arguments (the longest format is 280 characters) */
    {
        KsRsp *const *r;
        char names[KS_ARGS][KS_NAME], type[KS_ARGS];

        for (r = ks_oams_rsps; *r; r++) {
            KsRspSlot *slot = &M.node[0].k->rsp[KS_SLOT(*r)];

            CHECK(!slot->have || slot->nargs == ks_format_args((*r)->format, names, type));
        }
        CHECK(M.node[0].k->rsp[KS_SLOT(KR_OAMS_DRYER)].have && M.node[0].k->rsp[KS_SLOT(KR_OAMS_DRYER)].nargs == 14);
    }
    CHECK(uncompress((Bytef *)json, &len, blob, have) == Z_OK);
    json[len] = 0;
    CHECK(strstr(json, "\"AMS_FAMILY\":\"ams2\"") != NULL);
    CHECK(strstr(json, "\"BOARD_NAME\":\"ams2\"") != NULL);
    CHECK(strstr(json, "\"AMS_BAYS\":4") != NULL);
    CHECK(strstr(json, "\"identify_response offset=%u data=%.*s\":0") != NULL);
    CHECK(strstr(json, "\"identify offset=%u count=%c\":1") != NULL);
    CHECK(strstr(json, "\"OAMS_PROTOCOL_VERSION\":3") != NULL);
    CHECK(strstr(json, "\"HOST_WATCHDOG_MS\":5000") != NULL);
    CHECK(strstr(json, "ams_ht_get_dryer_status") != NULL);
    CHECK(strstr(json, "ams_ht_get_board_sensor_status") == NULL);
    free(json);
    /* the AMS HT: one bay, a dryer, the board status; the AMS 1: no dryer */
    json = ks_oams_dictionary("ams_ht", "t");
    CHECK(strstr(json, "\"AMS_BAYS\":1") && strstr(json, "\"BOARD_NAME\":\"ams-ht\"") && strstr(json, "ams_ht_get_board_sensor_status"));
    free(json);
    json = ks_oams_dictionary("ams1", "t");
    CHECK(strstr(json, "\"AMS_DRYER\":0") && !strstr(json, "ams_ht_dryer_start") && strstr(json, "ams_ht_clear_fault"));
    CHECK(!strstr(json, "AMS_HT_MAX_TARGET_CENTIC"));
    free(json);
    CHECK(ks_oams_dictionary("ams3", "t") == NULL);
}

/* a session to unit 0 configured as Klipper configures it; the time it ends at */
static int64_t t_configure(int64_t now)
{
    t_klipper(now, 0, t_id("ams2", "allocate_oids count=%c"), 1, (int64_t[]){ 0 });
    t_klipper(now + 1000, 0, t_id("ams2", "config_oams_ptfe length=%u"), 1, (int64_t[]){ 1940 });
    t_klipper(now + 2000, 0, t_id("ams2", "finalize_config crc=%u"), 1, (int64_t[]){ 1234 });
    t_drain(0, -1, NULL, 0, NULL, NULL);
    return now + 3000;
}

static int64_t t_configure_unit(int64_t now, int u, const char *model)
{
    t_klipper(now, u, t_id(model, "allocate_oids count=%c"), 1, (int64_t[]){ 0 });
    t_klipper(now + 1000, u, t_id(model, "config_oams_ptfe length=%u"), 1, (int64_t[]){ 1940 });
    t_klipper(now + 2000, u, t_id(model, "finalize_config crc=%u"), 1, (int64_t[]){ 1234 });
    t_drain(u, -1, NULL, 0, NULL, NULL);
    return now + 3000;
}

static void test_session(void)
{
    int stats = t_id("ams2", "oams_cmd_stats fps_value=%u hub_hes_value_0=%c hub_hes_value_1=%c hub_hes_value_2=%c hub_hes_value_3=%c "
                             "f1s_hes_value_0=%c f1s_hes_value_1=%c f1s_hes_value_2=%c f1s_hes_value_3=%c encoder_clicks=%u");
    int shutdown = t_id("ams2", "shutdown clock=%u static_string_id=%hu");
    int config = t_id("ams2", "config is_config=%c crc=%u is_shutdown=%c move_count=%hu");
    int status2 = t_id("ams2", "oams_action_status2 action=%c code=%c value=%u gen=%c");
    int tray = t_id("ams2", "ams_tray_info bay=%c state=%c code=%.*s material=%.*s color_rgba=%u nozzle_min_c=%hu nozzle_max_c=%hu");
    int64_t v[12], now;
    char why[160];

    CHECK(stats > 0 && shutdown > 0 && config > 0 && status2 > 0 && tray > 0);
    t_new(2);
    cb_dtr(&M, true, 1000);
    t_drain(0, -1, NULL, 0, NULL, NULL);
    T_credits[0] = T_credits[1] = 4;
    /* a spool in bay a before Klipper: read (2 s) */
    CHECK(cb_control(&M, "ams1a=pla/E53935/80/bambu:GFA00", why, sizeof(why)));
    CHECK(!cb_control(&M, "ams1e=pla", why, sizeof(why)));
    CHECK(!cb_control(&M, "ams3a=pla", why, sizeof(why)));
    CHECK(!cb_control(&M, "ams1a=wood/FF0000", why, sizeof(why)));
    now = t_configure(10000);
    t_run(now + 2500000000LL);          /* (the tag read of 2 s: the AMS is busy until it ends) */
    t_klipper(now + 2500000000LL, 0, t_id("ams2", "get_clock"), 0, NULL);
    t_drain(0, -1, NULL, 0, NULL, NULL);
    now += 2500000000LL;
    /* stats come several times a second once configured, with the bay's presence */
    t_run(now + 1000000000LL);
    CHECK(t_drain(0, stats, v, 10, NULL, NULL) >= 4);
    CHECK(v[5] == 1 && v[6] == 0);
    /* get_config: configured, not shut down */
    t_klipper(now + 1000000000LL, 0, t_id("ams2", "get_config"), 0, NULL);
    CHECK(t_drain(0, config, v, 4, NULL, NULL) == 1 && v[0] == 1 && v[2] == 0);
    /* a load of an empty bay is refused at once with its generation; of bay a, it runs: no arrival in this model, the bridge's overrun */
    t_klipper(now + 1100000000LL, 0, t_id("ams2", "oams_cmd_load_spool2 spool=%c gen=%c"), 2, (int64_t[]){ 1, 7 });
    CHECK(t_drain(0, status2, v, 4, NULL, NULL) == 1 && v[0] == OAMS_ST_LOADING && v[1] == OAMS_NO_SPOOL && v[3] == 7);
    t_klipper(now + 1200000000LL, 0, t_id("ams2", "oams_cmd_load_spool2 spool=%c gen=%c"), 2, (int64_t[]){ 0, 8 });
    t_run(now + 1300000000LL);
    CHECK(t_drain(0, status2, v, 4, NULL, NULL) == 0);
    t_klipper(now + 1300000000LL, 0, t_id("ams2", "oams_cmd_load_spool2 spool=%c gen=%c"), 2, (int64_t[]){ 0, 9 });
    CHECK(t_drain(0, status2, v, 4, NULL, NULL) == 1 && v[1] == OAMS_BUSY && v[3] == 9);
    /* the host confirms arrival: success, the distance fed */
    t_klipper(now + 3000000000LL, 0, t_id("ams2", "oams_cmd_load_arrived gen=%c"), 1, (int64_t[]){ 8 });
    CHECK(t_drain(0, status2, v, 4, NULL, NULL) == 1 && v[0] == OAMS_ST_LOADING && v[1] == OAMS_OK && v[3] == 8);
    CHECK(v[2] > 400 && v[2] < 700);
    CHECK(KS_OAMS(M.node[0].k)->loaded == 0);
    /* unloaded: the same back */
    t_klipper(now + 3100000000LL, 0, t_id("ams2", "oams_cmd_unload_spool2 gen=%c"), 1, (int64_t[]){ 10 });
    t_run(now + 6000000000LL);
    CHECK(t_drain(0, status2, v, 4, NULL, NULL) == 1 && v[0] == OAMS_ST_UNLOADING && v[1] == OAMS_OK && v[3] == 10);
    CHECK(KS_OAMS(M.node[0].k)->loaded == -1);
    /* a load whose path is longer than the host's PTFE length (500 clicks + 200 mm): the bridge's overrun - TIMEOUT, FEED_OVERRUN, once rewound */
    t_klipper(now + 6000000000LL, 0, t_id("ams2", "oams_cmd_load_spool3 spool=%c gen=%c clicks=%u"), 3, (int64_t[]){ 0, 11, 500 });
    {
        int64_t t, found = 0;

        for (t = now + 6500000000LL; t < now + 30000000000LL && !found; t += 500000000LL) {
            t_run(t);
            t_klipper(t, 0, t_id("ams2", "get_clock"), 0, NULL);     /* (Klipper's clock sync keeps the watchdog fed) */
            found = t_drain(0, status2, v, 4, NULL, NULL);
            if (found) {
                CHECK(t > now + 6000000000LL + 4000000000LL && t < now + 6000000000LL + 7000000000LL);
            }
        }
        CHECK(found == 1 && v[0] == OAMS_ST_LOADING && v[1] == OAMS_TIMEOUT && v[2] == OAMS_R_FEED_OVERRUN && v[3] == 11);
        CHECK(!KS_OAMS(M.node[0].k)->lost && KS_OAMS(M.node[0].k)->loaded == -1);
    }
}

static void test_watchdog(void)
{
    int shutdown = t_id("ams2", "shutdown clock=%u static_string_id=%hu");
    int config = t_id("ams2", "config is_config=%c crc=%u is_shutdown=%c move_count=%hu");
    int status2 = t_id("ams2", "oams_action_status2 action=%c code=%c value=%u gen=%c");
    int64_t v[8], now, t;
    char why[160];

    t_new(1);
    cb_dtr(&M, true, 1000);
    t_drain(0, -1, NULL, 0, NULL, NULL);
    T_credits[0] = 4;
    CHECK(cb_control(&M, "ams1b=petg/00AE42/100", why, sizeof(why)));
    now = t_configure(10000);
    /* fed every second: no shutdown */
    for (t = now; t < now + 20000000000LL; t += 1000000000LL) {
        t_klipper(t, 0, t_id("ams2", "get_clock"), 0, NULL);
        t_run(t + 500000000LL);
        t_drain(0, -1, NULL, 0, NULL, NULL);
    }
    CHECK(!M.node[0].k->shutdown);
    /* a load, then the host goes quiet: the load ends SESSION_LOST with its generation, the unit shuts down */
    t_klipper(t, 0, t_id("ams2", "oams_cmd_load_spool2 spool=%c gen=%c"), 2, (int64_t[]){ 1, 42 });
    t_run(t + 4900000000LL);
    CHECK(!M.node[0].k->shutdown);
    t_run(t + 5200000000LL);
    CHECK(M.node[0].k->shutdown);
    CHECK(t_drain(0, status2, v, 4, NULL, NULL) == 1 && v[1] == OAMS_SESSION_LOST && v[3] == 42);
    CHECK(KS_OAMS(M.node[0].k)->system_fault == OAMS_F_HOST_LOST);
    /* get_config says it: is_shutdown 1 */
    t_klipper(t + 6000000000LL, 0, t_id("ams2", "get_config"), 0, NULL);
    CHECK(t_drain(0, config, v, 4, NULL, NULL) == 1 && v[2] == 1);
    /* Klipper's reset (FIRMWARE_RESTART): offline in the roster, back online, a fresh session */
    T_rosters = 0;
    t_klipper(t + 6100000000LL, 0, t_id("ams2", "reset"), 0, NULL);
    t_drain(0, -1, NULL, 0, NULL, NULL);
    CHECK(T_rosters == 1 && T_roster[4] == 1 && T_roster[11] == 0);
    CHECK(!M.node[0].online);
    t_run(t + 6500000000LL);
    t_drain(0, -1, NULL, 0, NULL, NULL);
    CHECK(T_rosters == 2 && T_roster[11] == 1);
    CHECK(M.node[0].online && !M.node[0].k->shutdown && !M.node[0].k->configured);
    T_credits[0] = 4;
    T_seq[0] = 0;
    t_klipper(t + 6600000000LL, 0, t_id("ams2", "get_config"), 0, NULL);
    CHECK(t_drain(0, config, v, 4, NULL, NULL) == 1 && v[0] == 0 && v[2] == 0);
    (void)shutdown;
}

static void test_reattach(void)
{
    int config = t_id("ams2", "config is_config=%c crc=%u is_shutdown=%c move_count=%hu");
    int64_t v[8], now;

    /* the bridge's virtual MCU takes config_reset in a shutdown and out of one, and a new configuration after it */
    t_new(1);
    cb_dtr(&M, true, 1000);
    t_drain(0, -1, NULL, 0, NULL, NULL);
    T_credits[0] = 4;
    now = t_configure(10000);
    t_run(now + 8000000000LL);
    CHECK(M.node[0].k->shutdown);
    t_klipper(now + 8000000000LL, 0, t_id("ams2", "config_reset"), 0, NULL);
    t_klipper(now + 8000001000LL, 0, t_id("ams2", "get_config"), 0, NULL);
    CHECK(t_drain(0, config, v, 4, NULL, NULL) == 1 && v[0] == 0 && v[2] == 0);
    now = t_configure(now + 8000002000LL);
    t_run(now + 200000000LL);
    t_klipper(now + 200000000LL, 0, t_id("ams2", "get_config"), 0, NULL);
    CHECK(t_drain(0, config, v, 4, NULL, NULL) == 1 && v[0] == 1 && v[2] == 0);
    CHECK(KS_OAMS(M.node[0].k)->armed && KS_OAMS(M.node[0].k)->system_fault == 0);
}

static void test_chain(void)
{
    int link = t_id("ams2", "ams_link_status reachable=%c");
    int64_t v[2], now;
    char why[160];

    t_new(3);
    cb_dtr(&M, true, 1000);
    t_drain(0, -1, NULL, 0, NULL, NULL);
    CHECK(T_roster[4] == 3);
    T_credits[0] = T_credits[1] = T_credits[2] = 4;
    now = t_configure_unit(10000, 0, "ams2");
    now = t_configure_unit(now, 1, "ams_ht");
    /* the second AMS's cable: it and the third are unreachable (their sessions go on: the virtual MCUs are the bridge's) */
    T_rosters = 0;
    CHECK(cb_control(&M, "ams2=off", why, sizeof(why)));
    CHECK(t_drain(1, t_id("ams_ht", "ams_link_status reachable=%c"), v, 1, NULL, NULL) == 1 && v[0] == 0);
    CHECK(T_rosters == 0 && KS_OAMS(M.node[0].k)->reachable && !KS_OAMS(M.node[2].k)->reachable);
    /* a load there is refused at once */
    t_klipper(now, 1, t_id("ams_ht", "oams_cmd_load_spool2 spool=%c gen=%c"), 2, (int64_t[]){ 0, 3 });
    CHECK(t_drain(1, t_id("ams_ht", "oams_action_status2 action=%c code=%c value=%u gen=%c"), v, 2, NULL, NULL) == 1 && v[1] == OAMS_ERR);
    CHECK(cb_control(&M, "ams2=on", why, sizeof(why)));
    CHECK(t_drain(1, t_id("ams_ht", "ams_link_status reachable=%c"), v, 1, NULL, NULL) == 1 && v[0] == 1);
    /* the 24 V: none reachable */
    CHECK(cb_control(&M, "bridge=off", why, sizeof(why)));
    CHECK(t_drain(0, link, v, 1, NULL, NULL) == 1 && v[0] == 0);
    CHECK(!KS_OAMS(M.node[1].k)->reachable);
    CHECK(cb_control(&M, "bridge=on", why, sizeof(why)));
    CHECK(t_drain(0, link, v, 1, NULL, NULL) == 1 && v[0] == 1);
    CHECK(T_roster[4] == 3);
    CHECK(!cb_control(&M, "ams2b=pla", why, sizeof(why)));      /* an AMS HT has one bay */
    CHECK(cb_control(&M, "ams2a=tpu/EEEEEE/60", why, sizeof(why)));
    CHECK(KS_OAMS(M.node[1].k)->bay[0].present && KS_OAMS(M.node[1].k)->bay[0].tag == 0);
}

static void test_tags(void)
{
    int tray = t_id("ams2", "ams_tray_info bay=%c state=%c code=%.*s material=%.*s color_rgba=%u nozzle_min_c=%hu nozzle_max_c=%hu");
    int write = t_id("ams2", "ams_tray_write_result bay=%c result=%c");
    int64_t v[8], now;
    char why[160];
    uint8_t p[64];
    int len = 2, plen;
    uint16_t crc;

    t_new(1);
    cb_dtr(&M, true, 1000);
    t_drain(0, -1, NULL, 0, NULL, NULL);
    T_credits[0] = 4;
    now = t_configure(10000);
    /* a spool put in: "reading", then the tag decoded */
    CHECK(cb_control(&M, "ams1c=petg/2FBF71/100/bambu:GFG00", why, sizeof(why)));
    CHECK(t_drain(0, tray, v, 2, NULL, NULL) == 1 && v[0] == 2 && v[1] == OAMS_T_READING);
    t_run(now + 2500000000LL);
    t_klipper(now + 2500000000LL, 0, t_id("ams2", "get_clock"), 0, NULL);
    CHECK(t_drain(0, tray, v, 2, NULL, NULL) == 1 && v[0] == 2 && v[1] == OAMS_T_DECODED);
    /* a stored setting for a spool without a tag: admission, then completion */
    CHECK(cb_control(&M, "ams1d=pla/FFFFFF/100", why, sizeof(why)));
    t_run(now + 5000000000LL);
    t_drain(0, -1, NULL, 0, NULL, NULL);
    CHECK(KS_OAMS(M.node[0].k)->bay[3].state == OAMS_T_NO_TAG);
    memcpy(p, M.node[0].uid, CB_UID);
    len += t_vlq(p + CB_UID + len, t_id("ams2", "ams_set_tray_info bay=%c code=%*s material=%*s color_rgba=%u nozzle_min_c=%hu nozzle_max_c=%hu"));
    len += t_vlq(p + CB_UID + len, 3);
    p[CB_UID + len++] = 5;
    memcpy(p + CB_UID + len, "GFA00", 5);
    len += 5;
    p[CB_UID + len++] = 3;
    memcpy(p + CB_UID + len, "PLA", 3);
    len += 3;
    len += t_vlq(p + CB_UID + len, 0xffffffffLL);
    len += t_vlq(p + CB_UID + len, 190);
    len += t_vlq(p + CB_UID + len, 230);
    p[CB_UID] = len + 3;
    p[CB_UID + 1] = 0x10 | (T_seq[0]++ & 0xf);
    crc = ks_crc16(p + CB_UID, len);
    p[CB_UID + len++] = crc >> 8;
    p[CB_UID + len++] = crc & 0xff;
    p[CB_UID + len++] = 0x7e;
    plen = CB_UID + len;
    T_credits[0]--;
    t_host(now + 5000000000LL, CB_HOST_DATA, p, plen);
    CHECK(t_drain(0, write, v, 2, NULL, NULL) == 1 && v[0] == 3 && v[1] == 0);
    t_run(now + 5300000000LL);
    t_klipper(now + 5300000000LL, 0, t_id("ams2", "get_clock"), 0, NULL);
    CHECK(t_drain(0, write, v, 2, NULL, NULL) == 1 && v[1] == 5);
    CHECK(KS_OAMS(M.node[0].k)->bay[3].state == OAMS_T_DECODED && !strcmp(KS_OAMS(M.node[0].k)->bay[3].setting.code, "GFA00"));
}


/* ---- the filament path: calibration, loads, the follower, the cutter, the splitter, run-out, the store ---- */

static CfsLink T_link;


/*
 * The host's side of an operation on unit `u`, as OpenAMS does it: the command, then every 50 ms the clock
 * (Klipper's sync keeps the watchdog fed) and the buffer's reading - at or above 0.65 for 0.3 s after it was
 * seen below, the arrival, once - until the terminal status.  `e_mm_s`: the extruder meanwhile.  Its code;
 * `value` the status's value; `*at` the time it came.
 */
static int t_op(int64_t *at, int u, const char *model, const char *cmd, int n, const int64_t *args, int gen, bool confirm,
                double e_mm_s, int64_t *value)
{
    int status2 = t_id(model, "oams_action_status2 action=%c code=%c value=%u gen=%c");
    int64_t t = *at, above = 0, v[4] = { 0 };
    bool armed = false, sent = false;
    int found = 0;

    t_klipper(t, u, t_id(model, cmd), n, args);
    for (t += 50000000LL; t < *at + 60000000000LL && !found; t += 50000000LL) {
        float fps;

        T_link.e_mm += e_mm_s * 0.05;
        T_link.machine_seq++;
        t_run(t);
        t_klipper(t, u, t_id(model, "get_clock"), 0, NULL);
        if (M.n > 1) {
            t_klipper(t, !u, t_id(u ? "ams2" : "ams_ht", "get_clock"), 0, NULL);     /* (the other unit's session too) */
        }
        found = t_drain(u, status2, v, 4, NULL, NULL);
        fps = cb_fps(&M);
        armed |= fps < 0.65f;
        above = armed && fps >= 0.65f ? (above ? above : t) : 0;
        if (confirm && !sent && above && t - above >= 300000000LL) {
            t_klipper(t, u, t_id(model, "oams_cmd_load_arrived gen=%c"), 1, (int64_t[]){ gen });
            sent = true;
            found = t_drain(u, status2, v, 4, NULL, NULL);
        }
    }
    *at = t;
    CHECK(found == 1 && v[3] == gen);
    *value = v[2];
    return found ? (int)v[1] : -1;
}

/* the extruder runs `mm` at `mm_s` (the host keeps the units' sessions) */
static void t_extrude(int64_t *at, double mm, double mm_s)
{
    int64_t t, until = *at + (int64_t)(mm / mm_s * 1e9);

    for (t = *at + 50000000LL; t <= until; t += 50000000LL) {
        T_link.e_mm += mm_s * 0.05;
        T_link.machine_seq++;
        t_run(t);
        t_klipper(t, 0, t_id("ams2", "get_clock"), 0, NULL);
        t_klipper(t, 1, t_id("ams_ht", "get_clock"), 0, NULL);
        t_drain(0, -1, NULL, 0, NULL, NULL);
    }
    *at = t;
}

static void test_path(void)
{
    const char *load3 = "oams_cmd_load_spool3 spool=%c gen=%c clicks=%u", *unload2 = "oams_cmd_unload_spool2 gen=%c";
    KsOams *a1, *a2;
    int64_t now, value, cal;
    char why[160], saved[4096];

    t_new(2);
    memset(&T_link, 0, sizeof(T_link));
    T_link.machine_seq = 1;
    M.link = &T_link;
    a1 = KS_OAMS(M.node[0].k);
    a2 = KS_OAMS(M.node[1].k);
    cb_dtr(&M, true, 1000);
    t_drain(0, -1, NULL, 0, NULL, NULL);
    T_credits[0] = T_credits[1] = 4;
    CHECK(cb_control(&M, "ams1a=pla/E53935/100/bambu:GFA00", why, sizeof(why)));
    CHECK(cb_control(&M, "ams1b=pla/000000/100/bambu:GFA00", why, sizeof(why)));
    CHECK(cb_control(&M, "ams2a=petg/00AE42/100", why, sizeof(why)));
    now = t_configure_unit(10000, 0, "ams2");
    now = t_configure_unit(now, 1, "ams_ht");
    t_run(now + 2500000000LL);
    t_drain(0, -1, NULL, 0, NULL, NULL);
    now += 2500000000LL;
    CHECK(fabs(cb_fps(&M) - 0.5) < 0.01);
    /* calibration: to the arrival (the tube 1600 mm, 25 more to the gears, the buffer pressed), then rewound to the bay */
    CHECK(t_op(&now, 0, "ams2", "oams_cmd_calibrate_ptfe_length3 spool=%c gen=%c max_clicks=%u", 3, (int64_t[]){ 0, 1, 4560 }, 1, true, 0, &cal)
          == OAMS_OK);
    CHECK(cal > 1625 * OAMS_CLICKS_PER_MM && cal < 1645 * OAMS_CLICKS_PER_MM);
    CHECK(a1->fil.out == -1 && a1->loaded == -1 && fabs(cb_fps(&M) - 0.5) < 0.01);
    CHECK(fabs(a1->odo) < 1);
    /* a load with that length: arrival, the follower; the filament at the head's entry */
    CHECK(t_op(&now, 0, "ams2", load3, 3, (int64_t[]){ 0, 2, cal }, 2, true, 0, &value) == OAMS_OK);
    CHECK(llabs(value - cal) < 5 && a1->loaded == 0 && a1->follower);
    CHECK(T_link.at_toolhead == 1 && fp_in_gears(&M.fp, &a1->fil));
    /* printing: the extruder draws 200 mm at 8 mm/s; the follower keeps the buffer near its middle */
    {
        double left = a1->bay[0].left_mm, lo = 1, hi = 0;
        int i;

        for (i = 0; i < 25; i++) {
            t_extrude(&now, 8, 8);
            lo = cb_fps(&M) < lo ? cb_fps(&M) : lo;
            hi = cb_fps(&M) > hi ? cb_fps(&M) : hi;
        }
        CHECK(lo > 0.3 && hi < 0.7);
        CHECK(fabs(left - a1->bay[0].left_mm - 200) < 15);
    }
    /* an unload without a cut: the standing gears hold it (RETRACT_TIMEOUT) */
    CHECK(t_op(&now, 0, "ams2", unload2, 1, (int64_t[]){ 3 }, 3, false, 0, &value) == OAMS_TIMEOUT && value == OAMS_R_RETRACT_TIMEOUT);
    CHECK(a1->fil.out == 0 && a1->loaded == 0);
    /* the cutter cuts above the gears; the unload pulls it back to the bay */
    T_link.cuts++;
    T_link.machine_seq++;
    t_run(now + 50000000LL);
    CHECK(M.cut == 1 && fabs(a1->fil.tip - (1600 + CB_CUTTER)) < 1);
    CHECK(t_op(&now, 0, "ams2", unload2, 1, (int64_t[]){ 4 }, 4, false, 0, &value) == OAMS_OK);
    CHECK(a1->fil.out == -1 && a1->loaded == -1 && T_link.at_toolhead == 0);
    /* T0 -> T1: bay b of ams1, then the AMS HT's filament stops at the splitter while ams1's is past it */
    CHECK(t_op(&now, 0, "ams2", load3, 3, (int64_t[]){ 1, 5, cal }, 5, true, 0, &value) == OAMS_OK);
    CHECK(T_link.at_toolhead == 2);
    CHECK(t_op(&now, 1, "ams_ht", load3, 3, (int64_t[]){ 0, 6, cal }, 6, true, 0, &value) == OAMS_TIMEOUT && value == OAMS_R_FEED_STALLED);
    CHECK(a2->fil.out == -1 && a2->loaded == -1);
    T_link.cuts++;
    CHECK(t_op(&now, 0, "ams2", unload2, 1, (int64_t[]){ 7 }, 7, false, 0, &value) == OAMS_OK);
    CHECK(t_op(&now, 1, "ams_ht", load3, 3, (int64_t[]){ 0, 8, cal }, 8, true, 0, &value) == OAMS_OK);
    CHECK(T_link.at_toolhead == 5 && a2->loaded == 0 && M.cut == 2);
    /* the store: as it was left, after a restart */
    CHECK(cb_save(&M, saved, sizeof(saved)));
    CHECK(strstr(saved, "fil 3f09d2c41702 a 16") && strstr(saved, "left 3f09d2c41702 a ") && strstr(saved, "air 3f09d2c41702 22.0 40.0"));
    {
        char *line, *rest, copy[4096];

        t_new(2);
        M.link = &T_link;
        a1 = KS_OAMS(M.node[0].k);
        a2 = KS_OAMS(M.node[1].k);
        CHECK(cb_control(&M, "ams1a=pla/E53935/100/bambu:GFA00", why, sizeof(why)));
        CHECK(cb_control(&M, "ams2a=petg/00AE42/100", why, sizeof(why)));
        snprintf(copy, sizeof(copy), "%s", saved);
        for (line = strtok_r(copy, "\n", &rest); line; line = strtok_r(NULL, "\n", &rest)) {
            CHECK(cb_restore(&M, line));
        }
        CHECK(a2->fil.out == 0 && a2->loaded == 0 && fp_at_head(&M.fp, &a2->fil) && a1->fil.out == -1);
        CHECK(a2->bay[0].left_mm < a2->bay[0].total_mm);
        cb_dtr(&M, true, now);
        t_drain(0, -1, NULL, 0, NULL, NULL);
        T_credits[0] = T_credits[1] = 4;
        T_seq[0] = T_seq[1] = 0;
        now = t_configure_unit(now + 1000, 0, "ams2");
        now = t_configure_unit(now, 1, "ams_ht");
        T_link.machine_seq++;
        t_run(now + 2500000000LL);
        t_drain(0, -1, NULL, 0, NULL, NULL);
        now += 2500000000LL;
        CHECK(T_link.at_toolhead == 5);
    }
    /* run-out while printing: the spool's end leaves the bay; the tail is pulled through the tube by the extruder and,
       once past the hub, is a piece of its own; the AMS HT can be loaded again behind it */
    a2->follower = true;
    a2->bay[0].left_mm = 40;
    t_extrude(&now, 60, 20);
    CHECK(!a2->bay[0].present && a2->bay[0].percent == 0);
    CHECK(a2->fil.ended || M.fp.loose[0].out == 0);
    t_extrude(&now, 250, 50);
    CHECK(a2->fil.out == -1 && M.fp.loose[0].out == 0 && T_link.at_toolhead == 5);
    /* (past the hub nothing is the unit's: a load is not refused as "already loaded"; the follower the host
       leaves on is not starved at once - OpenAMS stops it after 60 mm - but 200 mm on) */
    CHECK(a2->loaded == -1 && !a2->motion_fault && a2->starving);
    t_extrude(&now, 250, 50);
    CHECK(a2->motion_fault == OAMS_F_STARVED && !a2->follower);
    a2->motion_fault = 0;
    t_extrude(&now, 1450, 100);
    CHECK(M.fp.loose[0].out == -1 && T_link.at_toolhead == 0 && !a2->motion_fault);
    CHECK(cb_control(&M, "ams2a=petg/00AE42/100", why, sizeof(why)));
    t_run(now + 2500000000LL);
    now += 2500000000LL;
    t_drain(1, -1, NULL, 0, NULL, NULL);
    t_klipper(now, 1, t_id("ams_ht", "get_clock"), 0, NULL);
    CHECK(t_op(&now, 1, "ams_ht", load3, 3, (int64_t[]){ 0, 9, cal }, 9, true, 0, &value) == OAMS_OK);
    /* a jam: nothing moves, FEED_STALLED; "ok" frees it */
    T_link.cuts++;
    CHECK(t_op(&now, 1, "ams_ht", unload2, 1, (int64_t[]){ 10 }, 10, false, 0, &value) == OAMS_OK);
    CHECK(cb_control(&M, "ams1a=jam", why, sizeof(why)));
    CHECK(t_op(&now, 0, "ams2", load3, 3, (int64_t[]){ 0, 11, cal }, 11, true, 0, &value) == OAMS_TIMEOUT && value == OAMS_R_FEED_STALLED);
    CHECK(cb_control(&M, "ams1a=ok", why, sizeof(why)));
    CHECK(t_op(&now, 0, "ams2", load3, 3, (int64_t[]){ 0, 12, cal }, 12, true, 0, &value) == OAMS_OK);
    M.link = NULL;
}

/* ---- the air and the dryers ---- */

static void test_dryer(void)
{
    int result = t_id("ams_ht", "ams_ht_dryer_result result=%c"), dryer = t_id("ams_ht", "ams_ht_get_dryer_status");
    int status = t_id("ams_ht", "ams_ht_dryer_status state=%c fault=%c target_centic=%hu heater_centic=%hi chamber_centic=%hi "
                                "humidity_mgm3=%u remaining_s=%u heater_permille=%hu fan_permille=%hu fan_rpm=%u fan_pwm_permille=%hu "
                                "vent_position=%c purging=%c door_closed=%c");
    int env = t_id("ams_ht", "ams_environment rh_centipercent=%hu temperature_centic=%hi valid=%c");
    int64_t v[14], now, t;
    KsOams *ht, *pro;
    char why[160], saved[4096];
    bool opened = false;

    t_new(2);
    ht = KS_OAMS(M.node[1].k);
    pro = KS_OAMS(M.node[0].k);
    cb_dtr(&M, true, 1000);
    t_drain(0, -1, NULL, 0, NULL, NULL);
    T_credits[0] = T_credits[1] = 4;
    CHECK(cb_control(&M, "ams2_rh=60", why, sizeof(why)) && cb_control(&M, "ams2_temp=25", why, sizeof(why)));
    CHECK(!cb_control(&M, "ams2_rh=160", why, sizeof(why)) && !cb_control(&M, "ams2_smell=bad", why, sizeof(why)));
    now = t_configure_unit(10000, 0, "ams2");
    now = t_configure_unit(now, 1, "ams_ht");
    /* the inside follows the room */
    for (t = now; t < now + 3600000000000LL; t += 1000000000LL) {
        t_run(t);
        if ((t - now) % 4000000000LL == 0) {
            t_klipper(t, 0, t_id("ams2", "get_clock"), 0, NULL);
            t_klipper(t, 1, t_id("ams_ht", "get_clock"), 0, NULL);
            t_drain(0, -1, NULL, 0, NULL, NULL);
        }
    }
    now = t;
    t_klipper(now, 1, t_id("ams_ht", "ams_get_environment"), 0, NULL);
    CHECK(t_drain(1, env, v, 3, NULL, NULL) == 1 && llabs(v[0] - 6000) < 200 && llabs(v[1] - 2500) < 50 && v[2] == 1);
    /* dry at 65 C for 1 h: preheat, then the timed dry with the vents open near the target; the humidity falls */
    t_klipper(now, 1, t_id("ams_ht", "ams_ht_dryer_start target_centic=%hu duration_s=%u hold_after=%c"), 3, (int64_t[]){ 6500, 3600, 0 });
    CHECK(t_drain(1, result, v, 1, NULL, NULL) == 1 && v[0] == OAMS_REQ_OK);
    t_klipper(now, 1, t_id("ams_ht", "ams_ht_dryer_start target_centic=%hu duration_s=%u hold_after=%c"), 3, (int64_t[]){ 6500, 3600, 0 });
    CHECK(t_drain(1, result, v, 1, NULL, NULL) == 1 && v[0] == OAMS_REQ_BUSY);
    for (t = now + 1000000000LL; t < now + 5400000000000LL; t += 1000000000LL) {
        t_run(t);
        if ((t - now) % 4000000000LL == 0) {
            t_klipper(t, 0, t_id("ams2", "get_clock"), 0, NULL);
            t_klipper(t, 1, t_id("ams_ht", "get_clock"), 0, NULL);
            t_drain(0, -1, NULL, 0, NULL, NULL);
            t_drain(1, -1, NULL, 0, NULL, NULL);
        }
        opened |= ht->vent == 2;
        if (t == now + 600000000000LL) {
            CHECK(ht->dryer_state == OAMS_D_TIMED && fabs(ht->chamber_c - 65) < 3);
            t_klipper(t, 1, dryer, 0, NULL);
            CHECK(t_drain(1, status, v, 14, NULL, NULL) == 1 && v[0] == OAMS_D_TIMED && v[2] == 6500 && v[9] == 2400 && v[11] == 2 &&
                  v[13] == 1 && v[5] < 10000);
        }
    }
    now = t;
    CHECK(opened && ht->dryer_state == OAMS_D_OFF && ht->vent == 1 && ht->ah < 4 && ht->dried);
    /* a restart of the printer mid-dry: the cycle goes on */
    t_klipper(now, 1, t_id("ams_ht", "ams_ht_dryer_start2 target_centic=%hu duration_s=%u hold_after=%c rotate=%c"), 4,
              (int64_t[]){ 6000, 7200, 1, 0 });
    CHECK(t_drain(1, result, v, 1, NULL, NULL) == 1 && v[0] == OAMS_REQ_OK);
    CHECK(cb_save(&M, saved, sizeof(saved)) && strstr(saved, "dry 3f09d2c41702 1 6000 7200 1 0"));
    {
        char *line, *rest, copy[4096];

        t_new(2);
        snprintf(copy, sizeof(copy), "%s", saved);
        for (line = strtok_r(copy, "\n", &rest); line; line = strtok_r(NULL, "\n", &rest)) {
            CHECK(cb_restore(&M, line));
        }
        ht = KS_OAMS(M.node[1].k);
        pro = KS_OAMS(M.node[0].k);
        CHECK(ht->dryer_state == OAMS_D_PREHEAT && ht->dryer_target == 6000 && ht->dryer_hold && ht->room_rh == 60);
    }
    /* the AMS 2 Pro does not dry with filament out; a fan that stands is a fault, cleared once it turns */
    cb_dtr(&M, true, now);
    t_drain(0, -1, NULL, 0, NULL, NULL);
    T_credits[0] = T_credits[1] = 4;
    T_seq[0] = T_seq[1] = 0;
    now = t_configure_unit(now + 1000, 0, "ams2");
    now = t_configure_unit(now, 1, "ams_ht");
    pro->loaded = 0;
    t_klipper(now, 0, t_id("ams2", "ams_ht_dryer_start target_centic=%hu duration_s=%u hold_after=%c"), 3, (int64_t[]){ 5000, 3600, 0 });
    CHECK(t_drain(0, t_id("ams2", "ams_ht_dryer_result result=%c"), v, 1, NULL, NULL) == 1 && v[0] == OAMS_REQ_BUSY);
    pro->loaded = -1;
    CHECK(cb_control(&M, "ams1_fan=stalled", why, sizeof(why)));
    t_klipper(now, 0, t_id("ams2", "ams_ht_dryer_start target_centic=%hu duration_s=%u hold_after=%c"), 3, (int64_t[]){ 5000, 3600, 0 });
    CHECK(t_drain(0, t_id("ams2", "ams_ht_dryer_result result=%c"), v, 1, NULL, NULL) == 1 && v[0] == OAMS_REQ_OK);
    t_run(now + 1500000000LL);
    t_klipper(now + 1500000000LL, 0, t_id("ams2", "get_clock"), 0, NULL);
    CHECK(pro->dryer_state == OAMS_D_FAULT && pro->dryer_fault == OAMS_F_FAN_STALLED);
    t_klipper(now + 1500000000LL, 0, t_id("ams2", "ams_ht_clear_fault"), 0, NULL);
    CHECK(pro->dryer_fault == OAMS_F_FAN_STALLED);
    CHECK(cb_control(&M, "ams1_fan=ok", why, sizeof(why)));
    t_klipper(now + 1600000000LL, 0, t_id("ams2", "ams_ht_clear_fault"), 0, NULL);
    CHECK(pro->dryer_fault == 0 && pro->dryer_state == OAMS_D_OFF);
    /* the buffer stuck: its reading stays where it was */
    CHECK(cb_control(&M, "buffer=stuck", why, sizeof(why)) && pro->buffer_stuck);
    CHECK(cb_control(&M, "buffer=ok", why, sizeof(why)) && !pro->buffer_stuck);
}

/* units plugged in and out of a running bridge, named as scribbler names them, with their own tubes */
static void test_plug(void)
{
    char why[200];
    int64_t now;

    t_new(1);
    cb_dtr(&M, true, 1000);
    t_drain(0, -1, NULL, 0, NULL, NULL);
    T_credits[0] = 4;
    now = t_configure(10000);
    CHECK(T_roster[4] == 1);
    T_rosters = 0;
    /* a second AMS at the end of the chain: a new roster with both, its own name and tube */
    CHECK(cb_control(&M, "plug=ams_ht/3f09d2c41702/0102030405060708090a0b0c/ams7/1200", why, sizeof(why)));
    t_drain(0, -1, NULL, 0, NULL, NULL);
    CHECK(M.n == 2 && T_rosters == 1 && T_roster[4] == 2 && !memcmp(T_roster + 12, T_UID[1], 6) && T_roster[18] == 1);
    CHECK(!strcmp(M.node[1].name, "ams7") && fabs(M.node[1].tube - 1200) < 1e-9);
    CHECK(fabs(KS_OAMS(M.node[1].k)->fil.tube - (1200 + CB_SPLIT_TUBE + CB_BUF_TUBE)) < 1e-9);
    CHECK(T_wake[1] != INT64_MAX);
    /* its words by its name; the number of its place means nothing */
    CHECK(cb_control(&M, "ams7a=petg/00AE42/100", why, sizeof(why)));
    CHECK(KS_OAMS(M.node[1].k)->bay[0].present);
    CHECK(!cb_control(&M, "ams2a=pla", why, sizeof(why)) && strstr(why, "ams1, ams7"));
    /* refused: the same uid or name again, a bad name, a fifth unit */
    CHECK(!cb_control(&M, "plug=ams1/3f09d2c41702/0102030405060708090a0b0c/ams3", why, sizeof(why)));
    CHECK(!cb_control(&M, "plug=ams1/3f09d2c41703/0102030405060708090a0b0c/ams7", why, sizeof(why)));
    CHECK(!cb_control(&M, "plug=ams1/3f09d2c41703/0102030405060708090a0b0c/left", why, sizeof(why)) && strstr(why, "ams and a number"));
    CHECK(!cb_control(&M, "plug=ams1/3f09d2c417/0102030405060708090a0b0c", why, sizeof(why)));
    CHECK(cb_control(&M, "plug=ams1/3f09d2c41703/0102030405060708090a0b0c", why, sizeof(why)) && !strcmp(M.node[2].name, "ams3"));
    CHECK(cb_control(&M, "plug=ams1/3f09d2c41704/0102030405060708090a0b0c", why, sizeof(why)) && M.n == 4);
    CHECK(!cb_control(&M, "plug=ams1/3f09d2c41705/0102030405060708090a0b0c", why, sizeof(why)) && strstr(why, "up to 4"));
    /* behind a pulled cable, a new unit is cut off too */
    CHECK(cb_control(&M, "unplug=ams4", why, sizeof(why)) && M.n == 3);
    CHECK(cb_control(&M, "ams3=off", why, sizeof(why)));
    CHECK(cb_control(&M, "plug=ams1/3f09d2c41704/0102030405060708090a0b0c/ams4", why, sizeof(why)) && !M.node[3].powered);
    CHECK(cb_control(&M, "ams3=on", why, sizeof(why)) && M.node[3].powered);
    /* only the last can go, and the roster says so */
    CHECK(!cb_control(&M, "unplug=ams7", why, sizeof(why)) && strstr(why, "not the last"));
    CHECK(!cb_control(&M, "unplug=ams9", why, sizeof(why)));
    t_drain(0, -1, NULL, 0, NULL, NULL);
    T_rosters = 0;
    CHECK(cb_control(&M, "unplug=ams4", why, sizeof(why)) && cb_control(&M, "unplug=ams3", why, sizeof(why)) && M.n == 2);
    t_drain(0, -1, NULL, 0, NULL, NULL);
    CHECK(T_rosters == 2 && T_roster[4] == 2 && M.fp.nfil == 2);
    /* the tubes after the splitter: every unit's way to the head */
    cb_tubes(&M, 100, 300);
    CHECK(fabs(KS_OAMS(M.node[1].k)->fil.tube - 1600) < 1e-9 && fabs(M.fp.xbuf_at - 300) < 1e-9 && fabs(M.fp.joint - 400) < 1e-9);
    (void)now;
}

int main(void)
{
    test_roster();
    test_identify();
    test_session();
    test_watchdog();
    test_reattach();
    test_chain();
    test_tags();
    test_path();
    test_dryer();
    test_plug();
    printf("cortex bridge: %d checks, %d failed\n", t_checks, t_failed);
    return t_failed != 0;
}
