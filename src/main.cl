// SPDX-License-Identifier: Apache-2.0
// Bezel | native CLI, app policy and trusted IPC dispatcher.
mod update;
mod build;
mod bundle;
#[axiom] extern "C" fn bezel_quote(s: String) -> String;
#[axiom] extern "C" fn bezel_bridge_register_asset(path: String, bytes: String) -> i64;
#[axiom] extern "C" fn bezel_bridge_set_capabilities(mask: i64, dir: String, roots: String, metadata: String, native_commands: String);
#[axiom] extern "C" fn bezel_bridge_set_csp(s: String) -> i64;
#[axiom] extern "C" fn bezel_bridge_window_set_title(s: String) -> i64;
#[axiom] extern "C" fn bezel_bridge_tray_set(s: String, tip: String) -> i64;
#[axiom] extern "C" fn bezel_bridge_eval_js(s: String) -> i64;
#[axiom] extern "C" fn bezel_bridge_option(arg: String, value: String) -> i64;
#[axiom] extern "C" fn bezel_bridge_desktop(window_options: String, single_instance: String, media: i64, setup: String) -> i64;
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
#[axiom] extern "C" fn bezel_bundle_home(roots: String, look: i64) -> String;

fn version() -> String { "0.7.11" }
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
    // Platform bits, the same numbers as BEZEL_CAP_* in bezel_platform.h.
    if name == "window:control" { return 65536; }
    if name == "window:all" { return 131072; }
    if name == "events" { return 262144; }
    if name == "opener" { return 524288; }
    if name == "app:restart" { return 1048576; }
    if name == "ipc" { return 2097152; }
    if name == "dialog:open" { return 4194304; }
    if name == "window:close-guard" { return 8388608; }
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
    updates: String, window_options: String, single_instance: String, media: i64, setup: String,
    web: String, clack: Vec<String>, dock: bool, win_sources: Vec<String>, win_libs: String,
    macos_sources: Vec<String>, linux_sources: Vec<String>, macos_libs: String, linux_libs: String, error: String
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

fn materials() -> String {
    " titlebar selection menu popover sidebar headerView sheet windowBackground hudWindow fullScreenUI tooltip contentBackground underWindowBackground underPageBackground "
}

