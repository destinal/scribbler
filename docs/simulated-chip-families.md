# Adding a firmware family to the simulated chips

A simulated chip (level 2 in `docs/fidelity.md`) is our engine speaking Klipper's chip
protocol in place of a controller's firmware. The engine reads the dictionary out of the
printer's own firmware file, so it knows which commands that build has. It can only act on a
command if somebody has written a model of it.

Those models are grouped by **family**: mainline Klipper, a vendor's additions, a fork. Each
family is one file in `qemu/hw/arm/`. This page says how to add one, and how to cover a
trivial command without writing any C.

## The pieces

| File | What it holds |
|---|---|
| `klipper_sim.c.inc` | The engine: the protocol, the clock and its timers, and the commands that are timed to the clock (digital outputs, steppers, trsync, end switches, analogue inputs). Family `klipper`. |
| `klipper_sim_families.c.inc` | The list of families. A new family adds two lines here. |
| `klipper_sim_devices.c.inc` | Mainline Klipper's buses and sensors: tmcuart, SPI, ADXL345, buttons, counters, light strips. |
| `klipper_sim_canbus.c.inc` | The two commands a chip on CAN is asked. |
| `klipper_sim_creality.c.inc` | Creality's fan check. |
| `klipper_sim_prtouch.c.inc`, `_nebula`, `_prtouch3` | Creality's nozzle-pressure probes. prtouch_v3 of the Hi's generation also as a stream of readings (a start with `min_hold` equal to `max_hold`: the i7's check of its strain gauge). |
| `klipper_sim_kalico.c.inc` | Kalico's load cell probe and its names for Klipper's commands. |
| `klipper_sim_c5.c.inc` | The FlashForge Creator 5's chips. |
| `klipper_sim_lis2dw.c.inc` | The LIS2DW12 as Klipper's first firmware for it reads it (`lis2dw_data`): the Hi's and the K2 family's accelerometers. And as the later firmware reads it (`sensor_bulk_data`, `query_lis2dw oid rest_ticks`): the U1's first tool head. |
| `klipper_sim_ldc1612.c.inc` | I2C and the LDC1612 (the BTT Eddy). |
| `klipper_sim_snapmaker.c.inc` | Snapmaker's additions (the U1's tool heads and its main chip): the nozzle coil and its level an end switch homes on, the power-loss watch (a head's on its supply's voltage, the main chip's on the mains signal), its forms of `config_endstop`, `config_stepper` and `queue_step`. |
| `klipper_sim_zalign.c.inc` | Creality's Hi and K2 family: `z_align` (two Z motors levelled against their switches; the K2's form with `safeDist`), `z_align_up`, `ioRemap` (one pin copied to another), `query_gpio_status`, the K2's `query_finetuning` (stand-alone test only). Not modelled: `query_z_align2`. |
| `klipper_sim_apax.c.inc` | Creality's `prtouch_apax`: the nozzle's pressure sensor and the extruder's speed streamed to Klipper. |
| `klipper_sim_transparent.c.inc` | Creality's K2 family: `transparent_send`, frames passed to the extruder's closed-loop drive on the chip's second serial port (`KsHw.behind`). And the K3 tool head's form with a sequence number: a repeat of the last answer, statuses, the frame's CRC-8. |
| `klipper_sim_moveq.c.inc` | Creality's firmware of the SPARKX i7's generation: `get_move_queue_status`, the move queue's use told to Klipper (which holds steps back by it), and `get_config`'s count as that firmware says it. The counts themselves are the engine's. |
| `klipper_sim_limitpos.c.inc` | Creality's `limit_pos_detect` (the i7's cutter calibration): one motor stepped by the chip until a pin changes. |
| `klipper_sim_k3.c.inc` | Creality's K3 mainboard (a GD32H737 that drives X, Y and Z itself with GigaDevice's motor library): the long `config_mclib`, each motor's stall flag read as its end switch, the IMU homing's wire to the tool head (`arm_imu_home_motion`), step counts and a pin's level for the cutter and the feed unit. Not modelled: the eddy scans of the nozzle offset calibration (`eddy_xy_*`), `query_current`. |
| `klipper_sim_k3noz.c.inc` | Creality's K3 tool head (a GD32F303): its LSM6DSOE accelerometer and gyroscope read and packed as the firmware does (`lsm6dsoe_data`), and the IMU homing's recording - the wire from the mainboard watched by the pin hook (`.seen`), the sensor's queue held, drained into a ring of 256, read back by `query_lsm6dsoe_home_stream_*`. Not modelled: its software UART, `z_align`. |
| `klipper_sim_oams.c.inc` | OpenAMS's unit protocol (contract C1): each Bambu Lab AMS behind a Cortex Bridge (`cortex_bridge.c.inc`, a USB device of the board's emulator) is a chip of this family. Its dictionary is our own, made by the family (`ks_oams_dictionary()`), not read from a firmware file. Also Klipper's `config_reset`, for every chip. |
| `klipper_sim_stubs.c.inc` | Commands described in a JSON file (see the last section). |

