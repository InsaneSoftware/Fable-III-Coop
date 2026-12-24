//! ReShade (post-processing add-on) kept in `my_new_launcher\reshade\`.
//!
//! Our `xlive.dll` loads `ReShade32.dll` from there when `F3L_PRELOAD` names it, and
//! `RESHADE_BASE_PATH_OVERRIDE` makes ReShade keep its settings, log, cache and screenshots
//! in that same folder, so nothing lands in the game folder.

use std::path::{Path, PathBuf};

pub fn dir(home: &Path) -> PathBuf {
    home.join("reshade")
}

pub fn dll(home: &Path) -> PathBuf {
    dir(home).join("ReShade32.dll")
}

pub fn installed(home: &Path) -> bool {
    dll(home).is_file() && dir(home).join("Shaders").is_dir()
}

/// One switchable effect: label, technique as ReShade names it, and its settings block.
pub struct Effect {
    pub label: &'static str,
    /// Lower-case name for summaries.
    pub short: &'static str,
    pub hint: &'static str,
    pub technique: &'static str,
    pub settings: &'static str,
}

pub const EFFECTS: [Effect; 3] = [
    Effect {
        label: "Smooth edges (SMAA)",
        short: "smooth edges",
        hint: "Anti-aliasing; the game has none of its own.",
        technique: "SMAA@SMAA.fx",
        settings: "[SMAA.fx]\nEdgeDetectionType=1\nEdgeDetectionThreshold=0.100000\nMaxSearchSteps=98\nMaxSearchStepsDiagonal=16\nCornerRounding=25\n",
    },
    Effect {
        label: "Sharpen (CAS)",
        short: "sharpen",
        hint: "Brings back detail lost to the game's soft image.",
        technique: "ContrastAdaptiveSharpen@CAS.fx",
        settings: "[CAS.fx]\nContrast=0.000000\nSharpening=0.800000\n",
    },
    Effect {
        label: "Richer colours (Vibrance)",
        short: "richer colours",
        hint: "Lifts muted colours without oversaturating the rest.",
        technique: "Vibrance@Vibrance.fx",
        settings: "[Vibrance.fx]\nVibrance=0.200000\nVibranceRGBBalance=1.000000,1.000000,1.000000\n",
    },
];

/// Writes the preset for the chosen effects, and a first `ReShade.ini` if there is none.
/// An existing `ReShade.ini` is left alone: ReShade keeps its own settings in it.
pub fn prepare(home: &Path, enabled: &[bool; 3]) -> Result<(), String> {
    let dir = dir(home);
    let chosen: Vec<&Effect> = EFFECTS.iter().zip(enabled).filter(|(_, on)| **on).map(|(e, _)| e).collect();
    let techniques: Vec<&str> = chosen.iter().map(|e| e.technique).collect();
    let mut preset = format!("Techniques={0}\nTechniqueSorting={0}\nPreprocessorDefinitions=\n\n", techniques.join(","));
    for e in &chosen {
        preset.push_str(e.settings);
        preset.push('\n');
    }
    std::fs::write(dir.join("Launcher.ini"), preset).map_err(|e| format!("Could not write the ReShade preset: {e}"))?;

    let ini = dir.join("ReShade.ini");
    if !ini.exists() {
        let text = "[GENERAL]\nEffectSearchPaths=.\\Shaders\\**\nTextureSearchPaths=.\\Textures\\**\nPresetPath=.\\Launcher.ini\nIntermediateCachePath=.\\cache\nNoReloadOnInit=0\n\n[OVERLAY]\nTutorialProgress=4\n\n[SCREENSHOT]\nSavePath=.\\screenshots\n";
        let _ = std::fs::create_dir_all(dir.join("cache"));
        std::fs::write(&ini, text).map_err(|e| format!("Could not write ReShade.ini: {e}"))?;
    }
    Ok(())
}
