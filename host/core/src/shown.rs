//! The temperatures the printer itself shows, beside the simulator's own.
//!
//! The simulator's status ("printer": "hotend", "bed", "chamber", "heaters") has the physical
//! temperatures at the thermistors. What the printer's screen, Klipper, Mainsail and Creality Print
//! show is Klipper's reading of those thermistors, and the two differ where the firmware reads a
//! thermistor through a table of its own: Creality's adc_temp_list -> actual_temp_list (the SPARKX
//! i7's bed: "60" is the thermistor at 71.7 C), or a [thermistor] curve that is not the one the
//! simulator answers with (the i7's hot end after its first start). The status's "printer.shown"
//! has the printer's figures, from one of two places ("from"):
//! - "klipper": Klipper's own, asked through Moonraker (`from_klipper`), where Moonraker answers;
//! - "configuration": worked out from the printer's configuration as the last start read it
//!   (`Readings::shown`): the simulator's answer on the converter, read back by Klipper's curve for
//!   the configured sensor_type and pull-up, then through Creality's table where temp_offset_flag is
//!   set (klippy/extras/adc_temperature.py of Creality's firmware: the same code in F009, F022,
//!   F027, F030 and the Hi's). Where the printer has no Moonraker (the stock K1 family, the KE, the
//!   CR-10 SE) or it does not answer yet. Without Klipper's lag behind a heater that climbs.
//!
//! A heater whose sensor is of no kind known here (a PT1000, a thermocouple ...) has no figure.

use crate::cfg::{self, Config, Section};
use serde_json::{json, Map, Value};

/// Steinhart-Hart coefficients through three (degrees, ohms) points, as Klipper's thermistor.py and
/// the simulator (printer_boards.c thermistor_coefficients) make them: where no such curve passes
/// through them, the curve of one constant (beta) through the first and the last.
fn coefficients(p: [[f64; 2]; 3]) -> [f64; 3] {
    let it: Vec<f64> = p.iter().map(|q| 1.0 / (q[0] + 273.15)).collect();
    let l: Vec<f64> = p.iter().map(|q| q[1].ln()).collect();
    let l3: Vec<f64> = l.iter().map(|v| v * v * v).collect();
    let c3 = ((it[0] - it[1]) - (it[0] - it[2]) * (l[0] - l[1]) / (l[0] - l[2]))
        / ((l3[0] - l3[1]) - (l3[0] - l3[2]) * (l[0] - l[1]) / (l[0] - l[2]));
    if c3 <= 0.0 {
        let c2 = (it[0] - it[2]) / (l[0] - l[2]);
        return [it[0] - c2 * l[0], c2, 0.0];
    }
    let c2 = ((it[0] - it[1]) - c3 * (l3[0] - l3[1])) / (l[0] - l[1]);
    [it[0] - c2 * l[0] - c3 * l3[0], c2, c3]
}

fn ohms(c: &[f64; 3], temp: f64) -> f64 {
    if c[2] == 0.0 {
        return ((1.0 / (temp + 273.15) - c[0]) / c[1]).exp();
    }
    let y = (c[0] - 1.0 / (temp + 273.15)) / (2.0 * c[2]);
    let x = ((c[1] / (3.0 * c[2])).powi(3) + y * y).sqrt();
    ((x - y).cbrt() - (x + y).cbrt()).exp()
}

fn degrees(c: &[f64; 3], ohms: f64) -> f64 {
    let l = ohms.ln();
    1.0 / (c[0] + c[1] * l + c[2] * l * l * l) - 273.15
}

/// How the simulator answers a thermistor: its curve and the pull-up it is read against.
#[derive(Clone, Debug, PartialEq)]
pub struct Answer {
    curve: [f64; 3],
    pullup: f64,
}

impl Answer {
    /// The simulator's own thermistor (printer_boards.c thermistor_adc): an EPCOS 100K B57560G104F,
    /// as Klipper has it, against 4.7 kOhm.
    pub fn built_in() -> Answer {
        Answer { curve: coefficients([[25.0, 100000.0], [150.0, 1641.9], [250.0, 226.15]]), pullup: 4700.0 }
    }

    /// A description's thermistor ({"points": [[degrees, ohms] x 3], "pullup"}: "thermistor_tables",
    /// a further heater's "sensor"); the built-in one where it has none.
    pub fn of(table: &Value) -> Answer {
        let points: Vec<[f64; 2]> =
            table["points"].as_array().into_iter().flatten().filter_map(|p| Some([p[0].as_f64()?, p[1].as_f64()?])).collect();
        match (points.as_slice(), table["pullup"].as_f64()) {
            ([a, b, c], Some(pullup)) if pullup > 0.0 && [a, b, c].iter().all(|p| p[1] > 0.0) => {
                Answer { curve: coefficients([*a, *b, *c]), pullup }
            }
            _ => Answer::built_in(),
        }
    }

