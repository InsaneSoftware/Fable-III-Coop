//! The few Windows calls the launcher needs, declared by hand to avoid a dependency.

use std::ffi::c_void;

type Handle = *mut c_void;

const TH32CS_SNAPPROCESS: u32 = 0x2;
const TH32CS_SNAPMODULE: u32 = 0x8;
const TH32CS_SNAPMODULE32: u32 = 0x10;
const PROCESS_VM_OPERATION: u32 = 0x0008;
const PROCESS_VM_READ: u32 = 0x0010;
const PROCESS_VM_WRITE: u32 = 0x0020;
const PAGE_EXECUTE_READWRITE: u32 = 0x40;
const PROCESS_SET_INFORMATION: u32 = 0x0200;
const PROCESS_QUERY_LIMITED_INFORMATION: u32 = 0x1000;

#[repr(C)]
struct ProcessEntry {
    size: u32,
    usage: u32,
    pid: u32,
    heap: usize,
    module: u32,
    threads: u32,
    parent: u32,
    priority: i32,
    flags: u32,
    exe: [u16; 260],
}

#[repr(C)]
struct ModuleEntry {
    size: u32,
    module_id: u32,
    pid: u32,
    global_usage: u32,
    process_usage: u32,
    base: usize,
    base_size: u32,
    handle: Handle,
    name: [u16; 256],
    path: [u16; 260],
}

#[repr(C)]
#[derive(Default)]
struct SystemTime {
    year: u16,
    month: u16,
    day_of_week: u16,
    day: u16,
    hour: u16,
    minute: u16,
    second: u16,
    ms: u16,
}

#[link(name = "kernel32")]
extern "system" {
    fn CreateToolhelp32Snapshot(flags: u32, pid: u32) -> Handle;
    fn Process32FirstW(snapshot: Handle, entry: *mut ProcessEntry) -> i32;
    fn Process32NextW(snapshot: Handle, entry: *mut ProcessEntry) -> i32;
    fn OpenProcess(access: u32, inherit: i32, pid: u32) -> Handle;
    fn GetProcessAffinityMask(process: Handle, process_mask: *mut usize, system_mask: *mut usize) -> i32;
    fn SetProcessAffinityMask(process: Handle, mask: usize) -> i32;
    fn CloseHandle(handle: Handle) -> i32;
    fn GetLocalTime(time: *mut SystemTime);
    fn Module32FirstW(snapshot: Handle, entry: *mut ModuleEntry) -> i32;
    fn Module32NextW(snapshot: Handle, entry: *mut ModuleEntry) -> i32;
    fn ReadProcessMemory(process: Handle, address: usize, buffer: *mut u8, size: usize, read: *mut usize) -> i32;
    fn WriteProcessMemory(process: Handle, address: usize, buffer: *const u8, size: usize, written: *mut usize) -> i32;
    fn VirtualProtectEx(process: Handle, address: usize, size: usize, protect: u32, old: *mut u32) -> i32;
    fn FlushInstructionCache(process: Handle, address: usize, size: usize) -> i32;
}

#[repr(C)]
#[derive(Default, Clone, Copy)]
struct Rect {
    left: i32,
    top: i32,
    right: i32,
    bottom: i32,
}

#[repr(C)]
#[derive(Default)]
struct MonitorInfo {
    size: u32,
    monitor: Rect,
    work: Rect,
    flags: u32,
}

#[repr(C)]
struct BrowseInfo {
    owner: Handle,
    root: *const c_void,
    display_name: *mut u16,
    title: *const u16,
    flags: u32,
    callback: *const c_void,
    param: isize,
    image: i32,
}

#[link(name = "shell32")]
extern "system" {
    fn SHBrowseForFolderW(info: *const BrowseInfo) -> *mut c_void;
    fn SHGetPathFromIDListW(item: *const c_void, path: *mut u16) -> i32;
}

#[link(name = "ole32")]
extern "system" {
    fn CoInitializeEx(reserved: *const c_void, model: u32) -> i32;
    fn CoTaskMemFree(memory: *mut c_void);
}

