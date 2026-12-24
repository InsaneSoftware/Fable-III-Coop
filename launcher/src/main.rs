//! Insane Fable III Coop Mod: the launcher.
//!
//! Lives in a folder of its own (anywhere; see `Paths::find_game`) and never writes into the game's
//! own files. It starts `Fable3.exe` directly with `my_new_launcher\bin` added to the DLL
//! search path, so the game finds our `xlive.dll` without any file being placed next to
//! the game's own files. The stock launcher chain (FableLauncher -> F3Secu -> Fable3) is
//! bypassed: our xlive.dll contains the SMS service that replaces SecuROM.
//!
//! `Fable3Launcher.exe --play` presses Play by itself once the window is up.
#![windows_subsystem = "windows"]

mod backup;
mod config;
mod reshade;
mod video;
mod win;

use config::Config;
use eframe::egui;
use std::path::{Path, PathBuf};
use std::process::Command;
use std::sync::{Arc, Mutex};
use std::time::{Duration, Instant};
use video::Video;

use egui::Color32;

const GREEN: Color32 = Color32::from_rgb(98, 190, 118);
const RED: Color32 = Color32::from_rgb(226, 92, 92);
const AMBER: Color32 = Color32::from_rgb(226, 172, 60);
const BG: Color32 = Color32::from_rgb(20, 22, 27);
const CARD: Color32 = Color32::from_rgb(29, 33, 41);
const BAR: Color32 = Color32::from_rgb(14, 16, 20);
const LINE: Color32 = Color32::from_rgb(48, 54, 66);
const ACCENT: Color32 = Color32::from_rgb(214, 168, 79);
const TEXT: Color32 = Color32::from_rgb(222, 225, 231);
const MUTED: Color32 = Color32::from_rgb(141, 148, 161);

/// Folders the launcher works with. `home` is the folder holding this exe.
#[derive(Clone)]
struct Paths {
    home: PathBuf,
    game: PathBuf,
}

impl Paths {
    fn detect() -> Self {
        let exe = std::env::current_exe().unwrap_or_default();
        let home = exe.parent().map(Path::to_path_buf).unwrap_or_default();
        let game = home.parent().map(Path::to_path_buf).unwrap_or_default();
        Paths { home, game }
    }
    /// The game folder: the one chosen by the user if any, else the folder our own folder
    /// sits in, else a Steam library on any drive.
    fn find_game(&mut self, chosen: &str) {
        if !chosen.is_empty() {
            self.game = PathBuf::from(chosen);
            return;
        }
        let parent = self.home.parent().map(Path::to_path_buf).unwrap_or_default();
        let found = std::iter::once(parent.clone())
            .chain(('C'..='Z').flat_map(|drive| {
                ["Steam", "SteamLibrary", "Program Files (x86)\\Steam", "Games\\Steam"]
                    .map(|library| PathBuf::from(format!("{drive}:\\{library}\\steamapps\\common\\Fable 3")))
            }))
            .find(|dir| dir.join("Fable3.exe").is_file());
        self.game = found.unwrap_or(parent);
    }
    fn bin(&self) -> PathBuf {
        self.home.join("bin")
    }
    fn xlive(&self) -> PathBuf {
        self.bin().join("xlive.dll")
    }
    fn log(&self) -> PathBuf {
        self.home.join("logs").join("xlive.log")
    }
    fn settings(&self) -> PathBuf {
        self.home.join("launcher.ini")
    }
    fn backup(&self) -> PathBuf {
        self.home.join("backup")
    }
}

struct Check {
    label: &'static str,
    ok: bool,
    /// A failed required check blocks Play; a failed optional one is only a warning.
    required: bool,
    detail: String,
}

#[derive(Default, Clone)]
struct Live {
    steam: bool,
    game: bool,
    log_tail: String,
}

fn tail(path: &Path, lines: usize) -> String {
    let text = std::fs::read(path)
        .map(|b| String::from_utf8_lossy(&b).into_owned())
        .unwrap_or_default();
    let all: Vec<&str> = text
        .lines()
        .filter(|l| !l.contains("XLiveRender") && !l.contains("XWSARecvFrom"))
        .collect();
    all[all.len().saturating_sub(lines)..].join("\n")
}

fn system32_x86() -> PathBuf {
    let win = std::env::var("WINDIR").unwrap_or_else(|_| "C:\\Windows".into());
    PathBuf::from(win).join("SysWOW64")
}

fn run_checks(p: &Paths) -> Vec<Check> {
    let sys = system32_x86();
    let file = |label, path: PathBuf, required, missing: &str| {
        let ok = path.is_file();
        Check {
            label,
            ok,
            required,
            detail: if ok { String::new() } else { format!("{missing} ({})", path.display()) },
        }
    };
    let mut checks = vec![
        file("Game found", p.game.join("Fable3.exe"), true, "Fable3.exe is missing"),
        file("Stock launcher present", p.game.join("FableLauncher.exe"), false, "FableLauncher.exe is missing (not needed, we launch Fable3.exe directly)"),
        file("Our xlive.dll built", p.xlive(), true, "build the f3xlive project first"),
        file("DirectX 9 (d3dx9_42)", sys.join("d3dx9_42.dll"), true, "install the DirectX June 2010 runtime"),
        file("DirectX audio (X3DAudio1_7)", sys.join("X3DAudio1_7.dll"), true, "install the DirectX June 2010 runtime"),
        file("Controller input (XInput1_3)", sys.join("XInput1_3.dll"), true, "install the DirectX June 2010 runtime"),
    ];
    // Windows searches its own system folder before PATH, so a real GfWL install would
    // be loaded instead of ours.
    let real = sys.join("xlive.dll");
    checks.push(Check {
        label: "No other xlive.dll in the way",
        ok: !real.is_file() && !p.game.join("xlive.dll").is_file(),
        required: false,
        detail: "another xlive.dll is installed and will be used instead of ours".into(),
    });
    checks
}

