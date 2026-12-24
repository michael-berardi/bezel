// SPDX-License-Identifier: Apache-2.0
// Bezel | native CLI, app policy and trusted IPC dispatcher.
mod update;
#[axiom] extern "C" fn bezel_quote(s: String) -> String;
#[axiom] extern "C" fn bezel_bridge_register_asset(path: String, bytes: String) -> i64;
#[axiom] extern "C" fn bezel_bridge_set_capabilities(mask: i64, dir: String, roots: String, metadata: String, native_commands: String);
#[axiom] extern "C" fn bezel_bridge_set_csp(s: String) -> i64;
#[axiom] extern "C" fn bezel_bridge_window_set_title(s: String) -> i64;
#[axiom] extern "C" fn bezel_bridge_tray_set(s: String, tip: String) -> i64;
#[axiom] extern "C" fn bezel_bridge_emit_event(name: String, json: String) -> i64;
#[axiom] extern "C" fn bezel_bridge_eval_js(s: String) -> i64;
#[axiom] extern "C" fn bezel_bridge_quit(code: i64);
#[axiom] extern "C" fn bezel_bridge_option(arg: String, value: String) -> i64;
#[axiom] extern "C" fn bezel_bridge_set_updates(name: String, repo: String, version: String);
#[axiom] extern "C" fn bezel_bridge_run(title: String, width: i64, height: i64, flags: i64, eval: String, shot: String, timeout: i64) -> i64;
#[axiom] extern "C" fn bezel_grants() -> i64;
#[axiom] extern "C" fn bezel_roots() -> String;
#[axiom] extern "C" fn bezel_info() -> String;
#[axiom] extern "C" fn bezel_scoped_file(op: i64, path: String, content: String) -> String;
#[axiom] extern "C" fn bezel_file_kind(path: String) -> i64;
#[axiom] extern "C" fn bezel_embedded_config() -> String;
#[axiom] extern "C" fn bezel_embedded_manifest() -> String;
#[axiom] extern "C" fn bezel_load_embedded() -> i64;
#[axiom] extern "C" fn bezel_stage() -> String;
#[axiom] extern "C" fn bezel_self() -> String;
#[axiom] extern "C" fn bezel_write_bundle(dst: String, config: String, manifest: String) -> i64;

fn version() -> String { "0.5.0" }
fn quote(s: String) -> String { unsafe { bezel_quote(s) } }
fn stage_dir() -> String { unsafe { bezel_stage() } }
fn program_path() -> String { unsafe { bezel_self() } }
fn kind(path: String) -> i64 { unsafe { bezel_file_kind(path) } }
fn join(dir: String, name: String) -> String { std::path::join(dir, name) }

// Low four bits are the native ABI. No implicit grants, even for diagnostics.
fn capability(name: String) -> i64 {
    if name == "window" { return 1; }
    if name == "clipboard:read" { return 2; }
    if name == "clipboard:write" { return 4; }
    if name == "dialog" { return 8; }
    if name == "fs:read" { return 16; }
    if name == "fs:write" { return 32; }
    if name == "fs:list" { return 64; }
    if name == "crypto:sha256" { return 128; }
    if name == "json:canonical" { return 256; }
    if name == "app:info" { return 512; }
    if name == "ping" { return 1024; }
    0
}

#[total]
fn permits(mask: i64, required: i64) -> i64
    requires { mask >= 0 && required >= 0 }
    ensures { result >= 0 && result <= 1 }
{
    if required != 0 && (mask & required) == required { 1 } else { 0 }
}

// A mirror is a disposable twin of the app. It permits only commands that
// cannot change anything: fs:read, fs:list, crypto:sha256, json:canonical,
// app:info and ping. Everything else is denied, granted or not.
#[total]
fn mirror_permits(bit: i64) -> i64
    requires { bit >= 0 }
    ensures { result >= 0 && result <= 1 }
{
    if bit != 0 && (bit & 2000) == bit { 1 } else { 0 }
}

// The native bridge asks before any page command runs in a mirror. Unknown,
// built-in bezel.* and native.* commands have no bit, so they are denied.
#[no_mangle]
pub extern "C" fn bezel_clack_mirror_gate(cmd: String) -> i64 {
    mirror_permits(capability(cmd.replace(".", ":")))
}

#[total]
fn within_root(path: String, root: String) -> i64
    requires { root.len() > 0 }
    ensures { result >= 0 && result <= 1 }
{
    if path == root || path.starts_with(format!("{}/", root)) { 1 } else { 0 }
}