// "scheme://host" in lower case. The platform refuses the same ones.
fn valid_origin(origin: String) -> bool {
    let parts = origin.split("://");
    if parts.len() != 2 { return false; }
    let scheme = parts[0];
    let host = parts[1];
    if scheme.len() > 31 || host.len() > 63 || !valid_name(scheme.clone(), "+.") || !valid_name(host.clone(), ".") { return false; }
    if origin != origin.to_lowercase() || origin.contains("_") || !"abcdefghijklmnopqrstuvwxyz".contains(scheme.slice(0, 1)) || host.starts_with(".") || host.starts_with("-") { return false; }
    !" http https file ftp ws wss data blob about javascript mailto tel ".contains(" " + scheme + " ")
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
        native_commands: "", sources: Vec::new(), frameworks: "", libs: "", updates: "",
        window_options: "", single_instance: "", media: 0, setup: "",
        web: "web", clack: Vec::new(), dock: true, win_sources: Vec::new(), win_libs: "",
        macos_sources: Vec::new(), linux_sources: Vec::new(), macos_libs: "", linux_libs: "", error: "" };
    let mut section = String::new();
    let mut seen = String::new();
    let mut sections = String::new();
    let mut pending = String::new();
    let mut menu_opts = String::new();
    for entry in source.lines() {
        let line = pending.clone() + strip_comment(entry);
        if line == "" { continue; }
        if line == "[app]" || line == "[window]" || line == "[security]" || line == "[capabilities]" || line == "[native]" || line == "[window_capabilities]" || line == "[menu]" || line == "[updates]" {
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
        if section == "[window_capabilities]" {
            let label = key.replace("\"", "");
            let bare = if label.ends_with("*") { label.slice(0, label.len() - 1) } else { label.clone() };
            let ok_label = label != "main" && (label == "*" || valid_name(bare, ""));
            if !v.is_array() || !ok_label { app.error = "invalid window capabilities: " + key; return app; }
            let mut bits: i64 = 0;
            let mut i: usize = 0;
            while i < v.len() {
                let bit = capability(v.at(i).unwrap().as_str().unwrap_or(""));
                // fs, crypto and ping grants are app-wide; a window needs "ipc" to use them
                if bit == 0 || (bit & 16711695) != bit { app.error = "not a window capability for " + label; return app; }
                bits = bits | bit;
                i += 1;
            }
            app.setup.push_str("c\t" + label + "\t" + bits.to_string() + "\n");
        } else if field == "[menu]items" {
            if !v.is_array() { app.error = "expected string array: " + key; return app; }
            let mut i: usize = 0;
            while i < v.len() {
                let item = v.at(i).unwrap().as_str().unwrap_or("");
                if item.split("|").len() < 3 || item.contains("\n") || item.contains("\t") { app.error = "menu items are Menu|id|Title|Accelerator"; return app; }
                app.setup.push_str("m\t" + item + "\n");
                i += 1;
            }
        } else if field == "[menu]window_close" {
            if raw != "true" && raw != "false" { app.error = "expected boolean: " + key; return app; }
            menu_opts.push_str(",\"windowClose\":" + raw);
        } else if field == "[menu]order" {
            if !v.is_array() { app.error = "expected string array: " + key; return app; }
            let mut i: usize = 0;
            while i < v.len() {
                let title = v.at(i).unwrap().as_str().unwrap_or("");
                if title == "" { app.error = "expected nonempty menu title"; return app; }
                i += 1;
            }
            menu_opts.push_str(",\"order\":" + std::json::stringify(v));
        } else if field == "[security]media" {
            if !v.is_array() { app.error = "expected string array: " + key; return app; }
            let mut i: usize = 0;
            while i < v.len() {
                let kind_name = v.at(i).unwrap().as_str().unwrap_or("");
                if kind_name == "camera" { app.media = app.media | 1; }
                else if kind_name == "microphone" { app.media = app.media | 2; }
                else { app.error = "media is camera or microphone"; return app; }
                i += 1;
            }
        } else if field == "[app]origin" {
            let origin = v.as_str().unwrap_or("");
            if !valid_origin(origin.clone()) { app.error = "origin is scheme://host, and not a scheme of the browser's"; return app; }
            app.setup.push_str("o\t" + origin + "\n");
        } else if field == "[app]dock_icon" {
            if raw != "true" && raw != "false" { app.error = "expected boolean: " + key; return app; }
            app.dock = raw == "true";
            if !app.dock { app.setup.push_str("d\t0\n"); }
        } else if field == "[window]vibrancy" && v.is_str() {
            let material = v.as_str().unwrap_or("");
            if !valid_name(material.clone(), "") || !materials().contains(" " + material.clone() + " ") { app.error = "unknown window material: " + material; return app; }
            app.flags = app.flags | 8;
            app.window_options.push_str(",\"vibrancy\":" + quote(material));
        } else if field == "[window]vibrancy_state" {
            let state = v.as_str().unwrap_or("");
            if state != "followsWindow" && state != "active" && state != "inactive" { app.error = "vibrancy_state is followsWindow, active or inactive"; return app; }
            app.window_options.push_str(",\"vibrancyState\":" + quote(state));
        } else if field == "[window]traffic_light_position" {
            if !v.is_array() || v.len() != 2 { app.error = "traffic_light_position is [x, y]"; return app; }
            let x = std::json::stringify(v.at(0).unwrap());
            let y = std::json::stringify(v.at(1).unwrap());
            if x.parse_i64().unwrap_or(-1) < 0 || y.parse_i64().unwrap_or(-1) < 0 { app.error = "traffic_light_position is [x, y]"; return app; }
            app.window_options.push_str(",\"trafficLightPosition\":{\"x\":" + x + ",\"y\":" + y + "}");
        } else if field == "[app]single_instance" {
            let id = v.as_str().unwrap_or("");
            if !valid_name(id.clone(), ".") { app.error = "expected an identifier: " + key; return app; }
            app.single_instance = id;
        } else if field == "[window]file_drops" || field == "[window]close_guard" || field == "[window]traffic_lights" || field == "[window]traffic_lights_dimmed" || field == "[window]always_on_top" || field == "[window]center" {
            if raw != "true" && raw != "false" { app.error = "expected boolean: " + key; return app; }
            let mut option = "fileDrops";
            if key == "close_guard" { option = "closeGuard"; }
            if key == "traffic_lights" { option = "trafficLights"; }
            if key == "traffic_lights_dimmed" { option = "trafficLightsDimmed"; }
            if key == "always_on_top" { option = "alwaysOnTop"; }
            if key == "center" { option = "center"; }
            app.window_options.push_str("," + quote(option) + ":" + raw);
        } else if field == "[window]title_bar" {
            if v.as_str().unwrap_or("") != "overlay" { app.error = "title_bar is \"overlay\""; return app; }
            app.window_options.push_str(",\"titleBar\":\"overlay\"");
        } else if field == "[window]min_width" || field == "[window]min_height" {
            let size = raw.parse_i64().unwrap_or(0);
            if size < 1 || size > 16384 { app.error = "invalid window size"; return app; }
            let mut option = "minWidth";
            if key == "min_height" { option = "minHeight"; }
            app.window_options.push_str("," + quote(option) + ":" + raw);
        } else if field == "[app]name" || field == "[app]version" || field == "[window]title" || field == "[security]csp" {
            let text = v.as_str().unwrap_or("");
            if text == "" { app.error = "expected nonempty string: " + key; return app; }
            if key == "name" { app.name = text; }
            if key == "version" { app.version = text; }
            if key == "title" { app.title = text; }
            if key == "csp" { app.csp = text; }
        } else if field == "[app]web" {
            app.web = relative(v.as_str().unwrap_or(""));
            if app.web == "" { app.error = "web is a folder in the app's folder"; return app; }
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
                  field == "[native]c_sources" || field == "[native]macos_c_sources" || field == "[native]linux_c_sources" || field == "[native]windows_c_sources" ||
                  field == "[native]clack_sources" || field == "[native]macos_frameworks" ||
                  field == "[native]link_libs" || field == "[native]macos_link_libs" || field == "[native]linux_link_libs" || field == "[native]windows_link_libs" {
            if !v.is_array() { app.error = "expected string array: " + key; return app; }
            let mut i: usize = 0;
            while i < v.len() {
                let val = v.at(i).unwrap().as_str().unwrap_or("");
                if key == "c_sources" || key == "macos_c_sources" || key == "linux_c_sources" || key == "windows_c_sources" {
                    let path = relative(val.clone());
                    if val.ends_with("/") || (!path.ends_with(".c") && !path.ends_with(".m")) {
                        app.error = "invalid native source: " + val; return app;
                    }
                    if key == "macos_c_sources" { app.macos_sources.push(path); }
                    else if key == "linux_c_sources" { app.linux_sources.push(path); }
                    else if key == "windows_c_sources" { app.win_sources.push(path); }
                    else { app.sources.push(path); }
                } else if key == "clack_sources" {
                    let path = relative(val.clone());
                    let unit = std::path::stem(path.clone());
                    if val.ends_with("/") || !path.ends_with(".cl") || !valid_name(unit.clone(), "") || unit.contains("-") ||
                       "0123456789".contains(unit.slice(0, 1)) || " main update build bundle desktop ".contains(" " + unit.clone() + " ") {
                        app.error = "invalid native source: " + val; return app;
                    }
                    for other in app.clack.clone() { if std::path::stem(other) == unit { app.error = "two native sources with one name: " + val; return app; } }
                    app.clack.push(path);
                } else if key == "macos_frameworks" || key == "link_libs" || key == "macos_link_libs" || key == "linux_link_libs" || key == "windows_link_libs" {
                    if val.starts_with("-") || val.starts_with(".") || !valid_name(val.clone(), ".+") {
                        app.error = "invalid native library or framework: " + val; return app;
                    }
                    if key == "macos_frameworks" { app.frameworks.push_str(quote(val) + ", "); }
                    else if key == "macos_link_libs" { app.macos_libs.push_str(quote(val) + ", "); }
                    else if key == "linux_link_libs" { app.linux_libs.push_str(quote(val) + ", "); }
                    else if key == "windows_link_libs" { app.win_libs.push_str(quote(val) + ", "); }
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
    if menu_opts != "" { app.setup.push_str("M\t{" + menu_opts.slice(1, menu_opts.len()) + "}\n"); }
    if app.title == "" { app.title = app.name.clone(); }
    if app.name == "" || pending != "" { app.error = "missing app.name or incomplete config"; }
    if (app.mask & 112) != 0 && app.roots == "" { app.error = "fs capabilities require fs_roots"; }
    app
}

fn metadata(app: App, triple: String) -> String {
    let mut os = std::env::os();
    let mut arch = std::env::arch();
    if triple.contains("windows") { os = "windows"; }
    else if triple.contains("linux") { os = "linux"; }
    else if triple.contains("darwin") || triple.contains("apple") { os = "macos"; }
    if triple.starts_with("x86_64") { arch = "x86_64"; }
    else if triple.starts_with("aarch64") || triple.starts_with("arm64") { arch = "aarch64"; }
    "{\"name\":" + quote(app.name) + ",\"version\":" + quote(app.version) + ",\"bezel\":" + quote(version()) + ",\"os\":" + quote(os) + ",\"arch\":" + quote(arch) + ",\"capabilities\":" + app.caps + ",\"fs_roots\":" + app.root_list + "}"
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

fn takes_value(arg: String) -> bool {
    arg == "--eval" || arg == "--screenshot" || arg == "--auto-exit-ms" || arg == "--width" || arg == "--height" || arg == "--hot-css" || arg == "--hot-js" || arg == "--allow-mirror-read"
}

fn embedded_help_requested(args: Vec<String>) -> bool {
    let mut i: usize = 1;
    while i < args.len() {
        let arg = args[i];
        if arg == "--" { break; }
        if arg == "--help" || arg == "-h" { return true; }
        if takes_value(arg) { i += 1; }
        i += 1;
    }
    false
}
// The bridge owns the options this loop does not know: --width, --height
// and the mirror set. It reports how many arguments it used.
fn run_options(app: App, args: Vec<String>, start: usize, embedded: bool) -> i32 {
    let mut flags = app.flags;
    let mut eval = String::new();
    let mut shot = String::new();
    let mut ms: i64 = 0;
    let mut i = start;
    while i < args.len() {
        let arg = args[i];
        i += 1;
        if embedded && arg == "--" { break; }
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
            let used = unsafe { bezel_bridge_option(arg.clone(), value) };
            if used == 0 { return 1; }
            if used < 0 {
                if embedded { continue; }
                return fail("unknown option: " + arg);
            }
            i += (used - 1) as usize;
        }
    }
    if app.csp != "" && unsafe { bezel_bridge_set_csp(app.csp) } != 0 { return fail("cannot set CSP"); }
    let mut options = String::new();
    if app.window_options != "" { options = "{" + app.window_options.slice(1, app.window_options.len()) + "}"; }
    if unsafe { bezel_bridge_desktop(options, app.single_instance, app.media, app.setup) } != 0 { return fail("invalid window, menu or permission setting"); }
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
    let mut triple = String::new();
    let mut release = false;
    let mut plain = false;
    let mut source = String::new();
    if !embedded {
        if args.len() == 1 || args[1] == "--help" || args[1] == "-h" { build::help(); return 0; }
        cmd = args[1];
        if cmd == "--version" || cmd == "-V" { println!("bezel {}", version()); return 0; }
        if cmd == "update" { return update::command(args); }
        if cmd == "doctor" {
            if args.len() > 3 || (args.len() == 3 && args[2] != "--json") { return fail("usage: bezel doctor [--json]"); }
            build::doctor(args.len() == 3);
            return 0;
        }
        if args.len() < 3 { build::help(); return 2; }
        dir = args[2];
        if cmd == "new" && args.len() == 3 { return build::scaffold(dir); }
        if cmd == "build" || cmd == "bundle" {
            cmd = "build";
            dir = "";
            let mut i: usize = 2;
            while i < args.len() {
                let arg = args[i];
                if arg == "--release" { release = true; }
                else if arg == "--no-bundle" { plain = true; }
                else if arg == "--target" && i + 1 < args.len() { i += 1; triple = args[i]; }
                else if arg == "-o" && i + 1 < args.len() { i += 1; out = args[i]; }
                else if dir == "" && !arg.starts_with("-") { dir = arg; }
                else { return fail("usage: bezel build [--target triple] [--release] [--no-bundle] [-o out] <dir>"); }
                i += 1;
            }
            if dir == "" { return fail("missing app directory"); }
        } else if cmd == "inspect" {
            if args.len() > 4 || (args.len() == 4 && args[3] != "--json") { return fail("usage: bezel inspect <dir> [--json]"); }
        } else if cmd == "ipc-call" {
            if args.len() != 5 { return fail("usage: bezel ipc-call <dir> <cmd> <json>"); }
        } else if cmd == "mirror" { unsafe { bezel_bridge_option("--mirror", ""); } }
        else if cmd != "run" { return fail("unknown command: " + cmd); }
        let file = join(dir.clone(), "bezel.toml");
        if kind(file.clone()) != 1 { return fail("missing or unsafe bezel.toml"); }
        source = std::fs::read_to_string(file).unwrap_or("");
        config = build::settings(source.clone());
    }
    let app = parse_config(config.clone());
    if app.error != "" { return fail("bezel.toml: " + app.error); }
    if embedded && args.len() == 2 && (args[1] == "--version" || args[1] == "-V") { println!("{} {}", app.name, app.version); return 0; }
    if embedded && embedded_help_requested(args.clone()) {
        println!("{} {}\n\nOptions:\n  -h, --help                 Show this help\n  -V, --version              Show version\n  --manifest                 Print embedded asset manifest\n  --headless                 Run without a visible window or Dock icon\n  --eval <js>                Evaluate JavaScript and exit\n  --screenshot <png>         Save a screenshot and exit\n  --auto-exit-ms <ms>        Exit after <ms> milliseconds\n  --devtools                 Enable web inspector\n  --width <px>               Initial window width\n  --height <px>              Initial window height\n  --mirror                   Run a hidden, non-persistent mirror (denies side effects)\n  --hot-css <file>           Inject CSS in mirror mode\n  --hot-js <file>            Run JS in mirror mode\n  --json                     Emit JSON output in mirror mode\n  --allow-mirror-read <cmd>  Allow one read-only native command in mirror mode", app.name, app.version);
        return 0;
    }
    if embedded && app.roots != "" {
        let mut look = 0;
        for arg in args.clone() { if arg == "--" { break; } if arg == "--mirror" { look = 1; } }
        let home = unsafe { bezel_bundle_home(app.roots.clone(), look) };
        if home != "" { dir = home; }
    }
    let root = std::fs::canonicalize(dir);
    if root == "" { return fail("cannot resolve app directory"); }
    let info = metadata(app.clone(), triple.clone());
    unsafe { bezel_bridge_set_capabilities(app.mask, root.clone(), app.roots.clone(), info.clone(), app.native_commands.clone()); }
    if embedded {
        if app.updates != "" { unsafe { bezel_bridge_set_updates(app.name.clone(), app.updates.clone(), app.version.clone()); } }
        if args.len() == 2 && args[1] == "--manifest" { println!("{}", unsafe { bezel_embedded_manifest() }); return 0; }
        if unsafe { bezel_load_embedded() } != 0 { return fail("cannot register embedded assets"); }
        return run_options(app, args, 1, true);
    }
    if cmd == "ipc-call" {
        let response = unsafe { bezel_clack_ipc_dispatch(args[3], args[4]) };
        if response.starts_with("!") { return fail(response); }
        println!("{}", response);
        return 0;
    }
    let wrong = build::problem(source.clone());
    if wrong != "" { return fail("bezel.toml: " + wrong); }
    let mut web = root.clone();
    for part in app.web.split("/") {
        web = join(web, part);
        if kind(web.clone()) != 2 { return fail("missing or unsafe folder: " + app.web); }
    }
    if kind(join(web.clone(), "index.html")) != 1 { return fail("missing " + app.web + "/index.html"); }
    let files = walk(web, "");
    if files.starts_with("!") { return fail(files); }
    let manifest = "{\"app\":" + info.clone() + ",\"capabilities\":" + app.caps.clone() + ",\"assets\":[" + files + "]}";
    if cmd == "inspect" { println!("{}", manifest); return 0; }
    if cmd == "build" { return build::app(root, app, config, manifest, out, release, plain, source, triple); }
    if cmd == "run" && build::compiler() == "" { return 1; }
    run_options(app, args, 3, false)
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
fn desktop_settings() {
    let app = parse_config("[app]\nname=\"a\"\norigin=\"tauri://localhost\"\ndock_icon=false\n[window]\nvibrancy=\"sidebar\"\nvibrancy_state=\"active\"\ntraffic_light_position=[14, 25]");
    assert_eq!(app.error, "");
    assert_eq!(app.setup, "o\ttauri://localhost\nd\t0\n");
    assert_eq!(app.window_options, ",\"vibrancy\":\"sidebar\",\"vibrancyState\":\"active\",\"trafficLightPosition\":{\"x\":14,\"y\":25}");
    assert_eq!(app.flags, 9);
    for origin in ["http://localhost", "file://x", "Tauri://localhost", "tauri://localhost/", "tauri://a:1", "tauri", "://a", "tauri://"] {
        assert!(!valid_origin(origin));
    }
    assert!(parse_config("[app]\nname=\"a\"\n[window]\nvibrancy=\"glass\"").error != "");
    assert!(parse_config("[app]\nname=\"a\"\n[window]\ntraffic_light_position=[14]").error != "");
    let dim = parse_config("[app]\nname=\"a\"\n[window]\ntraffic_lights_dimmed=true");
    assert_eq!(dim.error, "");
    assert_eq!(dim.window_options, ",\"trafficLightsDimmed\":true");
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
    assert!(parse_config(native.clone() + "macos_frameworks=[42]").error != "");
    let xplat = parse_config(native.clone() + "macos_c_sources=[\"native/macos/metal.m\"]\nlinux_c_sources=[\"native/linux/gl.c\"]\nwindows_c_sources=[\"native/windows/dx.c\"]\nmacos_link_libs=[\"c++\"]\nlinux_link_libs=[\"dl\"]\nwindows_link_libs=[\"dwmapi\"]");
    assert_eq!(xplat.error, "");
    assert_eq!(xplat.macos_sources.len(), 1);
    assert_eq!(xplat.macos_sources[0], "native/macos/metal.m");
    assert_eq!(xplat.linux_sources.len(), 1);
    assert_eq!(xplat.linux_sources[0], "native/linux/gl.c");
    assert_eq!(xplat.win_sources.len(), 1);
    assert_eq!(xplat.win_sources[0], "native/windows/dx.c");
    assert_eq!(xplat.macos_libs, "\"c++\", ");
    assert_eq!(xplat.linux_libs, "\"dl\", ");
    assert_eq!(xplat.win_libs, "\"dwmapi\", ");
    assert!(parse_config(native.clone() + "macos_c_sources=[\"../bad.m\"]").error != "");
    assert!(parse_config(native.clone() + "linux_link_libs=[\"-lbad\"]").error != "");
}

#[test]
fn embedded_help_args() {
    assert!(embedded_help_requested(vec!["app", "--help"]));
    assert!(embedded_help_requested(vec!["app", "-h"]));
    assert!(embedded_help_requested(vec!["app", "--headless", "--help"]));
    assert!(!embedded_help_requested(vec!["app", "--eval", "--help"]));
    assert!(!embedded_help_requested(vec!["app", "--", "--help"]));
    assert!(!embedded_help_requested(vec!["app", "-psn_0_12345"]));
    assert!(!embedded_help_requested(vec!["app"]));
}