    /// The share of the converter's full scale it reads at `temp`: the simulator's 12-bit reading.
    fn reading(&self, temp: f64) -> f64 {
        let r = ohms(&self.curve, temp);
        (4095.0 * r / (self.pullup + r) + 0.5).floor() / 4095.0
    }
}

/// How Klipper reads a thermistor ([extruder], [heater_bed], [heater_generic NAME],
/// [temperature_sensor NAME]): its sensor_type's curve, the pull-up and inline resistor, and
/// Creality's table (adc_temp_list -> actual_temp_list) where temp_offset_flag is set.
#[derive(Clone, Debug, PartialEq)]
pub struct Reading {
    curve: [f64; 3],
    pullup: f64,
    inline: f64,
    table: Option<([f64; 6], [f64; 6])>,
}

/// A thermistor's three points by its sensor_type: one of Klipper's own (`cfg::KLIPPER_THERMISTORS`,
/// one point and a beta made into three on its curve) or a [thermistor NAME] of the configuration.
fn sensor_points(c: &Config, kind: &str) -> Option<[[f64; 2]; 3]> {
    let beta_points = |t0: f64, r0: f64, beta: f64| {
        let at = |t: f64| [t, r0 * (beta * (1.0 / (t + 273.15) - 1.0 / (t0 + 273.15))).exp()];
        [at(t0), at(t0 + 75.0), at(t0 + 175.0)]
    };
    let kind = kind.trim();
    if let Some((_, v)) = cfg::KLIPPER_THERMISTORS.iter().find(|(n, _)| n.eq_ignore_ascii_case(kind)) {
        return Some(if v[3] == 0.0 { beta_points(v[0], v[1], v[2]) } else { [[v[0], v[1]], [v[2], v[3]], [v[4], v[5]]] });
    }
    let t = c.get(&format!("thermistor {kind}"))?;
    let f = |k: &str| t.get(k).and_then(|v| v.trim().parse::<f64>().ok());
    let (t1, r1) = (f("temperature1")?, f("resistance1")?);
    if let Some(beta) = f("beta") {
        return Some(beta_points(t1, r1, beta));
    }
    Some([[t1, r1], [f("temperature2")?, f("resistance2")?], [f("temperature3")?, f("resistance3")?]])
}

impl Reading {
    /// The section's reading, where its sensor_type is a thermistor known here.
    pub fn of(c: &Config, section: &Section) -> Option<Reading> {
        let points = sensor_points(c, section.get("sensor_type")?)?;
        if points.iter().any(|p| p[1] <= 0.0) {
            return None;
        }
        let num = |k: &str, or: f64| section.get(k).and_then(|v| v.trim().parse::<f64>().ok()).unwrap_or(or);
        let list = |k: &str| -> Option<[f64; 6]> {
            let v: Vec<f64> = section.get(k)?.split(',').map(|x| x.trim().parse::<f64>().ok()).collect::<Option<_>>()?;
            v.try_into().ok()
        };
        // (Klipper's getboolean: true, yes, on or 1, in any case)
        let flag =
            section.get("temp_offset_flag").is_some_and(|v| ["true", "yes", "on", "1"].contains(&v.trim().to_ascii_lowercase().as_str()));
        let table = if flag {
            // Creality's defaults where the lists are not given
            let default = [25.0, 100.0, 180.0, 200.0, 220.0, 300.0];
            let (adc, actual) = (
                section.get("adc_temp_list").map(|_| list("adc_temp_list")).unwrap_or(Some(default)),
                section.get("actual_temp_list").map(|_| list("actual_temp_list")).unwrap_or(Some(default)),
            );
            Some((adc?, actual?))
        } else {
            None
        };
        Some(Reading { curve: coefficients(points), pullup: num("pullup_resistor", 4700.0), inline: num("inline_resistor", 0.0), table })
    }

    /// What Klipper makes of the converter's share `adc` (thermistor.py calc_temp, then Creality's
    /// adc_temperature.py adc_callback).
    fn degrees(&self, adc: f64) -> f64 {
        let adc = adc.clamp(0.00001, 0.99999);
        let t = degrees(&self.curve, self.pullup * adc / (1.0 - adc) - self.inline);
        let Some((at, actual)) = &self.table else { return t };
        // below the first point: as read; from the fifth on: on the last stretch, beyond the end too
        // (at the first point itself Creality's code has no answer: taken as read)
        if t <= at[0] {
            return t;
        }
        let i = (1..5).filter(|&i| t >= at[i]).last().unwrap_or(0);
        (t - at[i]) * (actual[i + 1] - actual[i]) / (at[i + 1] - at[i]) + actual[i]
    }