/// True when `starter-save` in our folder holds at least one `.bin` save file.
fn has_starter_save(home: &Path) -> bool {
    std::fs::read_dir(home.join("starter-save")).is_ok_and(|entries| {
        entries.flatten().any(|e| e.path().extension().is_some_and(|x| x.eq_ignore_ascii_case("bin")))
    })
}

fn clean_name(name: &str) -> String {
    name.chars()
        .filter(|c| c.is_ascii_alphanumeric() || *c == '_' || *c == '-')
        .take(15)
        .collect()
}

fn launch(p: &Paths, cfg: &Config) -> Result<(), String> {
    let old = std::env::var_os("PATH").unwrap_or_default();
    let mut dirs = vec![p.bin()];
    dirs.extend(std::env::split_paths(&old));
    let path = std::env::join_paths(dirs).map_err(|e| e.to_string())?;
    // Launch Fable3.exe directly: our xlive.dll contains the SMS service that replaces
    // the SecuROM chain (F3Secu.exe), so the stock launcher is not needed. This avoids
    // the activation screen on PCs where SecuROM was never activated.
    let mut cmd = Command::new(p.game.join("Fable3.exe"));
    cmd.current_dir(&p.game)
        .env("PATH", path)
        .env("F3L_PLAYER", &cfg.player)
        .env_remove("F3L_LIVE")
        .env_remove("F3L_FPS_LIMIT")
        .env_remove("F3L_STARTER_SAVE")
        .env_remove("F3L_PRELOAD")
        .env_remove("RESHADE_BASE_PATH_OVERRIDE");
    if cfg.reshade && reshade::installed(&p.home) {
        reshade::prepare(&p.home, &cfg.effects)?;
        cmd.env("F3L_PRELOAD", reshade::dll(&p.home)).env("RESHADE_BASE_PATH_OVERRIDE", reshade::dir(&p.home));
    }
    if cfg.live {
        cmd.env("F3L_LIVE", "1");
    }
    if cfg.starter_save && has_starter_save(&p.home) {
        cmd.env("F3L_STARTER_SAVE", "1");
    }
    if cfg.fps_limit() > 0 {
        cmd.env("F3L_FPS_LIMIT", cfg.fps_limit().to_string());
    }
    cmd.spawn()
        .map(|_| ())
        .map_err(|e| format!("Could not start Fable3.exe: {e}"))
}

/// `Fable3.exe` v1.1.1.3: the function at this offset queues a start-up logo movie
/// (`microsoft_logo.bik`, `lionhead_logo.bik`); its only four callers are those logos.
/// Replacing its first instruction (`sub esp, 8`) with `ret 4` makes it queue nothing.
const QUEUE_LOGO_RVA: usize = 0x21BFE0;
const QUEUE_LOGO_OLD: [u8; 3] = [0x83, 0xEC, 0x08];
const QUEUE_LOGO_NEW: [u8; 3] = [0xC2, 0x04, 0x00];

fn skip_intro(pid: u32) -> Option<Result<(), String>> {
    let base = win::module_base(pid, "fable3.exe")?;
    Some(win::patch_memory(pid, base + QUEUE_LOGO_RVA, &QUEUE_LOGO_OLD, &QUEUE_LOGO_NEW))
}

/// What to do to the game process once it exists.
struct GameOptions {
    cores: Option<u32>,
    intro: bool,
    /// Borderless window wanted; holds the resolution the game renders at.
    borderless: Option<(u32, u32)>,
}

/// One line per option, shown under it in the UI.
#[derive(Default, Clone)]
struct Status {
    cores: String,
    intro: String,
    window: String,
}

/// Waits for `Fable3.exe` and applies the per-process options to every copy that appears.
/// Keeps watching for a while because the copy-protection chain decides when the game
/// process is created; with the borderless option it watches until the game closes,
/// because the game puts its border back when it recreates its window.
fn watch_game(opts: GameOptions, status: Arc<Mutex<Status>>, ctx: egui::Context) {
    std::thread::spawn(move || {
        let set = |change: &dyn Fn(&mut Status)| {
            change(&mut status.lock().unwrap());
            ctx.request_repaint();
        };
        let waiting = "Waiting for Fable3.exe…";
        set(&|s| {
            s.cores = if opts.cores.is_some() { waiting.into() } else { String::new() };
            s.intro = if opts.intro { waiting.into() } else { String::new() };
            s.window = if opts.borderless.is_some() { waiting.into() } else { String::new() };
        });
        let start = Instant::now();
        let mut seen: Vec<u32> = Vec::new();
        // Processes whose module list was not readable yet, with the time they appeared.
        let mut intro_todo: Vec<(u32, Instant)> = Vec::new();
        let mut first_seen: Option<Instant> = None;
        loop {
            let running = win::pids("fable3.exe");
            for &pid in &running {
                if seen.contains(&pid) {
                    continue;
                }
                seen.push(pid);
                first_seen.get_or_insert_with(Instant::now);
                if let Some(cores) = opts.cores {
                    let text = match win::limit_cores(pid, cores) {
                        Ok(mask) => format!("Fable3.exe (process {pid}) limited to {} cores.", mask.count_ones()),
                        Err(e) => format!("Core limit not applied: {e}"),
                    };
                    set(&|s| s.cores = text.clone());
                }
                if opts.intro {
                    intro_todo.push((pid, Instant::now()));
                }
            }
            intro_todo.retain(|(pid, since)| {
                let text = match skip_intro(*pid) {
                    Some(Ok(())) => format!("Intro videos switched off {} ms after the game appeared.", since.elapsed().as_millis()),
                    Some(Err(e)) => format!("Intro skip not applied: {e}"),
                    None if since.elapsed() > Duration::from_secs(20) => "Intro skip not applied: could not find the game in memory.".into(),
                    None => return true,
                };
                set(&|s| s.intro = text.clone());
                false
            });
            if let Some((width, height)) = opts.borderless {
                for &pid in &running {
                    if let Some((w, h)) = win::make_borderless(pid) {
                        let text = if (w as u32, h as u32) == (width, height) {
                            format!("Borderless window applied ({w} x {h}).")
                        } else {
                            format!("Borderless window applied: screen {w} x {h}, game renders {width} x {height}.")
                        };
                        set(&|s| s.window = text.clone());
                    }
                }
            }
            match first_seen {
                None if start.elapsed() > Duration::from_secs(300) => {
                    let gone = "Not applied: Fable3.exe did not appear.";
                    set(&|s| {
                        for line in [&mut s.cores, &mut s.intro, &mut s.window] {
                            if !line.is_empty() {
                                *line = gone.into();
                            }
                        }
                    });
                    break;
                }
                // Poll fast until the patch is in: it has to land before the game reaches its logos.
                None => std::thread::sleep(Duration::from_millis(20)),
                Some(_) if !intro_todo.is_empty() => std::thread::sleep(Duration::from_millis(20)),
                Some(_) if opts.borderless.is_some() && running.is_empty() => break,
                Some(t) if opts.borderless.is_none() && t.elapsed() > Duration::from_secs(60) => break,
                Some(_) => std::thread::sleep(Duration::from_millis(200)),
            }
        }
    });
}

