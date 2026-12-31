//! INI configuration loader with live mtime reload and optional environment variable overrides.

use std::env;
use std::fs;
use std::path::{Path, PathBuf};
use std::time::SystemTime;

#[derive(Clone, Debug, PartialEq, Eq)]
pub struct Config {
    pub enabled: bool,
    pub debug_log: bool,
    pub only_when_inside_vehicle: bool,
    pub auto_enter_vehicle_on_call: bool,
    pub stay_in_vehicle_during_repair: bool,
}

impl Default for Config {
    fn default() -> Self {
        Self {
            enabled: true,
            debug_log: false,
            only_when_inside_vehicle: true,
            auto_enter_vehicle_on_call: true,
            stay_in_vehicle_during_repair: true,
        }
    }
}

pub const DEFAULT_INI: &str = "\
; Better Scooter Bros Configuration (Universal Linux)

[General]
Enabled=true
DebugLog=false

[VehicleBehavior]
; Only keep or warp the player into a vehicle when already inside one when calling Scooter Bros
OnlyWhenInsideVehicle=true
; Automatically enter the newly delivered vehicle when calling Scooter Bros
AutoEnterVehicleOnCall=true
; Prevent the character from being forced out of the car when fixing it from inside
StayInVehicleDuringRepair=true
";

fn parse_bool(raw: &str, fallback: bool) -> bool {
    match raw.trim().to_ascii_lowercase().as_str() {
        "true" | "1" | "yes" | "on" => true,
        "false" | "0" | "no" | "off" => false,
        _ => fallback,
    }
}

impl Config {
    pub fn parse_ini(text: &str) -> Self {
        let mut cfg = Self::default();
        for raw_line in text.lines() {
            let line = raw_line.trim();
            if line.is_empty()
                || line.starts_with(';')
                || line.starts_with('#')
                || line.starts_with('[')
            {
                continue;
            }
            let Some((key, val)) = line.split_once('=') else {
                continue;
            };
            match key.trim().to_ascii_lowercase().as_str() {
                "enabled" => cfg.enabled = parse_bool(val, cfg.enabled),
                "debuglog" => cfg.debug_log = parse_bool(val, cfg.debug_log),
                "onlywheninsidevehicle" => {
                    cfg.only_when_inside_vehicle = parse_bool(val, cfg.only_when_inside_vehicle);
                }
                "autoentervehicleoncall" => {
                    cfg.auto_enter_vehicle_on_call =
                        parse_bool(val, cfg.auto_enter_vehicle_on_call);
                }
                "stayinvehicleduringrepair" => {
                    cfg.stay_in_vehicle_during_repair =
                        parse_bool(val, cfg.stay_in_vehicle_during_repair);
                }
                _ => {}
            }
        }
        cfg
    }

    pub fn apply_env_overrides(&mut self) {
        if let Ok(v) = env::var("BSB_ENABLED") {
            self.enabled = parse_bool(&v, self.enabled);
        }
        if let Ok(v) = env::var("BSB_DEBUG") {
            self.debug_log = parse_bool(&v, self.debug_log);
        }
        if let Ok(v) = env::var("BSB_ONLY_WHEN_INSIDE") {
            self.only_when_inside_vehicle = parse_bool(&v, self.only_when_inside_vehicle);
        }
        if let Ok(v) = env::var("BSB_AUTO_ENTER") {
            self.auto_enter_vehicle_on_call = parse_bool(&v, self.auto_enter_vehicle_on_call);
        }
        if let Ok(v) = env::var("BSB_STAY_IN_VEHICLE") {
            self.stay_in_vehicle_during_repair = parse_bool(&v, self.stay_in_vehicle_during_repair);
        }
    }

    pub fn load_or_create(path: &Path) -> (Self, Option<SystemTime>) {
        if !path.exists() {
            if let Some(parent) = path.parent() {
                let _ = fs::create_dir_all(parent);
            }
            let _ = fs::write(path, DEFAULT_INI);
        }
        let mtime = fs::metadata(path).ok().and_then(|m| m.modified().ok());
        let mut cfg = fs::read_to_string(path)
            .map(|text| Self::parse_ini(&text))
            .unwrap_or_default();
        cfg.apply_env_overrides();
        (cfg, mtime)
    }
}

pub fn resolve_ini_path(module_dir: Option<&Path>) -> PathBuf {
    if let Ok(custom) = env::var("BETTER_SCOOTER_BROS_INI")
        && !custom.trim().is_empty()
    {
        return PathBuf::from(custom);
    }

    if let Some(dir) = module_dir {
        let beside = dir.join("BetterScooterBros.ini");
        if beside.exists() {
            return beside;
        }
    }

    if let Ok(cwd) = env::current_dir() {
        let in_cwd = cwd.join("BetterScooterBros.ini");
        if in_cwd.exists() {
            return in_cwd;
        }
    }

    if let Some(xdg) = config_dir() {
        let in_xdg = xdg.join("BetterScooterBros.ini");
        if in_xdg.exists() {
            return in_xdg;
        }
    }

    if let Some(dir) = module_dir {
        return dir.join("BetterScooterBros.ini");
    }

    config_dir()
        .unwrap_or_else(|| PathBuf::from("."))
        .join("BetterScooterBros.ini")
}

fn config_dir() -> Option<PathBuf> {
    if let Ok(xdg) = env::var("XDG_CONFIG_HOME")
        && !xdg.is_empty()
    {
        return Some(PathBuf::from(xdg).join("better-scooter-bros"));
    }
    env::var("HOME")
        .ok()
        .filter(|h| !h.is_empty())
        .map(|h| PathBuf::from(h).join(".config").join("better-scooter-bros"))
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn parses_default_ini() {
        let cfg = Config::parse_ini(DEFAULT_INI);
        assert_eq!(cfg, Config::default());
    }

    #[test]
    fn parses_custom_values_case_insensitively() {
        let text = "\
            ; comment\n\
            [General]\n\
            enabled = yes\n\
            debuglog = 1\n\
            [VehicleBehavior]\n\
            AutoEnterVehicleOnCall = false\n\
            StayInVehicleDuringRepair = ON\n\
            OnlyWhenInsideVehicle = 0\n";
        let cfg = Config::parse_ini(text);
        assert!(cfg.enabled);
        assert!(cfg.debug_log);
        assert!(!cfg.auto_enter_vehicle_on_call);
        assert!(cfg.stay_in_vehicle_during_repair);
        assert!(!cfg.only_when_inside_vehicle);
    }
}