    /// What the printer shows for a thermistor at `temp` that the simulator answers as `answer`.
    pub fn shows(&self, answer: &Answer, temp: f64) -> f64 {
        self.degrees(answer.reading(temp))
    }
}

/// The printer's sensors as the simulator answers them and Klipper reads them, from its
/// configuration and its description (printer.json): `shown` works out what the printer shows.
#[derive(Clone, Debug, Default, PartialEq)]
pub struct Readings {
    hotend: Option<(Answer, Reading)>,
    bed: Option<(Answer, Reading)>,
    chamber: Option<(Answer, Reading)>,
    heaters: Vec<(String, Answer, Reading)>,
}

impl Readings {
    /// `c`: the printer's configuration; `desc`: its description - the hot end's and the bed's
    /// "thermistor_tables", the further "heaters" (each with its "section" and its "sensor") and the
    /// "chamber"'s input, as `cfg` made them from the same configuration.
    pub fn of(c: &Config, desc: &Value) -> Readings {
        let pair = |section: &str, answer: Answer| Some((answer, Reading::of(c, c.get(section)?)?));
        let mut r = Readings {
            hotend: pair("extruder", Answer::of(&desc["thermistor_tables"]["hotend"])),
            bed: pair("heater_bed", Answer::of(&desc["thermistor_tables"]["bed"])),
            ..Readings::default()
        };
        // the chamber's air: what `cfg` gives the simulator as the chamber's input, the first
        // [temperature_sensor ...chamber...] - read on the built-in curve - else a chamber heater's sensor
        r.chamber =
            c.keys().find(|n| n.starts_with("temperature_sensor ") && n.contains("chamber")).and_then(|n| pair(n, Answer::built_in()));
        let chamber_in = (desc["chamber"]["mcu"].as_i64(), desc["chamber"]["channel"].as_i64());
        for h in desc["heaters"].as_array().into_iter().flatten() {
            let (Some(name), Some(section)) = (h["name"].as_str(), h["section"].as_str()) else { continue };
            // (a chamber heater whose sensor is the chamber's own input is answered on the built-in curve)
            let shared =
                h["role"] == "chamber" && chamber_in.0.is_some() && (h["adc_mcu"].as_i64(), h["adc_channel"].as_i64()) == chamber_in;
            if let Some((answer, reading)) = pair(section, if shared { Answer::built_in() } else { Answer::of(&h["sensor"]) }) {
                if r.chamber.is_none() && h["role"] == "chamber" {
                    r.chamber = Some((answer.clone(), reading.clone()));
                }
                r.heaters.push((name.to_string(), answer, reading));
            }
        }
        r
    }

    /// {"from": "configuration", "hotend", "bed", "chamber", "heaters": [{name, temp}]} for the
    /// simulator's `printer` (its status), each where both have it.
    pub fn shown(&self, printer: &Value) -> Value {
        let round = |t: f64| json!((t * 100.0).round() / 100.0);
        let mut o = json!({"from": "configuration"});
        for (key, pair) in [("hotend", &self.hotend), ("bed", &self.bed), ("chamber", &self.chamber)] {
            if let (Some((answer, reading)), Some(t)) = (pair, printer[key].as_f64()) {
                o[key] = round(reading.shows(answer, t));
            }
        }
        let heaters: Vec<Value> = printer["heaters"]
            .as_array()
            .into_iter()
            .flatten()
            .filter_map(|h| {
                let (name, t) = (h["name"].as_str()?, h["temp"].as_f64()?);
                let (_, answer, reading) = self.heaters.iter().find(|(n, _, _)| n == name)?;
                Some(json!({"name": name, "temp": round(reading.shows(answer, t))}))
            })
            .collect();
        if !heaters.is_empty() {
            o["heaters"] = json!(heaters);
        }
        o
    }
}

