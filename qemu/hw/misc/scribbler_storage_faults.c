/*
 * "scribbler-faults": a block filter under each drive of a printer (its eMMC or SD card, its NAND,
 * a USB stick), so that faults can be set on its storage while it runs.  With no fault set it
 * passes every request through unchanged (a call more per request, nothing else).
 *
 *   -drive if=sd,driver=scribbler-faults,file.filename=disk.img,cache=writeback
 *
 * The faults, per drive (named by its image file's name without its folder: "disk.img"), set on
 * the machine's property "storage-faults" as "NAME WORD...", or "NAME clear":
 *   read_errors=N     one 512-byte sector in N cannot be read: a read that touches it fails (EIO).
 *                     Which sectors is drawn from the seed and the sector's number, so the same
 *                     sectors fail every time, as bad sectors do.
 *   write_errors=N    the same for writes (a write, a write of zeroes or a discard touching one)
 *   full (full=1)     every write fails: a worn-out eMMC that has gone read-only (full=0: no more)
 *   damaged=N         one sector in N reads back with one bit flipped (which, from the seed): the
 *                     data on the drive is not changed by this - only by the printer writing back
 *                     what it read
 *   slow=MS           every request waits MS milliseconds of the machine's time first - for a
 *                     drive whose controller does not wait for it (a USB stick: its requests are
 *                     asynchronous)
 *   busy=MS           after each write the card stays busy programming for MS milliseconds (an SD
 *                     card or eMMC, whose model reads and writes at once: the card reports
 *                     "programming, not ready for data" in its status meanwhile, hw/sd/sd.c,
 *                     scribbler_storage_busy) - so a slow card's writes, which the driver waits for
 *   seed=S            the seed (1)
 * Reading the property: a JSON list, one entry per drive: its name, the faults on it and what they
 * did (reads, writes, failed, flipped, slowed).
 * How the storage models show a failure to the system: the SD card model sets "ECC failed" or
 * "error" in the card's status and the host controllers report a data CRC error for a failed read
 * (sdbus_take_data_error); the SPI NAND its ECC and program/erase status; a USB stick's SCSI
 * disk an I/O error in its answer (CHECK CONDITION).
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#include "qemu/osdep.h"
#include "qemu/module.h"
#include "qemu/option.h"
#include "qemu/timer.h"
#include "qemu/coroutine.h"
#include "qapi/error.h"
#include "qom/object.h"
#include "block/block-io.h"
#include "block/block_int.h"
#include "system/block-backend.h"
#include "hw/core/boards.h"

#define SF_SECTOR   512

typedef struct SfState {
    QLIST_ENTRY(SfState) next;
    BlockDriverState *bs;
    char *name;                         /* the image's file name, without its folder */
    uint32_t read_every, write_every, damage_every, seed;
    uint32_t slow_ms, busy_ms;
    bool full;
    int64_t busy_until;                 /* QEMU_CLOCK_VIRTUAL, ns */
    uint64_t reads, writes, read_failed, write_failed, flipped, slowed;
} SfState;

static QLIST_HEAD(, SfState) sf_all = QLIST_HEAD_INITIALIZER(sf_all);

static uint64_t sf_mix(uint64_t z)
{
    z = (z ^ (z >> 30)) * 0xbf58476d1ce4e5b9ull;
    z = (z ^ (z >> 27)) * 0x94d049bb133111ebull;
    return z ^ (z >> 31);
}

/* a number for this sector, from the seed and what it is drawn for */
static uint64_t sf_draw(SfState *s, unsigned what, uint64_t sector)
{
    return sf_mix(((uint64_t)s->seed << 32 | what) * 0x9e3779b97f4a7c15ull + sector);
}

/* whether a sector in [offset, offset + bytes) is one of every N drawn for WHAT */
static bool sf_hits(SfState *s, unsigned what, uint32_t every, int64_t offset, int64_t bytes)
{
    int64_t first = offset / SF_SECTOR, last = (offset + MAX(bytes, 1) - 1) / SF_SECTOR, i;

    if (!every) {
        return false;
    }
    for (i = first; i <= last; i++) {
        if (sf_draw(s, what, i) % every == 0) {
            return true;
        }
    }
    return false;
}

static void coroutine_fn sf_wait(SfState *s)
{
    if (s->slow_ms) {
        s->slowed++;
        qemu_co_sleep_ns(QEMU_CLOCK_VIRTUAL, (int64_t)s->slow_ms * SCALE_MS);
    }
}

static char *sf_get(Object *obj, Error **errp);
static void sf_set(Object *obj, const char *value, Error **errp);

/* the machine's property: added with the first drive (a machine's class is there by then) */
static void sf_machine_property(void)
{
    ObjectClass *mc = object_class_by_name(TYPE_MACHINE);

    if (mc && !object_class_property_find(mc, "storage-faults")) {
        object_class_property_add_str(mc, "storage-faults", sf_get, sf_set);
        object_class_property_set_description(mc, "storage-faults",
            "Faults on the drives (\"NAME read_errors=N write_errors=N damaged=N slow=MS busy=MS full seed=S\", \"NAME clear\"); "
            "reading it: each drive's faults and what they did, as JSON");
    }
}