fn relative(raw: String) -> String {
    let mut path = raw.clone();
    if raw.starts_with("./") { path = raw.slice(2, raw.len()); }
    if path.ends_with("/") { path = path.slice(0, path.len() - 1); }
    if path.contains("\\") || path.contains(":") || path.contains("\n") || path.contains("\r") { return ""; }
    for part in path.split("/") {
        if part == "" || part == "." || part == ".." { return ""; }
    }
    path
}

fn scoped(op: i64, value: Json) -> String {
    let p = value.get("path");
    if p.is_none() { return "!expected {path: string}"; }
    let path = relative(p.unwrap().as_str().unwrap_or(""));
    if path == "" { return "!capability denied: invalid relative path"; }
    let mut content = String::new();
    if op == 32 {
        let c = value.get("content");
        if c.is_none() || !c.unwrap().is_str() { return "!expected {path: string, content: string}"; }
        content = c.unwrap().as_str().unwrap();
    }
    let roots = unsafe { bezel_roots() };
    for root in roots.lines() {
        if root != "" && within_root(path.clone(), root.clone()) == 1 && (op == 64 || path != root) {
            return unsafe { bezel_scoped_file(op, path, content) };
        }
    }
    "!capability denied: outside declared roots"
}

// Both callers use the same handler. '!' cannot start a valid JSON result;
// the native adapter translates it into a rejected Promise.
#[no_mangle]
pub extern "C" fn bezel_clack_ipc_dispatch(cmd: String, payload: String) -> String {
    let cap = cmd.replace(".", ":");
    let bit = capability(cap.clone());
    let mask = unsafe { bezel_grants() };
    if permits(mask, bit) != 1 { return format!("!capability denied: {}", cap); }
    let parsed = std::json::parse(payload);
    if parsed.is_err() { return "!invalid JSON payload"; }
    let value = parsed.unwrap();
    if cmd == "ping" { return "{\"pong\":true,\"echo\":" + std::json::stringify(value) + "}"; }
    if cmd == "app.info" { return unsafe { bezel_info() }; }
    if cmd == "json.canonical" { return std::json::stringify_canonical(value); }
    if cmd == "crypto.sha256" {
        if value.is_str() { return quote(std::crypto::sha256::hex(value.as_str().unwrap())); }
        let text = value.get("text");
        if text.is_none() || !text.unwrap().is_str() { return "!expected {text: string}"; }
        return quote(std::crypto::sha256::hex(text.unwrap().as_str().unwrap()));
    }
    if cmd == "fs.list" || cmd == "fs.read" || cmd == "fs.write" { return scoped(bit, value); }
    "!unknown command"
}

struct App {
    name: String, version: String, title: String, width: i64, height: i64,
    flags: i64, csp: String, mask: i64, caps: String, roots: String, root_list: String,
    native_commands: String, sources: Vec<String>, frameworks: String, libs: String,
    updates: String,
    error: String
}

// Match the ASCII names understood by the platform and native linker.
fn valid_name(name: String, extra: String) -> bool {
    let chars = "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_-" + extra;
    let mut i: usize = 0;
    while i < name.len() {
        if !chars.contains(name.slice(i, i + 1)) { return false; }
        i += 1;
    }
    name != ""
}

// "owner/name" of a GitHub repository, safe to put in a URL.
fn github_repo(repo: String) -> bool {
    let mut parts = 0;
    for part in repo.split("/") {
        if part == "." || part == ".." || !valid_name(part.clone(), ".") { return false; }
        parts += 1;
    }
    parts == 2 && repo.len() <= 140
}

// Restricted TOML grammar: sections, double-quoted strings, booleans,
// decimal integers and string arrays. Reject duplicate and unknown fields.
fn strip_comment(line: String) -> String {
    let mut i: usize = 0;
    let mut quoted = false;
    let mut escaped = false;
    while i < line.len() {
        let ch = line.slice(i, i + 1);
        if !escaped && ch == "\"" { quoted = !quoted; }
        if !quoted && ch == "#" { return line.slice(0, i).trim(); }
        escaped = !escaped && ch == "\\";
        i += 1;
    }
    line.trim()
}

