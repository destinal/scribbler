/*
 * TJC X2 panel: touch. Included by tjc_x2.c. Written from our own notes on how the panel firmware reads its touch
 * screen (tjc job); the controllers' register layouts are the ones their makers publish.
 *
 * The factory record's touch field (+0x16) tells the firmware what it has:
 *   1  resistive: pen down = port 0x40015000 pin 5 low; the converter at 0x4000c000 (0x50 channel: 2 = X, 4 = Y;
 *      0x08 write ~0 = start, bit 12 = done; 0x10 bits 11:0 = result), turned into pixels by the calibration in the
 *      settings block (see TJC_ADC_X/Y).
 *   2  capacitive, Goodix-style registers at I2C address 0x5d: 0x814e status (bit 7 data ready, bits 3:0 points),
 *      0x814f on: 8 bytes a point (id, x, y, size: 16-bit little-endian), cleared by writing 0 to 0x814e.
 *   3  capacitive, FocalTech-style at 0x38: 0x02 points, 0x03 on: 6 bytes a point (event << 6 | x 11:8, x 7:0,
 *      id << 4 | y 11:8, y 7:0, weight, area).
 * The Plus 4's panel has a Hynitron CST3240; this firmware knows only the two protocols above, so the chip answers in
 * one of them. Which one is not known from public sources: touch=gt (default) or touch=ft picks.
 * The capacitive controllers sit on an I2C bus the firmware bit-bangs: port 0x40011000 pin 12 = SCL, pin 13 = SDA
 * (0x08: bits 15:0 drive pins low, bits 31:16 release them high; 0x00 reads the lines back). Their interrupt line is
 * port 0x40015000 pin 5, low while a report is waiting. The same bus has a clock chip at 0x51; it does not answer here.
 * Touches come from QEMU's absolute pointer (a VNC client's mouse, or input-send-event).
 */

#define GPIO_I2C        0x11000
#define I2C_SCL         (1u << 12)
#define I2C_SDA         (1u << 13)
#define GPIO_TINT       0x15000
#define TINT_PIN        (1u << 5)
#define TOUCH_REPEAT_NS (20 * SCALE_MS)

enum { TOUCH_NONE, TOUCH_RES, TOUCH_GT, TOUCH_FT };
enum { I2C_IDLE, I2C_ADDR, I2C_WRITE, I2C_READ, I2C_IGNORE };

static unsigned tjc_port(hwaddr w)
{
    return (w - 0x11000) / 0x1000;                   /* ports at 0x40011000 .. 0x40018000 */
}

static bool tjc_is_port(hwaddr w)
{
    return w >= 0x11000 && w < 0x19000 && (w & 0xfff) < 0x20;
}

/* ---- the capacitive controller's registers */

static uint8_t touch_reg(TjcX2 *s, uint16_t r)
{
    unsigned x = s->tx, y = s->ty;

    if (s->touch_kind == TOUCH_GT) {
        switch (r) {
        case 0x8140: return '9';                     /* product ID "911" */
        case 0x8141: return '1';
        case 0x8142: return '1';
        case 0x8146: return 800 & 0xff;              /* resolution */
        case 0x8147: return 800 >> 8;
        case 0x8148: return 480 & 0xff;
        case 0x8149: return 480 >> 8;
        case 0x814e: return (s->touch_ready ? 0x80 : 0) | (s->touch_down ? 1 : 0);
        case 0x814f: return 0;                       /* the point's id */
        case 0x8150: return x & 0xff;
        case 0x8151: return x >> 8;
        case 0x8152: return y & 0xff;
        case 0x8153: return y >> 8;
        case 0x8154: return 0x20;                    /* size */
        }
        return 0;
    }
    switch (r) {
    case 0x02: return s->touch_down ? 1 : 0;
    case 0x03: return (s->touch_down ? 0x80 : 0x40) | ((x >> 8) & 0xf);
    case 0x04: return x & 0xff;
    case 0x05: return (y >> 8) & 0xf;
    case 0x06: return y & 0xff;
    case 0x07: return 0x20;
    case 0xa8: return 0x11;                          /* vendor ID */
    }
    return 0;
}

static void touch_arm_repeat(TjcX2 *s);

static void touch_reg_write(TjcX2 *s, uint16_t r, uint8_t v)
{
    if (s->touch_kind == TOUCH_GT && r == 0x814e && !(v & 0x80)) {
        s->touch_ready = false;
        touch_arm_repeat(s);
    }
}