/* ---- the filter ---- */

static int sf_open(BlockDriverState *bs, QDict *options, int flags, Error **errp)
{
    SfState *s = bs->opaque;
    const char *file;
    int ret;

    ret = bdrv_open_file_child(NULL, options, "file", bs, errp);
    if (ret < 0) {
        return ret;
    }
    GRAPH_RDLOCK_GUARD_MAINLOOP();
    bs->supported_write_flags = bs->file->bs->supported_write_flags | BDRV_REQ_WRITE_UNCHANGED;
    bs->supported_zero_flags = bs->file->bs->supported_zero_flags | BDRV_REQ_WRITE_UNCHANGED;
    file = bs->file->bs->filename;
    s->name = g_path_get_basename(file && *file ? file : "drive");
    s->seed = 1;
    s->bs = bs;
    QLIST_INSERT_HEAD(&sf_all, s, next);
    sf_machine_property();
    return 0;
}

static void sf_close(BlockDriverState *bs)
{
    SfState *s = bs->opaque;

    QLIST_REMOVE(s, next);
    g_free(s->name);
}

static int64_t coroutine_fn GRAPH_RDLOCK sf_co_getlength(BlockDriverState *bs)
{
    return bdrv_co_getlength(bs->file->bs);
}

/* one bit of each damaged sector read, flipped */
static void sf_damage(SfState *s, int64_t offset, int64_t bytes, QEMUIOVector *qiov)
{
    int64_t i, first = offset / SF_SECTOR, last = (offset + bytes - 1) / SF_SECTOR;

    for (i = first; i <= last; i++) {
        uint64_t d = sf_draw(s, 3, i);
        int64_t at = i * SF_SECTOR + (int64_t)((d >> 32) % SF_SECTOR) - offset;
        uint8_t b;

        if (d % s->damage_every || at < 0 || at >= bytes) {
            continue;
        }
        qemu_iovec_to_buf(qiov, at, &b, 1);
        b ^= 1 << ((d >> 48) & 7);
        qemu_iovec_from_buf(qiov, at, &b, 1);
        s->flipped++;
    }
}

static int coroutine_fn GRAPH_RDLOCK
sf_co_preadv(BlockDriverState *bs, int64_t offset, int64_t bytes, QEMUIOVector *qiov, BdrvRequestFlags flags)
{
    SfState *s = bs->opaque;
    int ret;

    s->reads++;
    sf_wait(s);
    if (sf_hits(s, 1, s->read_every, offset, bytes)) {
        s->read_failed++;
        return -EIO;
    }
    ret = bdrv_co_preadv(bs->file, offset, bytes, qiov, flags);
    if (ret >= 0 && s->damage_every && bytes > 0) {
        sf_damage(s, offset, bytes, qiov);
    }
    return ret;
}

/* before a write of any kind: whether it fails */
static int sf_write_fault(SfState *s, int64_t offset, int64_t bytes)
{
    s->writes++;
    if (s->full) {
        /* (EIO, not ENOSPC: QEMU stops the whole machine on ENOSPC from a disk whose error policy is
         * the default, werror=enospc - a USB stick's) */
        s->write_failed++;
        return -EIO;
    }
    if (sf_hits(s, 2, s->write_every, offset, bytes)) {
        s->write_failed++;
        return -EIO;
    }
    return 0;
}

static void sf_wrote(SfState *s)
{
    if (s->busy_ms) {
        s->busy_until = qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL) + (int64_t)s->busy_ms * SCALE_MS;
        s->slowed++;
    }
}

static int coroutine_fn GRAPH_RDLOCK
sf_co_pwritev(BlockDriverState *bs, int64_t offset, int64_t bytes, QEMUIOVector *qiov, BdrvRequestFlags flags)
{
    SfState *s = bs->opaque;
    int ret;

    sf_wait(s);
    ret = sf_write_fault(s, offset, bytes);
    if (ret < 0) {
        return ret;
    }
    ret = bdrv_co_pwritev(bs->file, offset, bytes, qiov, flags);
    sf_wrote(s);
    return ret;
}

static int coroutine_fn GRAPH_RDLOCK
sf_co_pwrite_zeroes(BlockDriverState *bs, int64_t offset, int64_t bytes, BdrvRequestFlags flags)
{
    SfState *s = bs->opaque;
    int ret;

    sf_wait(s);
    ret = sf_write_fault(s, offset, bytes);
    if (ret < 0) {
        return ret;
    }
    ret = bdrv_co_pwrite_zeroes(bs->file, offset, bytes, flags);
    sf_wrote(s);
    return ret;
}

static int coroutine_fn GRAPH_RDLOCK sf_co_pdiscard(BlockDriverState *bs, int64_t offset, int64_t bytes)
{
    SfState *s = bs->opaque;
    int ret;

    sf_wait(s);
    ret = sf_write_fault(s, offset, bytes);
    if (ret < 0) {
        return ret;
    }
    return bdrv_co_pdiscard(bs->file, offset, bytes);
}

