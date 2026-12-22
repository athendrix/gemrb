// SPDX-FileCopyrightText: 2026 Contributors to the GemRB project <https://gemrb.org>
//
// SPDX-License-Identifier: GPL-2.0-or-later

//! Desync recovery with our game (fork/VALHALLA.md, "Desync recovery"; Valhalla SPEC §20.6a): two
//! devices of `valhalla-net` in one process, joined over QUIC on this machine. Once both play, the
//! joiner's server gets another XP value for one character (found in its memory by the character's
//! ability scores), as a drifted simulation would. The check waits for the desync, the report and
//! the host's state, then compares both servers' states and what each player's client shows.
//!
//!   resync-check GAME.hall OUT_DIR STR,STREXTRA,INT,WIS,DEX,CON,CHR [PORT]
//!
//! Use scores no other character of the game has. Environment: HZ (frames a second, 15), SETTLE
//! (frames between the join and the drift, 400), AFTER (frames to wait for the client, 1200), CLICKS,
//! VERBOSE. A client's memory also holds freed copies of old sheets, which nothing corrects: the check
//! passes when as many copies show the host's value as before the drift, and says how many old ones are left.
use anyhow::{Context, Result, bail};
use std::path::{Path, PathBuf};
use std::sync::{Arc, Mutex};
use std::time::{Duration, Instant};
use valhalla_net::{NetOptions, NetPlay, Notice};
use valhalla_runtime::session::SessionOptions;
use valhalla_runtime::{Desk, Game, LoadOptions, Pad, Runtime};

/// Where the ability scores (IE_STR 36 .. IE_CHR 42) stand in memory as consecutive u32; XP (IE_XP 44) follows.
fn sheets(g: &mut Game, scores: &[u32]) -> Vec<(usize, u32)> {
    let len = g.memory_bytes();
    let mem = g.read_memory(0, len).unwrap_or_default();
    let pat: Vec<u8> = scores.iter().flat_map(|s| s.to_le_bytes()).collect();
    let mut out = Vec::new();
    for at in (0..mem.len().saturating_sub(pat.len() + 8)).step_by(4) {
        if mem[at..at + pat.len()] == pat[..] {
            let xp = at + 8 * 4;
            out.push((xp, u32::from_le_bytes(mem[xp..xp + 4].try_into().unwrap())));
        }
    }
    out
}

/// CLICKS="FRAME:X,Y FRAME:X,Y": left clicks, counted from the device's own start (12 frames held), in
/// the manifest's logical units: what brings a client from its start screen into the game.
fn clicks() -> Result<Vec<(u64, i16, i16)>> {
    let text = std::env::var("CLICKS").unwrap_or_default();
    text.split_whitespace()
        .map(|c| {
            let (f, p) = c.split_once(':').context("CLICKS: FRAME:X,Y")?;
            let (x, y) = p.split_once(',').context("CLICKS: FRAME:X,Y")?;
            Ok((f.parse()?, x.parse()?, y.parse()?))
        })
        .collect()
}

struct Dev {
    clicks: Vec<(u64, i16, i16)>,
    frames: u64,
    name: &'static str,
    net: NetPlay,
    log: Arc<Mutex<Vec<String>>>,
}

impl Dev {
    fn new(rt: &Runtime, rom: &Arc<valhalla_format::Rom>, dir: &Path, name: &'static str, port: u16, join: Option<std::net::SocketAddr>) -> Result<Self> {
        let home = dir.join(name);
        std::fs::create_dir_all(&home)?;
        let log = Arc::new(Mutex::new(Vec::new()));
        let (l1, l2) = (log.clone(), log.clone());
        let config = valhalla_net::Config { diag_dir: Some(home.join("desync")), ..Default::default() };
        let (net, notices) = NetPlay::new(
            rt,
            rom.clone(),
            1,
            Box::new(move |seed| {
                let l = l1.clone();
                SessionOptions { seed, log: Some(Arc::new(move |s: &str| l.lock().unwrap().push(format!("server: {s}")))), ..Default::default() }
            }),
            Box::new(move |_| {
                let l = l2.clone();
                LoadOptions { log: Some(Box::new(move |s: &str| l.lock().unwrap().push(format!("client: {s}")))), ..Default::default() }
            }),
            NetOptions { nearby: false, port, join, identity: home.join("device.key"), seed: 7, config, ..Default::default() },
        )?;
        for n in notices {
            println!("{name}: {n}");
        }
        Ok(Self { clicks: clicks()?, frames: 0, name, net, log })
    }