fn parse_config(source: String) -> App {
    let mut app = App { name: "", version: "0.1.0", title: "", width: 1024, height: 720,
        flags: 1, csp: "", mask: 0, caps: "[]", roots: "", root_list: "[]",
        native_commands: "", sources: Vec::new(), frameworks: "", libs: "", updates: "", error: "" };
    let mut section = String::new();
    let mut seen = String::new();
    let mut sections = String::new();
    let mut pending = String::new();
    for entry in source.lines() {
        let line = pending.clone() + strip_comment(entry);
        if line == "" { continue; }
        if line == "[app]" || line == "[window]" || line == "[security]" || line == "[capabilities]" || line == "[native]" || line == "[updates]" {
            if sections.contains(line.clone()) { app.error = "duplicate section: " + line; return app; }
            sections.push_str(line.clone());
            section = line;
            continue;
        }
        let sep = line.find("=");
        if sep < 1 { app.error = "expected key = value"; return app; }
        let key = line.slice(0, sep as usize).trim();
        let mut raw = line.slice((sep + 1) as usize, line.len()).trim();
        if raw.starts_with("[") && !raw.ends_with("]") { pending = line; continue; }
        pending = "";
        if raw.starts_with("[") && raw.ends_with("]") {
            let body = raw.slice(0, raw.len() - 1).trim();
            if body.ends_with(",") { raw = body.slice(0, body.len() - 1) + "]"; }
        }
        let mut field = section.clone() + key.clone();
        // Normalize policy aliases before checking duplicates; never silently
        // merge grants whose union would differ from the inspected metadata.
        if field == "[capabilities]allow" { field = "[security]capabilities"; }
        if field == "[capabilities]fs_roots" { field = "[security]fs_roots"; }
        let marker = "|" + field.clone() + "|";
        if seen.contains(marker) { app.error = "duplicate field: " + key; return app; }
        seen.push_str(marker);
        let parsed = std::json::parse(raw.clone());
        if parsed.is_err() || raw.contains("\\u0000") { app.error = "invalid value for " + key; return app; }
        let v = parsed.unwrap();
        if field == "[app]name" || field == "[app]version" || field == "[window]title" || field == "[security]csp" {
            let text = v.as_str().unwrap_or("");
            if text == "" { app.error = "expected nonempty string: " + key; return app; }
            if key == "name" { app.name = text; }
            if key == "version" { app.version = text; }
            if key == "title" { app.title = text; }
            if key == "csp" { app.csp = text; }
        } else if field == "[updates]repo" {
            let repo = v.as_str().unwrap_or("");
            if !github_repo(repo.clone()) { app.error = "expected repo = \"owner/name\""; return app; }
            app.updates = repo;
        } else if field == "[window]width" || field == "[window]height" {
            let size = raw.parse_i64().unwrap_or(0);
            if size < 1 || size > 16384 { app.error = "invalid window size"; return app; }
            if key == "width" { app.width = size; } else { app.height = size; }
        } else if field == "[window]frameless" || field == "[window]resizable" || field == "[window]transparent" || field == "[window]vibrancy" {
            if raw != "true" && raw != "false" { app.error = "expected boolean: " + key; return app; }
            if key == "resizable" && raw == "false" { app.flags -= 1; }
            if key == "frameless" && raw == "true" { app.flags = app.flags | 2; }
            if key == "transparent" && raw == "true" { app.flags = app.flags | 4; }
            if key == "vibrancy" && raw == "true" { app.flags = app.flags | 8; }
        } else if field == "[security]capabilities" || field == "[security]fs_roots" ||
                  field == "[native]c_sources" || field == "[native]macos_frameworks" || field == "[native]link_libs" {
            if !v.is_array() { app.error = "expected string array: " + key; return app; }
            let mut i: usize = 0;
            while i < v.len() {
                let val = v.at(i).unwrap().as_str().unwrap_or("");
                if key == "c_sources" {
                    let path = relative(val.clone());
                    if val.ends_with("/") || (!path.ends_with(".c") && !path.ends_with(".m")) {
                        app.error = "invalid native source: " + val; return app;
                    }
                    app.sources.push(path);
                } else if key == "macos_frameworks" || key == "link_libs" {
                    if val.starts_with("-") || val.starts_with(".") || !valid_name(val.clone(), ".+") {
                        app.error = "invalid native library or framework: " + val; return app;
                    }
                    if key == "macos_frameworks" { app.frameworks.push_str(quote(val) + ", "); }
                    else { app.libs.push_str(quote(val) + ", "); }
                } else if key == "fs_roots" {
                    let root = relative(val);
                    if root == "" { app.error = "invalid filesystem root"; return app; }
                    app.roots.push_str(root + "\n");
                } else if val.starts_with("native:") {
                    // One exact grant per command; no namespace or wildcard grants.
                    if val.len() > 128 || val.ends_with(":") || val.contains("::") || !valid_name(val.clone(), ":/.") {
                        app.error = "invalid native capability: " + val; return app;
                    }
                    app.native_commands.push_str(val.replace(":", ".") + "\n");
                } else {
                    let bit = capability(val.clone());
                    if bit == 0 { app.error = "unknown capability: " + val; return app; }
                    app.mask = app.mask | bit;
                }
                i += 1;
            }
            if key == "fs_roots" { app.root_list = std::json::stringify(v); }
            else if key == "capabilities" { app.caps = std::json::stringify(v); }
        } else { app.error = "unknown field: " + field; return app; }
    }
    if app.title == "" { app.title = app.name.clone(); }
    if app.name == "" || pending != "" { app.error = "missing app.name or incomplete config"; }
    if (app.mask & 112) != 0 && app.roots == "" { app.error = "fs capabilities require fs_roots"; }
    app
}