#[derive(Clone, Copy, PartialEq)]
enum Tab {
    Home,
    Display,
    Graphics,
    Game,
    Saves,
    Log,
}

const TABS: [(Tab, &str); 6] = [
    (Tab::Home, "Home"),
    (Tab::Display, "Display"),
    (Tab::Graphics, "Graphics"),
    (Tab::Game, "Game"),
    (Tab::Saves, "Saves"),
    (Tab::Log, "Log"),
];

fn family(name: &str) -> egui::FontFamily {
    egui::FontFamily::Name(name.into())
}

fn apply_style(ctx: &egui::Context) {
    use egui::{FontFamily, FontId, Stroke, TextStyle};

    // Windows' own fonts read better than the built-in one; the built-in fonts stay as
    // fallback, so a missing file only changes the look.
    let mut fonts = egui::FontDefinitions::default();
    let dir = PathBuf::from(std::env::var("WINDIR").unwrap_or_else(|_| "C:\\Windows".into())).join("Fonts");
    let fallback = fonts.families.get(&FontFamily::Proportional).cloned().unwrap_or_default();
    for (name, file) in [("ui", "segoeui.ttf"), ("strong", "seguisb.ttf"), ("title", "palab.ttf")] {
        let mut list = fallback.clone();
        if let Ok(bytes) = std::fs::read(dir.join(file)) {
            fonts.font_data.insert(name.into(), egui::FontData::from_owned(bytes));
            list.insert(0, name.into());
        }
        if name == "ui" {
            fonts.families.insert(FontFamily::Proportional, list);
        } else {
            if fonts.font_data.contains_key("ui") {
                list.insert(1.min(list.len()), "ui".into());
            }
            fonts.families.insert(family(name), list);
        }
    }
    ctx.set_fonts(fonts);

    let mut style = (*ctx.style()).clone();
    style.spacing.item_spacing = egui::vec2(10.0, 8.0);
    style.spacing.button_padding = egui::vec2(14.0, 6.0);
    style.spacing.interact_size.y = 30.0;
    style.spacing.scroll.bar_width = 6.0;
    style.spacing.combo_width = 150.0;
    style.text_styles.insert(TextStyle::Body, FontId::new(15.0, FontFamily::Proportional));
    style.text_styles.insert(TextStyle::Button, FontId::new(15.0, FontFamily::Proportional));
    style.text_styles.insert(TextStyle::Small, FontId::new(12.5, FontFamily::Proportional));
    style.text_styles.insert(TextStyle::Heading, FontId::new(30.0, family("title")));

    let mut v = egui::Visuals::dark();
    v.panel_fill = BG;
    v.window_fill = CARD;
    v.window_stroke = Stroke::new(1.0_f32, LINE);
    v.extreme_bg_color = Color32::from_rgb(16, 18, 23);
    v.override_text_color = Some(TEXT);
    v.selection.bg_fill = ACCENT.linear_multiply(0.28);
    v.selection.stroke = Stroke::new(1.0_f32, ACCENT);
    v.widgets.noninteractive.bg_stroke = Stroke::new(1.0_f32, LINE);
    v.widgets.inactive.weak_bg_fill = Color32::from_rgb(48, 53, 65);
    v.widgets.inactive.bg_fill = Color32::from_rgb(48, 53, 65);
    v.widgets.hovered.weak_bg_fill = Color32::from_rgb(60, 66, 80);
    v.widgets.hovered.bg_fill = Color32::from_rgb(60, 66, 80);
    v.widgets.hovered.bg_stroke = Stroke::new(1.0_f32, ACCENT);
    v.widgets.active.weak_bg_fill = Color32::from_rgb(72, 78, 93);
    v.widgets.active.bg_stroke = Stroke::new(1.0_f32, ACCENT);
    v.widgets.open.bg_stroke = Stroke::new(1.0_f32, ACCENT);
    for w in [
        &mut v.widgets.noninteractive,
        &mut v.widgets.inactive,
        &mut v.widgets.hovered,
        &mut v.widgets.active,
        &mut v.widgets.open,
    ] {
        w.rounding = 7.0.into();
    }
    style.visuals = v;
    ctx.set_style(style);
}

/// A titled box that groups related options.
fn card<R>(ui: &mut egui::Ui, title: &str, add: impl FnOnce(&mut egui::Ui) -> R) -> R {
    let inner = egui::Frame::none()
        .fill(CARD)
        .stroke(egui::Stroke::new(1.0_f32, LINE))
        .rounding(12.0)
        .inner_margin(egui::Margin::symmetric(20.0, 16.0))
        .show(ui, |ui| {
            ui.set_width(ui.available_width());
            ui.label(egui::RichText::new(title).font(egui::FontId::new(17.0, family("strong"))).color(ACCENT));
            ui.add_space(6.0);
            add(ui)
        })
        .inner;
    ui.add_space(8.0);
    inner
}

