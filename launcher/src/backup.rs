//! Copies the save folder into `my_new_launcher\backup\saves\<timestamp>\`.

use std::path::{Path, PathBuf};

pub fn save_folder() -> Option<PathBuf> {
    let profile = std::env::var_os("USERPROFILE")?;
    Some(PathBuf::from(profile).join("Saved Games").join("Lionhead Studios").join("Fable 3"))
}

fn copy_dir(from: &Path, to: &Path, files: &mut u32, bytes: &mut u64) -> std::io::Result<()> {
    std::fs::create_dir_all(to)?;
    for entry in std::fs::read_dir(from)? {
        let entry = entry?;
        let target = to.join(entry.file_name());
        if entry.file_type()?.is_dir() {
            copy_dir(&entry.path(), &target, files, bytes)?;
        } else {
            *bytes += std::fs::copy(entry.path(), &target)?;
            *files += 1;
        }
    }
    Ok(())
}

/// Returns a line for the user describing what was copied.
pub fn backup_saves(home: &Path) -> Result<String, String> {
    let from = save_folder().ok_or("USERPROFILE is not set")?;
    if !from.is_dir() {
        return Err(format!("No save folder found ({})", from.display()));
    }
    let name = crate::win::timestamp();
    let to = home.join("backup").join("saves").join(&name);
    if to.exists() {
        return Err("A backup with this timestamp already exists; try again.".into());
    }
    let (mut files, mut bytes) = (0, 0);
    copy_dir(&from, &to, &mut files, &mut bytes).map_err(|e| format!("Backup failed: {e}"))?;
    Ok(format!(
        "Saved {files} files ({:.1} MB) to backup\\saves\\{name}",
        bytes as f64 / 1_048_576.0
    ))
}