fn metadata(app: App) -> String {
    "{\"name\":" + quote(app.name) + ",\"version\":" + quote(app.version) + ",\"bezel\":" + quote(version()) + ",\"os\":" + quote(std::env::os()) + ",\"arch\":" + quote(std::env::arch()) + ",\"capabilities\":" + app.caps + ",\"fs_roots\":" + app.root_list + "}"
}

// read_dir returns sorted base names. Snapshot bytes once, so hashes, bundles
// and development-mode responses describe the same bytes (including NULs).
fn walk(web: String, prefix: String) -> String {
    let dir = join(web.clone(), prefix.clone());
    if kind(dir.clone()) != 2 { return "!expected web directory"; }
    let entries = std::fs::read_dir(dir);
    if entries.is_err() { return "!cannot read web directory"; }
    let mut items = String::new();
    for name in entries.unwrap() {
        let path = prefix.clone() + name;
        let full = join(web.clone(), path.clone());
        let ty = kind(full.clone());
        let mut item = String::new();
        if ty == 2 {
            item = walk(web.clone(), path.clone() + "/");
            if item.starts_with("!") { return item; }
        } else if ty == 1 {
            let file = std::fs::read_to_string(full);
            if file.is_err() { return "!cannot read asset: " + path; }
            let data = file.unwrap();
            let hash = std::crypto::sha256::hex(data.clone());
            if unsafe { bezel_bridge_register_asset(path.clone(), data.clone()) } != 0 { return "!invalid asset path"; }
            item = "{\"path\":" + quote(path) + ",\"size\":" + format!("{}", data.len()) + ",\"sha256\":" + quote(hash) + "}";
        } else { return "!symlink or special file in web/: " + path; }
        if item != "" {
            if items != "" { items.push_str(","); }
            items.push_str(item);
        }
    }
    items
}

fn fail(msg: String) -> i32 { eprintln!("bezel: {}", msg); 1 }
fn help() {
    println!("Bezel {} · native desktop apps with Clack\n\n  bezel doctor [--json]\n  bezel new <dir>\n  bezel inspect <dir> [--json]\n  bezel ipc-call <dir> <command> <json>\n  bezel run <dir> [options]\n  bezel mirror <dir> [options]\n  bezel build [--release] [-o <out>] <dir>\n  bezel update [--check | --skip | --rollback | --auto on|off|status | --notify on|off|status]\n\nRun options (also accepted by built apps):\n  --headless  --eval <js>  --screenshot <png>  --auto-exit-ms <ms>  --devtools\n  --width <px>  --height <px>\n\nMirror options (bezel mirror, or --mirror on a built app): a hidden,\nnon-persistent twin where every side effect is denied\n  --hot-css <file>  --hot-js <file>  --json  --allow-mirror-read <native:cmd>", version());
}

// Ask the compiler that `bezel build` will use, so the report cannot go stale.
fn clack_version() -> String {
    let mut args: Vec<String> = Vec::new();
    args.push("--version");
    let compiler = std::env::var("CLACK").unwrap_or("clack");
    let process = std::process::run(compiler, args, std::env::current_dir());
    if !process.ok { return "not found"; }
    process.stdout_str.trim().replace("clack ", "")
}

fn doctor(json: bool) {
    let os = std::env::os();
    let mut backend = "GTK3 + WebKit2GTK";
    if os == "macos" { backend = "AppKit + WKWebView"; }
    if os == "windows" { backend = "Win32 + WebView2"; }
    if json {
        let report = "{\"bezel\":" + quote(version()) + ",\"clack\":" + quote(clack_version()) + ",\"capability_engine\":\"1\",\"os\":" + quote(os) + ",\"arch\":" + quote(std::env::arch()) + ",\"backend\":" + quote(backend) + "}";
        println!("{}", report);
    } else {
        println!("Bezel {} · {} / {}\n{}\nClack {} · capability engine v1", version(), os, std::env::arch(), backend, clack_version());
    }
}