/* ---- the I2C slave, watching the bit-banged lines */

static uint8_t i2c_addr(TjcX2 *s)
{
    return s->touch_kind == TOUCH_GT ? 0x5d : s->touch_kind == TOUCH_FT ? 0x38 : 0xff;
}

static void i2c_byte_done(TjcX2 *s)
{
    uint8_t b = s->i2c_sh;

    switch (s->i2c_state) {
    case I2C_ADDR:
        if ((b >> 1) != i2c_addr(s)) {
            s->i2c_state = I2C_IGNORE;
            return;
        }
        s->i2c_rw = b & 1;
        s->i2c_widx = 0;
        s->i2c_sda = 0;                              /* ack */
        return;
    case I2C_WRITE:
        if (s->touch_kind == TOUCH_GT && s->i2c_widx < 2) {
            s->i2c_ptr = s->i2c_widx ? (s->i2c_ptr & 0xff00) | b : b << 8;
        } else if (s->touch_kind == TOUCH_FT && s->i2c_widx == 0) {
            s->i2c_ptr = b;
        } else {
            touch_reg_write(s, s->i2c_ptr++, b);
        }
        s->i2c_widx++;
        s->i2c_sda = 0;
        return;
    case I2C_READ:
        s->i2c_sda = 1;                              /* the master acks or not */
        return;
    }
}

static void i2c_scl_fall(TjcX2 *s)
{
    if (s->i2c_state == I2C_IDLE || s->i2c_state == I2C_IGNORE) {
        return;
    }
    if (s->i2c_nbit == 8 && !s->i2c_ackclk) {
        s->i2c_ackclk = true;
        i2c_byte_done(s);
        return;
    }
    if (s->i2c_ackclk) {
        bool was_addr = s->i2c_state == I2C_ADDR;

        s->i2c_ackclk = false;
        s->i2c_nbit = 0;
        s->i2c_sh = 0;
        s->i2c_sda = 1;
        if (was_addr) {
            s->i2c_state = s->i2c_rw ? I2C_READ : I2C_WRITE;
        } else if (s->i2c_state == I2C_READ && s->i2c_nack) {
            s->i2c_state = I2C_IGNORE;
            return;
        }
        if (s->i2c_state == I2C_READ) {
            s->i2c_out = touch_reg(s, s->i2c_ptr++);
            if (s->touch_kind == TOUCH_FT && s->i2c_ptr - 1 == 0x02) {
                s->touch_ready = false;              /* the report was taken */
                touch_arm_repeat(s);
            }
            s->i2c_sda = s->i2c_out >> 7;
        }
        return;
    }
    if (s->i2c_state == I2C_READ && s->i2c_nbit > 0 && s->i2c_nbit < 8) {
        s->i2c_sda = (s->i2c_out >> (7 - s->i2c_nbit)) & 1;
    }
}

static void i2c_scl_rise(TjcX2 *s, bool sda)
{
    if (s->i2c_state == I2C_IDLE || s->i2c_state == I2C_IGNORE) {
        return;
    }
    if (s->i2c_nbit < 8) {
        if (s->i2c_state != I2C_READ) {
            s->i2c_sh = (s->i2c_sh << 1) | sda;
        }
        s->i2c_nbit++;
    } else if (s->i2c_state == I2C_READ) {
        s->i2c_nack = sda;
    }
}

/* the master changed port 0x40011000's pins: old and new output latches */
static void i2c_lines(TjcX2 *s, uint32_t old, uint32_t now)
{
    bool scl0 = old & I2C_SCL, scl1 = now & I2C_SCL, sda0 = old & I2C_SDA, sda1 = now & I2C_SDA;

    if (scl0 != scl1) {
        if (scl1) {
            i2c_scl_rise(s, sda1 && s->i2c_sda);
        } else {
            i2c_scl_fall(s);
        }
    }
    if (sda0 != sda1 && scl1) {
        if (!sda1) {                                 /* start (or repeated start) */
            s->i2c_state = I2C_ADDR;
            s->i2c_nbit = 0;
            s->i2c_sh = 0;
            s->i2c_ackclk = false;
            s->i2c_nack = false;
        } else {                                     /* stop */
            s->i2c_state = I2C_IDLE;
        }
        s->i2c_sda = 1;
    }
}

/* ---- the GPIO ports the touch screen uses: 0x00 pins in, 0x08 drive (bits 15:0 low, 31:16 high) */

