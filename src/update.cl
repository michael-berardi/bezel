// SPDX-License-Identifier: Apache-2.0
// `bezel update`, the daily release check and its notice. `bezel build` puts
// an empty copy of this module in the apps it makes: they never check.
#[axiom] extern "C" fn bezel_tty(fd: i64) -> i64;
#[axiom] extern "C" fn bezel_detach(program: String, a: String, b: String) -> i64;
#[axiom] extern "C" fn bezel_lock(dir: String, tries: i64) -> i64;
#[axiom] extern "C" fn bezel_unlock() -> i64;
#[axiom] extern "C" fn bezel_exchange(a: String, b: String) -> i64;
#[axiom] extern "C" fn bezel_age(path: String) -> i64;
#[axiom] extern "C" fn bezel_private_dir(path: String) -> i64;
#[axiom] extern "C" fn bezel_missing(path: String) -> i64;
#[axiom] extern "C" fn bezel_plain(s: String, limit: i64) -> String;

struct State {
    latest: String, notes: String, error: String, skipped: String,
    shown: String, asked: String, checked: i64, shown_at: i64
}
struct Settings { auto: bool, notify: bool }
// `how` is empty when Bezel may replace this copy, or says what to do instead.
struct Place { bin: String, sdk: String, how: String }

fn env(name: String) -> String { std::env::var(name).unwrap_or("") }
fn words(line: String) -> Vec<String> {
    let mut list: Vec<String> = Vec::new();
    for word in line.split(" ") { list.push(word); }
    list
}

// x.y.z as one number, or -1 for anything else (prereleases included).
pub fn version_key(v: String) -> i64 {
    let parts = v.split(".");
    if parts.len() != 3 { return -1; }
    let mut key: i64 = 0;
    for part in parts {
        let n = part.parse_i64().unwrap_or(-1);
        if n < 0 || n > 99999 || format!("{}", n) != part { return -1; }
        key = key * 100000 + n;
    }
    key
}
fn newer(candidate: String, current: String) -> bool {
    let key = version_key(candidate);
    key >= 0 && key > version_key(current)
}

// The check result is a cache. The two switches are settings and live apart.
fn folder(variable: String, mac: String, other: String) -> String {
    let base = env(variable);
    if base.starts_with("/") { return crate::join(base, "bezel"); }
    let home = std::env::home_dir();
    if home == "" { return ""; }
    if std::env::os() == "macos" { return crate::join(home, mac); }
    crate::join(home, other)
}
fn cache_dir() -> String { folder("XDG_CACHE_HOME", "Library/Caches/bezel", ".cache/bezel") }
fn config_dir() -> String { folder("XDG_CONFIG_HOME", ".config/bezel", ".config/bezel") }

// One lock for the state and one for the installation, always in this order.
// The system drops them when this process ends, however it ends.
fn lock(at: Place, tries: i64) -> bool {
    let dir = cache_dir();
    if dir == "" || std::fs::create_dir_all(dir.clone()).is_err() || unsafe { bezel_lock(dir, tries) } != 0 { return false; }
    if at.how == "" && unsafe { bezel_lock(std::path::parent(at.sdk), tries) } != 0 { unsafe { bezel_unlock(); } return false; }
    true
}

fn read_json(path: String) -> Json {
    let source = std::fs::read_to_string(path).unwrap_or("{}");
    std::json::parse(source).unwrap_or(std::json::parse("{}").unwrap())
}
fn text(v: Json, key: String) -> String {
    let item = v.get(key);
    if item.is_none() { return ""; }
    item.unwrap().as_str().unwrap_or("")
}
fn number(v: Json, key: String) -> i64 { text(v, key).parse_i64().unwrap_or(0) }
fn pair(key: String, value: String) -> String { crate::quote(key) + ":" + crate::quote(value) }

fn state_file() -> String { crate::join(cache_dir(), "update.json") }
fn settings_file() -> String { crate::join(config_dir(), "settings.json") }