fn scaffold(dir: String) -> i32 {
    let web = join(dir.clone(), "web");
    if std::fs::exists(dir.clone()) { return fail("target already exists"); }
    let config = "[app]\nname = \"My Bezel App\"\nversion = \"0.1.0\"\n\n[window]\nwidth = 960\nheight = 640\nresizable = true\n\n[security]\ncapabilities = [\"ping\", \"app:info\"]\n";
    let html = "<!doctype html>\n<html lang=\"en\"><meta charset=\"utf-8\"><title>My Bezel App</title>\n<link rel=\"stylesheet\" href=\"style.css\">\n<main><small>BEZEL / 01</small><h1>Hello, desktop.</h1>\n<button>Ping native</button><pre aria-live=\"polite\"></pre></main>\n<script src=\"app.js\"></script></html>\n";
    let js = "const out = document.querySelector('pre');\ndocument.querySelector('button').onclick = async () => {\n  const reply = await window.bezel.invoke('ping', { message: 'Hello' });\n  out.textContent = JSON.stringify(reply, null, 2);\n};\n";
    let css = "body { margin: 0; min-height: 100vh; display: grid; place-items: center; background: #15191f; color: #ecf2fa; font: 18px system-ui; }\nsmall { color: #7bd4c8; letter-spacing: .25em; }\nbutton { font: inherit; padding: .6em 1em; border: 0; border-radius: 12px; background: #7bd4c8; cursor: pointer; }\npre { height: 6em; }\n";
    if std::fs::create_dir_all(web.clone()).is_err() || std::fs::write(join(dir.clone(), "bezel.toml"), config).is_err() || std::fs::write(join(web.clone(), "index.html"), html).is_err() || std::fs::write(join(web.clone(), "app.js"), js).is_err() || std::fs::write(join(web, "style.css"), css).is_err() { return fail("could not create app"); }
    println!("Created {}. Run: bezel run {}", dir, dir);
    0
}

fn stage_sources(home: String, tmp: String) -> bool {
    let mut backend = "platform/linux/bezel_linux.c";
    if std::env::os() == "macos" { backend = "platform/macos/bezel_macos.m"; }
    if std::env::os() == "windows" { backend = "platform/windows/bezel_win.c"; }
    let mut files: Vec<String> = Vec::new();
    files.push("clack.toml");
    files.push("src/main.cl");
    files.push("platform/bezel_platform.h");
    files.push("platform/bezel_update.h");
    files.push(backend);
    for file in files {
        let src = join(home.clone(), file.clone());
        let dst = join(tmp.clone(), file);
        if std::fs::create_dir_all(std::path::parent(dst.clone())).is_err() || std::fs::copy(src, dst).is_err() { return false; }
    }
    // Built apps get no updater: only the bezel command checks for releases.
    let none = "pub fn command(args: Vec<String>) -> i32 { 1 }\npub fn before() {}\npub fn after(quiet: bool, ok: bool) {}\n";
    if std::fs::write(join(tmp.clone(), "src/update.cl"), none).is_err() { return false; }
    std::fs::copy(join(home, "platform/bezel_clack_bridge.c"), join(tmp, "platform/bridge_impl.h")).is_ok()
}

// Give each translation unit a private, generated filename. App paths never
// enter TOML or overwrite the staged SDK, even with matching basenames.
fn stage_native(root: String, tmp: String, app: App) -> String {
    if app.sources.len() == 0 && app.frameworks == "" && app.libs == "" && app.updates == "" { return ""; }
    let file = join(tmp.clone(), "clack.toml");
    let mut project = std::fs::read_to_string(file.clone()).unwrap_or("");
    if project == "" { return "cannot read SDK clack.toml"; }
    if !project.contains("\nc_sources = [") || !project.contains("\nlink_libs = [") ||
       !project.contains("\nc_flags = [") || !project.contains("\nmacos_frameworks = [") {
        return "incompatible Bezel SDK: missing native build settings";
    }
    if app.updates != "" {
        project = project.replace("\nc_flags = [", "\nc_flags = [\"-DBEZEL_UPDATE_NOTICE=1\", ");
    }
    let mut units = String::new();
    let mut index: usize = 0;
    for path in app.sources {
        let mut src = root.clone();
        for part in path.split("/") {
            src = join(src, part);
            if kind(src.clone()) < 1 { return "missing or unsafe native source: " + path; }
        }
        let ext = if path.ends_with(".m") { "m" } else { "c" };
        let unit = format!("plugin_{}.{}", index, ext);
        if kind(src.clone()) != 1 || std::fs::copy(src, join(tmp.clone(), unit.clone())).is_err() {
            return "cannot copy native source: " + path;
        }
        units.push_str(quote(unit) + ", ");
        index += 1;
    }
    if units != "" {
        project = project.replace("\nc_flags = [", "\nc_flags = [\"-DBEZEL_HAS_APP_PLUGIN=1\", ");
        project = project.replace("\nc_sources = [", "\nc_sources = [" + units);
    }
    project = project.replace("\nmacos_frameworks = [", "\nmacos_frameworks = [" + app.frameworks);
    project = project.replace("\nlink_libs = [", "\nlink_libs = [" + app.libs);
    if std::fs::write(file, project).is_err() { return "cannot write native clack.toml"; }
    ""
}

