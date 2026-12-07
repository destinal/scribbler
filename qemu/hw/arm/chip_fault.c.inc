/*
 * The machines' "chip-fault" property (gd32f303.c, rp2040.c): the last lockup of the chip's
 * processor as armv7m_nvic.c took it (scribbler_lockup), as one JSON object.  The format is the
 * launcher's to read (host/core: the crash watch); every number a JSON integer, times in
 * milliseconds of the chip's own (virtual) time since the emulator started:
 *   {"v":1,"chip_ms":N,"dead":bool,"lockups":N[,"lockup":{...}] ... }
 * the caller adds its own keys (the reset ring) and the closing brace.  Only reads.
 */

static void chip_fault_u32(GString *j, const char *key, bool ok, uint32_t v)
{
    if (ok) {
        g_string_append_printf(j, ",\"%s\":%" PRIu32, key, v);
    } else {
        g_string_append_printf(j, ",\"%s\":null", key);
    }
}

static GString *chip_fault_json(int64_t now_ns)
{
    const ScribblerLockup *l = &scribbler_lockup;
    static const char *const regs[8] = { "r0", "r1", "r2", "r3", "r12", "lr", "pc", "xpsr" };
    GString *j = g_string_new(NULL);
    int i;

    g_string_append_printf(j, "{\"v\":1,\"chip_ms\":%" PRId64 ",\"dead\":%s,\"lockups\":%" PRIu32,
                           now_ns / SCALE_MS, scribbler_lockup_dead ? "true" : "false", l->count);
    if (!l->count) {
        return j;
    }
    g_string_append_printf(j, ",\"lockup\":{\"chip_ms\":%" PRId64 ",\"kind\":%d,\"exc\":%d", l->at_ns / SCALE_MS, l->kind, l->exc);
    if (l->taking) {
        g_string_append_printf(j, ",\"taking\":%d", l->taking);
    }
    if (l->cause) {
        g_string_append_printf(j, ",\"cause\":\"%s\"", l->cause);
    } else {
        g_string_append(j, ",\"cause\":null");
    }
    chip_fault_u32(j, "pc", true, l->pc);
    chip_fault_u32(j, "sp", true, l->sp);
    chip_fault_u32(j, "lr", true, l->lr);
    chip_fault_u32(j, "xpsr", true, l->xpsr);
    chip_fault_u32(j, "active", true, l->active);
    chip_fault_u32(j, "vtor", true, l->vtor);
    chip_fault_u32(j, "cfsr", l->fault_regs, l->cfsr);
    chip_fault_u32(j, "hfsr", l->fault_regs, l->hfsr);
    chip_fault_u32(j, "mmfar", l->fault_regs, l->mmfar);
    chip_fault_u32(j, "bfar", l->fault_regs, l->bfar);
    chip_fault_u32(j, "shcsr", l->fault_regs, l->shcsr);
    if (l->frame_ok) {
        g_string_append(j, ",\"frame\":{");
        for (i = 0; i < 8; i++) {
            g_string_append_printf(j, "%s\"%s\":%" PRIu32, i ? "," : "", regs[i], l->frame[i]);
        }
        g_string_append(j, "}");
    } else {
        g_string_append(j, ",\"frame\":null");
    }
    chip_fault_u32(j, "pc_half", l->pc_half_ok, l->pc_half);
    chip_fault_u32(j, "vec_sp", l->vec_ok[0], l->vec[0]);
    chip_fault_u32(j, "vec_reset", l->vec_ok[1], l->vec[1]);
    chip_fault_u32(j, "vec_hardfault", l->vec_ok[2], l->vec[2]);
    chip_fault_u32(j, "vec_active", l->vec_ok[3], l->vec[3]);
    g_string_append(j, "}");
    return j;
}
