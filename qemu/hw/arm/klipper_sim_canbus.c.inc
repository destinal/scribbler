/*
 * The commands of a chip on CAN, for a simulated chip (klipper_sim.c.inc): the host asks for
 * the bus's state and for the chip's uuid and node id.  How such a chip's bytes travel in CAN
 * frames is klipper_sim_can.c.inc, on the board's side.
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */

/* the responses this family sends, as the firmware's dictionary has them */
KS_RESPONSE(KR_CANBUS_STATUS, "canbus_status rx_error=%u tx_error=%u tx_retries=%u canbus_bus_state=%u");
KS_RESPONSE(KR_CANBUS_ID, "canbus_id canbus_uuid=%.*s canbus_nodeid=%u");

/* a chip on CAN: its controller's error counts and state - none, "active" (0): the simulated bus loses nothing */
static void ks_get_canbus_status(KSim *k, const int64_t *a, const uint8_t *data, int dlen)
{
    KS_SEND(k, KR_CANBUS_STATUS, 0, 0, 0, 0);
}

/* a chip on CAN: its uuid and node id (the host checks them when it connects) */
static void ks_get_canbus_id(KSim *k, const int64_t *a, const uint8_t *data, int dlen)
{
    uint8_t uuid[6] = { 0 };
    int node = k->hw.canbus_id ? k->hw.canbus_id(k->hw.opaque, uuid) : -1;

    ks_send(k, KR_CANBUS_ID, (const int64_t[]){ 6, node < 0 ? 0 : node }, uuid, 6);
}

/* ---- what this family registers ---- */

static KsRsp *const ks_canbus_rsps[] = {
    KR_CANBUS_STATUS, KR_CANBUS_ID,
    NULL
};

static const KsCmd ks_canbus_cmds[] = {
    { "get_canbus_status", ks_get_canbus_status, KS_IN_SHUTDOWN },
    { "get_canbus_id", ks_get_canbus_id, KS_IN_SHUTDOWN },
    { NULL }
};

KSIM_REGISTER(canbus, ks_canbus_cmds, ks_canbus_rsps, NULL);
