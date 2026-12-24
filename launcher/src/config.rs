//! Launcher options, kept in `launcher.ini` as plain `key=value` lines.

use std::path::Path;

#[derive(Clone, PartialEq)]
pub struct Config {
    pub player: String,
    pub core_limit: bool,
    pub cores: u32,
    pub live: bool,
    pub skip_intro: bool,
    /// Give a player name without saves the co-op starter save (done by our xlive.dll).
    pub starter_save: bool,
    /// Only used while the game's own setting is "windowed".
    pub borderless: bool,
    /// Load ReShade, and which of `reshade::EFFECTS` are on.
    pub reshade: bool,
    pub effects: [bool; 3],
    /// Text of the frame-rate field; empty or 0 means no cap.
    pub fps: String,
    /// Folder holding `Fable3.exe`; empty means "find it yourself".
    pub game_dir: String,
    /// Lines with keys this version does not know; written back unchanged.
    other: Vec<String>,
}

pub fn logical_cores() -> u32 {
    std::thread::available_parallelism().map(|n| n.get() as u32).unwrap_or(1)
}

impl Config {
    pub fn load(path: &Path) -> Self {
        let mut c = Config {
            player: "Hero".into(),
            core_limit: false,
            cores: logical_cores().min(8),
            live: true,
            skip_intro: false,
            starter_save: false,
            borderless: false,
            reshade: false,
            effects: [true, true, false],
            fps: String::new(),
            game_dir: String::new(),
            other: Vec::new(),
        };
        let text = std::fs::read_to_string(path).unwrap_or_default();
        for line in text.lines() {
            let Some((key, value)) = line.split_once('=') else {
                if !line.trim().is_empty() {
                    c.other.push(line.to_string());
                }
                continue;
            };
            let value = value.trim();
            let on = value == "1" || value.eq_ignore_ascii_case("true");
            match key.trim() {
                "player" if !value.is_empty() => c.player = value.to_string(),
                "player" => {}
                "core_limit" => c.core_limit = on,
                "cores" => c.cores = value.parse().unwrap_or(c.cores),
                "live" => c.live = on,
                "skip_intro" => c.skip_intro = on,
                "starter_save" => c.starter_save = on,
                "borderless" => c.borderless = on,
                "reshade" => c.reshade = on,
                "fx_smaa" => c.effects[0] = on,
                "fx_sharpen" => c.effects[1] = on,
                "fx_vibrance" => c.effects[2] = on,
                "fps_limit" if value != "0" => c.fps = value.to_string(),
                "fps_limit" => {}
                "game_dir" => c.game_dir = value.to_string(),
                _ => c.other.push(line.to_string()),
            }
        }
        c.cores = c.cores.clamp(1, logical_cores());
        c
    }

    /// The file contents for these options.
    pub fn render(&self) -> String {
        let mut text = format!(
            "player={}\ncore_limit={}\ncores={}\nlive={}\nfps_limit={}\nskip_intro={}\nborderless={}\nreshade={}\nfx_smaa={}\nfx_sharpen={}\nfx_vibrance={}\ngame_dir={}\nstarter_save={}\n",
            self.player,
            self.core_limit as u8,
            self.cores,
            self.live as u8,
            self.fps_limit(),
            self.skip_intro as u8,
            self.borderless as u8,
            self.reshade as u8,
            self.effects[0] as u8,
            self.effects[1] as u8,
            self.effects[2] as u8,
            self.game_dir,
            self.starter_save as u8
        );
        for line in &self.other {
            text.push_str(line);
            text.push('\n');
        }
        text
    }

    pub fn save(&self, path: &Path) -> std::io::Result<()> {
        std::fs::write(path, self.render())
    }

    /// The frame-rate cap as a number; 0 means off.
    pub fn fps_limit(&self) -> u32 {
        self.fps.trim().parse().unwrap_or(0)
    }
}