Two files are about how bytes travel, not about commands, and register nothing:
`klipper_sim_usb.c.inc` (a chip whose line is its USB port; and the USB port of a chip on a
UART whose firmware makes it Klipper's USB-to-CAN bridge, the U1's main chip) and
`klipper_sim_can.c.inc` (a chip on CAN). `klipper_sim_u1_board.c.inc` is the U1's main chip on
the simulated printer: its TMC2240 drivers on SPI, that bridge device, a program from the ROM's
DFU loader.

## A family file

```c
/* the responses the family sends, each as the firmware's dictionary has it */
KS_RESPONSE(KR_THING_STATE, "thing_state oid=%c value=%u");

/* what the family keeps for one of its oids */
typedef struct KsThing {
    int pin;
    uint32_t rest_ticks;
} KsThing;

static void ks_thing_stop(KSim *k, KsObj *o);
KS_KIND(KO_THING, ks_thing_stop, NULL, sizeof(KsThing));
#define ks_thing(o) ((KsThing *)(o)->x)

static void ks_config_thing(KSim *k, const int64_t *a, const uint8_t *data, int dlen)
{
    KsObj *o = ks_obj_new(k, a[0], KO_THING);       /* a[0] is oid, a[1] is pin: the order of the format below */

    if (o) {
        ks_thing(o)->pin = a[1];
    }
}

static void ks_query_thing(KSim *k, const int64_t *a, const uint8_t *data, int dlen)
{
    KsObj *o = ks_obj(k, a[0], KO_THING);

    if (o) {
        KS_SEND(k, KR_THING_STATE, o->oid, k->hw.pin_in(k->hw.opaque, ks_thing(o)->pin));
    }
}

static KsRsp *const ks_thing_rsps[] = { KR_THING_STATE, NULL };

static const KsCmd ks_thing_cmds[] = {
    { "config_thing oid=%c pin=%u", ks_config_thing },
    { "query_thing oid=%c", ks_query_thing },
    { NULL }
};

KSIM_REGISTER(thing, ks_thing_cmds, ks_thing_rsps, NULL);
```

Then, in `klipper_sim_families.c.inc`, include the file and add `&ks_family_thing` to the
list. Nothing else in the engine changes.

### Commands

- Each entry is the command's **format string, copied from the firmware's dictionary**, and
  the handler. To see a firmware's dictionary: `tools/simchip-replay.py` extracts it, or look
  at what Klipper logs when it connects.
- The handler gets the arguments in `a[]` **in the order of your format string**. For an
  argument of bytes (`%*s`), `a[]` holds the count, and `data` / `dlen` the bytes.
- Binding is by name: the command's name and the names of its arguments. A firmware that
  sends the same arguments in another order still binds. A firmware whose command has
  different arguments does not; add a second entry with that form (as Kalico's
  `query_adxl345` without a clock).
- Add `KS_IN_SHUTDOWN` as a third field for a command the firmware also accepts while shut
  down.
