//! The game's display settings: `%APPDATA%\Lionhead Studios\Fable 3\VideoOptions.xml`.
//!
//! The file belongs to the user's profile, not to the game folder. Only the four values
//! below are replaced; every other byte of the file is kept. The first write copies the
//! untouched file to `my_new_launcher\backup\VideoOptions.xml.orig`.

use std::path::{Path, PathBuf};

#[derive(Clone, PartialEq)]
pub struct Video {
    pub width: u32,
    pub height: u32,
    pub fullscreen: bool,
    pub vsync: bool,
}

pub fn path() -> Option<PathBuf> {
    let appdata = std::env::var_os("APPDATA")?;
    Some(PathBuf::from(appdata).join("Lionhead Studios").join("Fable 3").join("VideoOptions.xml"))
}

/// Byte range of the text inside `<tag ...>` and `</tag>`.
fn span(text: &str, tag: &str) -> Option<(usize, usize)> {
    let open = format!("<{tag}");
    let mut from = 0;
    loop {
        let at = from + text[from..].find(&open)?;
        let after = at + open.len();
        // Skip longer tags that merely start with this name.
        match text[after..].chars().next()? {
            '>' | ' ' | '\t' => {
                let start = after + text[after..].find('>')? + 1;
                let end = start + text[start..].find(&format!("</{tag}>"))?;
                return Some((start, end));
            }
            _ => from = after,
        }
    }
}

fn get<'a>(text: &'a str, tag: &str) -> Result<&'a str, String> {
    span(text, tag)
        .map(|(a, b)| text[a..b].trim())
        .ok_or_else(|| format!("VideoOptions.xml has no <{tag}> value"))
}

fn set(text: &mut String, tag: &str, value: &str) -> Result<(), String> {
    let (a, b) = span(text, tag).ok_or_else(|| format!("VideoOptions.xml has no <{tag}> value"))?;
    text.replace_range(a..b, value);
    Ok(())
}

fn parse(text: &str) -> Result<Video, String> {
    let number = |tag| get(text, tag)?.parse::<u32>().map_err(|_| format!("<{tag}> is not a number"));
    let flag = |tag| get(text, tag).map(|v| v.eq_ignore_ascii_case("true"));
    Ok(Video {
        width: number("ScreenResolutionX")?,
        height: number("ScreenResolutionY")?,
        fullscreen: flag("Fullscreen")?,
        vsync: flag("VSync")?,
    })
}

/// What the launcher writes when the game has never made its settings file (a PC where the
/// game has not run yet). Same layout as the file the game writes itself.
const TEMPLATE: &str = "<?xml version=\"1.0\"?>\n<VideoOptions>\n\t<Version type=\"uint\">3</Version>\n\t<AdapterOrdinal type=\"uint\">0</AdapterOrdinal>\n\t<ScreenResolutionX type=\"int\">1920</ScreenResolutionX>\n\t<ScreenResolutionY type=\"int\">1080</ScreenResolutionY>\n\t<Fullscreen type=\"bool\">False</Fullscreen>\n\t<VSync type=\"bool\">True</VSync>\n\t<TextureDetail type=\"int\">4</TextureDetail>\n\t<ModelDetail type=\"int\">4</ModelDetail>\n\t<WaterDetail type=\"int\">4</WaterDetail>\n\t<ShadowDetail type=\"int\">4</ShadowDetail>\n\t<EffectsDetail type=\"int\">3</EffectsDetail>\n\t<EnvironmentDetail type=\"int\">4</EnvironmentDetail>\n\t<TreeDetail type=\"int\">4</TreeDetail>\n\t<DrawDistance type=\"int\">4</DrawDistance>\n\t<Calibrated type=\"bool\">True</Calibrated>\n</VideoOptions>\n";

/// True when the game's settings file is not there yet.
pub fn missing() -> bool {
    path().is_some_and(|p| !p.exists())
}

/// The start values for a PC without a settings file: a 1920 x 1080 window, or the screen's
/// own size when that is smaller.
pub fn default_for(screen: Option<(u32, u32)>) -> Video {
    let (width, height) = match screen {
        Some((w, h)) if w < 1920 || h < 1080 => (w, h),
        _ => (1920, 1080),
    };
    Video { width, height, fullscreen: false, vsync: true }
}