static uint32_t tjc_port_in(TjcX2 *s, hwaddr w)
{
    unsigned p = tjc_port(w);
    uint32_t v = s->port_out[p];

    if (w == GPIO_I2C) {
        v &= ~I2C_SDA;
        if ((s->port_out[p] & I2C_SDA) && s->i2c_sda) {
            v |= I2C_SDA;
        }
    }
    if (w == GPIO_TINT) {
        bool low = s->touch_kind == TOUCH_RES ? s->touch_down : s->touch_kind != TOUCH_NONE && s->touch_ready;

        v = low ? v & ~TINT_PIN : v | TINT_PIN;
    }
    return v;
}

static void tjc_port_write(TjcX2 *s, hwaddr w, uint32_t v)
{
    unsigned p = tjc_port(w);
    uint32_t old = s->port_out[p];

    if ((w & 0xfff) != 0x08) {
        return;
    }
    s->port_out[p] = (old & ~(v & 0xffff)) | (v >> 16);
    if ((w & ~0xfff) == GPIO_I2C) {
        i2c_lines(s, old, s->port_out[p]);
    }
}

/* ---- the resistive converter: 0x4000c010 gives the channel 0x50 selects */

static uint32_t touch_adc(TjcX2 *s)
{
    switch (s->regs[0xc050 / 4]) {
    case 2:
        return s->touch_down ? TJC_ADC_X(s->tx) : 0;
    case 4:
        return s->touch_down ? TJC_ADC_Y(s->ty) : 0;
    }
    return 0;
}

/* ---- touches from QEMU's pointer */

static TjcX2 *tjc_touch_owner;

static void touch_arm_repeat(TjcX2 *s)
{
    if (s->touch_down && s->touch_kind > TOUCH_RES) {
        timer_mod(s->touch_timer, qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL) + TOUCH_REPEAT_NS);
    }
}

static void touch_repeat(void *opaque)
{
    TjcX2 *s = opaque;

    if (s->touch_down) {
        s->touch_ready = true;                       /* a new scan while the finger stays */
        touch_arm_repeat(s);
    }
}

static void touch_event(DeviceState *dev, QemuConsole *src, QemuInputEvent *evt)
{
    TjcX2 *s = tjc_touch_owner;

    if (evt->type == INPUT_EVENT_KIND_ABS) {
        int64_t v = evt->abs.value;

        if (evt->abs.axis == INPUT_AXIS_X) {
            s->ax = v;
        } else if (evt->abs.axis == INPUT_AXIS_Y) {
            s->ay = v;
        }
    } else if (evt->type == INPUT_EVENT_KIND_BTN && evt->btn.button == INPUT_BUTTON_LEFT) {
        s->bdown = evt->btn.down;
    }
}

static void touch_sync(DeviceState *dev)
{
    TjcX2 *s = tjc_touch_owner;
    unsigned w = s->lcd_w ? s->lcd_w : 800, h = s->lcd_h ? s->lcd_h : 480;
    /* back from QEMU's scale (pixel * ABS_MAX / size, as VNC sends it) to the pixel */
    unsigned x = MIN(((uint64_t)s->ax * w + INPUT_EVENT_ABS_MAX / 2) / INPUT_EVENT_ABS_MAX, w - 1);
    unsigned y = MIN(((uint64_t)s->ay * h + INPUT_EVENT_ABS_MAX / 2) / INPUT_EVENT_ABS_MAX, h - 1);

    if (s->sim) {                               /* the simulated panel: the touch goes straight in */
        sim_touch(s, x, y, s->bdown);
        return;
    }
    if (s->bdown == s->touch_down && (!s->bdown || (x == s->tx && y == s->ty))) {
        return;
    }
    s->tx = x;
    s->ty = y;
    s->touch_down = s->bdown;
    s->touch_ready = true;                           /* a report waits: press, move or release */
    touch_arm_repeat(s);
}

static const QemuInputHandler touch_handler = {
    .name = "tjc-x2 touch screen",
    .mask = INPUT_EVENT_MASK_BTN | INPUT_EVENT_MASK_ABS,
    .event = touch_event,
    .sync = touch_sync,
};

static void tjc_touch_init(TjcX2 *s)
{
    tjc_touch_owner = s;
    s->i2c_sda = 1;
    s->touch_timer = timer_new_ns(QEMU_CLOCK_VIRTUAL, touch_repeat, s);
    qemu_input_handler_activate(qemu_input_handler_register(NULL, &touch_handler));
}