fn load() -> State {
    let v = read_json(state_file());
    State { latest: text(v.clone(), "latest"), notes: text(v.clone(), "notes"), error: text(v.clone(), "error"),
        skipped: text(v.clone(), "skipped"), shown: text(v.clone(), "shown"), asked: text(v.clone(), "asked"),
        checked: number(v.clone(), "checked"), shown_at: number(v, "shown_at") }
}
fn save(s: State) -> bool {
    let body = "{" + pair("latest", s.latest) + "," + pair("notes", s.notes) + "," + pair("error", s.error) + ","
        + pair("skipped", s.skipped) + "," + pair("shown", s.shown) + "," + pair("asked", s.asked) + ","
        + pair("checked", format!("{}", s.checked)) + "," + pair("shown_at", format!("{}", s.shown_at)) + "}\n";
    std::fs::write_atomic(state_file(), body).is_ok()
}
fn settings() -> Settings {
    if unsafe { bezel_missing(settings_file()) } == 1 { return Settings { auto: false, notify: true }; }
    // A file we cannot read may hold a "no", so only a clear "on" counts.
    let v = read_json(settings_file());
    Settings { auto: text(v.clone(), "auto") == "on", notify: text(v, "notify") == "on" }
}
fn on_off(value: bool) -> String { if value { "on" } else { "off" } }
fn drop_file(path: String) -> bool {
    std::fs::remove_file(path.clone());
    let mut args: Vec<String> = Vec::new();
    args.push(std::path::parent(path.clone()));
    // Only an empty folder goes: the web view may keep its own files there.
    std::process::run("/bin/rmdir", args, "/");
    !std::fs::exists(path)
}
// Defaults need no file, so going back to them leaves nothing behind.
fn save_settings(s: Settings) -> bool {
    if !s.auto && s.notify { return drop_file(settings_file()); }
    std::fs::create_dir_all(config_dir()).is_ok() &&
        std::fs::write_atomic(settings_file(), "{" + pair("auto", on_off(s.auto)) + "," + pair("notify", on_off(s.notify)) + "}\n").is_ok()
}

// ~/.curlrc is ignored. Test fixtures use local files or loopback HTTP only.
fn curl(url: String, out: String, seconds: i64, options: String, protocol: String) -> String {
    let mut args = words("--disable --silent --show-error --fail --max-filesize 50000000 --user-agent bezel-update-check " + options);
    if protocol == "=https" { args.push("--tlsv1.2"); }
    if protocol == "=http" { args.push("--noproxy"); args.push("*"); }
    args.push("--proto");
    args.push(protocol);
    args.push("--max-time");
    args.push(format!("{}", seconds));
    args.push("--output");
    args.push(out);
    args.push("--");
    args.push(url);
    let program = if std::env::os() == "windows" { "curl" } else { "/usr/bin/curl" };
    // curl's own limit does not cover everything it can wait for.
    let result = std::process::run_timeout(program, args, "/", (seconds + 1) * 1000);
    if result.ok { return ""; }
    let cause = unsafe { bezel_plain(result.stderr_str, 300) }.trim();
    if cause == "" { "curl could not run" } else { cause }
}

pub fn download(url: String, out: String, seconds: i64, protocol: String) -> String {
    let limit = if protocol == "=http" { "0" } else { "5" };
    curl(url, out, seconds, "--location --max-redirs " + limit, protocol)
}

// The first lines of the release notes, without terminal control codes.
fn summary(body: String) -> String {
    let mut out = String::new();
    let mut count = 0;
    for raw in unsafe { bezel_plain(body, 2000) }.lines() {
        let line = raw.trim();
        if line == "" || count == 12 { continue; }
        out.push_str("  " + line + "\n");
        count += 1;
    }
    out
}

// One anonymous GET. The cause of a failure is kept, and the next automatic
// check still waits a day.
fn check(old: State) -> State {
    let mut s = old;
    s.checked = std::time::unix_secs();
    let tmp = crate::stage_dir();
    if tmp == "" { s.error = "cannot create a temporary folder"; return s; }
    let custom = env("BEZEL_UPDATE_API");
    let mut url = "https://api.github.com/repos/michael-berardi/bezel/releases/latest";
    if custom != "" { url = custom.clone(); }
    let file = crate::join(tmp.clone(), "release.json");
    let cause = curl(url, file.clone(), 3, "--max-redirs 0", if custom != "" { "=file" } else { "=https" });
    let source = std::fs::read_to_string(file).unwrap_or("");
    std::fs::remove_dir_all(tmp);
    if cause != "" { s.error = "release check failed: " + cause; return s; }
    let parsed = std::json::parse(source);
    if parsed.is_err() { s.error = "release check failed: unreadable answer"; return s; }
    let v = parsed.unwrap();
    let mut tag = text(v.clone(), "tag_name");
    if tag == "" { s.error = "release check failed: no release in the answer"; return s; }
    if tag.starts_with("v") { tag = tag.slice(1, tag.len()); }
    // A fresh answer replaces the old one, also when it offers nothing.
    s.error = "";
    s.latest = "";
    s.notes = "";
    let flags = std::json::stringify(v.clone());
    if flags.contains("\"draft\":true") || flags.contains("\"prerelease\":true") || version_key(tag.clone()) < 0 { return s; }
    s.latest = tag;
    s.notes = summary(text(v, "body"));
    s
}

