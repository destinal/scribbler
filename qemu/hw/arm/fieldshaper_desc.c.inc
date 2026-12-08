/*
 * ---- FieldShaper's part of the description (printer_boards.c includes this before desc_res_profile()) ----
 * A resonance profile's "disturbances" and "sensor" (fieldshaper_model.c.inc says what they are; the host's
 * resonance.rs checks them first): {"kind": "motor" | "belt" | "ripple" | "extruder" | "fan", "motor": "x" | "y" |
 * "a" | "b" | "z" | "e", "per": "electrical" | "rev" | "mm", "period_mm", "harmonic", "um" (a position error) or
 * "mms2" (a force), "phase_deg", "dir": [x, y, z] (a force's), "fan", "hz", "plane": [[x, y, z], [x, y, z]] (a fan's)},
 * and {"odr_error_ppm", "delay_us", "jitter_us"}.
 */

static void fs_vec(const QList *l, double *v)
{
    int i;

    for (i = 0; i < 3; i++) {
        v[i] = desc_item(l, i, 0);
    }
}

static void fs_desc_profile(const QDict *o, ResProfile *p)
{
    const QList *l = qdict_get_qlist(o, "disturbances");
    const QDict *sen = qdict_get_qdict(o, "sensor");
    const QListEntry *e;
    FsProfile *fp;

    if (!l && !sen) {
        return;
    }
    fp = g_new0(FsProfile, 1);
    if (l) {
        QLIST_FOREACH_ENTRY(l, e) {
            const QDict *x = qobject_to(QDict, qlist_entry_obj(e));
            const char *kind, *motor, *per;
            FsDist *d = &fp->d[fp->n];

            if (!x || fp->n >= FS_NDIST) {
                continue;
            }
            kind = qdict_get_try_str(x, "kind") ?: "motor";
            motor = qdict_get_try_str(x, "motor") ?: "x";
            per = qdict_get_try_str(x, "per") ?: "electrical";
            d->motor = strchr("xa", motor[0]) ? 0 : strchr("yb", motor[0]) ? 1 : motor[0] == 'z' ? 2 : 3;
            d->harmonic = desc_num(x, "harmonic", 1);
            d->phase = desc_num(x, "phase_deg", 0) * M_PI / 180;
            d->kind = FS_POS;
            d->amp = desc_num(x, "um", 0);
            d->per = !strcmp(per, "rev") ? FS_PER_REV : !strcmp(per, "mm") ? FS_PER_MM : FS_PER_ELEC;
            d->period_mm = desc_num(x, "period_mm", d->per == FS_PER_REV ? 40 : 2);
            if (!strcmp(kind, "belt")) {
                d->per = FS_PER_MM;
                d->period_mm = desc_num(x, "period_mm", 2);
            } else if (!strcmp(kind, "ripple") || !strcmp(kind, "extruder")) {
                d->kind = FS_FORCE;
                d->amp = desc_num(x, "mms2", 0);
                if (!strcmp(kind, "extruder")) {
                    d->motor = 3;
                }
                fs_vec(qdict_get_qlist(x, "dir"), d->dir);
            } else if (!strcmp(kind, "fan")) {
                d->kind = FS_FORCE;
                d->per = FS_PER_FAN;
                d->motor = -1;
                d->fan = desc_num(x, "fan", 0);
                d->amp = desc_num(x, "mms2", 0);
                d->hz = desc_num(x, "hz", FAN_RPM / 60.0);
                fs_vec(desc_sublist(qdict_get_qlist(x, "plane"), 0), d->plane[0]);
                fs_vec(desc_sublist(qdict_get_qlist(x, "plane"), 1), d->plane[1]);
                if (!qdict_get_qlist(x, "plane")) {
                    d->plane[0][0] = d->plane[1][2] = 1;    /* (turning in X and Z) */
                }
                fp->fan = true;
            }
            fp->force |= d->kind == FS_FORCE;
            fp->n++;
        }
    }
    if (sen) {
        fp->odr_ppm = desc_num(sen, "odr_error_ppm", 0);
        fp->delay_ns = desc_num(sen, "delay_us", 0) * 1000;
        fp->jitter_ns = desc_num(sen, "jitter_us", 0) * 1000;
    }
    p->fs = fp;
}