fn compile_app(home: String, tmp: String, root: String, app: App, config: String, manifest: String, out: String, release: bool) -> i32 {
    if !stage_sources(home, tmp.clone()) { return fail("missing Bezel source SDK; set BEZEL_HOME to the Bezel checkout"); }
    let error = stage_native(root, tmp.clone(), app);
    if error != "" { return fail(error); }
    let path = join(tmp.clone(), "platform/bezel_clack_bridge.c");
    if unsafe { bezel_write_bundle(path, config, manifest) } != 0 { return fail("cannot write embedded assets"); }
    let mut argv: Vec<String> = Vec::new();
    argv.push("build");
    if release { argv.push("--release"); }
    argv.push("-o");
    argv.push(out.clone());
    argv.push(tmp);
    let compiler = std::env::var("CLACK").unwrap_or("clack");
    let process = std::process::run(compiler, argv, std::env::current_dir());
    if !process.ok {
        eprintln!("{}", process.stderr_str);
        return fail("standalone Clack build failed");
    }
    println!("Built {}", out);
    0
}

fn build_app(root: String, app: App, config: String, manifest: String, out: String, release: bool) -> i32 {
    let bin = std::path::parent(unsafe { bezel_self() });
    let mut home = std::path::parent(bin.clone());
    if std::fs::exists(join(bin.clone(), "platform/bezel_clack_bridge.c")) {
        home = bin;
    } else if std::fs::exists(join(home.clone(), "share/bezel/platform/bezel_clack_bridge.c")) {
        home = join(home, "share/bezel");
    }
    let sdk = std::env::var("BEZEL_HOME").unwrap_or(home);
    let tmp = unsafe { bezel_stage() };
    if tmp == "" { return fail("cannot create private staging directory"); }
    let code = compile_app(sdk, tmp.clone(), root, app, config, manifest, out, release);
    std::fs::remove_dir_all(tmp);
    code
}

// The bridge owns the options this loop does not know: --width, --height
// and the mirror set. It reports how many arguments it used.
fn run_options(app: App, args: Vec<String>, start: usize) -> i32 {
    let mut flags = app.flags;
    let mut eval = String::new();
    let mut shot = String::new();
    let mut ms: i64 = 0;
    let mut i = start;
    while i < args.len() {
        let arg = args[i];
        i += 1;
        if arg == "--headless" { flags = flags | 32; }
        else if arg == "--devtools" { flags = flags | 16; }
        else if arg == "--eval" || arg == "--screenshot" || arg == "--auto-exit-ms" {
            if i >= args.len() || args[i] == "" { return fail("expected option value"); }
            if arg == "--eval" { eval = args[i]; }
            if arg == "--screenshot" { shot = args[i]; }
            if arg == "--auto-exit-ms" {
                ms = args[i].parse_i64().unwrap_or(-1);
                if ms < 1 || ms > 2147483647 { return fail("invalid timeout"); }
            }
            i += 1;
        } else {
            let mut value = String::new();
            if i < args.len() { value = args[i]; }
            let used = unsafe { bezel_bridge_option(arg, value) };
            if used < 1 { return 1; }
            i += (used - 1) as usize;
        }
    }
    if app.csp != "" && unsafe { bezel_bridge_set_csp(app.csp) } != 0 { return fail("cannot set CSP"); }
    unsafe { bezel_bridge_run(app.title, app.width, app.height, flags, eval, shot, ms) as i32 }
}

fn main() -> i32 {
    let args = std::env::args();
    update::before();
    let code = cli(args.clone());
    let mut quiet = args.len() < 2;
    for arg in args {
        if arg == "update" || arg == "mirror" || arg == "--mirror" || arg == "ipc-call" || arg == "--headless" || arg == "--json" { quiet = true; }
    }
    update::after(quiet, code == 0);
    code
}

