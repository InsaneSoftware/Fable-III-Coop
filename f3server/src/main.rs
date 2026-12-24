//! f3server: directory and packet relay for Fable III co-op through f3xlive.
//!
//! One port number, used for both TCP and UDP (default 31003).
//!
//! TCP, text lines (see PROTOCOL.md):
//!   client: HELLO 1 <xuid hex> <name>        server: WELCOME <vip> <token hex>
//!   client: SESSION <rest of line>           server to the others: PEER <xuid> <vip> <name> <rest>
//!   client: NOSESSION                        server to the others: PEER <xuid> <vip> <name> -
//!   client: PING                             server: PONG
//!   on disconnect                            server to the others: GONE <xuid>
//! The server does not look inside the session text; the DLLs agree on it between them.
//!
//! UDP, binary:
//!   "F3" 01 <token 8 bytes>                  ties the sender's address to a client; answered with "F3" 01
//!   "F3" 02 <vip 4 bytes> <payload>          to the server: vip is the destination;
//!                                            from the server: vip is the sender
//!
//! Every client is every other client's friend. No accounts, no passwords: run it for
//! people you trust, or keep the port closed to the outside.

use std::collections::HashMap;
use std::io::{BufRead, BufReader, Read, Write};
use std::net::{Ipv4Addr, SocketAddr, TcpListener, TcpStream, UdpSocket};
use std::sync::{Arc, Mutex};
use std::time::{Duration, SystemTime, UNIX_EPOCH};

const DEFAULT_PORT: u16 = 31003;
const MAX_LINE: usize = 8192;
const MAX_CLIENTS: usize = 64;

struct Client {
    xuid: u64,
    name: String,
    vip: Ipv4Addr,
    token: u64,
    stream: TcpStream,
    session: Option<String>,
    udp: Option<SocketAddr>,
}

#[derive(Default)]
struct State {
    next_id: u32,
    clients: HashMap<u32, Client>,
    by_udp: HashMap<SocketAddr, u32>,
}

type Shared = Arc<Mutex<State>>;

fn now() -> String {
    let s = SystemTime::now().duration_since(UNIX_EPOCH).map(|d| d.as_secs()).unwrap_or(0);
    format!("{:02}:{:02}:{:02}", (s / 3600) % 24, (s / 60) % 60, s % 60)
}

macro_rules! log {
    ($($a:tt)*) => { println!("{} {}", now(), format!($($a)*)) };
}

fn token() -> u64 {
    // No random crate: mix the clock with a hasher seeded by the standard library.
    use std::collections::hash_map::RandomState;
    use std::hash::{BuildHasher, Hasher};
    let mut h = RandomState::new().build_hasher();
    h.write_u128(SystemTime::now().duration_since(UNIX_EPOCH).map(|d| d.as_nanos()).unwrap_or(0));
    h.finish() | 1
}

fn peer_line(c: &Client) -> String {
    format!("PEER {:016x} {} {} {}\n", c.xuid, c.vip, c.name, c.session.as_deref().unwrap_or("-"))
}

fn send(stream: &TcpStream, line: &str) {
    let mut s = stream;
    let _ = s.write_all(line.as_bytes());
}

fn broadcast(st: &State, except: u32, line: &str) {
    for (id, c) in &st.clients {
        if *id != except {
            send(&c.stream, line);
        }
    }
}

fn remove(st: &mut State, id: u32, why: &str) {
    if let Some(c) = st.clients.remove(&id) {
        if let Some(a) = c.udp {
            st.by_udp.remove(&a);
        }
        let _ = c.stream.shutdown(std::net::Shutdown::Both);
        log!("{} ({:016x}, {}) left: {}", c.name, c.xuid, c.vip, why);
        broadcast(st, id, &format!("GONE {:016x}\n", c.xuid));
    }
}