static int coroutine_fn GRAPH_RDLOCK sf_co_flush(BlockDriverState *bs)
{
    return bdrv_co_flush(bs->file->bs);
}

static BlockDriver bdrv_scribbler_faults = {
    .format_name            = "scribbler-faults",
    .instance_size          = sizeof(SfState),
    .bdrv_open              = sf_open,
    .bdrv_close             = sf_close,
    .bdrv_child_perm        = bdrv_default_perms,
    .bdrv_co_getlength      = sf_co_getlength,
    .bdrv_co_preadv         = sf_co_preadv,
    .bdrv_co_pwritev        = sf_co_pwritev,
    .bdrv_co_pwrite_zeroes  = sf_co_pwrite_zeroes,
    .bdrv_co_pdiscard       = sf_co_pdiscard,
    .bdrv_co_flush          = sf_co_flush,
    .is_filter              = true,
};

/* hw/sd/sd.c: a card still programming what was written */
bool scribbler_storage_busy(BlockBackend *blk);

bool scribbler_storage_busy(BlockBackend *blk)
{
    BlockDriverState *bs = blk_bs(blk);
    SfState *s;

    if (!bs || bs->drv != &bdrv_scribbler_faults) {
        return false;
    }
    s = bs->opaque;
    return s->busy_ms && qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL) < s->busy_until;
}

/* ---- the machine's "storage-faults" ---- */

static char *sf_get(Object *obj, Error **errp)
{
    GString *out = g_string_new("[");
    SfState *s;
    bool first = true;

    QLIST_FOREACH(s, &sf_all, next) {
        g_string_append_printf(out, "%s{\"name\": \"%s\", \"read_errors\": %u, \"write_errors\": %u, \"full\": %s, "
                               "\"damaged\": %u, \"slow_ms\": %u, \"busy_ms\": %u, \"seed\": %u, \"reads\": %" PRIu64
                               ", \"writes\": %" PRIu64 ", \"read_failed\": %" PRIu64 ", \"write_failed\": %" PRIu64
                               ", \"flipped\": %" PRIu64 ", \"slowed\": %" PRIu64 "}",
                               first ? "" : ", ", s->name, s->read_every, s->write_every, s->full ? "true" : "false",
                               s->damage_every, s->slow_ms, s->busy_ms, s->seed, s->reads, s->writes, s->read_failed,
                               s->write_failed, s->flipped, s->slowed);
        first = false;
    }
    g_string_append(out, "]");
    return g_string_free(out, false);
}

static void sf_set(Object *obj, const char *value, Error **errp)
{
    g_auto(GStrv) w = g_strsplit(value, " ", -1);
    SfState *s, *found = NULL;
    SfState n;
    int i;

    QLIST_FOREACH(s, &sf_all, next) {
        if (w[0] && !strcmp(s->name, w[0])) {
            found = s;
        }
    }
    if (!found) {
        error_setg(errp, "storage-faults: \"NAME WORD...\" for one of the drives (the image's file name)");
        return;
    }
    n = *found;
    for (i = 1; w[i]; i++) {
        const char *eq = strchr(w[i], '=');
        unsigned v = 0;
        char *end = NULL;

        if (!*w[i]) {
            continue;
        }
        if (!strcmp(w[i], "clear")) {
            n.read_every = n.write_every = n.damage_every = n.slow_ms = n.busy_ms = 0;
            n.full = false;
            n.busy_until = 0;
            continue;
        }
        if (!strcmp(w[i], "full")) {
            n.full = true;
            continue;
        }
        if (eq) {
            v = strtoul(eq + 1, &end, 10);
        }
        if (!eq || !end || *end || eq[1] == 0) {
            error_setg(errp, "storage-faults: \"%s\"? (read_errors=N write_errors=N damaged=N slow=MS busy=MS full seed=S clear)", w[i]);
            return;
        }
#define SF_WORD(word) (strlen(word) == (size_t)(eq - w[i]) && !strncmp(w[i], word, eq - w[i]))
        if (SF_WORD("read_errors")) {
            n.read_every = v;
        } else if (SF_WORD("write_errors")) {
            n.write_every = v;
        } else if (SF_WORD("damaged")) {
            n.damage_every = v;
        } else if (SF_WORD("slow")) {
            n.slow_ms = MIN(v, 60000);
        } else if (SF_WORD("busy")) {
            n.busy_ms = MIN(v, 60000);
        } else if (SF_WORD("full")) {
            n.full = v != 0;
        } else if (SF_WORD("seed")) {
            n.seed = v;
        } else {
            error_setg(errp, "storage-faults: no such word \"%.*s\"", (int)(eq - w[i]), w[i]);
            return;
        }
#undef SF_WORD
    }
    found->read_every = n.read_every;
    found->write_every = n.write_every;
    found->damage_every = n.damage_every;
    found->slow_ms = n.slow_ms;
    found->busy_ms = n.busy_ms;
    found->full = n.full;
    found->seed = n.seed;
    found->busy_until = n.busy_until;
}

static void sf_init(void)
{
    bdrv_register(&bdrv_scribbler_faults);
}

block_init(sf_init);
