/*
 * A chip's emulator started anew while the printer runs (rejoin=on): the chip was switched
 * between emulated and simulated (`scribbler hw ID run CHIP ... --now`, host/core/src/liveswap.rs).
 * Included by printer_boards.c.
 *
 * On a real printer that is a chip reset or reflashed: the chip starts from nothing, its pins
 * let go, while the printer around it stays where it was.  So the World is as the other emulators,
 * and this chip's emulator before this one, left it - where the axes are, how warm things are,
 * the faults the person set, the chamber's air.  board_init() does not set the scene (the first
 * chip's emulator does that at a printer's start) and does not make the chamber's air the room's;
 * chip_rejoin_world() has the heaters this emulator works out take up their temperatures from the
 * World.  What the chip had of its own - its memory, its pins' levels - is gone, as with a reset:
 * its heaters stay off until its firmware switches them on.
 */

static bool boards_get_rejoin(Object *obj, Error **errp)
{
    return BOARDS_MACHINE(obj)->rejoin;
}

static void boards_set_rejoin(Object *obj, bool value, Error **errp)
{
    BOARDS_MACHINE(obj)->rejoin = value;
}

static void chip_rejoin_props(ObjectClass *oc)
{
    object_class_property_add_bool(oc, "rejoin", boards_get_rejoin, boards_set_rejoin);
    object_class_property_set_description(oc, "rejoin", "With world=: the chip's emulator is started anew while the printer runs; "
                                          "the World is kept as it is (where the axes are, how warm things are), not set as at a start");
}

/* at the end of board_init(), rejoin=on: the heaters' temperatures as the World has them */
static void chip_rejoin_world(BoardState *s)
{
    const BoardDesc *d = s->d;
    int i;

    if (!s->rejoin || !s->world_path) {
        return;
    }
    s->hotend.temp = s->w->temp[0];
    s->bed.temp = s->w->temp[1];
    for (i = 0; i < d->nhotend_more && i < NHOTEND_MORE; i++) {
        s->hotend_more[i].temp = s->w->temp_more[i];
    }
    for (i = 0; i < d->ngeneric && i < NGENERIC; i++) {
        s->generic[i].temp = s->w->gen_temp[i];
    }
    if (d->chamber_chip == s->chip) {
        s->air = s->w->chamber_temp;
    }
}
