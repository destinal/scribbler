/*
 * The families of firmware a simulated chip (klipper_sim.c.inc) can stand in for: each file
 * registers its commands and responses with KSIM_REGISTER(); a new family is a file of its
 * own, a line here to include it and a line in the list.  docs/simulated-chip-families.md
 * says how one is written.
 *
 * The list's order is the order a command is looked up in: a later family's entry for a
 * command is taken only if no earlier family has that command with the same arguments.
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#include "klipper_sim_devices.c.inc"    /* Klipper: the drivers' serial lines, SPI, the ADXL345, buttons, counters, light strips */
#include "klipper_sim_canbus.c.inc"     /* Klipper: what a chip on CAN is asked */
#include "klipper_sim_creality.c.inc"   /* Creality: the fan check */
#include "klipper_sim_prtouch.c.inc"    /* Creality: the nozzle-pressure probe (prtouch_v2, its analogue form, prtouch_v3) */
#include "klipper_sim_kalico.c.inc"     /* Kalico: its load cell probe, its names for Klipper's commands */
#include "klipper_sim_crhx711s.c.inc"   /* Creality: its own hx711s (the Ender-5 Max's leveling board) */
#include "klipper_sim_crdirzctl.c.inc"  /* Creality: its own dirzctl, Z stepped by the chip (the Ender-5 Max's mainboard) */
#include "klipper_sim_lis2dw.c.inc"     /* Klipper: the LIS2DW12 as its first firmware reads it (the Hi, the K2 family) */
#include "klipper_sim_c5.c.inc"         /* FlashForge: the Creator 5's chips */
#include "klipper_sim_ldc1612.c.inc"    /* Klipper: I2C and the LDC1612 (the BTT Eddy) */
#include "klipper_sim_snapmaker.c.inc"  /* Snapmaker: the U1's coil, power-loss watch, its forms of Klipper's commands */
#include "klipper_sim_zalign.c.inc"     /* Creality, the Hi and the K2 family: z_align, ioRemap, query_gpio_status */
#include "klipper_sim_apax.c.inc"       /* Creality, the same: the pressure sensor's stream (prtouch_apax) */
#include "klipper_sim_transparent.c.inc" /* Creality, the K2 family: the pass-through to the extruder's closed-loop drive */
#include "klipper_sim_moveq.c.inc"      /* Creality, the i7's generation: the move queue's use, told to Klipper (get_move_queue_status) */
#include "klipper_sim_limitpos.c.inc"   /* Creality, the i7's generation: a motor stepped by the chip until a pin changes (limit_pos_detect) */
#include "klipper_sim_k3.c.inc"         /* Creality, the K3's mainboard (GD32H737, mclib): its motors' stall flags, IMU homing */
#include "klipper_sim_k3noz.c.inc"      /* Creality, the K3's tool head (GD32F303): its LSM6DSOE, the recording of an IMU homing */
#include "klipper_sim_oams.c.inc"        /* OpenAMS: an AMS behind a Cortex Bridge (contract C1), each a chip of its own (cortex_bridge.c.inc) */

static KsFamily *const ks_families[] = {
    &ks_family_klipper,                 /* klipper_sim.c.inc itself: what is timed to the clock */
    &ks_family_devices,
    &ks_family_canbus,
    &ks_family_creality,
    &ks_family_prtouch,
    &ks_family_kalico,
    &ks_family_crhx711s,
    &ks_family_crdirzctl,
    &ks_family_prtouch3,
    &ks_family_c5,
    &ks_family_lis2dw,                  /* (after the Creator 5's: a bare "config_lis2dw" in a test means that family's) */
    &ks_family_ldc1612,
    &ks_family_snapmaker,
    &ks_family_zalign,
    &ks_family_apax,
    &ks_family_transparent,
    &ks_family_moveq,
    &ks_family_limitpos,
    &ks_family_k3,                      /* (after the Creator 5's: its mclib_* commands and their oids are shared) */
    &ks_family_k3noz,
    &ks_family_oams,
};
#define KS_NFAMILIES    ((int)(sizeof(ks_families) / sizeof(ks_families[0])))

/* (KSim keeps a place for each family's state of a chip: raise KS_FAMILIES_MAX when the list outgrows it) */
typedef char KsFamiliesFit[KS_NFAMILIES <= KS_FAMILIES_MAX ? 1 : -1];