/// Small grey explanation under an option.
fn hint(ui: &mut egui::Ui, text: impl Into<String>) {
    ui.label(egui::RichText::new(text).size(12.5).color(MUTED));
}

/// One option: name and explanation on the left, its control on the right.
fn row(ui: &mut egui::Ui, title: &str, description: &str, control: impl FnOnce(&mut egui::Ui)) {
    ui.horizontal(|ui| {
        ui.vertical(|ui| {
            ui.set_width((ui.available_width() - 250.0).max(160.0));
            ui.label(title);
            if !description.is_empty() {
                hint(ui, description);
            }
        });
        ui.with_layout(egui::Layout::right_to_left(egui::Align::Center), control);
    });
    ui.add_space(4.0);
}

fn divider(ui: &mut egui::Ui) {
    ui.add_space(2.0);
    let area = ui.available_rect_before_wrap();
    ui.painter().hline(area.x_range(), area.top(), egui::Stroke::new(1.0_f32, LINE));
    ui.add_space(8.0);
}

/// An on/off switch.
fn toggle(ui: &mut egui::Ui, on: &mut bool) -> egui::Response {
    let (rect, mut response) = ui.allocate_exact_size(egui::vec2(42.0, 22.0), egui::Sense::click());
    if response.clicked() {
        *on = !*on;
        response.mark_changed();
    }
    if ui.is_rect_visible(rect) {
        let t = ui.ctx().animate_bool_responsive(response.id, *on);
        let off = Color32::from_rgb(58, 64, 78);
        let mix = |a: u8, b: u8| (a as f32 + (b as f32 - a as f32) * t) as u8;
        let fill = Color32::from_rgb(mix(off.r(), ACCENT.r()), mix(off.g(), ACCENT.g()), mix(off.b(), ACCENT.b()));
        let radius = rect.height() / 2.0;
        ui.painter().rect_filled(rect, radius, fill);
        if response.hovered() {
            ui.painter().rect_stroke(rect, radius, egui::Stroke::new(1.0_f32, ACCENT));
        }
        let x = egui::lerp((rect.left() + radius)..=(rect.right() - radius), t);
        ui.painter().circle_filled(egui::pos2(x, rect.center().y), radius - 3.5, Color32::from_rgb(244, 245, 248));
    }
    response.on_hover_cursor(egui::CursorIcon::PointingHand)
}

/// A coloured dot followed by text.
fn dot(ui: &mut egui::Ui, color: Color32, text: impl Into<egui::WidgetText>) {
    ui.horizontal(|ui| {
        let (area, _) = ui.allocate_exact_size(egui::vec2(10.0, 18.0), egui::Sense::hover());
        ui.painter().circle_filled(area.center(), 4.0, color);
        ui.label(text);
    });
}

fn on_off(on: bool) -> &'static str {
    if on {
        "on"
    } else {
        "off"
    }
}

/// The display settings to show, and what the game's file holds (`None` when there is no
/// file yet; the start values are shown then).
fn load_video() -> (Result<Video, String>, Option<Video>) {
    if video::missing() {
        return (Ok(video::default_for(win::desktop_resolution())), None);
    }
    let video = video::load();
    let file = video.clone().ok();
    (video, file)
}

struct App {
    paths: Paths,
    checks: Vec<Check>,
    cfg: Config,
    /// What `launcher.ini` holds, to write only on change.
    cfg_saved: Config,
    /// Display settings as edited here, and as they are in the game's file.
    video: Result<Video, String>,
    video_file: Option<Video>,
    video_note: String,
    modes: Vec<(u32, u32)>,
    live: Arc<Mutex<Live>>,
    status: Arc<Mutex<Status>>,
    backup_note: Result<String, String>,
    message: String,
    started: Option<Instant>,
    was_running: bool,
    autoplay: bool,
    tab: Tab,
    /// Filled by the folder dialog's thread: `Some(None)` means it was cancelled.
    picked: Arc<Mutex<Option<Option<PathBuf>>>>,
    picking: bool,
    game_note: String,
}

impl App {
    fn new(ctx: &egui::Context) -> Self {
        apply_style(ctx);
        let mut paths = Paths::detect();
        let live = Arc::new(Mutex::new(Live::default()));
        // Poll running processes and the log off the UI thread.
        {
            let live = live.clone();
            let paths = paths.clone();
            let ctx = ctx.clone();
            std::thread::spawn(move || loop {
                let names = win::processes();
                let has = |name: &str| names.iter().any(|(n, _)| n == name);
                let next = Live {
                    steam: has("steam.exe"),
                    game: has("fable3.exe"),
                    log_tail: tail(&paths.log(), 200),
                };
                *live.lock().unwrap() = next;
                ctx.request_repaint();
                std::thread::sleep(Duration::from_secs(2));
            });
        }
        let cfg = Config::load(&paths.settings());
        paths.find_game(&cfg.game_dir);
        // Bring an older or hand-edited file up to the current set of keys.
        if std::fs::read_to_string(paths.settings()).ok().as_deref() != Some(cfg.render().as_str()) {
            let _ = cfg.save(&paths.settings());
        }
        let (video, video_file) = load_video();
        let cfg_saved = cfg.clone();
        let mut cfg = cfg;
        if video_file.is_none() && video.is_ok() {
            // First start on this PC: a plain window, not borderless.
            cfg.borderless = false;
        }
        App {
            checks: run_checks(&paths),
            cfg_saved,
            cfg,
            video_file,
            video,
            video_note: String::new(),
            modes: win::display_modes(),
            paths,
            live,
            status: Arc::new(Mutex::new(Status::default())),
            backup_note: Ok(String::new()),
            message: String::new(),
            started: None,
            was_running: false,
            autoplay: std::env::args().any(|a| a == "--play"),
            picked: Arc::new(Mutex::new(None)),
            picking: false,
            game_note: String::new(),
            // `--tab=display` opens on that tab.
            tab: std::env::args()
                .find_map(|a| a.strip_prefix("--tab=").map(str::to_lowercase))
                .and_then(|name| TABS.iter().find(|(_, label)| label.to_lowercase() == name))
                .map_or(Tab::Home, |(tab, _)| *tab),
        }
    }