/// The same from Klipper's own readings (`Moonraker::temperatures`: {Klipper's object name: degrees},
/// in its configuration's order): {"from": "klipper", "hotend", "bed", "chamber", "heaters"}, each
/// only where Klipper has the object - "extruder", "heater_bed", the chamber's first
/// [temperature_sensor ...chamber...] (the one `cfg` gives the simulator), else its chamber heater;
/// [heater_generic NAME] or [heater_chamber NAME] for each of the simulator's further heaters.
pub fn from_klipper(klipper: &Map<String, Value>, printer: &Value) -> Value {
    let round = |v: &Value| v.as_f64().map(|t| json!((t * 100.0).round() / 100.0));
    let mut o = json!({"from": "klipper"});
    for (key, object) in [("hotend", "extruder"), ("bed", "heater_bed")] {
        if let Some(t) = klipper.get(object).and_then(round) {
            o[key] = t;
        }
    }
    let heater_of = |name: &str| {
        [format!("heater_generic {name}"), format!("heater_chamber {name}"), name.to_string()].into_iter().find(|n| klipper.contains_key(n))
    };
    if printer["chamber"].is_number() {
        let sensor = klipper.keys().find(|n| n.starts_with("temperature_sensor ") && n.contains("chamber")).cloned();
        let heater = || {
            printer["heaters"]
                .as_array()?
                .iter()
                .filter_map(|h| h["name"].as_str())
                .filter(|n| n.to_ascii_lowercase().contains("chamber") || *n == "heater_chamber")
                .find_map(heater_of)
        };
        if let Some(t) = sensor.or_else(heater).and_then(|n| round(&klipper[&n])) {
            o["chamber"] = t;
        }
    }
    let heaters: Vec<Value> = printer["heaters"]
        .as_array()
        .into_iter()
        .flatten()
        .filter_map(|h| {
            let name = h["name"].as_str()?;
            Some(json!({"name": name, "temp": round(&klipper[&heater_of(name)?])?}))
        })
        .collect();
    if !heaters.is_empty() {
        o["heaters"] = json!(heaters);
    }
    o
}

#[cfg(test)]
mod tests {
    use super::*;
    use std::path::Path;

    fn config(text: &str) -> Config {
        cfg::parse(text, Path::new("."))
    }

    // the SPARKX i7's [heater_bed] and, after its first start, its hot end's own table (F022)
    const I7: &str = "[thermistor my_thermistor]\ntemperature1: 25\nresistance1: 100000\ntemperature2: 150\nresistance2: 1296.7\n\
                      temperature3: 250\nresistance3: 192.73\n\n[extruder]\nheater_pin:nozzle_mcu:PB8\nsensor_type: my_thermistor\n\
                      sensor_pin:nozzle_mcu:PA0#PC5\n\n[heater_bed]\nheater_pin: PC8\nsensor_type: EPCOS 100K B57560G104F\nsensor_pin: PC4\n\
                      temp_offset_flag:True\nadc_temp_list:  25,40,55,80,100,110\nactual_temp_list: 25,38,50,65,80,110\n";

    #[test]
    fn the_i7s_bed_shows_60_with_the_thermistor_at_71_7() {
        let r = Readings::of(&config(I7), &json!({}));
        let bed = r.bed.as_ref().unwrap();
        // Creality's table: 55 -> 50, 80 -> 65; the thermistor at 71.67 is "60" (within the converter's step)
        assert!((bed.1.shows(&bed.0, 71.667) - 60.0).abs() < 0.1, "{}", bed.1.shows(&bed.0, 71.667));
        // below the table's first point: as read; on its stretches; past its end the last stretch goes on
        for (thermistor, shown) in [(20.0, 20.0), (40.0, 38.0), (100.0, 80.0), (110.0, 110.0), (115.0, 125.0)] {
            assert!((bed.1.shows(&bed.0, thermistor) - shown).abs() < 0.15, "{thermistor}: {}", bed.1.shows(&bed.0, thermistor));
        }
        // the hot end: a curve of its own, read from the simulator's EPCOS answer (cooler than the thermistor when hot)
        let hot = r.hotend.as_ref().unwrap();
        assert!((hot.1.shows(&hot.0, 25.0) - 25.0).abs() < 0.2);
        let at220 = hot.1.shows(&hot.0, 220.0);
        assert!(at220 < 215.0 && at220 > 200.0, "{at220}");
        let shown = r.shown(&json!({"hotend": 25.0, "bed": 71.667}));
        assert_eq!((shown["from"].as_str(), shown["bed"].as_f64().map(f64::round)), (Some("configuration"), Some(60.0)));
    }

