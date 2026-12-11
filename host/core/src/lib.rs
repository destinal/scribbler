//! scribbler: emulated Creality printers. A printer is a directory: its eMMC image, the Klipper
//! configuration and microcontroller firmware taken from its firmware, and what was fitted to
//! it since (mods). Started, it is one emulator for the SoC's board and one for each
//! microcontroller, kept together by `runner`; everything else talks to those through the
//! sockets in the printer's run directory.

pub mod adb;
pub mod adbfiles;
pub mod adblink;
pub mod allwinner;
pub mod attach;
pub mod bedclear;
pub mod board;
pub mod bootimage;
pub mod buffers;
pub mod capture;
pub mod cfg;
pub mod cfs;
pub mod chipdebug;
pub mod chipsview;
pub mod composite;
pub mod crash;
pub mod detach;
pub mod developer;
pub mod disk;
pub mod diskimage;
pub mod doctor;
pub mod extlinux;
pub mod nano;
pub mod ocfs;
pub mod os_choice;
pub mod probes;
pub mod redact;
pub mod report;
pub mod units;
pub mod usb;
pub mod usbaccess;
pub mod usbhost;
pub mod webcam;
/// Making an empty ext4 file system (the `ext4fs` crate's).
pub use ext4fs::mkfs as ext4;
pub mod fat;
pub mod faults;
pub mod faults_io;
pub mod fdt;
pub mod fetch;
pub mod firmware;
pub mod first_start;
pub mod flashforge;
pub mod flashhist;
pub mod flashnote;
pub mod fsx;
pub mod generic;
pub mod hardware_mods;
pub mod hw;
pub mod ingenic;
pub mod jsonfmt;
/// Replaying an ext4 journal (the `ext4fs` crate's).
pub use ext4fs::jbd2;
pub mod kimage;
pub mod klippy_socket;
pub mod lan;
pub mod liveswap;
pub mod machine;
pub mod making;
pub mod mods;
pub mod moonraker;
pub mod motion;
pub mod nand;
pub mod parts;
pub mod paths;
pub mod plastic;
pub mod ports;
pub mod proto;
pub mod qmp;
pub mod recipe;
pub mod resonance;
pub mod rfb;
pub mod rpiboot;
pub mod runner;
pub mod serial_screen;
pub mod services;
pub mod shaper_ab;
pub mod shown;
pub mod simchips;
pub mod simdict;
pub mod snapmaker;
pub mod snapshot;
pub mod sound;
pub mod sovol;
pub mod term;
pub mod timing;
#[cfg(target_os = "macos")]
mod timing_macos;
pub mod tools;
pub mod tweaks;
pub mod ubifs;
pub mod ucl_host;
pub mod vib;