// Only `make install` gives Bezel a folder of its own (share/bezel), so only
// that layout is replaced. Anything else may sit among the user's files.
fn place() -> Place {
    let bin = crate::program_path();
    let dir = std::path::parent(bin.clone());
    let sdk = crate::join(std::path::parent(dir.clone()), "share/bezel");
    let marker = "platform/bezel_clack_bridge.c";
    let mut how = "in your Bezel checkout run: git pull && make install PREFIX=<where you installed it>";
    if bin.contains("/Cellar/") { how = "Homebrew installed this copy; run: brew upgrade bezel"; }
    else if std::fs::exists(crate::join(dir.clone(), marker)) && !std::fs::exists(crate::join(dir, ".git")) {
        how = "unpack the new download into a new folder: https://github.com/michael-berardi/bezel/releases/latest";
    } else if std::env::os() == "macos" && std::env::arch() == "aarch64" && bin.ends_with("/bin/bezel") && crate::kind(bin.clone()) == 1 && crate::kind(sdk.clone()) == 2
        && std::fs::exists(crate::join(sdk.clone(), marker)) { how = ""; }
    Place { bin: bin, sdk: sdk, how: how }
}

// Two sibling folders of share/bezel are ours while they hold this marker.
fn work_dir(at: Place) -> String { at.sdk + ".update" }
fn kept_dir(at: Place) -> String { at.sdk + ".previous" }
fn mark(dir: String) -> String { crate::join(dir, ".bezel") }
fn marked(dir: String) -> bool { crate::kind(dir.clone()) == 2 && crate::kind(mark(dir)) == 1 }
fn clear(dir: String) -> bool {
    if !std::fs::exists(dir.clone()) { return true; }
    marked(dir.clone()) && std::fs::remove_dir_all(dir).is_ok()
}

// What is installed, read from the disk: another bezel may have changed it
// since this one started.
fn sdk_version(sdk: String) -> String {
    for line in std::fs::read_to_string(crate::join(sdk, "clack.toml")).unwrap_or("").lines() {
        if line.starts_with("version = \"") && line.len() > 12 { return line.slice(11, line.len() - 1); }
    }
    ""
}
fn program_version(program: String) -> String {
    let answer = std::process::run_timeout(program, words("--version"), "/", 10000);
    if !answer.ok || !answer.stdout_str.starts_with("bezel ") { return ""; }
    answer.stdout_str.trim().replace("bezel ", "")
}

// Trade the installed platform folder and program for the ones in `dir`. Each
// trade is one atomic step, and trading again is the way back.
fn trade(at: Place, dir: String) -> String {
    let sdk = crate::join(dir.clone(), "sdk");
    if unsafe { bezel_exchange(sdk.clone(), at.sdk.clone()) } != 0 { return "cannot replace " + at.sdk; }
    if unsafe { bezel_exchange(crate::join(dir, "bezel"), at.bin.clone()) } == 0 { return ""; }
    unsafe { bezel_exchange(sdk, at.sdk); }
    "cannot replace " + at.bin
}
// Finish or undo a trade that was cut short after its first step, when the
// platform folder that belongs to the installed program is still in `dir`.
fn mend(at: Place, dir: String) -> bool {
    if !marked(dir.clone()) { return true; }
    let version = program_version(at.bin);
    if version == "" { return false; }
    if sdk_version(at.sdk.clone()) == version { return true; }
    let sdk = crate::join(dir, "sdk");
    sdk_version(sdk.clone()) == version && unsafe { bezel_exchange(sdk, at.sdk) } == 0
}
// Nobody else is updating while we hold the lock, so what is left of an
// update was cut short. Mend first: never delete the only matching files.
fn tidy(at: Place) -> bool {
    let work = work_dir(at.clone());
    mend(at.clone(), crate::join(work.clone(), "next")) && mend(at.clone(), kept_dir(at)) && clear(work)
}