    #[test]
    fn a_standard_thermistor_shows_what_it_is_at() {
        // the K1C's: EPCOS on both, no table - what the simulator answers with; and a Generic 3950 bed
        let c = config(
            "[extruder]\nsensor_type: EPCOS 100K B57560G104F\nsensor_pin: PA1\n[heater_bed]\nsensor_type: EPCOS 100K B57560G104F\n\
                        sensor_pin: PA0\n[heater_generic dryer]\nsensor_type: Generic 3950\nsensor_pin: PA3\npullup_resistor: 10000\n\
                        [temperature_sensor mcu_temp]\nsensor_type: temperature_mcu\n",
        );
        let desc = json!({"heaters": [{"name": "dryer", "section": "heater_generic dryer", "role": "body",
                                       "sensor": {"points": [[25.0, 100000.0], [150.0, 1770.0], [250.0, 230.0]], "pullup": 10000.0}}]});
        let r = Readings::of(&c, &desc);
        for t in [20.0, 60.0, 100.0, 220.0, 300.0] {
            let s = r.shown(&json!({"hotend": t, "bed": t, "heaters": [{"name": "dryer", "temp": t}]}));
            for v in [&s["hotend"], &s["bed"], &s["heaters"][0]["temp"]] {
                assert!((v.as_f64().unwrap() - t).abs() < 0.6, "{t}: {s}");
            }
        }
        // a sensor of no kind known here: no figure; no chamber where the simulator has none
        let r = Readings::of(&config("[extruder]\nsensor_type: PT1000\n[heater_bed]\nsensor_type: EPCOS 100K B57560G104F\n"), &json!({}));
        assert_eq!(r.shown(&json!({"hotend": 200.0, "bed": 60.0, "chamber": 30.0})).get("hotend"), None);
        assert!(r.shown(&json!({"bed": 60.0})).get("chamber").is_none());
    }

    #[test]
    fn creality_table_without_its_lists_and_a_beta() {
        // temp_offset_flag alone: Creality's default lists (25,100,180,200,220,300 both ways) - as read
        let c = config("[heater_bed]\nsensor_type: NTC 100K beta 3950\nsensor_pin: PA0\ntemp_offset_flag: true\n");
        let r = Readings::of(&c, &json!({}));
        let bed = r.bed.as_ref().unwrap();
        assert!(bed.1.table.is_some());
        // a beta 3950 against the simulator's EPCOS: not what the thermistor is at, but near it at room
        assert!((bed.1.shows(&bed.0, 25.0) - 25.0).abs() < 0.3);
        // a list that is not six figures: Klipper would refuse it - no figure
        let c = config("[heater_bed]\nsensor_type: EPCOS 100K B57560G104F\ntemp_offset_flag: True\nadc_temp_list: 25,40\n");
        assert!(Readings::of(&c, &json!({})).bed.is_none());
    }

    #[test]
    fn what_the_printer_shows_from_klipper() {
        let map = |v: Value| v.as_object().unwrap().clone();
        let i7 = map(json!({"extruder": 24.123456, "heater_bed": 58.7049, "temperature_sensor mcu_temp": 41.0}));
        assert_eq!(from_klipper(&i7, &json!({"hotend": 26.0, "bed": 69.5})), json!({"from": "klipper", "hotend": 24.12, "bed": 58.7}));
        // no chamber where the simulator has none, though Klipper has a sensor of that name
        let k2 = map(
            json!({"extruder": 200.0, "heater_bed": 60.0, "heater_generic chamber_heater": 45.0, "temperature_sensor chamber_temp": 44.5}),
        );
        assert!(from_klipper(&k2, &json!({"hotend": 200.0, "bed": 60.0})).get("chamber").is_none());
        // the chamber: its [temperature_sensor ...chamber...]; each further heater by its section
        let sim = json!({"hotend": 200.0, "bed": 60.0, "heaters": [{"name": "chamber_heater", "temp": 45.2}], "chamber": 44.9});
        assert_eq!(
            from_klipper(&k2, &sim),
            json!({"from": "klipper", "hotend": 200.0, "bed": 60.0, "chamber": 44.5,
                                                   "heaters": [{"name": "chamber_heater", "temp": 45.0}]})
        );
        // no chamber sensor: the chamber heater's own reads the chamber's air; [heater_chamber] by its bare name
        let c5 = map(json!({"extruder": 30.0, "heater_chamber": 33.0}));
        let sim = json!({"heaters": [{"name": "heater_chamber", "temp": 33.1}], "chamber": 33.1});
        assert_eq!(
            from_klipper(&c5, &sim),
            json!({"from": "klipper", "hotend": 30.0, "chamber": 33.0, "heaters": [{"name": "heater_chamber", "temp": 33.0}]})
        );
        assert_eq!(from_klipper(&map(json!({})), &json!({"hotend": 20.0, "bed": 20.0})), json!({"from": "klipper"}));
    }
}