    fn frame(&mut self, rt: &Runtime, step: u64) -> Result<Vec<Notice>> {
        let f = self.frames;
        self.frames += 1;
        if let Some(&(at, x, y)) = self.clicks.iter().rev().find(|c| f + 10 >= c.0) {
            let seat = self.net.seats()[0];
            let desk = Desk { x, y, buttons: u8::from(f >= at && f < at + 12) * Desk::LEFT, flags: Desk::INSIDE | Desk::SAFE, ..Default::default() };
            self.net.session().set_desk(seat, Some(desk));
        }
        let n = self.net.frame(rt, &[Some(Pad::default())])?;
        for x in &n {
            println!("[{step:>6}] {}: {x}", self.name);
        }
        for l in self.log.lock().unwrap().drain(..) {
            println!("[{step:>6}] {} {l}", self.name);
        }
        let seat = self.net.seats()[0];
        self.net.session().render(seat)?;
        Ok(n)
    }

    fn shot(&mut self, dir: &Path, what: &str) -> Result<()> {
        let seat = self.net.seats()[0];
        if let Some(f) = self.net.session().render(seat)? {
            let mut b = format!("P6\n{} {}\n255\n", f.width, f.height).into_bytes();
            for p in f.rgba.chunks_exact(4) {
                b.extend_from_slice(&p[..3]);
            }
            std::fs::write(dir.join(format!("{}-{what}.ppm", self.name)), b)?;
        }
        Ok(())
    }

    fn xp(&mut self, scores: &[u32]) -> (Vec<u32>, Vec<u32>) {
        let seat = self.net.seats()[0];
        let only = |v: Vec<(usize, u32)>| v.into_iter().map(|x| x.1).collect::<Vec<_>>();
        let s = only(sheets(self.net.session().server(), scores));
        let c = self.net.session().client(seat).map(|c| only(sheets(c, scores))).unwrap_or_default();
        (s, c)
    }
}