/// Shows Windows' "choose a folder" dialog and waits for it. `None` when cancelled.
/// Call it from a thread of its own: it blocks until the dialog closes.
pub fn pick_folder(title: &str) -> Option<std::path::PathBuf> {
    use std::os::windows::ffi::OsStringExt;
    let title: Vec<u16> = title.encode_utf16().chain(Some(0)).collect();
    let mut name = [0u16; 260];
    let mut path = [0u16; 1024];
    unsafe {
        CoInitializeEx(std::ptr::null(), 2); // apartment threaded, needed by the new-style dialog
        let info = BrowseInfo {
            owner: std::ptr::null_mut(),
            root: std::ptr::null(),
            display_name: name.as_mut_ptr(),
            title: title.as_ptr(),
            flags: 0x1 | 0x40 | 0x200, // file-system folders only, new style, no "New folder" button
            callback: std::ptr::null(),
            param: 0,
            image: 0,
        };
        let item = SHBrowseForFolderW(&info);
        if item.is_null() {
            return None;
        }
        let ok = SHGetPathFromIDListW(item, path.as_mut_ptr());
        CoTaskMemFree(item);
        if ok == 0 {
            return None;
        }
    }
    let len = path.iter().position(|c| *c == 0).unwrap_or(0);
    Some(std::ffi::OsString::from_wide(&path[..len]).into())
}

#[link(name = "user32")]
extern "system" {
    fn EnumDisplaySettingsW(device: *const u16, mode: u32, devmode: *mut u32) -> i32;
    fn EnumWindows(callback: extern "system" fn(Handle, isize) -> i32, param: isize) -> i32;
    fn GetWindowThreadProcessId(window: Handle, pid: *mut u32) -> u32;
    fn IsWindowVisible(window: Handle) -> i32;
    fn IsIconic(window: Handle) -> i32;
    fn GetWindowLongPtrW(window: Handle, index: i32) -> isize;
    fn SetWindowLongPtrW(window: Handle, index: i32, value: isize) -> isize;
    fn SetWindowPos(window: Handle, after: Handle, x: i32, y: i32, cx: i32, cy: i32, flags: u32) -> i32;
    fn MonitorFromWindow(window: Handle, flags: u32) -> Handle;
    fn GetMonitorInfoW(monitor: Handle, info: *mut MonitorInfo) -> i32;
    fn GetClientRect(window: Handle, rect: *mut Rect) -> i32;
    fn GetWindowRect(window: Handle, rect: *mut Rect) -> i32;
}

const GWL_STYLE: i32 = -16;
const GWL_EXSTYLE: i32 = -20;
const WS_CAPTION: isize = 0x00C0_0000;
/// Caption, sizing frame, system menu, minimise and maximise boxes.
const WS_FRAME_BITS: isize = 0x00CF_0000;
/// Dialog frame, window edge, client edge, static edge.
const WS_EX_FRAME_BITS: isize = 0x0002_0301;

struct WindowSearch {
    pid: u32,
    found: Vec<Handle>,
}

extern "system" fn collect_window(window: Handle, param: isize) -> i32 {
    let search = unsafe { &mut *(param as *mut WindowSearch) };
    let mut pid = 0u32;
    unsafe { GetWindowThreadProcessId(window, &mut pid) };
    if pid == search.pid && unsafe { IsWindowVisible(window) } != 0 {
        search.found.push(window);
    }
    1
}