- Families are searched in the order of the list, and the first match wins.
- A command of the dictionary that no family has is not an error until Klipper sends it.
  Then the chip stops with "`<command>`: no model in the simulated chip - set
  chip.`<name>`=emulated", which shows in Klipper's log and on the printer's screen.

### Responses

- `KS_RESPONSE(NAME, "format")` declares a response; list every one in the family's
  responses table, or it is never found in a dictionary.
- Send with `KS_SEND(k, NAME, values...)`, values in the order of your format. With bytes:
  `ks_send(k, NAME, (const int64_t[]){ ... }, bytes, count)`, the count standing in the
  bytes' place.
- `ks_have(k, NAME)` says whether this firmware's dictionary has the response. Sending one it
  has not stops the chip with an error that names it.

### Oids

- `KS_KIND(NAME, stop, free, size)` declares a kind of oid. `size` bytes are allocated and
  zeroed for each one, at `o->x`.
- `stop` runs at a shutdown, after the oid's two timers (`o->tm`, `o->tm2`) are taken out:
  put outputs back to their defaults there. `free` is only for memory the oid owns beyond
  `o->x`. Either may be NULL.
- `ks_obj_new(k, oid, KIND)` makes one (in a `config_...` handler); `ks_obj(k, oid, KIND)`
  finds it and stops the chip with "Invalid oid type" if it is something else.

### Time

Everything that happens at a clock is a timer: set `o->tm.fn` and call
`ks_timer_set(k, &o->tm, clock)`. The handler runs with `k->now` at that clock. `ks_us(k, n)`
is n microseconds in clock ticks; `ks_clock64(k, c)` widens a 32-bit clock from the line. A
command that schedules something in the past must go through `ks_too_close()`, which does
what this firmware does about it.

Steps, end switches, trsync and the output edges stay in the engine. A family that needs to
stop motion uses `ks_trsync_trigger_now()`, as the probes do.

### The printer