pub fn load() -> Result<Video, String> {
    let path = path().ok_or("APPDATA is not set")?;
    let text = std::fs::read_to_string(&path)
        .map_err(|_| "No VideoOptions.xml yet. Start the game once; it creates the file.".to_string())?;
    parse(&text)
}

pub fn save(v: &Video, backup_dir: &Path) -> Result<(), String> {
    if !(640..=16384).contains(&v.width) || !(480..=16384).contains(&v.height) {
        return Err(format!("{} x {} is not a usable resolution", v.width, v.height));
    }
    let path = path().ok_or("APPDATA is not set")?;
    let fresh = !path.exists();
    let mut text = if fresh {
        if let Some(dir) = path.parent() {
            std::fs::create_dir_all(dir).map_err(|e| format!("Could not create the game's settings folder: {e}"))?;
        }
        TEMPLATE.to_string()
    } else {
        std::fs::read_to_string(&path).map_err(|e| format!("Could not read VideoOptions.xml: {e}"))?
    };

    let backup = backup_dir.join("VideoOptions.xml.orig");
    if !fresh && !backup.exists() {
        std::fs::create_dir_all(backup_dir)
            .and_then(|_| std::fs::copy(&path, &backup).map(|_| ()))
            .map_err(|e| format!("Could not back up VideoOptions.xml, nothing changed: {e}"))?;
    }

    let flag = |on| if on { "True" } else { "False" };
    set(&mut text, "ScreenResolutionX", &v.width.to_string())?;
    set(&mut text, "ScreenResolutionY", &v.height.to_string())?;
    set(&mut text, "Fullscreen", flag(v.fullscreen))?;
    set(&mut text, "VSync", flag(v.vsync))?;
    // Make sure the result still reads back as intended before replacing the file.
    if parse(&text).as_ref() != Ok(v) {
        return Err("Internal error while editing VideoOptions.xml; nothing changed".into());
    }
    std::fs::write(&path, text).map_err(|e| format!("Could not write VideoOptions.xml: {e}"))
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn writes_start_values_when_there_is_no_file() {
        let dir = std::env::temp_dir().join(format!("f3l-test-{}", std::process::id()));
        let _ = std::fs::remove_dir_all(&dir);
        std::env::set_var("APPDATA", &dir);
        assert!(missing());
        let v = default_for(None);
        save(&v, &dir.join("backup")).unwrap();
        assert!(!missing() && load() == Ok(v));
        assert!(!dir.join("backup").join("VideoOptions.xml.orig").exists());
        assert_eq!(std::fs::read_to_string(path().unwrap()).unwrap(), TEMPLATE);
        let _ = std::fs::remove_dir_all(&dir);
    }

    const SAMPLE: &str = "<?xml version=\"1.0\"?>\n<VideoOptions>\n\t<Version type=\"uint\">3</Version>\n\t<ScreenResolutionX type=\"int\">2560</ScreenResolutionX>\n\t<ScreenResolutionY type=\"int\">1440</ScreenResolutionY>\n\t<Fullscreen type=\"bool\">True</Fullscreen>\n\t<VSync type=\"bool\">True</VSync>\n\t<TextureDetail type=\"int\">4</TextureDetail>\n</VideoOptions>\n";

    #[test]
    fn reads_and_replaces_only_the_four_values() {
        let v = parse(SAMPLE).unwrap();
        assert!(v.width == 2560 && v.height == 1440 && v.fullscreen && v.vsync);
        let mut text = SAMPLE.to_string();
        set(&mut text, "ScreenResolutionX", "1600").unwrap();
        set(&mut text, "ScreenResolutionY", "900").unwrap();
        set(&mut text, "Fullscreen", "False").unwrap();
        set(&mut text, "VSync", "False").unwrap();
        let expected = SAMPLE
            .replace(">2560<", ">1600<")
            .replace(">1440<", ">900<")
            .replace("\"bool\">True<", "\"bool\">False<");
        assert_eq!(text, expected);
        assert!(set(&mut text, "Missing", "1").is_err());
        assert!(parse(TEMPLATE) == Ok(default_for(None)));
        assert!(default_for(Some((1366, 768))).width == 1366);
    }
}