fn cli(args: Vec<String>) -> i32 {
    let mut config = unsafe { bezel_embedded_config() };
    let embedded = config != "";
    let mut cmd = "run";
    let mut dir = std::env::current_dir();
    let mut out = String::new();
    let mut release = false;
    if !embedded {
        if args.len() == 1 || args[1] == "--help" || args[1] == "-h" { help(); return 0; }
        cmd = args[1];
        if cmd == "--version" || cmd == "-V" { println!("bezel {}", version()); return 0; }
        if cmd == "update" { return update::command(args); }
        if cmd == "doctor" {
            if args.len() > 3 || (args.len() == 3 && args[2] != "--json") { return fail("usage: bezel doctor [--json]"); }
            doctor(args.len() == 3);
            return 0;
        }
        if args.len() < 3 { help(); return 2; }
        dir = args[2];
        if cmd == "new" && args.len() == 3 { return scaffold(dir); }
        if cmd == "build" {
            dir = "";
            let mut i: usize = 2;
            while i < args.len() {
                let arg = args[i];
                if arg == "--release" { release = true; }
                else if arg == "-o" && i + 1 < args.len() { i += 1; out = args[i]; }
                else if dir == "" && !arg.starts_with("-") { dir = arg; }
                else { return fail("usage: bezel build [--release] [-o out] <dir>"); }
                i += 1;
            }
            if dir == "" { return fail("missing app directory"); }
            if out == "" { out = "bezel-app"; }
        } else if cmd == "inspect" {
            if args.len() > 4 || (args.len() == 4 && args[3] != "--json") { return fail("usage: bezel inspect <dir> [--json]"); }
        } else if cmd == "ipc-call" {
            if args.len() != 5 { return fail("usage: bezel ipc-call <dir> <cmd> <json>"); }
        } else if cmd == "mirror" { unsafe { bezel_bridge_option("--mirror", ""); } }
        else if cmd != "run" { return fail("unknown command: " + cmd); }
        let file = join(dir.clone(), "bezel.toml");
        if kind(file.clone()) != 1 { return fail("missing or unsafe bezel.toml"); }
        config = std::fs::read_to_string(file).unwrap_or("");
    }
    let app = parse_config(config.clone());
    if app.error != "" { return fail("bezel.toml: " + app.error); }
    let root = std::fs::canonicalize(dir);
    if root == "" { return fail("cannot resolve app directory"); }
    let info = metadata(app.clone());
    unsafe { bezel_bridge_set_capabilities(app.mask, root.clone(), app.roots.clone(), info.clone(), app.native_commands.clone()); }
    if embedded {
        if app.updates != "" { unsafe { bezel_bridge_set_updates(app.name.clone(), app.updates.clone(), app.version.clone()); } }
        if args.len() == 2 && args[1] == "--manifest" { println!("{}", unsafe { bezel_embedded_manifest() }); return 0; }
        if unsafe { bezel_load_embedded() } != 0 { return fail("cannot register embedded assets"); }
        return run_options(app, args, 1);
    }
    if cmd == "ipc-call" {
        let response = unsafe { bezel_clack_ipc_dispatch(args[3], args[4]) };
        if response.starts_with("!") { return fail(response); }
        println!("{}", response);
        return 0;
    }
    let web = join(root.clone(), "web");
    if kind(join(web.clone(), "index.html")) != 1 { return fail("missing web/index.html"); }
    let files = walk(web, "");
    if files.starts_with("!") { return fail(files); }
    let manifest = "{\"app\":" + info.clone() + ",\"capabilities\":" + app.caps.clone() + ",\"assets\":[" + files + "]}";
    if cmd == "inspect" { println!("{}", manifest); return 0; }
    if cmd == "build" { return build_app(root, app, config, manifest, out, release); }
    run_options(app, args, 3)
}

#[test]
fn policy_is_positive_and_explicit() {
    assert_eq!(permits(0, 1), 0);
    assert_eq!(permits(2047, capability("invalid")), 0);
    assert_eq!(permits(16, 32), 0);
    assert_eq!(permits(16, 48), 0);
    assert_eq!(permits(48, 48), 1);
    assert_eq!(permits(1024, capability("ping")), 1);
}

#[test]
fn mirror_denies_every_effect() {
    assert_eq!(unsafe { bezel_clack_mirror_gate("ping") }, 1);
    assert_eq!(unsafe { bezel_clack_mirror_gate("app.info") }, 1);
    assert_eq!(unsafe { bezel_clack_mirror_gate("crypto.sha256") }, 1);
    assert_eq!(unsafe { bezel_clack_mirror_gate("json.canonical") }, 1);
    assert_eq!(unsafe { bezel_clack_mirror_gate("fs.read") }, 1);
    assert_eq!(unsafe { bezel_clack_mirror_gate("fs.list") }, 1);
    assert_eq!(unsafe { bezel_clack_mirror_gate("fs.write") }, 0);
    assert_eq!(unsafe { bezel_clack_mirror_gate("clipboard.write") }, 0);
    assert_eq!(unsafe { bezel_clack_mirror_gate("clipboard.read") }, 0);
    assert_eq!(unsafe { bezel_clack_mirror_gate("dialog") }, 0);
    assert_eq!(unsafe { bezel_clack_mirror_gate("window") }, 0);
    assert_eq!(unsafe { bezel_clack_mirror_gate("bezel.clipboard.write") }, 0);
    assert_eq!(unsafe { bezel_clack_mirror_gate("bezel.dialog.saveFile") }, 0);
    assert_eq!(unsafe { bezel_clack_mirror_gate("bezel.dialog.openFile") }, 0);
    assert_eq!(unsafe { bezel_clack_mirror_gate("bezel.window.setTitle") }, 0);
    assert_eq!(unsafe { bezel_clack_mirror_gate("native.save") }, 0);
    assert_eq!(unsafe { bezel_clack_mirror_gate("native.stat") }, 0);
    assert_eq!(unsafe { bezel_clack_mirror_gate("native.stats.reset") }, 0);
    assert_eq!(unsafe { bezel_clack_mirror_gate("made.up") }, 0);
    assert_eq!(unsafe { bezel_clack_mirror_gate("native.stats") }, 0);
    assert_eq!(mirror_permits(0), 0);
    assert_eq!(mirror_permits(capability("ping")), 1);
    assert_eq!(mirror_permits(capability("fs:write")), 0);
    assert_eq!(mirror_permits(capability("fs:read") | capability("fs:write")), 0);
}

