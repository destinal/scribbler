/*
 * ---- the logic analyzer's capture: starting, ending, saying how it goes (the "capture" property) ----
 * printer_boards.c includes this where BoardState is known; scribbler_capture.c.inc records.
 */
static void cap_json_str(GString *o, const char *s)
{
    g_string_append_c(o, '"');
    for (; s && *s; s++) {
        if (*s == '"' || *s == '\\') {
            g_string_append_printf(o, "\\%c", *s);
        } else if ((unsigned char)*s < 0x20) {
            g_string_append_printf(o, "\\u%04x", *s);
        } else {
            g_string_append_c(o, *s);
        }
    }
    g_string_append_c(o, '"');
}

static void cap_mask_json(GString *o, const uint32_t *m)
{
    int i;
    bool first = true;

    g_string_append_c(o, '[');
    for (i = 0; i < CAP_NPIN; i++) {
        if (m[i / 32] >> (i % 32) & 1) {
            g_string_append_printf(o, first ? "%d" : ", %d", i);
            first = false;
        }
    }
    g_string_append_c(o, ']');
}

/* what the capture is and how it went: the property's answer, and NAME.json */
static char *cap_status(BoardState *s, Capture *c, const char *state)
{
    GString *o = g_string_new(NULL);

    g_string_append_printf(o, "{\"format\": 1, \"state\": \"%s\"", state);
    if (c) {
        g_string_append(o, ", \"name\": ");
        cap_json_str(o, c->name);
        g_string_append(o, ", \"dir\": ");
        cap_json_str(o, c->dir);
        qemu_mutex_lock(&c->lock);
        g_string_append_printf(o, ", \"chip\": %d, \"simulated\": %s, \"t0\": %" PRId64 ", \"t_end\": %" PRId64
                               ", \"ring_ns\": %" PRId64 ", \"groups\": %u, \"events\": %" PRIu64 ", \"bytes\": %" PRIu64
                               ", \"written\": %" PRIu64 ", \"chunks\": %zu, \"chunks_reused\": %" PRIu64 ", \"waited_ns\": %" PRId64
                               ", \"dropped\": 0, \"write_error\": %d, \"chunk_bytes\": %d, \"on_shutdown\": %s",
                               s->chip, c->sim ? "true" : "false", c->t0, c->t_end, c->ring_ns, c->groups, c->events,
                               c->bytes, c->written, c->nchunks, c->chunks_reused, c->waited_ns, c->write_errno, CAP_CHUNK,
                               c->on_shutdown ? "true" : "false");
        qemu_mutex_unlock(&c->lock);
        g_string_append(o, ", \"pins_out\": ");
        cap_mask_json(o, c->pins_out);
        g_string_append(o, ", \"pins_in\": ");
        cap_mask_json(o, c->pins_in);
        g_string_append(o, ", \"saved_by\": ");
        if (c->saved_by[0]) {
            cap_json_str(o, c->saved_by);
        } else {
            g_string_append(o, "null");
        }
    }
    g_string_append_c(o, '}');
    return g_string_free(o, false);
}

static void cap_write_json(BoardState *s, Capture *c, const char *state)
{
    g_autofree char *text = cap_status(s, c, state);
    g_autofree char *path = g_strdup_printf("%s/%s.json", c->dir, c->name);
    g_autofree char *tmp = g_strdup_printf("%s.new", path);

    if (g_file_set_contents(tmp, text, -1, NULL)) {
        g_rename(tmp, path);
    }
}

static void cap_free(Capture *c)
{
    CapChunk *k, *n;

    for (k = c->free; k; k = n) {
        n = k->next;
        g_free(k);
    }
    for (k = c->full; k; k = n) {
        n = k->next;
        g_free(k);
    }
    g_free(c->cur);
    if (c->trigger_timer) {
        timer_free(c->trigger_timer);
    }
    qemu_mutex_destroy(&c->lock);
    qemu_cond_destroy(&c->cond);
    g_free(c->dir);
    g_free(c->name);
    g_free(c);
}

static void cap_start_writer(Capture *c)
{
    c->writing = true;
    qemu_thread_create(&c->thread, "capture-writer", cap_writer, c, QEMU_THREAD_JOINABLE);
}

/* the capture ends: in ring mode `save` writes what the ring holds, else it is let go */
static void cap_finish(BoardState *s, bool save)
{
    Capture *c = cap_now;

    if (!c) {
        return;
    }
    cap_on = false;
    cap_now = NULL;
    c->t_end = clock_shared_now();
    if (c->cur && c->cur->len) {
        cap_push(c, c->cur);
        c->cur = NULL;
    }
    if (c->ring_ns && save) {
        c->ring_ns = 0;
        cap_start_writer(c);
    }
    if (c->writing) {
        qemu_mutex_lock(&c->lock);
        c->quit = true;
        qemu_cond_broadcast(&c->cond);
        qemu_mutex_unlock(&c->lock);
        qemu_thread_join(&c->thread);
    }
    fclose(c->f);
    cap_write_json(s, c, c->writing ? "saved" : "discarded");
    if (!c->writing) {
        g_autofree char *path = g_strdup_printf("%s/%s.evt", c->dir, c->name);

        g_unlink(path);
    }
    cap_free(c);
}

static bool cap_mask_parse(uint32_t *m, const char *hex)
{
    /* pins as hex: the lowest pin the last digit (as a number) */
    int n = strlen(hex), i;

    memset(m, 0, CAP_NPIN / 8);
    for (i = 0; i < n && i < CAP_NPIN / 4; i++) {
        int d = g_ascii_xdigit_value(hex[n - 1 - i]);

        if (d < 0) {
            return false;
        }
        m[i / 8] |= (uint32_t)d << (i % 8 * 4);
    }
    return true;
}