    fn video_changed(&self) -> bool {
        // No file yet counts as changed, so Play and Save write the start values.
        match (&self.video, &self.video_file) {
            (Ok(v), Some(f)) => v != f,
            (Ok(_), None) => true,
            _ => false,
        }
    }

    /// Writes the display settings to the game's settings file if they were changed here.
    fn apply_video(&mut self) -> Result<(), String> {
        if !self.video_changed() {
            return Ok(());
        }
        let Ok(v) = self.video.clone() else { return Ok(()) };
        video::save(&v, &self.paths.backup())?;
        self.video_file = Some(v);
        self.video_note = "Display settings saved.".into();
        Ok(())
    }

    fn reload_video(&mut self) {
        (self.video, self.video_file) = load_video();
    }

    fn play(&mut self, ctx: &egui::Context) {
        if !win::pids("fable3.exe").is_empty() {
            self.message = "The game is already running.".into();
            return;
        }
        self.cfg.player = clean_name(&self.cfg.player);
        if self.cfg.player.is_empty() {
            self.cfg.player = "Hero".into();
        }
        if let Err(e) = self.apply_video() {
            self.message = format!("Not started. {e}");
            return;
        }
        match launch(&self.paths, &self.cfg) {
            Ok(()) => {
                self.message = "Starting… the copy-protection check can take up to a minute.".into();
                self.started = Some(Instant::now());
                *self.status.lock().unwrap() = Status::default();
                let opts = GameOptions {
                    cores: self.cfg.core_limit.then_some(self.cfg.cores),
                    intro: self.cfg.skip_intro,
                    borderless: match &self.video {
                        Ok(v) if self.cfg.borderless && !v.fullscreen => Some((v.width, v.height)),
                        _ => None,
                    },
                };
                if opts.cores.is_some() || opts.intro || opts.borderless.is_some() {
                    watch_game(opts, self.status.clone(), ctx.clone());
                }
            }
            Err(e) => self.message = e,
        }
    }

    /// Opens the folder dialog on its own thread; `take_game_folder` picks up the answer.
    fn choose_game_folder(&mut self, ctx: &egui::Context) {
        if self.picking {
            return;
        }
        self.picking = true;
        let picked = self.picked.clone();
        let ctx = ctx.clone();
        std::thread::spawn(move || {
            let folder = win::pick_folder("Choose the folder that holds Fable3.exe");
            *picked.lock().unwrap() = Some(folder);
            ctx.request_repaint();
        });
    }

    fn take_game_folder(&mut self) {
        let Some(answer) = self.picked.lock().unwrap().take() else { return };
        self.picking = false;
        let Some(folder) = answer else { return };
        if folder.join("Fable3.exe").is_file() {
            self.cfg.game_dir = folder.display().to_string();
            self.paths.game = folder;
            self.checks = run_checks(&self.paths);
            self.game_note.clear();
        } else {
            self.game_note = format!("There is no Fable3.exe in {}. Nothing was changed.", folder.display());
        }
    }

    fn game_folder_row(&mut self, ui: &mut egui::Ui, idle: bool) {
        let folder = self.paths.game.display().to_string();
        row(ui, "Game folder", &folder, |ui| {
            let label = if self.picking { "Choosing…" } else { "Choose folder…" };
            if ui.add_enabled(idle && !self.picking, egui::Button::new(label)).clicked() {
                self.choose_game_folder(ui.ctx());
            }
        });
        if !self.game_note.is_empty() {
            ui.colored_label(AMBER, self.game_note.as_str());
        }
    }

    /// Short description of the current choices, for the Home tab.
    fn setup_lines(&self) -> Vec<(&'static str, String)> {
        let display = match &self.video {
            Ok(v) => {
                let mode = if v.fullscreen {
                    "Fullscreen"
                } else if self.cfg.borderless {
                    "Borderless"
                } else {
                    "Windowed"
                };
                format!("{mode}, {} x {}, VSync {}", v.width, v.height, on_off(v.vsync))
            }
            Err(_) => "Not available yet".to_string(),
        };
        let graphics = if self.cfg.reshade && reshade::installed(&self.paths.home) {
            let names: Vec<&str> = reshade::EFFECTS.iter().zip(self.cfg.effects).filter(|(_, on)| *on).map(|(e, _)| e.short).collect();
            if names.is_empty() {
                "ReShade on, no effects chosen".to_string()
            } else {
                format!("ReShade: {}", names.join(", "))
            }
        } else {
            "Standard picture".to_string()
        };
        let cores = if self.cfg.core_limit { format!("{} cores", self.cfg.cores) } else { "all cores".to_string() };
        vec![
            ("Display", display),
            ("Graphics", graphics),
            ("Game", format!("Intro videos {}, {cores}", if self.cfg.skip_intro { "skipped" } else { "shown" })),
            ("Co-op", on_off(self.cfg.live).to_string()),
        ]
    }