fn clean_name(s: &str) -> String {
    let n: String = s.chars().filter(|c| c.is_ascii_alphanumeric() || *c == '_' || *c == '-').take(15).collect();
    if n.is_empty() { "Player".into() } else { n }
}

fn handle(stream: TcpStream, addr: SocketAddr, shared: Shared) {
    let _ = stream.set_nodelay(true);
    let _ = stream.set_read_timeout(Some(Duration::from_secs(60)));
    let _ = stream.set_write_timeout(Some(Duration::from_secs(5)));
    let mut reader = BufReader::new(match stream.try_clone() {
        Ok(s) => s,
        Err(_) => return,
    });
    let mut my_id: Option<u32> = None;
    let mut line = String::new();
    let why = loop {
        line.clear();
        match (&mut reader).take(MAX_LINE as u64).read_line(&mut line) {
            Ok(0) => break "connection closed".to_string(),
            Ok(_) if !line.ends_with('\n') => break "line too long".to_string(),
            Ok(_) => {}
            Err(e) => break format!("read error: {}", e.kind()),
        }
        let text = line.trim_end();
        let (cmd, rest) = text.split_once(' ').unwrap_or((text, ""));
        match (cmd, my_id) {
            ("HELLO", None) => {
                let p: Vec<&str> = rest.split(' ').collect();
                let xuid = p.get(1).and_then(|x| u64::from_str_radix(x, 16).ok());
                let (Some(&"1"), Some(xuid)) = (p.first(), xuid) else {
                    send(&stream, "ERROR bad hello\n");
                    break "bad hello".to_string();
                };
                let name = clean_name(p.get(2).copied().unwrap_or(""));
                let mut st = shared.lock().unwrap();
                // The same player signing in again replaces the old connection.
                let old: Vec<u32> = st.clients.iter().filter(|(_, c)| c.xuid == xuid).map(|(i, _)| *i).collect();
                for i in old {
                    remove(&mut st, i, "signed in again");
                }
                if st.clients.len() >= MAX_CLIENTS {
                    send(&stream, "ERROR server full\n");
                    break "server full".to_string();
                }
                // Virtual addresses 10.254.0.2 .. 10.254.255.254, never reused while the server runs
                // until the counter wraps.
                let vip = loop {
                    st.next_id = st.next_id % 65000 + 1;
                    let n = st.next_id + 1;
                    let v = Ipv4Addr::new(10, 254, (n >> 8) as u8, (n & 255) as u8);
                    if n & 255 != 0 && n & 255 != 255 && !st.clients.values().any(|c| c.vip == v) {
                        break v;
                    }
                };
                let id = st.next_id;
                let Ok(out) = stream.try_clone() else { break "clone failed".to_string() };
                let c = Client { xuid, name: name.clone(), vip, token: token(), stream: out, session: None, udp: None };
                send(&stream, &format!("WELCOME {} {:016x}\n", vip, c.token));
                for other in st.clients.values() {
                    send(&stream, &peer_line(other));
                }
                broadcast(&st, id, &peer_line(&c));
                log!("{} ({:016x}) joined from {} as {}; {} online", name, xuid, addr, vip, st.clients.len() + 1);
                st.clients.insert(id, c);
                my_id = Some(id);
            }
            ("SESSION", Some(id)) | ("NOSESSION", Some(id)) => {
                let mut st = shared.lock().unwrap();
                let Some(c) = st.clients.get_mut(&id) else { break "replaced".to_string() };
                let new = if cmd == "SESSION" && !rest.is_empty() { Some(rest.to_string()) } else { None };
                if c.session.is_some() != new.is_some() {
                    log!("{} {}", c.name, if new.is_some() { "published a session" } else { "removed its session" });
                }
                c.session = new;
                let l = peer_line(c);
                broadcast(&st, id, &l);
            }
            // "INVITE <xuid>": pass an invitation on to that player as "INVITED <our xuid>".
            ("INVITE", Some(id)) => {
                let st = shared.lock().unwrap();
                let Some(me) = st.clients.get(&id) else { break "replaced".to_string() };
                let target = u64::from_str_radix(rest.trim(), 16).ok();
                match st.clients.values().find(|c| Some(c.xuid) == target && c.xuid != me.xuid) {
                    Some(to) => {
                        send(&to.stream, &format!("INVITED {:016x}\n", me.xuid));
                        log!("{} invited {}", me.name, to.name);
                    }
                    None => send(&stream, "ERROR no such player\n"),
                }
            }
            ("PING", _) => send(&stream, "PONG\n"),
            _ => {
                send(&stream, "ERROR unknown command\n");
            }
        }
    };
    if let Some(id) = my_id {
        remove(&mut shared.lock().unwrap(), id, &why);
    } else {
        log!("{} dropped before hello: {}", addr, why);
    }
}