// Regular files and folders only.
fn plain_tree(path: String) -> bool {
    let ty = crate::kind(path.clone());
    if ty != 2 { return ty == 1; }
    let names = std::fs::read_dir(path.clone());
    if names.is_err() { return false; }
    for name in names.unwrap() { if !plain_tree(crate::join(path.clone(), name)) { return false; } }
    true
}

// On macOS, verify the unpacked program's Apple Developer ID signature,
// identifier and team before running it. Local file:// tests may override the
// requirement with BEZEL_UPDATE_REQUIREMENT (ignored for real HTTPS releases).
pub fn verify_signature(program: String, local: bool, identifier: String) -> String {
    if std::env::os() != "macos" { return ""; }
    let mut req = "=anchor apple generic and identifier \"" + identifier + "\" and certificate 1[field.1.2.840.113635.100.6.2.6] and certificate leaf[field.1.2.840.113635.100.6.1.13] and certificate leaf[subject.OU] = \"T63VT9UAY2\"";
    if local {
        let test_req = env("BEZEL_UPDATE_REQUIREMENT");
        if test_req != "" { req = "=" + test_req; }
    }
    let mut args = words("--verify --strict -R");
    args.push(req);
    args.push("--");
    args.push(program);
    let result = std::process::run_timeout("/usr/bin/codesign", args, "/", 10000);
    if result.ok { return ""; }
    let cause = unsafe { bezel_plain(result.stderr_str, 300) }.trim();
    if cause == "" { "code signature check failed" } else { "code signature check failed: " + cause }
}

pub fn exchange(a: String, b: String) -> bool { unsafe { bezel_exchange(a, b) == 0 } }

// Both installers unpack only the named, SHA-256 verified archive, in private.
pub fn unpack_release(work: String, from: String, name: String, protocol: String) -> String {
    let sums = crate::join(work.clone(), "SHA256SUMS");
    let archive = crate::join(work.clone(), "archive.tar.gz");
    let mut expected = String::new();
    for line in std::fs::read_to_string(sums).unwrap_or("").lines() {
        if line.len() == 66 + name.len() && line.ends_with(format!("  {}", name)) { expected = line.slice(0, 64); }
    }
    if expected == "" { return "the release has no checksum for " + name; }
    let cause = download(from + name.clone(), archive.clone(), 300, protocol);
    if cause != "" { return "download failed: " + cause; }
    if std::crypto::sha256::hex(std::fs::read_to_string(archive.clone()).unwrap_or("")) != expected {
        return "checksum mismatch for " + name;
    }
    let fresh = crate::join(work.clone(), "new");
    if std::fs::create_dir_all(fresh.clone()).is_err() { return "cannot write to " + work; }
    let mut unpack = words("-xzf");
    unpack.push(archive);
    unpack.push("-C");
    unpack.push(fresh.clone());
    if !std::process::run("/usr/bin/tar", unpack, "/").ok || !plain_tree(fresh.clone()) { return "cannot unpack " + name; }
    ""
}

// Download, verify and try the new version without touching the installed one.
// The result is work/next: the marker, the program and its platform folder.
fn prepare(work: String, version: String, previous: String) -> String {
    let custom = env("BEZEL_RELEASE_BASE");
    let mut base = "https://github.com/michael-berardi/bezel/releases/download";
    if custom != "" { base = custom.clone(); }
    let name = "bezel-" + version.clone() + "-macos-arm64.tar.gz";
    let from = base + "/v" + version.clone() + "/";
    let sums = crate::join(work.clone(), "SHA256SUMS");
    let protocol = if custom != "" { "=file" } else { "=https" };
    let cause = download(format!("{}SHA256SUMS", from), sums, 30, protocol.clone());
    if cause != "" { return "download failed: " + cause; }
    let why = unpack_release(work.clone(), from, name.clone(), protocol);
    if why != "" { return why; }
    let fresh = crate::join(work.clone(), "new");
    let next = crate::join(work.clone(), "next");
    let sdk = crate::join(next.clone(), "sdk");
    if std::fs::create_dir_all(sdk.clone()).is_err() { return "cannot write to " + work; }
    let program = crate::join(next.clone(), "bezel");
    if std::fs::rename(crate::join(fresh.clone(), "bezel"), program.clone()).is_err() { return "no program in " + name; }
    for part in words("clack.toml src platform runtime") {
        if std::fs::rename(crate::join(fresh.clone(), part.clone()), crate::join(sdk.clone(), part.clone())).is_err() { return "no " + part + " in " + name; }
    }
    let sig = verify_signature(program.clone(), custom != "", "bezel");
    if sig != "" { return sig; }
    if program_version(program.clone()) != version || sdk_version(sdk.clone()) != version { return "the download does not run here as Bezel " + version; }
    // A Bezel that cannot build with the installed Clack is not an update.
    let clack = crate::build::clack_version();
    if clack != "not found" {
        std::env::set_var("BEZEL_HOME", sdk.clone());
        let app = crate::join(work.clone(), "app");
        let mut create = words("new");
        create.push(app.clone());
        let mut build = words("build --release -o");
        build.push(crate::join(work.clone(), "app-bin"));
        build.push(app);
        if !std::process::run(program.clone(), create, "/").ok || !std::process::run(program, build, "/").ok {
            return "Bezel " + version + " cannot build an app with your Clack " + clack + "; update Clack first";
        }
    }
    // The new folder remembers what it replaced, for a later rollback.
    if previous != "" && std::fs::write(crate::join(sdk, ".previous"), previous).is_err() { return "cannot write to " + work; }
    if std::fs::write(mark(next), "").is_err() { return "cannot write to " + work; }
    ""
}