A handler reaches the simulated printer only through `k->hw` (pins, the converter, the
stepper drivers' datagrams, SPI, I2C, strain gauges). If a family needs something new from
the printer, add a member to `KsHw` and fill it in `klipper_sim_board.c.inc`; members may be
NULL where a board has none.

### Optional hooks

After the init function, `KSIM_REGISTER` takes optional members by name:

```c
KSIM_REGISTER(thing, ks_thing_cmds, ks_thing_rsps, ks_thing_init,
              .state_size = sizeof(KsThingChip), .dict = ks_thing_dict, .start = ks_thing_start);
```

| Member | When it is called |
|---|---|
| init (the fourth argument) | once, when a chip is made, after its dictionary has been read |
| `.state_size` | not a call: that many bytes are kept for each chip, zeroed, at `KS_STATE(k, thing)` |
| `.dict` | for every value in the dictionary, as it is read (constants, enumerations) |
| `.start` | when the chip starts, and again after each reset |
| `.shutdown` | when the chip shuts down |
| `.pin` | when an end switch reads a pin: return its level if the pin is one the firmware makes itself, else -1 |
| `.homing` | when an end switch starts or stops homing |
| `.step` | when a stepper has made a step (its pins moved, its position counted), at `k->now` |
| `.triggered` | when an end switch has triggered its trsync, just before the trsync stops its steppers |
| `.seen` | when an input the family watches (`ks_pin_watch(k, pin, true)`, as an interrupt on its edges) changed level as the chip sees it - the board moved it, or another chip on a wire - at `k->now` (the board must tell: `ksim_pin_seen()`; the GD32F303's does) |
| `.free` | when the chip is no more (a newly flashed program's dictionary takes its place): free what the family's state owns beyond itself |

A family's hooks are called for every simulated chip, so each must first decide whether the
chip is one of its own (the Creator 5's family looks at the dictionary's constants).

## Checking a family

1. Add checks to `klipper_sim_test.c.inc` and run it; it needs no QEMU:
   `cc -DKLIPPER_SIM_TEST -x c -o t klipper_sim.c.inc -lm && ./t`
2. Record an emulated printer's chip lines and replay them into the simulated chip:
   `tools/simchip-replay.py TAP DICT`.
3. Prove the printer model, simulated against emulated on the same printer: homing, moves,
   probing and a mesh, a print. Only then add the model to `PROVEN` in
   `host/core/src/simchips.rs`.

## Trivial commands without C: a stubs file

Some commands need no behaviour: a setting the simulation has no use for, a status that is
always the same. These can be described in a JSON file placed next to the firmware file the
chip is simulated from, named `<firmware file>.stubs.json`:

```json
{
  "family": "a name, for the log",
  "commands": {
    "config_thing": "ack",
    "query_thing": {
      "respond": "thing_state",
      "values": { "oid": "$oid", "value": 7, "clock": "$clock", "data": "0a0b0c" }
    },
    "thing_status": { "respond": "thing_status", "in_shutdown": true }
  }
}
```

- `"ack"`: the command is accepted and nothing happens.
- `"respond"`: the command is answered with that response. Each field in `"values"` is a
  number, `"$name"` (the command's argument of that name; bytes for a bytes argument),
  `"$clock"` (the chip's clock) or a string of hexadecimal digits (bytes). A field left out
  is 0.
- `"in_shutdown": true`: the command is also accepted while the chip is shut down.
- A stub only fills a gap. A command that a family has a model of keeps that model.
- A mistake in the file stops the emulator at start with a message that says what is wrong.
  A stub that names a response the firmware does not have stops the chip when the command
  comes.

A stubs file holds only the names of commands, responses and fields, and may be kept in
the repository. Firmware files and their dictionaries may not.

Use a stub only when "nothing happens" or "always this answer" is true of the real firmware
as far as Klipper can tell. Anything with timing, state or an effect on the printer needs a
handler in a family file.

## When Klipper changes a command

Klipper sometimes changes a command's arguments or a response's fields from one version to the
next. A family then registers both forms. The engine binds each command of the firmware's own
dictionary to the entry with the same name and arguments, so a chip running an older build gets
the older model and a newer build the newer one, as the real firmware of each version behaves.
Two handlers can share the work; a response with two forms is two `KS_RESPONSE`s with the same
name, and each is bound only to its own form.

Klipper v0.14.0 changed these, and the simulated chips have both forms:

| v0.13 and older | v0.14 | Where |
|---|---|---|
| `query_analog_in ... rest_ticks min_value ...`, answered by `analog_in_state ... value=%hu` for each reading | `query_analog_in ... rest_ticks bytes_per_report min_value ...`, the readings two bytes each in `analog_in_state ... values=%*s`, sent when the next one would not fit in `bytes_per_report` | `klipper_sim.c.inc` |
| `i2c_write`, `i2c_read` (`i2c_read_response`); no acknowledge stops the chip | `i2c_transfer oid write read_len`, answered by `i2c_response oid i2c_bus_status response`; no acknowledge is status 3 and the chip goes on | `klipper_sim_ldc1612.c.inc` |

Seen on 2026-12-11: a generic CB1 printer with a simulated Octopus v1.1 running Klipper v0.14.0
(c9559fa) firmware and host: Klipper ready, G28, the heaters' thermistors read (23.9 and 24.0 °C),
`ACCELEROMETER_QUERY` and `DUMP_TMC` answered. Before, the chip stopped at configuration.

Not modelled yet from v0.14: `trigger_analog` (`config_trigger_analog`, `trigger_analog_*`, the
`*_attach_trigger_analog` commands, and the new `sos_filter` forms). It replaced
`ldc1612_setup_home` for an eddy probe's homing and is what mainline's load cell probes use. A
simulated chip whose printer.cfg uses one stops with an error that names the command. The
comparison was made against the dictionary of an Octopus v1.1 build of v0.14.0 and Klipper's own
sources of v0.13.0 and v0.14.0: everything else that differs is a command no family has ever
modelled (displays, thermocouples, SDIO, further sensors), not a changed form.