/* the ring's trigger fired a while ago: what it holds is written */
static void cap_trigger_tick(void *opaque)
{
    cap_finish(opaque, true);
}

/* "start OPTIONS DIR": OPTIONS comma-separated: name=NAME, out=HEX, in=HEX (pin masks), groups=N, ring=NS, mem=BYTES,
   on=shutdown (ring mode: saved POST ns after the chip says "shutdown"), post=NS (default 500 ms) */
static bool cap_start(BoardState *s, const char *args, Error **errp)
{
    g_autofree char *opts = g_strdup(args);
    char *dir = strchr(opts, ' '), *tok, *save = NULL;
    Capture *c;
    g_autofree char *path = NULL;
    uint64_t mem = CAP_MEM_DEFAULT;

    if (cap_now) {
        error_setg(errp, "capture: a capture is already running (stop it first)");
        return false;
    }
    if (!dir || !dir[1]) {
        error_setg(errp, "capture: \"start OPTIONS DIR\"");
        return false;
    }
    *dir++ = 0;
    c = g_new0(Capture, 1);
    c->name = g_strdup_printf("chip%d", s->chip);
    c->post_ns = 500 * SCALE_MS;
    for (tok = strtok_r(opts, ",", &save); tok; tok = strtok_r(NULL, ",", &save)) {
        char *eq = strchr(tok, '=');
        const char *v = eq ? eq + 1 : "";
        bool ok = eq != NULL;

        if (eq) {
            *eq = 0;
        }
        if (!ok) {
        } else if (!strcmp(tok, "name")) {
            ok = *v && !strpbrk(v, "/\\:. ");
            g_free(c->name);
            c->name = g_strdup(v);
        } else if (!strcmp(tok, "out")) {
            ok = cap_mask_parse(c->pins_out, v);
        } else if (!strcmp(tok, "in")) {
            ok = cap_mask_parse(c->pins_in, v);
        } else if (!strcmp(tok, "groups")) {
            c->groups = strtoul(v, NULL, 0);
        } else if (!strcmp(tok, "ring")) {
            c->ring_ns = g_ascii_strtoll(v, NULL, 10);
            ok = c->ring_ns >= 0;
        } else if (!strcmp(tok, "on")) {
            ok = !strcmp(v, "shutdown");
            c->on_shutdown = ok;
        } else if (!strcmp(tok, "post")) {
            c->post_ns = g_ascii_strtoll(v, NULL, 10);
            ok = c->post_ns >= 0;
        } else if (!strcmp(tok, "mem")) {
            mem = g_ascii_strtoull(v, NULL, 10);
            ok = mem >= 2 * CAP_CHUNK;
        } else {
            ok = false;
        }
        if (!ok) {
            error_setg(errp, "capture: unknown option \"%s\"", tok);
            g_free(c->name);
            g_free(c);
            return false;
        }
    }
    c->dir = g_strdup(dir);
    path = g_strdup_printf("%s/%s.evt", c->dir, c->name);
    c->f = g_fopen(path, "wb");
    if (!c->f) {
        error_setg(errp, "capture: cannot write %s: %s", path, strerror(errno));
        g_free(c->name);
        g_free(c->dir);
        g_free(c);
        return false;
    }
    qemu_mutex_init(&c->lock);
    qemu_cond_init(&c->cond);
    c->max_chunks = MAX(mem / CAP_CHUNK, 2);
    c->sim = s->sim != NULL;
    memset(c->level_out, 0xff, sizeof(c->level_out));
    memset(c->level_in, 0xff, sizeof(c->level_in));
    c->t0 = c->prev = clock_shared_now();
    c->started_rt = get_clock();
    if (!c->ring_ns) {
        cap_start_writer(c);
    } else if (c->on_shutdown) {
        c->trigger_timer = timer_new_ns(QEMU_CLOCK_VIRTUAL, cap_trigger_tick, s);
    }
    cap_write_json(s, c, "recording");
    cap_now = c;
    cap_on = true;
    for (int pin = 0; pin < CAP_NPIN && pin / 16 < s->mcu[s->chip].nport; pin++) {
        if ((c->pins_out[pin / 32] | c->pins_in[pin / 32]) >> (pin % 32) & 1) {
            int level = gd32_get_pin(&s->mcu[s->chip], pin);

            cap_pin(CAP_K_START, pin, level);   /* (the level a change is then told against: out's) */
            c->level_in[pin] = c->level_out[pin];
        }
    }
    return true;
}

static char *boards_get_capture(Object *obj, Error **errp)
{
    BoardState *s = BOARDS_MACHINE(obj);

    return cap_status(s, cap_now, cap_now ? (cap_now->ring_ns ? "ring" : "recording") : "off");
}

static void boards_set_capture(Object *obj, const char *value, Error **errp)
{
    BoardState *s = BOARDS_MACHINE(obj);

    if (g_str_has_prefix(value, "start ")) {
        cap_start(s, value + 6, errp);
    } else if (!strcmp(value, "stop")) {
        cap_finish(s, false);
    } else if (!strcmp(value, "save")) {
        cap_finish(s, true);
    } else if (g_str_has_prefix(value, "mark ")) {
        if (cap_now) {
            cap_mark(value + 5);
        }
    } else {
        error_setg(errp, "capture: \"start OPTIONS DIR\", \"stop\", \"save\" or \"mark TEXT\"");
    }
}