    fn home_tab(&mut self, ui: &mut egui::Ui, live: &Live, idle: bool) {
        card(ui, "Player", |ui| {
            ui.add_enabled_ui(idle, |ui| {
                row(ui, "Player name", "Saves belong to this name. Letters, digits, _ and - only.", |ui| {
                    ui.add(egui::TextEdit::singleline(&mut self.cfg.player).char_limit(15).desired_width(180.0));
                });
            });
        });

        self.take_game_folder();
        let game_found = self.paths.game.join("Fable3.exe").is_file();
        if !game_found {
            card(ui, "Game not found", |ui| {
                dot(ui, RED, "The launcher could not find Fable III. Choose the folder that holds Fable3.exe.");
                hint(ui, "For Steam this is usually ...\\steamapps\\common\\Fable 3.");
                divider(ui);
                self.game_folder_row(ui, idle);
            });
        }

        let failed = self.checks.iter().filter(|c| !c.ok && c.required).count();
        let warnings = self.checks.iter().filter(|c| !c.ok && !c.required).count() + usize::from(!live.steam);
        card(ui, "Ready to play", |ui| {
            match (failed, warnings) {
                (0, 0) => dot(ui, GREEN, "Everything the game needs is in place."),
                (0, n) => dot(ui, AMBER, format!("Ready, with {n} warning{}.", if n == 1 { "" } else { "s" })),
                (n, _) => dot(ui, RED, format!("{n} problem{} to fix before you can play.", if n == 1 { "" } else { "s" })),
            }
            egui::CollapsingHeader::new(egui::RichText::new("Details").color(MUTED))
                .id_salt("checks")
                .default_open(failed + warnings > 0)
                .show(ui, |ui| {
                    for c in &self.checks {
                        let color = match (c.ok, c.required) {
                            (true, _) => GREEN,
                            (false, true) => RED,
                            (false, false) => AMBER,
                        };
                        dot(ui, color, c.label);
                        if !c.ok {
                            hint(ui, c.detail.as_str());
                        }
                    }
                    dot(ui, if live.steam { GREEN } else { AMBER }, "Steam running");
                    if !live.steam {
                        hint(ui, "Start Steam first; the game may refuse to start without it.");
                    }
                    if ui.button("Check again").clicked() {
                        self.checks = run_checks(&self.paths);
                    }
                    if game_found {
                        divider(ui);
                        self.game_folder_row(ui, idle);
                    }
                });
        });

        card(ui, "Your setup", |ui| {
            egui::Grid::new("setup").num_columns(2).spacing([24.0, 8.0]).show(ui, |ui| {
                for (name, value) in self.setup_lines() {
                    ui.label(egui::RichText::new(name).color(MUTED));
                    ui.label(value);
                    ui.end_row();
                }
            });
        });

        let status = self.status.lock().unwrap().clone();
        let lines: Vec<&String> = [&status.intro, &status.cores, &status.window].into_iter().filter(|l| !l.is_empty()).collect();
        if !lines.is_empty() {
            card(ui, "Last start", |ui| {
                for line in lines {
                    ui.label(line.as_str());
                }
            });
        }
    }

    fn display_tab(&mut self, ui: &mut egui::Ui, idle: bool) {
        let changed = self.video_changed();
        card(ui, "Screen", |ui| {
            match &mut self.video {
                Err(e) => hint(ui, e.as_str()),
                Ok(v) => {
                    ui.add_enabled_ui(idle, |ui| {
                        // 0 fullscreen, 1 windowed, 2 borderless window
                        let before = if v.fullscreen { 0 } else if self.cfg.borderless { 2 } else { 1 };
                        let mut mode = before;
                        row(ui, "Mode", "Borderless looks like fullscreen but switches to other windows instantly.", |ui| {
                            ui.selectable_value(&mut mode, 2, "Borderless");
                            ui.selectable_value(&mut mode, 1, "Windowed");
                            ui.selectable_value(&mut mode, 0, "Fullscreen");
                        });
                        if mode != before {
                            v.fullscreen = mode == 0;
                            self.cfg.borderless = mode == 2;
                            if let (2, Some((w, h))) = (mode, win::desktop_resolution()) {
                                v.width = w;
                                v.height = h;
                            }
                        }
                        divider(ui);
                        row(ui, "Resolution", "Pick from the list or type your own size.", |ui| {
                            ui.add(egui::DragValue::new(&mut v.height).range(480..=16384));
                            ui.label("x");
                            ui.add(egui::DragValue::new(&mut v.width).range(640..=16384));
                            egui::ComboBox::from_id_salt("resolution")
                                .width(120.0)
                                .selected_text(format!("{} x {}", v.width, v.height))
                                .show_ui(ui, |ui| {
                                    for (w, h) in &self.modes {
                                        let on = v.width == *w && v.height == *h;
                                        if ui.selectable_label(on, format!("{w} x {h}")).clicked() {
                                            v.width = *w;
                                            v.height = *h;
                                        }
                                    }
                                });
                        });
                        divider(ui);
                        row(ui, "VSync", "Matches the game to the screen's refresh to avoid tearing.", |ui| {
                            toggle(ui, &mut v.vsync);
                        });
                    });
                    if !v.fullscreen && self.cfg.borderless {
                        if let Some((w, h)) = win::desktop_resolution() {
                            if v.width > w || v.height > h {
                                ui.colored_label(AMBER, "This resolution is larger than the screen. The game keeps its window that large, so it will not fit.");
                            }
                        }
                        hint(ui, "Borderless: the launcher removes the window border after Play and fits the window to the screen. Keep the launcher open while you play.");
                    }
                }
            }
            if self.video.is_ok() {
                divider(ui);
                ui.horizontal(|ui| {
                    if ui.add_enabled(idle && changed, egui::Button::new("Save display settings")).clicked() {
                        self.video_note = match self.apply_video() {
                            Ok(()) => "Display settings saved.".into(),
                            Err(e) => e,
                        };
                    }
                    if ui.add_enabled(idle, egui::Button::new("Reload")).clicked() {
                        self.reload_video();
                        self.video_note.clear();
                    }
                    if self.video_file.is_none() {
                        hint(ui, "The game has no settings file on this PC yet. These start values are saved when you press Play.");
                    } else if changed {
                        hint(ui, "Not saved yet. Play saves them too.");
                    } else if !self.video_note.is_empty() {
                        hint(ui, self.video_note.as_str());
                    }
                });
            }
            let window = self.status.lock().unwrap().window.clone();
            if !window.is_empty() {
                hint(ui, window);
            }
        });
        hint(ui, "These settings live in the game's own VideoOptions.xml in your user profile, so changes made in the game show up here too.");
    }