// Call with the lock held.
fn install(at: Place, version: String, previous: String) -> String {
    let work = work_dir(at.clone());
    let kept = kept_dir(at.clone());
    for dir in words(".update .previous") {
        let path = at.sdk.clone() + dir;
        if std::fs::exists(path.clone()) && !marked(path.clone()) { return path + " is in the way and is not Bezel's; move it first"; }
    }
    if !tidy(at.clone()) { return "an earlier update was cut short and cannot be repaired; run make install again"; }
    if unsafe { bezel_private_dir(work.clone()) } != 0 { return "cannot write to " + std::path::parent(work); }
    if std::fs::write(mark(work.clone()), "").is_err() { return "cannot write to " + work; }
    let mut cause = prepare(work.clone(), version, previous);
    let next = crate::join(work, "next");
    if cause == "" && !clear(kept.clone()) { cause = "cannot replace " + kept; }
    if cause == "" { cause = trade(at.clone(), next.clone()); }
    // Installed, and `next` holds the old version. If it cannot be kept, a
    // rollback downloads it.
    if cause == "" { std::fs::rename(next, kept); }
    tidy(at);
    cause
}

fn ask(question: String, default_yes: bool) -> bool {
    print!("{} ", question);
    std::io::flush();
    let line = std::io::read_line();
    if line.is_err() { println!(""); return false; }
    let answer = line.unwrap().trim().to_lowercase();
    if answer == "" { return default_yes; }
    answer == "y" || answer == "yes"
}

fn update_now() -> i32 {
    let mut s = check(load());
    if !save(s.clone()) { return crate::fail("cannot write to " + cache_dir()); }
    if s.error != "" { return crate::fail(s.error); }
    let current = crate::version();
    if !newer(s.latest.clone(), current.clone()) { println!("Bezel {} is the latest version.", current); return 0; }
    let version = s.latest;
    println!("Bezel {} → {}\n{}", current, version, s.notes);
    let at = place();
    if at.how != "" { return crate::fail("this copy cannot update itself; " + at.how); }
    let person = unsafe { bezel_tty(0) } == 1 && unsafe { bezel_tty(1) } == 1;
    if person && !ask(format!("Install {} now? [Y/n]", version), true) { return 0; }
    let cause = install(at, version.clone(), current.clone());
    if cause != "" { return crate::fail(cause + ". Bezel " + current + " is still installed."); }
    println!("Installed Bezel {}. To go back: bezel update --rollback", version);
    let mut config = settings();
    s = load();
    if person && !config.auto && s.asked == "" {
        s.asked = "yes";
        save(s);
        if ask("Install future updates automatically? [y/N]", false) {
            config.auto = true;
            config.notify = true;
            if !save_settings(config) { return crate::fail("cannot write to " + config_dir()); }
            println!("Automatic updates are on. To turn them off: bezel update --auto off");
        }
    }
    0
}