fn main() -> Result<()> {
    let a: Vec<String> = std::env::args().collect();
    if a.len() < 4 {
        bail!("usage: resync-check GAME.hall OUT_DIR STR,STREXTRA,INT,WIS,DEX,CON,CHR [PORT]");
    }
    let out = PathBuf::from(&a[2]);
    let scores: Vec<u32> = a[3].split(',').map(|s| s.trim().parse()).collect::<Result<_, _>>().context("the ability scores")?;
    if scores.len() != 7 {
        bail!("seven ability scores");
    }
    let port: u16 = a.get(4).map_or(Ok(47931), |p| p.parse())?;
    let settle: u64 = std::env::var("SETTLE").ok().map_or(Ok(400), |s| s.parse())?;
    let after: u64 = std::env::var("AFTER").ok().map_or(Ok(1200), |s| s.parse())?;
    let rom = Arc::new(valhalla_format::Rom::open(Path::new(&a[1])).with_context(|| a[1].clone())?);
    let rt = Runtime::new()?;
    let mut host = Dev::new(&rt, &rom, &out, "host", port, None)?;
    let mut both = true;
    for s in 0..30 {
        host.frame(&rt, s)?;
    }
    let mut join = Dev::new(&rt, &rom, &out, "joiner", port + 1, Some(([127, 0, 0, 1], port).into()))?;
    let mut connected: Option<u64> = None;
    let mut poked: Option<u64> = None;
    let mut repaired: Option<(u64, Instant)> = None;
    // the client's copies with the host's value: before the drift, while it drifted, after the repair
    let (mut before, mut drifted, mut now) = (0, 0, 0);
    let right = |h: &[u32], c: &[u32]| c.iter().filter(|x| h.contains(x)).count();
    let mut t_poke = Instant::now();
    let mut slowest = Duration::ZERO;
    // the manifest's tick_hz (15), as a real host runs a session
    let hz: u64 = std::env::var("HZ").ok().map_or(Ok(15), |s| s.parse::<u64>())?.clamp(1, 240);
    let step_time = Duration::from_micros(1_000_000 / hz);
    let mut step = 30u64;
    loop {
        let t = Instant::now();
        host.frame(&rt, step)?;
        let tj = Instant::now();
        if join.frame(&rt, step)?.iter().any(|n| matches!(n, Notice::Connected { .. })) {
            connected = Some(step);
        }
        if poked.is_some() {
            slowest = slowest.max(tj.elapsed());
        }
        if let (Some(c), None) = (connected, poked) {
            if step == c + settle {
                println!("before: host xp {:?}, joiner xp {:?} (server, client)", host.xp(&scores), join.xp(&scores));
                println!("server memory {:.1} MiB; stats: {}", join.net.session().server().memory_bytes() as f64 / 1048576.0, join.net.status_line());
                host.shot(&out, "1-before")?;
                join.shot(&out, "1-before")?;
                let found = sheets(join.net.session().server(), &scores);
                if found.is_empty() {
                    bail!("no character with these ability scores in the server's memory");
                }
                for (at, xp) in &found {
                    join.net.session().server().poke_memory(*at, &(xp + 12345).to_le_bytes());
                }
                println!("[{step:>6}] the joiner's server drifts: {} copies of the XP changed by 12345", found.len());
                before = right(&host.xp(&scores).0, &join.xp(&scores).1);
                poked = Some(step);
                t_poke = Instant::now();
            }
        }
        if poked.is_some() && repaired.is_none() && join.net.replicated().stats().resyncs > 0 {
            println!("[{step:>6}] resynced {:.2} s after the drift; just after: joiner xp {:?}", t_poke.elapsed().as_secs_f64(), join.xp(&scores));
            join.shot(&out, "2-resynced")?;
            repaired = Some((step, Instant::now()));
        }
        if poked.is_some_and(|p| step == p + 15) {
            drifted = right(&host.xp(&scores).0, &join.xp(&scores).1);
            println!("[{step:>6}] drifted: joiner xp {:?}", join.xp(&scores));
        }
        if let Some((r, at)) = repaired {
            // the client follows with the server's next refresh round (Valhalla::DetailRefreshTicks)
            if step % 15 == 0 && step > r {
                let (h, j) = (host.xp(&scores).0, join.xp(&scores).1);
                if std::env::var_os("VERBOSE").is_some() {
                    println!("[{step:>6}] joiner's client: {j:?}");
                }
                now = right(&h, &j);
                if drifted < before && now >= before {
                    println!("[{step:>6}] the joiner's client shows the host's values {:.2} s after the repair ({now} copies, {} old ones left)", at.elapsed().as_secs_f64(), j.len() - now);
                    break;
                }
            }
            if step == r + after {
                break;
            }
        }
        if step > 30 + settle + 3000 + after || connected.is_none() && step > 3000 {
            both = false;
            break;
        }
        step += 1;
        if let Some(left) = step_time.checked_sub(t.elapsed()) {
            std::thread::sleep(left);
        }
    }
    host.shot(&out, "3-after")?;
    join.shot(&out, "3-after")?;
    let (h, j) = (host.xp(&scores), join.xp(&scores));
    println!("after: host xp {h:?}, joiner xp {j:?} (server, client)");
    let (sh, sj) = (host.net.replicated().stats().clone(), join.net.replicated().stats().clone());
    println!("host: hashes ok {} desyncs {}; joiner: hashes ok {} desyncs {} resyncs {}", sh.hashes_matched, sh.desyncs, sj.hashes_matched, sj.desyncs, sj.resyncs);
    println!("the joiner's slowest frame after the drift: {:.1} ms", slowest.as_secs_f64() * 1e3);
    let mut ok = both && repaired.is_some() && sj.resyncs >= 1;
    if h.0 != j.0 {
        println!("FAILED: the servers' sheets differ");
        ok = false;
    }
    println!("the client's copies with the host's value: {before} before the drift, {drifted} during, {now} after");
    if drifted >= before {
        println!("FAILED: the joiner's client never showed the drift: nothing checked");
        ok = false;
    } else if now < before {
        println!("FAILED: the joiner's client still shows what its drifted server sent");
        ok = false;
    }
    println!("{}", if ok { "resync check: repaired, and the client shows the host's game" } else { "resync check FAILED" });
    std::process::exit(if ok { 0 } else { 1 });
}