    fn graphics_tab(&mut self, ui: &mut egui::Ui, idle: bool) {
        card(ui, "Image enhancement", |ui| {
            if !reshade::installed(&self.paths.home) {
                hint(ui, "ReShade is not installed. It belongs in the reshade folder next to the launcher.");
                return;
            }
            ui.add_enabled_ui(idle, |ui| {
                row(ui, "ReShade", "Adds effects on top of the game's picture. Nothing in the game folder changes.", |ui| {
                    toggle(ui, &mut self.cfg.reshade);
                });
            });
            ui.add_enabled_ui(idle && self.cfg.reshade, |ui| {
                for (effect, on) in reshade::EFFECTS.iter().zip(self.cfg.effects.iter_mut()) {
                    divider(ui);
                    row(ui, effect.label, effect.hint, |ui| {
                        toggle(ui, on);
                    });
                }
            });
        });
        hint(ui, "Applied when the game starts. In the game, the Home key opens ReShade's own menu for fine-tuning.");
    }

    fn game_tab(&mut self, ui: &mut egui::Ui, idle: bool) {
        let status = self.status.lock().unwrap().clone();
        card(ui, "Start-up", |ui| {
            ui.add_enabled_ui(idle, |ui| {
                row(ui, "Skip intro videos", "Skips the two logo videos by changing the running game in memory. No file is changed.", |ui| {
                    toggle(ui, &mut self.cfg.skip_intro);
                });
            });
            if !status.intro.is_empty() {
                hint(ui, status.intro.as_str());
            }
        });

        card(ui, "Performance", |ui| {
            ui.add_enabled_ui(idle, |ui| {
                let description = format!("Old games can misbehave on many cores. Counts logical cores (threads); this PC has {}.", config::logical_cores());
                row(ui, "Limit CPU cores", &description, |ui| {
                    toggle(ui, &mut self.cfg.core_limit);
                    ui.label("cores");
                    ui.add_enabled(
                        self.cfg.core_limit,
                        egui::DragValue::new(&mut self.cfg.cores).range(1..=config::logical_cores()),
                    );
                    ui.label("first");
                });
            });
            if !status.cores.is_empty() {
                hint(ui, status.cores.as_str());
            }
            divider(ui);
            ui.add_enabled_ui(idle, |ui| {
                row(ui, "Frame-rate cap", "Not active yet: the value is only passed to the game. Empty or 0 = off.", |ui| {
                    ui.label("fps");
                    ui.add(egui::TextEdit::singleline(&mut self.cfg.fps).desired_width(56.0).char_limit(4));
                });
            });
            self.cfg.fps.retain(|c| c.is_ascii_digit());
        });

        card(ui, "Co-op", |ui| {
            ui.add_enabled_ui(idle, |ui| {
                row(ui, "Co-op", "Tells the game it is signed in to LIVE, which co-op needs. Turn off to play offline only.", |ui| {
                    toggle(ui, &mut self.cfg.live);
                });
            });
        });
    }

    fn saves_tab(&mut self, ui: &mut egui::Ui, idle: bool) {
        card(ui, "New players", |ui| {
            let available = has_starter_save(&self.paths.home);
            ui.add_enabled_ui(idle && available, |ui| {
                row(
                    ui,
                    "Start new players with the co-op starter save",
                    "Only used when this player name has no save yet; existing saves are never changed.",
                    |ui| {
                        toggle(ui, &mut self.cfg.starter_save);
                    },
                );
            });
            if !available {
                hint(ui, "Not available: the starter-save folder next to the launcher holds no .bin save files.");
            }
        });

        card(ui, "Save backup", |ui| {
            ui.label("Copies your whole save folder into a dated folder inside the launcher.");
            hint(ui, "From: Saved Games\\Lionhead Studios\\Fable 3     To: backup\\saves next to the launcher");
            ui.add_space(6.0);
            ui.horizontal(|ui| {
                if ui.button("Back up saves now").clicked() {
                    self.backup_note = backup::backup_saves(&self.paths.home);
                }
                if ui.button("Open backup folder").clicked() {
                    let dir = self.paths.backup().join("saves");
                    let _ = std::fs::create_dir_all(&dir);
                    let _ = Command::new("explorer").arg(dir).spawn();
                }
            });
            match &self.backup_note {
                Ok(text) if text.is_empty() => {}
                Ok(text) => dot(ui, GREEN, text.as_str()),
                Err(text) => dot(ui, RED, text.as_str()),
            }
        });
    }

    fn log_tab(&mut self, ui: &mut egui::Ui, live: &Live) {
        egui::Frame::none()
            .fill(CARD)
            .stroke(egui::Stroke::new(1.0_f32, LINE))
            .rounding(12.0)
            .inner_margin(egui::Margin::symmetric(20.0, 16.0))
            .show(ui, |ui| {
                ui.horizontal(|ui| {
                    ui.label(egui::RichText::new("Game log").font(egui::FontId::new(17.0, family("strong"))).color(ACCENT));
                    hint(ui, "what the game asked our xlive.dll for, newest at the bottom");
                    ui.with_layout(egui::Layout::right_to_left(egui::Align::Center), |ui| {
                        if ui.button("Open log folder").clicked() {
                            let _ = Command::new("explorer").arg(self.paths.home.join("logs")).spawn();
                        }
                    });
                });
                egui::ScrollArea::both().stick_to_bottom(true).auto_shrink([false, false]).show(ui, |ui| {
                    if live.log_tail.is_empty() {
                        hint(ui, "No log yet. It appears once the game has started.");
                    } else {
                        ui.add(
                            egui::Label::new(egui::RichText::new(&live.log_tail).monospace().size(11.5).color(MUTED))
                                .wrap_mode(egui::TextWrapMode::Extend),
                        );
                    }
                });
            });
    }
}