/// Makes the game's main window a borderless window that covers its whole monitor: removes
/// the title bar and frame and sizes the window to the monitor. The game may render at any
/// resolution; Direct3D scales its picture to the window. Returns `None` when there is
/// nothing to do, otherwise the monitor size.
pub fn make_borderless(pid: u32) -> Option<(i32, i32)> {
    let mut search = WindowSearch { pid, found: Vec::new() };
    unsafe { EnumWindows(collect_window, &mut search as *mut WindowSearch as isize) };
    for window in search.found {
        unsafe {
            let style = GetWindowLongPtrW(window, GWL_STYLE);
            let mut client = Rect::default();
            GetClientRect(window, &mut client);
            // Skip message boxes and minimised windows.
            if IsIconic(window) != 0 || client.right < 640 || client.bottom < 400 {
                continue;
            }
            let mut info = MonitorInfo { size: std::mem::size_of::<MonitorInfo>() as u32, ..Default::default() };
            if GetMonitorInfoW(MonitorFromWindow(window, 2), &mut info) == 0 {
                continue;
            }
            let m = info.monitor;
            let mut now = Rect::default();
            GetWindowRect(window, &mut now);
            let framed = style & WS_CAPTION == WS_CAPTION;
            let placed = (now.left, now.top, now.right, now.bottom) == (m.left, m.top, m.right, m.bottom);
            if !framed && placed {
                continue;
            }
            if framed {
                SetWindowLongPtrW(window, GWL_STYLE, style & !WS_FRAME_BITS);
                let ex = GetWindowLongPtrW(window, GWL_EXSTYLE);
                SetWindowLongPtrW(window, GWL_EXSTYLE, ex & !WS_EX_FRAME_BITS);
            }
            // SWP_NOZORDER | SWP_NOACTIVATE | SWP_FRAMECHANGED | SWP_NOSENDCHANGING. The last one
            // matters: the game answers the "about to resize" message by forcing the window
            // back to its render resolution, so a window smaller than that is refused without it.
            SetWindowPos(window, std::ptr::null_mut(), m.left, m.top, m.right - m.left, m.bottom - m.top, 0x4 | 0x10 | 0x20 | 0x400);
            return Some((m.right - m.left, m.bottom - m.top));
        }
    }
    None
}

/// The primary display's current resolution.
pub fn desktop_resolution() -> Option<(u32, u32)> {
    let mut dm = [0u32; 55];
    dm[17] = 220;
    // ENUM_CURRENT_SETTINGS
    (unsafe { EnumDisplaySettingsW(std::ptr::null(), u32::MAX, dm.as_mut_ptr()) } != 0).then_some((dm[43], dm[44]))
}

/// Every running process as (lower-case exe name, process id).
pub fn processes() -> Vec<(String, u32)> {
    let mut out = Vec::new();
    unsafe {
        let snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
        if snap as isize == -1 {
            return out;
        }
        let mut e: ProcessEntry = std::mem::zeroed();
        e.size = std::mem::size_of::<ProcessEntry>() as u32;
        let mut more = Process32FirstW(snap, &mut e);
        while more != 0 {
            let len = e.exe.iter().position(|c| *c == 0).unwrap_or(e.exe.len());
            out.push((String::from_utf16_lossy(&e.exe[..len]).to_lowercase(), e.pid));
            more = Process32NextW(snap, &mut e);
        }
        CloseHandle(snap);
    }
    out
}

/// Process ids of every running process with this exe name (lower case).
pub fn pids(name: &str) -> Vec<u32> {
    processes().into_iter().filter(|(n, _)| n == name).map(|(_, p)| p).collect()
}

/// Restrict a process to the first `cores` logical cores. Returns the mask that was set.
pub fn limit_cores(pid: u32, cores: u32) -> Result<usize, String> {
    unsafe {
        let h = OpenProcess(PROCESS_SET_INFORMATION | PROCESS_QUERY_LIMITED_INFORMATION, 0, pid);
        if h.is_null() {
            return Err(format!("could not open process {pid}: {}", std::io::Error::last_os_error()));
        }
        let (mut process_mask, mut system_mask) = (0usize, 0usize);
        if GetProcessAffinityMask(h, &mut process_mask, &mut system_mask) == 0 {
            system_mask = usize::MAX;
        }
        let wanted = if cores >= usize::BITS { usize::MAX } else { (1usize << cores) - 1 };
        let mask = wanted & system_mask;
        let result = if mask == 0 {
            Err("no usable cores in the requested range".to_string())
        } else if SetProcessAffinityMask(h, mask) == 0 {
            Err(format!("SetProcessAffinityMask failed: {}", std::io::Error::last_os_error()))
        } else {
            Ok(mask)
        };
        CloseHandle(h);
        result
    }
}