fn rollback() -> i32 {
    let at = place();
    if at.how != "" { return crate::fail("this copy cannot update itself; install the older version by hand"); }
    let current = crate::version();
    let mut s = load();
    if !save(s.clone()) { return crate::fail("cannot write to " + cache_dir()); }
    if !tidy(at.clone()) { return crate::fail("an earlier update was cut short and cannot be repaired; run make install again"); }
    let kept = kept_dir(at.clone());
    let mut version = std::fs::read_to_string(crate::join(at.sdk.clone(), ".previous")).unwrap_or("");
    let mut left = current.clone();
    let mut cause = String::new();
    let held = if marked(kept.clone()) { sdk_version(crate::join(kept.clone(), "sdk")) } else { "" };
    if newer(held.clone(), current.clone()) {
        // An earlier rollback did its work but was cut short before the end.
        version = current.clone();
        left = held;
    } else if held != "" {
        version = held;
        cause = trade(at, kept.clone());
    } else {
        if version_key(version.clone()) < 0 { return crate::fail("there is no earlier version to go back to"); }
        cause = install(at, version.clone(), "");
    }
    if cause != "" { return crate::fail(cause + ". Bezel " + current + " is still installed."); }
    clear(kept);
    println!("Went back to Bezel {}.", version);
    // Do not offer, or install, the version the user just left.
    s.skipped = left.clone();
    if !save(s) { return crate::fail("cannot write to " + cache_dir()); }
    println!("Bezel {} will not be offered again.", left);
    0
}

// The one automatic try for a version, and what went wrong with it.
fn tried_file(at: Place) -> String { crate::join(at.sdk, ".tried") }

fn switch_setting(name: String, value: String) -> i32 {
    let mut config = settings();
    let auto = name == "--auto";
    if value == "status" {
        println!("{}", on_off(if auto { config.auto } else { config.notify }));
        let s = load();
        let here = place();
        let tried = if here.how == "" { std::fs::read_to_string(tried_file(here)).unwrap_or("").lines() } else { Vec::new() };
        if auto && tried.len() > 1 { println!("Bezel {} was not installed: {}", tried[0], tried[1]); }
        if s.error != "" { println!("{}", s.error); }
        return 0;
    }
    if value != "on" && value != "off" { return crate::fail("usage: bezel update " + name + " on|off|status"); }
    let enable = value == "on";
    let at = place();
    if auto && enable && at.how != "" { return crate::fail("this copy cannot update itself; " + at.how); }
    // Both need the daily check, so there is one way to stop every request.
    let dropped = !auto && !enable && config.auto;
    if auto { config.auto = enable; } else { config.notify = enable; }
    if auto && enable { config.notify = true; }
    if dropped { config.auto = false; }
    if !save_settings(config) { return crate::fail("cannot change " + settings_file()); }
    if at.how == "" && ((auto && !enable) || dropped) { std::fs::remove_file(tried_file(at)); }
    if auto && !enable && !drop_file(state_file()) { return crate::fail("cannot remove " + state_file()); }
    println!("{} {}", if auto { "Automatic updates:" } else { "Daily check and notice:" }, value);
    if dropped { println!("Automatic updates: off, because they need the daily check"); }
    0
}

fn report(skip: bool) -> i32 {
    let mut s = load();
    let current = crate::version();
    // Skip the version the notice named, not one the user has not seen.
    let mut target = s.shown.clone();
    if !skip || !newer(target.clone(), current.clone()) || target == s.skipped {
        s = check(s);
        if !save(s.clone()) { return crate::fail("cannot write to " + cache_dir()); }
        if s.error != "" { return crate::fail(s.error); }
        target = s.latest.clone();
    }
    if !newer(target.clone(), current.clone()) { println!("Bezel {} is the latest version.", current); return 0; }
    if skip {
        s.skipped = target.clone();
        if !save(s) { return crate::fail("cannot write to " + cache_dir()); }
        println!("Bezel {} will not be offered again.", target);
        return 0;
    }
    println!("Bezel {} is available (you have {}). Run: bezel update", target, current);
    10
}

pub fn command(args: Vec<String>) -> i32 {
    let mut action = String::new();
    if args.len() > 2 { action = args[2]; }
    let setting = action == "--auto" || action == "--notify";
    let known = action == "" || action == "--check" || action == "--skip" || action == "--rollback" || action == "--background";
    if !(setting && args.len() == 4) && !(known && args.len() < 4) {
        return crate::fail("usage: bezel update [--check | --skip | --rollback | --auto on|off|status | --notify on|off|status]");
    }
    if !lock(place(), 20) { return crate::fail("another update is running, or " + cache_dir() + " cannot be used"); }
    let code = if setting { switch_setting(action, args[3]) }
        else if action == "" { update_now() }
        else if action == "--rollback" { rollback() }
        else if action == "--background" { background() }
        else { report(action == "--skip") };
    unsafe { bezel_unlock(); }
    code
}