impl eframe::App for App {
    fn update(&mut self, ctx: &egui::Context, _frame: &mut eframe::Frame) {
        let live = self.live.lock().unwrap().clone();
        let blocked = self.checks.iter().any(|c| c.required && !c.ok);
        let starting = self.started.is_some_and(|t| t.elapsed() < Duration::from_secs(90)) && !live.game;
        let idle = !live.game && !starting;
        if live.game {
            self.started = None;
            self.message.clear();
        }
        // The game can change its display settings itself; pick them up when it closes.
        if self.was_running && !live.game && !self.video_changed() {
            self.reload_video();
        }
        self.was_running = live.game;

        if self.autoplay {
            self.autoplay = false;
            if !blocked {
                self.play(ctx);
            }
        }

        let bar = egui::Frame::none().fill(BAR);

        egui::TopBottomPanel::top("top")
            .frame(bar.inner_margin(egui::Margin { left: 32.0, right: 32.0, top: 18.0, bottom: 0.0 }))
            .show_separator_line(false)
            .show(ctx, |ui| {
                ui.horizontal(|ui| {
                    ui.label(egui::RichText::new("INSANE FABLE III").heading().color(ACCENT));
                    ui.vertical(|ui| {
                        ui.add_space(15.0);
                        ui.label(egui::RichText::new("COOP MOD").size(11.5).color(MUTED));
                    });
                    ui.with_layout(egui::Layout::right_to_left(egui::Align::Center), |ui| {
                        let (color, text) = if live.game {
                            (GREEN, "Game is running")
                        } else if starting {
                            (AMBER, "Starting…")
                        } else if blocked {
                            (RED, "Not ready")
                        } else {
                            (GREEN, "Ready")
                        };
                        ui.colored_label(color, text);
                        let (area, _) = ui.allocate_exact_size(egui::vec2(10.0, 10.0), egui::Sense::hover());
                        ui.painter().circle_filled(area.center(), 4.0, color);
                    });
                });
                ui.add_space(8.0);
                ui.horizontal(|ui| {
                    ui.spacing_mut().item_spacing.x = 30.0;
                    for (tab, name) in TABS {
                        let selected = self.tab == tab;
                        let text = egui::RichText::new(name)
                            .font(egui::FontId::new(15.5, family("strong")))
                            .color(if selected { TEXT } else { MUTED });
                        let response = ui
                            .add(egui::Label::new(text).selectable(false).sense(egui::Sense::click()))
                            .on_hover_cursor(egui::CursorIcon::PointingHand);
                        if selected {
                            let y = response.rect.bottom() + 9.0;
                            ui.painter().hline(response.rect.x_range(), y, egui::Stroke::new(3.0_f32, ACCENT));
                        }
                        if response.clicked() {
                            self.tab = tab;
                        }
                    }
                });
                ui.add_space(10.0);
            });

        egui::TopBottomPanel::bottom("bottom")
            .frame(bar.inner_margin(egui::Margin::symmetric(32.0, 14.0)))
            .show_separator_line(false)
            .show(ctx, |ui| {
                ui.horizontal(|ui| {
                    ui.vertical(|ui| {
                        ui.set_width((ui.available_width() - 270.0).max(100.0));
                        ui.add_space(4.0);
                        ui.label(
                            egui::RichText::new(format!("Playing as {}", self.cfg.player))
                                .font(egui::FontId::new(16.0, family("strong"))),
                        );
                        if blocked {
                            hint(ui, "Fix the problems on the Home tab to play.");
                        } else if !self.message.is_empty() {
                            hint(ui, self.message.as_str());
                        } else {
                            hint(ui, self.setup_lines()[0].1.as_str());
                        }
                    });
                    ui.with_layout(egui::Layout::right_to_left(egui::Align::Center), |ui| {
                        let label = if live.game {
                            "Game is running"
                        } else if starting {
                            "Starting…"
                        } else {
                            "Play"
                        };
                        let enabled = !blocked && idle;
                        let text = egui::RichText::new(label).font(egui::FontId::new(20.0, family("strong")));
                        let button = if enabled {
                            egui::Button::new(text.color(Color32::from_rgb(30, 23, 8))).fill(ACCENT)
                        } else {
                            egui::Button::new(text.color(MUTED)).fill(CARD)
                        };
                        let clicked = ui
                            .add_enabled_ui(enabled, |ui| ui.add_sized([250.0, 50.0], button.rounding(10.0)).clicked())
                            .inner;
                        if clicked {
                            self.play(ctx);
                        }
                    });
                });
            });

        egui::CentralPanel::default()
            .frame(egui::Frame::none().fill(BG).inner_margin(egui::Margin { left: 32.0, right: 20.0, top: 18.0, bottom: 10.0 }))
            .show(ctx, |ui| {
                if self.tab == Tab::Log {
                    ui.set_width(ui.available_width() - 12.0);
                    self.log_tab(ui, &live);
                    return;
                }
                egui::ScrollArea::vertical().auto_shrink([false, false]).show(ui, |ui| {
                    // Keep the options in a readable column on wide windows.
                    let width = (ui.available_width() - 12.0).min(760.0);
                    ui.set_max_width(width);
                    match self.tab {
                        Tab::Home => self.home_tab(ui, &live, idle),
                        Tab::Display => self.display_tab(ui, idle),
                        Tab::Graphics => self.graphics_tab(ui, idle),
                        Tab::Game => self.game_tab(ui, idle),
                        Tab::Saves => self.saves_tab(ui, idle),
                        Tab::Log => {}
                    }
                });
            });

        if self.cfg != self.cfg_saved && self.cfg.save(&self.paths.settings()).is_ok() {
            self.cfg_saved = self.cfg.clone();
        }
    }
}

fn main() -> eframe::Result {
    let options = eframe::NativeOptions {
        viewport: egui::ViewportBuilder::default()
            .with_inner_size([900.0, 720.0])
            .with_min_inner_size([760.0, 560.0]),
        ..Default::default()
    };
    eframe::run_native(
        "Insane Fable III Coop Mod",
        options,
        Box::new(|cc| Ok(Box::new(App::new(&cc.egui_ctx)))),
    )
}