fn udp_loop(sock: UdpSocket, shared: Shared) {
    let mut buf = [0u8; 2048];
    let mut out = [0u8; 2048];
    loop {
        let (n, from) = match sock.recv_from(&mut buf) {
            Ok(x) => x,
            Err(_) => continue, // Windows reports ICMP errors of earlier sends here
        };
        if n < 3 || &buf[..2] != b"F3" {
            continue;
        }
        match buf[2] {
            1 if n >= 11 => {
                let tok = u64::from_le_bytes(buf[3..11].try_into().unwrap());
                let mut st = shared.lock().unwrap();
                let found = st.clients.iter().find(|(_, c)| c.token == tok).map(|(i, c)| (*i, c.udp));
                if let Some((id, old)) = found {
                    if old != Some(from) {
                        if let Some(o) = old {
                            st.by_udp.remove(&o);
                        }
                        st.by_udp.insert(from, id);
                        let c = st.clients.get_mut(&id).unwrap();
                        c.udp = Some(from);
                        log!("{} relays through {}", c.name, from);
                    }
                    let _ = sock.send_to(b"F3\x01", from);
                }
            }
            2 if n >= 7 => {
                let dst = Ipv4Addr::new(buf[3], buf[4], buf[5], buf[6]);
                let target = {
                    let st = shared.lock().unwrap();
                    let Some(src) = st.by_udp.get(&from).and_then(|i| st.clients.get(i)) else { continue };
                    let Some(d) = st.clients.values().find(|c| c.vip == dst) else { continue };
                    let Some(to) = d.udp else { continue };
                    (src.vip, to)
                };
                out[..3].copy_from_slice(b"F3\x02");
                out[3..7].copy_from_slice(&target.0.octets());
                out[7..n].copy_from_slice(&buf[7..n]);
                let _ = sock.send_to(&out[..n], target.1);
            }
            _ => {}
        }
    }
}

fn main() {
    let port = std::env::args().nth(1).and_then(|a| a.parse::<u16>().ok()).unwrap_or(DEFAULT_PORT);
    let shared: Shared = Arc::new(Mutex::new(State::default()));
    let listener = TcpListener::bind(("0.0.0.0", port)).unwrap_or_else(|e| {
        eprintln!("cannot listen on TCP port {}: {}", port, e);
        std::process::exit(1);
    });
    let udp = UdpSocket::bind(("0.0.0.0", port)).unwrap_or_else(|e| {
        eprintln!("cannot open UDP port {}: {}", port, e);
        std::process::exit(1);
    });
    log!("f3server listening on TCP and UDP port {}", port);
    {
        let s = shared.clone();
        std::thread::spawn(move || udp_loop(udp, s));
    }
    for conn in listener.incoming() {
        let Ok(stream) = conn else { continue };
        let addr = stream.peer_addr().unwrap_or_else(|_| SocketAddr::from(([0, 0, 0, 0], 0)));
        let s = shared.clone();
        std::thread::spawn(move || handle(stream, addr, s));
    }
}