#[test]
fn directory_boundaries() {
    assert_eq!(relative("./notes/"), "notes");
    assert_eq!(relative("/etc/passwd"), "");
    assert_eq!(relative("notes/../file"), "");
    assert_eq!(relative("notes/./file"), "");
    assert_eq!(relative("notes//file"), "");
    assert_eq!(relative("C:\\data"), "");
    assert_eq!(within_root("notes", "notes"), 1);
    assert_eq!(within_root("notes/a.md", "notes"), 1);
    assert_eq!(within_root("notes-other/a.md", "notes"), 0);
}

#[test]
fn config_defaults_and_arrays() {
    let empty = parse_config("[app]\nname=\"Small\"");
    assert_eq!(empty.error, "");
    assert_eq!(empty.mask, 0);
    let app = parse_config("[app]\nname=\"My #1 app\" # hi\n[security]\ncapabilities = [\n \"fs:read\", \n \"fs:list\",\n]\nfs_roots = [\"./notes/\"]");
    assert_eq!(app.error, "");
    assert_eq!(app.name, "My #1 app");
    assert_eq!(app.mask, 80);
    assert_eq!(app.roots, "notes\n");
}

#[test]
fn malformed_policies_fail_closed() {
    let base: String = "[app]\nname=\"test\"\n[security]\n";
    assert!(parse_config(base.clone() + "capabilities=[\"*\"]").error != "");
    assert!(parse_config(base.clone() + "capabilities=[\"fs:read\"]").error != "");
    assert!(parse_config(base.clone() + "capabilities=[false]").error != "");
    assert!(parse_config(base.clone() + "fs_roots=[\"../notes\"]").error != "");
    assert!(parse_config(base.clone() + "capabilities=[]\ncapabilities=[\"ping\"]").error != "");
    assert!(parse_config(base.clone() + "capabilities=[]\n[capabilities]\nallow=[\"fs:write\"]").error != "");
    assert!(parse_config(base + "unknown=42").error != "");
}

#[test]
fn update_notice_repository() {
    let base: String = "[app]\nname=\"Up\"\n[updates]\n";
    let app = parse_config(base.clone() + "repo=\"some-one/an.app_2\"");
    assert_eq!(app.error, "");
    assert_eq!(app.updates, "some-one/an.app_2");
    for bad in ["\"one\"", "\"a/b/c\"", "\"a/..\"", "\"a b/c\"", "\"a/c?x=1\"", "\"\"", "true"] {
        assert!(parse_config(base.clone() + "repo=" + bad).error != "");
    }
    assert!(parse_config(base + "feed=\"a/b\"").error != "");
}

#[test]
fn native_config_and_policy() {
    let base: String = "[app]\nname=\"Native\"\n[security]\n";
    let app = parse_config(base.clone() + "capabilities=[\"ping\",\"native:audio:start\"]\n[native]\nc_sources=[\"plugin.c\",\"./src/audio.m\"]\nmacos_frameworks=[\"AVFoundation\"]\nlink_libs=[\"sqlite3\",\"util\"]");
    assert_eq!(app.error, "");
    assert_eq!(app.native_commands, "native.audio.start\n");
    assert_eq!(app.mask, 1024);
    assert_eq!(app.sources.len(), 2);
    assert_eq!(app.sources[1], "src/audio.m");
    assert!(parse_config(base.clone() + "capabilities=[\"native:*\"]").error != "");
    assert!(parse_config(base.clone() + "capabilities=[\"native:add\\nother\"]").error != "");
    let native = base + "[native]\n";
    assert!(parse_config(native.clone() + "c_sources=[\"../out.c\"]").error != "");
    assert!(parse_config(native.clone() + "link_libs=[\"-flag\"]").error != "");
    assert!(parse_config(native + "macos_frameworks=[42]").error != "");
}