/// Where a module (lower-case file name) is loaded in a process. `None` while the process
/// is still too young to list its modules.
pub fn module_base(pid: u32, name: &str) -> Option<usize> {
    unsafe {
        let snap = CreateToolhelp32Snapshot(TH32CS_SNAPMODULE | TH32CS_SNAPMODULE32, pid);
        if snap as isize == -1 {
            return None;
        }
        let mut e: ModuleEntry = std::mem::zeroed();
        e.size = std::mem::size_of::<ModuleEntry>() as u32;
        let mut found = None;
        let mut more = Module32FirstW(snap, &mut e);
        while more != 0 {
            let len = e.name.iter().position(|c| *c == 0).unwrap_or(e.name.len());
            if String::from_utf16_lossy(&e.name[..len]).to_lowercase() == name {
                found = Some(e.base);
                break;
            }
            more = Module32NextW(snap, &mut e);
        }
        CloseHandle(snap);
        found
    }
}

/// Replaces bytes in the memory of a running process (nothing on disk changes). The bytes
/// there must equal `expect`; anything else is refused, so a different game version is
/// left alone.
pub fn patch_memory(pid: u32, address: usize, expect: &[u8], new: &[u8]) -> Result<(), String> {
    unsafe {
        let h = OpenProcess(PROCESS_VM_OPERATION | PROCESS_VM_READ | PROCESS_VM_WRITE, 0, pid);
        if h.is_null() {
            return Err(format!("could not open process {pid}: {}", std::io::Error::last_os_error()));
        }
        let mut now = vec![0u8; expect.len()];
        let mut n = 0usize;
        let result = if ReadProcessMemory(h, address, now.as_mut_ptr(), now.len(), &mut n) == 0 || n != now.len() {
            Err(format!("could not read game memory: {}", std::io::Error::last_os_error()))
        } else if now == new {
            Ok(())
        } else if now != expect {
            Err("this game version has different code there; left untouched".to_string())
        } else {
            let mut old = 0u32;
            if VirtualProtectEx(h, address, new.len(), PAGE_EXECUTE_READWRITE, &mut old) == 0 {
                Err(format!("could not unprotect game memory: {}", std::io::Error::last_os_error()))
            } else {
                let ok = WriteProcessMemory(h, address, new.as_ptr(), new.len(), &mut n) != 0 && n == new.len();
                let error = std::io::Error::last_os_error();
                VirtualProtectEx(h, address, new.len(), old, &mut old);
                FlushInstructionCache(h, address, new.len());
                if ok { Ok(()) } else { Err(format!("could not write game memory: {error}")) }
            }
        };
        CloseHandle(h);
        result
    }
}

/// Resolutions the primary display offers, largest first.
pub fn display_modes() -> Vec<(u32, u32)> {
    let mut modes: Vec<(u32, u32)> = Vec::new();
    // DEVMODEW is 220 bytes: dmSize is the u16 at byte 68, width and height the u32s at 172 and 176.
    let mut dm = [0u32; 55];
    let mut i = 0;
    loop {
        dm[17] = 220;
        if unsafe { EnumDisplaySettingsW(std::ptr::null(), i, dm.as_mut_ptr()) } == 0 {
            break;
        }
        let mode = (dm[43], dm[44]);
        if mode.0 >= 800 && mode.1 >= 600 && !modes.contains(&mode) {
            modes.push(mode);
        }
        i += 1;
    }
    modes.sort_by(|a, b| b.cmp(a));
    modes
}

/// Local time as `2026-12-23_21-05-09`, for folder names.
pub fn timestamp() -> String {
    let mut t = SystemTime::default();
    unsafe { GetLocalTime(&mut t) };
    format!("{:04}-{:02}-{:02}_{:02}-{:02}-{:02}", t.year, t.month, t.day, t.hour, t.minute, t.second)
}