// The detached helper: check, then install only if the user turned that on.
fn background() -> i32 {
    let config = settings();
    if !config.notify { return 0; }
    let s = check(load());
    if !save(s.clone()) { return 1; }
    let at = place();
    let version = s.latest;
    if !config.auto || at.how != "" || s.error != "" || version == s.skipped || !newer(version.clone(), crate::version()) { return 0; }
    let file = tried_file(at.clone());
    if std::fs::read_to_string(file.clone()).unwrap_or("").starts_with(version.clone() + "\n") { return 0; }
    if std::fs::write_atomic(file.clone(), version.clone() + "\n").is_err() { return 1; }
    let cause = install(at, version.clone(), crate::version());
    if cause == "" { return 0; }
    std::fs::write_atomic(file, version + "\n" + cause + "\n");
    1
}

fn silent() -> bool {
    if unsafe { bezel_tty(1) } != 1 || unsafe { bezel_tty(2) } != 1 { return true; }
    for name in words("CI BEZEL_NO_UPDATE_CHECK CLAUDECODE CODEX_SANDBOX GEMINI_CLI AI_AGENT") {
        if std::env::var(name).unwrap_or("\n") != "\n" { return true; }
    }
    false
}

// What an update leaves behind, until the new version has worked.
fn leftovers(at: Place) -> bool { at.how == "" && (marked(kept_dir(at.clone())) || marked(work_dir(at))) }

// Runs before every command, so that none meets a half-finished update.
pub fn before() {
    let at = place();
    if leftovers(at.clone()) && lock(at.clone(), 1) { tidy(at); unsafe { bezel_unlock(); } }
}

// Runs after a command has finished. It never waits: not for the network, and
// not for another bezel that is updating.
pub fn after(quiet: bool, ok: bool) {
    let current = crate::version();
    let at = place();
    let kept = kept_dir(at.clone());
    let left = leftovers(at.clone());
    let hush = quiet || silent();
    if (!left && hush) || !lock(at.clone(), 1) { return; }
    if left && tidy(at.clone()) && marked(kept.clone()) {
        // The old version goes once the new one has worked, or after a week.
        let done = ok || unsafe { bezel_age(mark(kept.clone())) } > 604800;
        if done && sdk_version(crate::join(kept.clone(), "sdk")) != current { clear(kept); }
    }
    let config = settings();
    if hush || !config.notify { unsafe { bezel_unlock(); } return; }
    let mut s = load();
    let now = std::time::unix_secs();
    let tell = newer(s.latest.clone(), current.clone()) && s.latest != s.skipped && (s.shown != s.latest || now - s.shown_at >= 86400 || s.shown_at > now);
    if tell { s.shown = s.latest.clone(); s.shown_at = now; }
    // A clock set back must not stop checks for good.
    let due = now - s.checked >= 86400 || s.checked > now;
    if due { s.checked = now; }
    // Record first: without a record, every command would repeat this.
    let saved = (tell || due) && save(s.clone());
    unsafe { bezel_unlock(); }
    if !saved { return; }
    if tell {
        eprintln!("bezel {} available (you have {}) · run: bezel update", s.latest, current);
        let auto = if config.auto || at.how != "" { "" } else { "turn on automatic updates: bezel update --auto on · " };
        eprintln!("\x1b[2m{}skip: bezel update --skip\x1b[0m", auto);
    }
    if due && unsafe { bezel_detach(at.bin.clone(), "update", "--background") } != 0 && lock(at, 1) {
        s.error = "the update check could not start";
        save(s);
        unsafe { bezel_unlock(); }
    }
}

#[test]
fn only_newer_stable_versions_count() {
    assert!(newer("0.4.10", "0.4.9"));
    assert!(newer("1.0.0", "0.99.99"));
    assert!(!newer("0.4.5", "0.4.5"));
    assert!(!newer("0.4.3", "0.4.5"));
    assert!(!newer("0.5.0-beta.1", "0.4.5"));
    assert!(!newer("0.5", "0.4.5"));
    assert!(!newer("0.05.0", "0.4.5"));
    assert!(!newer("", "0.4.5"));
    assert!(!newer("latest", "0.4.5"));
}
