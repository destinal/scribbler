/*
 * The faults' hooks in printer_boards.c (F3; the code: printer_faults.c.inc, the rules: fault_rules.h).
 * Included once, after the World and the board's types.
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#ifndef PRINTER_FAULTS_H
#define PRINTER_FAULTS_H

/* a thermistor's reading with the faults on it (slot: heater_slot(); table: read on its own curve and pull-up) */
static unsigned faults_adc(BoardState *s, int slot, Heater *h, unsigned raw, bool table);
/* the share of a heater's power that heats now (pin_on: its pin has it on) */
static double faults_heater_share(BoardState *s, int slot, bool pin_on);
/* an end switch: -1 as the carriage says, 0 never pressed, 1 pressed */
static int faults_stop(BoardState *s, int axis);
/* a driver's DIAG line (sensorless homing): the same */
static int faults_diag(BoardState *s, Driver *d);
/* a probe's "triggered", with the faults (switch, CR-Touch) */
static bool faults_probe_hit(BoardState *s, bool hit);
/* the nozzle's height as a strain gauge feels it */
static double faults_probe_height(BoardState *s, double height);
/* a fan held still */
static bool faults_fan_held(BoardState *s, int fan);
/* the filament switches' "nothing in it" bits, with the faults */
static int32_t faults_filament_bits(BoardState *s);
/* a microstep of an axis that does not reach the carriage, the bed or the filament: true */
static bool faults_step_lost(BoardState *s, int axis, bool up);
/* Z stepped: armed rules for a height */
static void faults_z(BoardState *s);
/* the World's rules changed: look again (from board_look()) */
static void faults_look(BoardState *s);
/* the control words "faultN=..." and "faults=clear": 0 not one of them, 1 done, -1 refused (errp) */
static int faults_control(BoardState *s, const char *word, const char *v, Error **errp);
/* the status's "faults" */
static void faults_status(BoardState *s, GString *o);

#endif
