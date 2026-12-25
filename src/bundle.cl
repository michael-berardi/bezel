// SPDX-License-Identifier: Apache-2.0
// `bezel build` on macOS: the .app that [bundle] in bezel.toml asks for. The
// apps it makes get an empty copy of this module.
#[axiom] extern "C" fn bezel_program_kind(path: String) -> i64;

pub struct Bundle {
    wanted: bool, identifier: String, executable: String, icon: String, category: String,
    copyright: String, minimum: String, number: String, plist: String, entitlements: String,
    helpers: Vec<String>, sources: Vec<String>, targets: Vec<String>,
    programs: Vec<String>, grants: Vec<String>, windows_icon: String, windows_helpers: Vec<String>, publisher: String, arch: String, agent: bool, error: String
}

fn header(line: String) -> bool { line.starts_with("[") && line.ends_with("]") && !line.contains("=") }
fn ours(line: String) -> bool { line == "[bundle]" || line == "[bundle.resources]" || line == "[bundle.entitlements]" }

// The settings an app itself needs: all but the ones for this module.
pub fn without(source: String) -> String {
    let mut out = String::new();
    let mut skip = false;
    for raw in source.lines() {
        let line = crate::strip_comment(raw.clone());
        if header(line.clone()) { skip = ours(line); }
        if !skip { out.push_str(raw + "\n"); }
    }
    out
}

fn digits(version: String, most: usize) -> bool {
    let parts = version.split(".");
    if parts.len() > most { return false; }
    for part in parts {
        let n = part.parse_i64().unwrap_or(-1);
        if n < 0 || format!("{}", n) != part { return false; }
    }
    true
}
fn identifier(id: String) -> bool {
    if !id.contains(".") || id.len() > 155 || !crate::valid_name(id.clone(), ".") || id.contains("_") { return false; }
    for part in id.split(".") { if part == "" { return false; } }
    true
}

pub fn read(source: String) -> Bundle {
    let mut b = Bundle { wanted: false, identifier: "", executable: "", icon: "", category: "", copyright: "",
        minimum: "14.0", number: "", plist: "", entitlements: "", helpers: Vec::new(), sources: Vec::new(),
        targets: Vec::new(), programs: Vec::new(), grants: Vec::new(), windows_icon: "", windows_helpers: Vec::new(), publisher: "", arch: "", agent: false, error: "" };
    let mut section = String::new();
    let mut pending = String::new();
    let mut seen: String = "\n";
    for entry in source.lines() {
        let line = pending.clone() + crate::strip_comment(entry);
        if line == "" { continue; }
        if pending == "" && header(line.clone()) {
            section = line.clone();
            if !ours(line.clone()) { continue; }
            b.wanted = true;
            if seen.contains("\n" + line + "\n") { b.error = "duplicate section: " + line; return b; }
            seen.push_str(line + "\n");
            continue;
        }
        if !ours(section.clone()) { continue; }
        // A quoted key may hold any character, "=" too.
        let mut sep: i64 = -1;
        if line.starts_with("\"") {
            let mut q: usize = 1;
            let mut esc = false;
            while q < line.len() {
                let ch = line.slice(q, q + 1);
                if esc { esc = false; }
                else if ch == "\\" { esc = true; }
                else if ch == "\"" { break; }
                q += 1;
            }
            if q < line.len() {
                let after = line.slice(q + 1, line.len());
                let eq = after.find("=");
                if eq >= 0 && after.slice(0, eq as usize).trim() == "" { sep = (q + 1) as i64 + eq; }
            }
        } else {
            sep = line.find("=");
        }
        if sep < 1 { b.error = "expected key = value in " + section; return b; }
        let mut key = line.slice(0, sep as usize).trim();
        let mut raw = line.slice((sep + 1) as usize, line.len()).trim();
        if raw.starts_with("[") && !raw.ends_with("]") { pending = line; continue; }
        pending = "";
        if raw.ends_with("]") {
            let body = raw.slice(0, raw.len() - 1).trim();
            if body.ends_with(",") { raw = body.slice(0, body.len() - 1) + "]"; }
        }
        if key.starts_with("\"") { key = key.slice(1, key.len() - 1); }
        let field = section.clone() + key.clone();
        if seen.contains("\n" + field.clone() + "\n") { b.error = "duplicate field: " + key; return b; }
        seen.push_str(field + "\n");
        let parsed = std::json::parse(raw.clone());
        if parsed.is_err() || raw.contains("\\u00") { b.error = "invalid value for " + key; return b; }
        let v = parsed.unwrap();
        if section == "[bundle]" && (key == "helpers" || key == "windows_helpers") {
            if !v.is_array() { b.error = "expected string array: " + key; return b; }
            let mut i: usize = 0;
            while i < v.len() {
                let path = crate::relative(v.at(i).unwrap().as_str().unwrap_or(""));
                if path == "" { b.error = key + " are files in the app's folder"; return b; }
                if key == "windows_helpers" { b.windows_helpers.push(path); } else { b.helpers.push(path); }
                i += 1;
            }
            continue;
        }
        let text = v.as_str().unwrap_or("");
        if text == "" { b.error = "expected nonempty string: " + key; return b; }
        if section != "[bundle]" {
            let path = crate::relative(key.clone());
            let other = crate::relative(text.clone());
            if path == "" || other == "" { b.error = "expected two relative paths without \"..\": " + key; return b; }
            if section == "[bundle.resources]" { b.sources.push(path); b.targets.push(other); }
            else { b.programs.push(path); b.grants.push(other); }
            continue;
        }
        if key == "identifier" { b.identifier = text; }
        else if key == "executable" { b.executable = text; }
        else if key == "copyright" { b.copyright = text; }
        else if key == "publisher" { b.publisher = text; }
        else if key == "category" { b.category = text.replace("public.app-category.", ""); }
        else if key == "minimum_macos" { b.minimum = text; }
        else if key == "build" { b.number = text; }
        else if key == "icon" || key == "windows_icon" || key == "info_plist" || key == "entitlements" {
            let path = crate::relative(text.clone());
            if path == "" { b.error = "not a file in the app's folder: " + text; return b; }
            if key == "icon" { b.icon = path.clone(); }
            if key == "windows_icon" { b.windows_icon = path.clone(); }
            if key == "info_plist" { b.plist = path.clone(); }
            if key == "entitlements" { b.entitlements = path; }
        } else { b.error = "unknown field: [bundle]" + key; return b; }
    }
    if !b.wanted { return b; }
    if pending != "" { b.error = "incomplete list in [bundle]"; }
    else if !identifier(b.identifier.clone()) { b.error = "[bundle] identifier is letters, digits, \"-\" and dots, as in com.example.app"; }
    else if b.executable != "" && (b.executable.starts_with(".") || !crate::valid_name(b.executable.clone(), " .")) { b.error = "invalid executable name"; }
    else if b.category != "" && (!crate::valid_name(b.category.clone(), "") || b.category.contains("_")) { b.error = "category is like \"developer-tools\""; }
    else if !digits(b.minimum.clone(), 3) || b.minimum.split(".")[0].parse_i64().unwrap_or(0) < 11 { b.error = "minimum_macos is a version, 11.0 or later"; }
    else if b.number != "" && !digits(b.number.clone(), 3) { b.error = "build is one to three numbers with dots"; }
    else if b.icon != "" && !b.icon.ends_with(".icns") && !b.icon.ends_with(".png") && !b.icon.ends_with(".ico") { b.error = "icon is an .icns, .ico or .png file"; }
    else if b.windows_icon != "" && !b.windows_icon.ends_with(".ico") && !b.windows_icon.ends_with(".png") { b.error = "windows_icon is an .ico or .png file"; }
    b
}

// Runs one tool. "" when it worked, or what it said. A message never names the
// signing identity, which holds a person's name.
fn tool(program: String, args: Vec<String>, hide: String) -> String {
    let done = std::process::run(program.clone(), args, "/");
    if done.ok { return ""; }
    let mut why = (done.stderr_str + done.stdout_str).trim();
    if hide != "" && hide != "-" {
        // This one lists every certificate that matches, by name.
        if why.contains("ambiguous") { why = "the identity fits more than one certificate; give the SHA-1 of one"; }
        why = why.replace(hide, "<identity>");
    }
    std::path::file_name(program) + ": " + if why == "" { "failed" } else { why }
}
fn list(a: String, b: String) -> Vec<String> { let mut v: Vec<String> = Vec::new(); v.push(a); v.push(b); v }

// A regular file inside the app's folder, no link anywhere on the way.
fn inside(root: String, path: String) -> String {
    let mut full = root;
    for part in path.split("/") {
        full = crate::join(full, part);
        if crate::kind(full.clone()) < 1 { return ""; }
    }
    full
}

fn copy(from: String, to: String) -> String {
    let mut args: Vec<String> = Vec::new();
    args.push("--norsrc"); args.push("--noextattr"); args.push("--noacl"); args.push("--noqtn");
    args.push(from); args.push(to);
    tool("/usr/bin/ditto", args, "")
}

fn xml(s: String) -> String { s.replace("&", "&amp;").replace("<", "&lt;").replace(">", "&gt;") }
fn entry(key: String, value: String) -> String { "  <key>" + key + "</key>\n  <string>" + xml(value) + "</string>\n" }

fn has(plist: String, key: String) -> bool {
    let mut args: Vec<String> = Vec::new();
    args.push("-extract"); args.push(key.replace(".", "\\.")); args.push("raw"); args.push("-o"); args.push("-"); args.push(plist);
    tool("/usr/bin/plutil", args, "") == ""
}
fn plist_problem(root: String, path: String) -> String {
    let file = inside(root, path.clone());
    if file == "" || crate::kind(file.clone()) != 1 { return "missing or unsafe file: " + path; }
    let mut args: Vec<String> = Vec::new();
    args.push("-lint"); args.push("-s"); args.push(file);
    if tool("/usr/bin/plutil", args, "") != "" { return "not a property list: " + path; }
    ""
}

// Everything that can be refused before the compiler runs.
pub fn problem(b: Bundle, root: String, name: String, version: String, media: i64) -> String {
    if name.contains("/") || name.contains(":") || name.starts_with(".") || name.contains("\n") || name.len() > 200 { return "[app] name cannot name a bundle"; }
    #[cfg(target_os = "macos")]
    if !digits(version, 3) && b.number == "" { return "[app] version is not one to three numbers, so set build in [bundle]"; }
    let mut files: Vec<String> = Vec::new();
    if b.icon != "" {
        if b.icon.ends_with(".ico") { return "icon on macOS must be .icns or .png"; }
        files.push(b.icon.clone());
    }
    for path in b.helpers.clone() { files.push(path); }
    for path in b.sources.clone() { files.push(path); }
    for path in files { if inside(root.clone(), path.clone()) == "" { return "missing or unsafe file: " + path; } }
    for path in b.helpers.clone() {
        if unsafe { bezel_program_kind(inside(root.clone(), path.clone())) } != 1 { return "helpers are compiled programs; put scripts in [bundle.resources]: " + path; }
    }
    #[cfg(target_os = "linux")]
    {
        if b.icon != "" && !b.icon.ends_with(".png") { return "Linux AppImage icon must be a .png file"; }
        if b.arch != "x86_64" && b.arch != "aarch64" { return "Linux AppImage is supported on x86_64 and aarch64 only"; }
        let mut check: Vec<String> = Vec::new();
        check.push("-version");
        if tool("mksquashfs", check, "") != "" { return "cannot find mksquashfs (install squashfs-tools)"; }
        return "";
    }
    if b.plist != "" {
        let why = plist_problem(root.clone(), b.plist.clone());
        if why != "" { return why; }
        for key in "CFBundleIdentifier CFBundleExecutable CFBundleName CFBundleVersion CFBundleShortVersionString CFBundlePackageType CFBundleIconFile LSMinimumSystemVersion LSApplicationCategoryType NSHumanReadableCopyright".split(" ") {
            if has(inside(root.clone(), b.plist.clone()), key.clone()) { return key + " comes from bezel.toml; take it out of " + b.plist; }
        }
    }
    let mut grants = b.grants.clone();
    if b.entitlements != "" { grants.push(b.entitlements.clone()); }
    for path in grants {
        let why = plist_problem(root.clone(), path);
        if why != "" { return why; }
    }
    // Without these macOS ends the app, or refuses without a question.
    let mut bit: i64 = 1;
    for need in "NSCameraUsageDescription com.apple.security.device.camera\nNSMicrophoneUsageDescription com.apple.security.device.audio-input".lines() {
        let words = need.split(" ");
        if (media & bit) != 0 {
            if b.plist == "" || !has(inside(root.clone(), b.plist.clone()), words[0].clone()) { return "[security] media needs " + words[0] + " in the info_plist file"; }
            if b.entitlements == "" || !has(inside(root.clone(), b.entitlements.clone()), words[1].clone()) { return "[security] media needs " + words[1] + " in the entitlements file"; }
        }
        bit = bit * 2;
    }
    ""
}

fn make_icon(from: String, work: String, to: String) -> String {
    if from.ends_with(".icns") { return copy(from, to); }
    let set = crate::join(work, "icon.iconset");
    if std::fs::create_dir_all(set.clone()).is_err() { return "cannot write the icon"; }
    for spec in "16 16x16\n32 16x16@2x\n32 32x32\n64 32x32@2x\n128 128x128\n256 128x128@2x\n256 256x256\n512 256x256@2x\n512 512x512\n1024 512x512@2x".lines() {
        let words = spec.split(" ");
        let mut args: Vec<String> = Vec::new();
        args.push("-z"); args.push(words[0].clone()); args.push(words[0].clone()); args.push(from.clone());
        args.push("--out"); args.push(crate::join(set.clone(), "icon_" + words[1] + ".png"));
        let why = tool("/usr/bin/sips", args, "");
        if why != "" { return why; }
    }
    let mut args: Vec<String> = Vec::new();
    args.push("-c"); args.push("icns"); args.push("-o"); args.push(to); args.push(set);
    tool("/usr/bin/iconutil", args, "")
}

fn info(b: Bundle, name: String, version: String, program: String) -> String {
    let mut out: String = "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n<!DOCTYPE plist PUBLIC \"-//Apple//DTD PLIST 1.0//EN\" \"http://www.apple.com/DTDs/PropertyList-1.0.dtd\">\n<plist version=\"1.0\">\n<dict>\n";
    let number = if b.number == "" { version.clone() } else { b.number.clone() };
    out.push_str(entry("CFBundleInfoDictionaryVersion", "6.0") + entry("CFBundlePackageType", "APPL"));
    out.push_str(entry("CFBundleName", name) + entry("CFBundleExecutable", program));
    out.push_str(entry("CFBundleIdentifier", b.identifier) + entry("CFBundleShortVersionString", version) + entry("CFBundleVersion", number));
    out.push_str(entry("LSMinimumSystemVersion", b.minimum));
    if b.icon != "" { out.push_str(entry("CFBundleIconFile", "AppIcon")); }
    if b.category != "" { out.push_str(entry("LSApplicationCategoryType", "public.app-category." + b.category)); }
    if b.copyright != "" { out.push_str(entry("NSHumanReadableCopyright", b.copyright)); }
    // no Dock icon from the first moment of a launch
    if b.agent { out.push_str("  <key>LSUIElement</key>\n  <true/>\n"); }
    out + "  <key>NSHighResolutionCapable</key>\n  <true/>\n</dict>\n</plist>\n"
}

// Defaults that the app's own file may change, then that file.
fn finish_info(file: String, extra: String, work: String) -> String {
    if extra != "" {
        let copied = crate::join(work.clone(), "extra.plist");
        let mut args: Vec<String> = Vec::new();
        args.push("-convert"); args.push("xml1"); args.push("-o"); args.push(copied.clone()); args.push(extra);
        let why = tool("/usr/bin/plutil", args, "");
        if why != "" { return why; }
        // PlistBuddy splits its command at spaces; neither path has any.
        let mut merge = list("-c", "Merge " + copied);
        merge.push(file.clone());
        let problem = tool("/usr/libexec/PlistBuddy", merge, "");
        if problem != "" { return problem; }
    }
    for pair in "CFBundleDevelopmentRegion en\nNSPrincipalClass NSApplication".lines() {
        let words = pair.split(" ");
        if has(file.clone(), words[0].clone()) { continue; }
        let mut args: Vec<String> = Vec::new();
        args.push("-insert"); args.push(words[0].clone()); args.push("-string"); args.push(words[1].clone()); args.push(file.clone());
        let why = tool("/usr/bin/plutil", args, "");
        if why != "" { return why; }
    }
    ""
}

struct Signer { identity: String, prefix: String, contents: String, skip: String, programs: Vec<String>, files: Vec<String> }

fn sign(s: Signer, path: String, id: String, grants: String) -> String {
    let mut args: Vec<String> = Vec::new();
    args.push("--force"); args.push("--options"); args.push("runtime");
    args.push(if s.identity == "-" { "--timestamp=none" } else { "--timestamp" });
    if id != "" { args.push("--identifier"); args.push(id); }
    // A program that came signed keeps what its maker said it needs.
    if grants != "" { args.push("--entitlements"); args.push(grants); } else { args.push("--preserve-metadata=entitlements"); }
    args.push("--sign"); args.push(s.identity.clone()); args.push(path.clone());
    let why = tool("/usr/bin/codesign", args, s.identity.clone());
    if why == "" { return ""; }
    "cannot sign " + path.slice(s.contents.len() + 1, path.len()) + ": " + why
}

fn code_folder(path: String, name: String) -> bool {
    for ending in ".app .framework .xpc .appex .bundle .plugin".split(" ") {
        if name.ends_with(ending) {
            for at in "Contents/Info.plist Resources/Info.plist Info.plist".split(" ") { if std::fs::exists(crate::join(path.clone(), at)) { return true; } }
        }
    }
    false
}

// Signs what is inside a folder before the folder: a signature seals the ones
// below it. Refuses a link that leaves the bundle, which would break it later.
fn sign_tree(s: Signer, dir: String) -> String {
    for name in std::fs::read_dir(dir.clone()).unwrap() {
        let path = crate::join(dir.clone(), name.clone());
        let short = path.slice(s.contents.len() + 1, path.len());
        let kind = crate::kind(path.clone());
        if kind == 2 {
            let why = sign_tree(s.clone(), path.clone());
            if why != "" { return why; }
        } else if kind != 1 {
            if !std::fs::canonicalize(path.clone()).starts_with(s.contents.clone() + "/") { return "a link to something outside the bundle, or to nothing: " + short; }
            continue;
        }
        let folder = kind == 2 && code_folder(path.clone(), name.clone());
        if !folder && (kind == 2 || short == s.skip || unsafe { bezel_program_kind(path.clone()) } < 1) { continue; }
        let mut grants = String::new();
        let mut i: usize = 0;
        while i < s.programs.len() { if s.programs[i] == short { grants = s.files[i].clone(); } i += 1; }
        let mut id = String::new();
        if !folder { id = s.prefix.clone() + "." + name; }
        let why = sign(s.clone(), path, id, grants);
        if why != "" { return why; }
    }
    ""
}

// ---- Linux AppImage bundling (no FUSE, pinned type-2 runtime) -------------

#[cfg(target_os = "linux")]
fn linux_copy(from: String, to: String) -> String {
    let mut args: Vec<String> = Vec::new();
    args.push("-a");
    if crate::kind(from.clone()) == 2 && crate::kind(to.clone()) == 2 {
        args.push(from + "/.");
        args.push(to);
    } else {
        args.push("-T");
        args.push(from);
        args.push(to);
    }
    tool("/bin/cp", args, "")
}

#[cfg(target_os = "linux")]
fn check_links(root_dir: String, dir: String) -> String {
    for name in std::fs::read_dir(dir.clone()).unwrap() {
        let path = crate::join(dir.clone(), name);
        let short = path.slice(root_dir.len() + 1, path.len());
        let kind = crate::kind(path.clone());
        if kind == 2 {
            let why = check_links(root_dir.clone(), path);
            if why != "" { return why; }
        } else if kind != 1 {
            if !std::fs::canonicalize(path).starts_with(root_dir.clone() + "/") {
                return "a link to something outside the bundle, or to nothing: " + short;
            }
        }
    }
    ""
}

#[cfg(target_os = "linux")]
fn desktop_category(cat: String) -> String {
    if cat == "developer-tools" { return "Development;"; }
    if cat == "productivity" || cat == "business" { return "Office;"; }
    if cat == "graphics-design" || cat == "photography" { return "Graphics;"; }
    if cat == "music" || cat == "video" { return "AudioVideo;"; }
    if cat == "games" { return "Game;"; }
    if cat == "education" || cat == "reference" { return "Education;"; }
    if cat == "finance" { return "Office;Finance;"; }
    if cat == "social-networking" { return "Network;"; }
    "Utility;"
}

#[cfg(target_os = "linux")]
fn desktop_escape(s: String) -> String {
    s.replace("\\", "\\\\").replace("\n", " ").replace("\r", " ")
}

#[cfg(target_os = "linux")]
fn shell_quote(s: String) -> String {
    "'" + s.replace("'", "'\\''") + "'"
}

#[cfg(target_os = "linux")]
fn desktop_entry(b: Bundle, name: String, version: String, main: String) -> String {
    let exec = if main.contains(" ") { "\"" + main + "\"" } else { main };
    let icon = if b.icon != "" { b.identifier.clone() } else { "application-x-executable" };
    let mut out: String = "[Desktop Entry]\nType=Application\n";
    out.push_str("Name=" + desktop_escape(name) + "\n");
    out.push_str("Exec=" + exec + "\n");
    out.push_str("Icon=" + icon + "\n");
    out.push_str("Categories=" + desktop_category(b.category) + "\n");
    out.push_str("X-AppImage-Version=" + desktop_escape(version) + "\n");
    out
}

#[cfg(target_os = "linux")]
fn app_run_script(id: String, name: String, main: String) -> String {
    // `ldd` takes a while, so it is only asked where the web view is not in the system's list.
    let script = r#"#!/bin/sh
HERE="$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)" || exit 1
# Started unpacked, out of another AppImage: that one's name is not ours.
{ [ -n "$APPDIR" ] && [ "$(CDPATH= cd -- "$APPDIR" 2>/dev/null && pwd -P)" = "$(CDPATH= cd -- "$HERE" && pwd -P)" ]; } || unset APPIMAGE
# An update is started by the version before, whose folder goes away with it: nothing may point there.
set -f
for var in $(env | sed -n 's|^\([A-Za-z_][A-Za-z_0-9]*\)=.*/\.mount_.*|\1|p'); do
  eval "old=\$$var" new=
  IFS=:
  for part in $old; do
    case $part in
      "$HERE"|"$HERE"/*) ;;
      */.mount_*) [ "$var" != GTK_EXE_PREFIX ] || unset GTK_THEME GDK_BACKEND; continue ;;
    esac
    new="$new${new:+:}$part"
  done
  unset IFS
  if [ -n "$new" ]; then export "$var=$new"; else unset "$var"; fi
done
set +f
export APPDIR="$HERE" BEZEL_BUNDLE_ID=@ID@
export PATH="$HERE/usr/bin:${PATH:-/usr/bin:/bin}"
[ ! -d "$HERE/usr/lib" ] || export LD_LIBRARY_PATH="$HERE/usr/lib${LD_LIBRARY_PATH:+:$LD_LIBRARY_PATH}"
main="$HERE/usr/bin/"@MAIN@ name=@NAME@
if ! PATH="$PATH:/usr/sbin:/sbin" ldconfig -p 2>/dev/null | grep -q 'libwebkit2gtk-4\.1\.so\.0'; then
  missing=
  if command -v ldd >/dev/null 2>&1; then missing="$(ldd "$main" 2>&1 | grep 'not found')"; fi
  if [ -n "$missing" ]; then
    text="$name needs WebKitGTK 4.1 and GTK 3, which this computer does not have.

Ubuntu, Debian: sudo apt install libwebkit2gtk-4.1-0
Fedora: sudo dnf install webkit2gtk4.1
Arch: sudo pacman -S webkit2gtk-4.1
openSUSE: sudo zypper install libwebkit2gtk-4_1-0"
    back=
    # An update that keeps the version before as NAME.previous gets it back: only when both were put there minutes ago.
    if [ -n "$APPIMAGE" ] && [ -x "$APPIMAGE.previous" ] &&
      [ -n "$(find "$APPIMAGE" -prune -cmin -10 2>/dev/null)" ] && [ -n "$(find "$APPIMAGE.previous" -prune -cmin -10 2>/dev/null)" ] && mv -f "$APPIMAGE.previous" "$APPIMAGE"; then
      back=1 text="$text

The version you had before is back. After that, update again."
    fi
    printf '%s\n\n%s\n' "$text" "$missing" >&2
    if [ -n "$DISPLAY$WAYLAND_DISPLAY" ]; then
      zenity --error --no-markup --title="$name" --text="$text" 2>/dev/null || [ $? = 1 ] || kdialog --title "$name" --error "$text" 2>/dev/null ||
        xmessage -center "$text" 2>/dev/null || notify-send "$name" "$text" 2>/dev/null
    fi
    [ -z "$back" ] || { unset APPDIR BEZEL_BUNDLE_ID LD_LIBRARY_PATH; exec "$APPIMAGE" "$@"; }
    exit 1
  fi
fi
exec "$main" "$@"
"#;
    script.replace("@ID@", shell_quote(id)).replace("@MAIN@", shell_quote(main)).replace("@NAME@", shell_quote(name))
}

#[cfg(target_os = "linux")]
fn file_sha256(path: String) -> String {
    let mut args: Vec<String> = Vec::new();
    args.push(path);
    let done = std::process::run("/usr/bin/sha256sum", args, "/");
    if !done.ok { return ""; }
    let out = done.stdout_str.trim();
    if out.len() < 64 { return ""; }
    out.slice(0, 64)
}

// Returns the verified AppImage type-2 runtime path, or "!error".
// Pinned to AppImage/type2-runtime release 20251108 (MIT license).
#[cfg(target_os = "linux")]
fn appimage_runtime(sdk: String, work: String, arch: String) -> String {
    let expected = if arch == "x86_64" {
        "2fca8b443c92510f1483a883f60061ad09b46b978b2631c807cd873a47ec260d"
    } else if arch == "aarch64" {
        "00cbdfcf917cc6c0ff6d3347d59e0ca1f7f45a6df1a428a0d6d8a78664d87444"
    } else {
        return "!unsupported AppImage architecture: " + arch;
    };
    let name = "runtime-" + arch.clone();

    let env_path = std::env::var("BEZEL_APPIMAGE_RUNTIME").unwrap_or("");
    if env_path != "" {
        if crate::kind(env_path.clone()) != 1 { return "!BEZEL_APPIMAGE_RUNTIME not found: " + env_path; }
        if file_sha256(env_path.clone()) != expected { return "!BEZEL_APPIMAGE_RUNTIME SHA-256 mismatch"; }
        return env_path;
    }

    let mut cache_base = std::env::var("XDG_CACHE_HOME").unwrap_or("");
    if cache_base == "" {
        let home = std::env::var("HOME").unwrap_or("");
        if home != "" { cache_base = crate::join(home, ".cache"); }
    }
    let cache_dir = if cache_base != "" { crate::join(cache_base, "bezel/appimage") } else { "" };

    let mut candidates: Vec<String> = Vec::new();
    candidates.push(crate::join(sdk, "appimage/" + name.clone()));
    candidates.push("/usr/local/share/bezel/appimage/" + name.clone());
    if cache_dir != "" { candidates.push(crate::join(cache_dir.clone(), name.clone())); }
    for path in candidates {
        if crate::kind(path.clone()) == 1 {
            if file_sha256(path.clone()) == expected { return path; }
            return "!cached AppImage runtime SHA-256 mismatch: " + path;
        }
    }

    let url = "https://github.com/AppImage/type2-runtime/releases/download/20251108/" + name.clone();
    let dl = crate::join(work, name.clone());
    let mut args: Vec<String> = Vec::new();
    args.push("--proto"); args.push("=https"); args.push("--tlsv1.2");
    args.push("-fsSL"); args.push("-o"); args.push(dl.clone()); args.push(url);
    let why = tool("curl", args, "");
    if why != "" { return "!cannot download AppImage type-2 runtime (set BEZEL_APPIMAGE_RUNTIME for offline builds): " + why; }
    if file_sha256(dl.clone()) != expected {
        std::fs::remove_file(dl);
        return "!downloaded AppImage type-2 runtime SHA-256 mismatch";
    }
    if cache_dir != "" && std::fs::create_dir_all(cache_dir.clone()).is_ok() {
        let cached = crate::join(cache_dir, name);
        let tmp_cache = cached.clone() + ".tmp";
        if std::fs::copy(dl.clone(), tmp_cache.clone()).is_ok() {
            if std::fs::rename(tmp_cache.clone(), cached.clone()).is_ok() { return cached; }
            std::fs::remove_file(tmp_cache);
        }
    }
    dl
}

#[cfg(target_os = "linux")]
fn assemble_linux(b: Bundle, root: String, sdk: String, name: String, version: String, program: String, work: String, app: String) -> String {
    let appdir = crate::join(work.clone(), "AppDir");
    let bin_dir = crate::join(appdir.clone(), "usr/bin");
    let resources = crate::join(appdir.clone(), "usr/share/resources");
    let main = if b.executable == "" { name.clone() } else { b.executable.clone() };
    if std::fs::create_dir_all(bin_dir.clone()).is_err() || std::fs::create_dir_all(resources.clone()).is_err() {
        return "cannot create AppDir";
    }
    let main_dst = crate::join(bin_dir.clone(), main.clone());
    if std::fs::rename(program, main_dst.clone()).is_err() { return "cannot move the program into AppDir"; }
    let why_mode = tool("/bin/chmod", list("0755", main_dst), "");
    if why_mode != "" { return why_mode; }

    for path in b.helpers.clone() {
        let to = crate::join(bin_dir.clone(), std::path::file_name(path.clone()));
        if std::fs::exists(to.clone()) { return "two programs with one name: " + path; }
        let why = linux_copy(inside(root.clone(), path), to.clone());
        if why != "" { return why; }
        let cm = tool("/bin/chmod", list("0755", to), "");
        if cm != "" { return cm; }
    }

    let mut i: usize = 0;
    while i < b.sources.len() {
        let from = inside(root.clone(), b.sources[i].clone());
        let to = crate::join(resources.clone(), b.targets[i].clone());
        if std::fs::exists(to.clone()) && (crate::kind(from.clone()) == 1 || crate::kind(to.clone()) == 1) {
            return "two resources with one name: " + b.targets[i].clone();
        }
        if std::fs::create_dir_all(std::path::parent(to.clone())).is_err() {
            return "cannot create a folder for " + b.targets[i].clone();
        }
        let why = linux_copy(from, to);
        if why != "" { return why; }
        i += 1;
    }

    if b.icon != "" {
        let src_icon = inside(root.clone(), b.icon.clone());
        let root_icon = crate::join(appdir.clone(), b.identifier.clone() + ".png");
        let dir_icon = crate::join(appdir.clone(), ".DirIcon");
        let hicolor = crate::join(appdir.clone(), "usr/share/icons/hicolor/256x256/apps");
        if std::fs::create_dir_all(hicolor.clone()).is_err() { return "cannot write icon folder"; }
        let why1 = linux_copy(src_icon.clone(), root_icon.clone());
        if why1 != "" { return why1; }
        let why2 = linux_copy(src_icon.clone(), dir_icon);
        if why2 != "" { return why2; }
        let why3 = linux_copy(src_icon, crate::join(hicolor, b.identifier.clone() + ".png"));
        if why3 != "" { return why3; }
    }

    let desktop_path = crate::join(appdir.clone(), b.identifier.clone() + ".desktop");
    let apps_dir = crate::join(appdir.clone(), "usr/share/applications");
    if std::fs::create_dir_all(apps_dir.clone()).is_err() { return "cannot create applications folder"; }
    let title = name.clone();
    let dtext = desktop_entry(b.clone(), name, version, main.clone());
    if std::fs::write(desktop_path, dtext.clone()).is_err() ||
       std::fs::write(crate::join(apps_dir, b.identifier.clone() + ".desktop"), dtext).is_err() {
        return "cannot write .desktop file";
    }

    let apprun = crate::join(appdir.clone(), "AppRun");
    if std::fs::write(apprun.clone(), app_run_script(b.identifier.clone(), title, main)).is_err() {
        return "cannot write AppRun";
    }
    let why_run = tool("/bin/chmod", list("0755", apprun), "");
    if why_run != "" { return why_run; }

    let real = std::fs::canonicalize(appdir.clone());
    let bad_link = check_links(real.clone(), real);
    if bad_link != "" { return bad_link; }

    let mut modes = list("-R", "u+rwX,go+rX,go-w");
    modes.push(appdir.clone());
    let refused = tool("/bin/chmod", modes, "");
    if refused != "" { return refused; }

    let runtime = appimage_runtime(sdk, work.clone(), b.arch);
    if runtime.starts_with("!") { return runtime.slice(1, runtime.len()); }

    let squash = crate::join(work, "app.squashfs");
    let mut sq_args: Vec<String> = Vec::new();
    sq_args.push(appdir);
    sq_args.push(squash.clone());
    sq_args.push("-root-owned");
    sq_args.push("-noappend");
    sq_args.push("-quiet");
    let sq_err = tool("mksquashfs", sq_args, "");
    if sq_err != "" { return "cannot pack AppImage: " + sq_err; }

    let mut cat_args: Vec<String> = Vec::new();
    cat_args.push("-c");
    cat_args.push("cat \"$1\" \"$2\" > \"$3\"");
    cat_args.push("_");
    cat_args.push(runtime);
    cat_args.push(squash);
    cat_args.push(app.clone());
    let cat_err = tool("/bin/sh", cat_args, "");
    if cat_err != "" { return "cannot assemble AppImage: " + cat_err; }
    tool("/bin/chmod", list("0755", app), "")
}

// Puts the finished program and its files together in `work`. "" or the cause.
pub fn assemble(b: Bundle, root: String, sdk: String, name: String, version: String, program: String, work: String, app: String) -> String {
    #[cfg(target_os = "linux")] { return assemble_linux(b, root, sdk, name, version, program, work, app); }
    let contents = crate::join(app.clone(), "Contents");
    let programs = crate::join(contents.clone(), "MacOS");
    let resources = crate::join(contents.clone(), "Resources");
    let main = if b.executable == "" { name.clone() } else { b.executable.clone() };
    if std::fs::create_dir_all(programs.clone()).is_err() || std::fs::create_dir_all(resources.clone()).is_err() { return "cannot create the bundle"; }
    if std::fs::rename(program, crate::join(programs.clone(), main.clone())).is_err() { return "cannot move the program into the bundle"; }
    for path in b.helpers.clone() {
        let to = crate::join(programs.clone(), std::path::file_name(path.clone()));
        if std::fs::exists(to.clone()) { return "two programs with one name: " + path; }
        let why = copy(inside(root.clone(), path), to);
        if why != "" { return why; }
    }
    let mut i: usize = 0;
    while i < b.sources.len() {
        let from = inside(root.clone(), b.sources[i].clone());
        let to = crate::join(resources.clone(), b.targets[i].clone());
        if std::fs::exists(to.clone()) && (crate::kind(from.clone()) == 1 || crate::kind(to.clone()) == 1) { return "two resources with one name: " + b.targets[i].clone(); }
        if std::fs::create_dir_all(std::path::parent(to.clone())).is_err() { return "cannot create a folder for " + b.targets[i].clone(); }
        let why = copy(from, to);
        if why != "" { return why; }
        i += 1;
    }
    if b.icon != "" {
        let to = crate::join(resources.clone(), "AppIcon.icns");
        if std::fs::exists(to.clone()) { return "two resources with one name: AppIcon.icns"; }
        let why = make_icon(inside(root.clone(), b.icon.clone()), work.clone(), to);
        if why != "" { return why; }
    }
    let plist = crate::join(contents.clone(), "Info.plist");
    if std::fs::write(plist.clone(), info(b.clone(), name, version, main.clone())).is_err() || std::fs::write(crate::join(contents.clone(), "PkgInfo"), "APPL????").is_err() { return "cannot write Info.plist"; }
    let mut extra = String::new();
    if b.plist != "" { extra = inside(root.clone(), b.plist.clone()); }
    let wrong = finish_info(plist, extra, work);
    if wrong != "" { return wrong; }
    // Every user of the Mac must be able to read what one of them installs.
    let mut modes = list("-R", "u+rwX,go+rX,go-w");
    modes.push(app.clone());
    let refused = tool("/bin/chmod", modes, "");
    if refused != "" { return refused; }

    // Finder data makes codesign refuse the app, and ditto lets some through.
    let cleaned = tool("/usr/bin/xattr", list("-crs", app.clone()), "");
    if cleaned != "" { return cleaned; }

    let real = std::fs::canonicalize(contents);
    let mut identity = std::env::var("BEZEL_SIGN_IDENTITY").unwrap_or("");
    if identity == "" { identity = "-"; }
    let mut files: Vec<String> = Vec::new();
    for path in b.grants.clone() { files.push(inside(root.clone(), path)); }
    for path in b.programs.clone() {
        let full = crate::join(real.clone(), path.clone());
        if !code_folder(full.clone(), path.clone()) && unsafe { bezel_program_kind(full) } < 1 { return "[bundle.entitlements] names no program: " + path; }
        if path == "MacOS/" + main { return "the app's own entitlements go in [bundle] entitlements"; }
    }
    let s = Signer { identity: identity.clone(), prefix: b.identifier.clone(), contents: real.clone(), skip: "MacOS/" + main, programs: b.programs.clone(), files: files };
    let unsigned = sign_tree(s.clone(), real);
    if unsigned != "" { return unsigned; }
    let mut own = String::new();
    if b.entitlements != "" { own = inside(root, b.entitlements.clone()); }
    let mut args: Vec<String> = Vec::new();
    args.push("--force"); args.push("--options"); args.push("runtime");
    args.push(if identity == "-" { "--timestamp=none" } else { "--timestamp" });
    if own != "" { args.push("--entitlements"); args.push(own); }
    args.push("--sign"); args.push(identity.clone()); args.push(app.clone());
    let why = tool("/usr/bin/codesign", args, identity.clone());
    if why != "" { return "cannot sign the app: " + why; }
    let mut check: Vec<String> = Vec::new();
    check.push("--verify"); check.push("--strict"); check.push("--deep"); check.push(app);
    tool("/usr/bin/codesign", check, identity)
}

// Moves the finished app into place. An older one goes back if that fails.
pub fn install(app: String, out: String, work: String) -> String {
    #[cfg(target_os = "linux")]
    let old = crate::join(work, "old.AppImage");
    #[cfg(not(target_os = "linux"))]
    let old = crate::join(work, "old.app");
    let replace = crate::kind(out.clone()) > 0 || std::fs::is_symlink(out.clone());
    if replace {
        #[cfg(target_os = "linux")]
        if crate::kind(out.clone()) != 1 || unsafe { bezel_program_kind(out.clone()) } < 1 {
            return "will not replace " + out + ": it is not an AppImage";
        }
        #[cfg(not(target_os = "linux"))]
        if crate::kind(out.clone()) != 2 || !std::fs::exists(crate::join(out.clone(), "Contents/Info.plist")) {
            return "will not replace " + out + ": it is not an app";
        }
        let why = tool("/bin/mv", list(out.clone(), old.clone()), "");
        if why != "" { return why; }
    }
    let why = tool("/bin/mv", list(app, out.clone()), "");
    if why != "" && replace { tool("/bin/mv", list(old, out), ""); }
    why
}


// ---- Windows resources (.rc / manifest / .ico) and NSIS setup.exe --------

fn win_icon_src(b: Bundle, root: String) -> String {
    let rel = if b.windows_icon != "" { b.windows_icon } else if b.icon != "" && !b.icon.ends_with(".icns") { b.icon } else { "" };
    if rel == "" { "" } else { inside(root, rel) }
}

pub fn problem_windows(b: Bundle, root: String, name: String, version: String) -> String {
    if name.contains("/") || name.contains("\\") || name.contains(":") || name.starts_with(".") || name.contains("\n") || name.contains("\"") || name.contains("<") || name.contains(">") || name.contains("|") || name.contains("?") || name.contains("*") || name.contains("`") || b.executable.contains("`") || name.ends_with(".") || name.ends_with(" ") || name.len() > 200 { return "[app] name cannot name a Windows installer"; }
    if version == "" { return "[app] version is empty"; }
    let rel = if b.windows_icon != "" { b.windows_icon.clone() } else if b.icon != "" && !b.icon.ends_with(".icns") { b.icon.clone() } else { "" };
    if rel != "" && inside(root.clone(), rel.clone()) == "" { return "missing or unsafe file: " + rel; }
    for path in b.windows_helpers.clone() { if inside(root.clone(), path.clone()) == "" { return "missing or unsafe file: " + path; } }
    for path in b.sources.clone() { if inside(root.clone(), path.clone()) == "" { return "missing or unsafe file: " + path; } }
    ""
}

pub fn make_win_resources(b: Bundle, sdk: String, root: String, name: String, version: String, tmp: String) -> String {
    let mut args = list(crate::join(sdk.clone(), "platform/windows/bundle.sh"), "res");
    args.push(sdk); args.push(tmp); args.push(name); args.push(version);
    args.push(b.identifier.clone()); args.push(b.executable.clone());
    args.push(b.copyright.clone()); args.push(b.publisher.clone());
    args.push(win_icon_src(b, root));
    let why = tool("/bin/sh", args, "");
    if why != "" { return "!" + why; }
    "build/app.res.o"
}

pub fn assemble_windows(b: Bundle, sdk: String, root: String, name: String, version: String, program: String, work: String, out: String) -> String {
    let mut helpers = String::new();
    for path in b.windows_helpers.clone() { helpers.push_str(inside(root.clone(), path) + "\n"); }
    let mut res = String::new();
    let mut i: usize = 0;
    while i < b.sources.len() {
        res.push_str(inside(root.clone(), b.sources[i].clone()) + "\t" + b.targets[i].clone() + "\n");
        i += 1;
    }
    let mut args = list(crate::join(sdk.clone(), "platform/windows/bundle.sh"), "nsis");
    args.push(sdk); args.push(work); args.push(out); args.push(program);
    args.push(name); args.push(version); args.push(b.identifier.clone());
    args.push(b.executable.clone()); args.push(b.publisher.clone());
    args.push(win_icon_src(b, root)); args.push(helpers); args.push(res);
    tool("/bin/sh", args, "")
}

#[test]
fn bundle_settings() {
    let base: String = "[app]\nname=\"x\"\n[bundle]\nidentifier=\"com.example.x\"\n";
    let plain = read("[app]\nname=\"x\"\n");
    assert!(!plain.wanted && plain.error == "");
    let b = read(base.clone() + "helpers=[\n \"bin/tool\",\n]\nminimum_macos=\"13.0\"\n[bundle.resources]\n\"a=b/\" = \"c/\"\n[bundle.entitlements]\n\"Resources/c/node\" = \"node.plist\"\n[menu]\nitems=[]");
    assert_eq!(b.error, "");
    assert_eq!(b.helpers[0], "bin/tool");
    assert_eq!(b.sources[0], "a=b");
    assert_eq!(b.targets[0], "c");
    assert_eq!(b.programs[0], "Resources/c/node");
    assert_eq!(without(base.clone() + "[menu]\nitems=[]"), "[app]\nname=\"x\"\n[menu]\nitems=[]\n");
    assert!(read("[bundle]\nidentifier=\"nodots\"").error != "");
    assert!(read("[bundle.resources]\n\"a\"=\"b\"").error != "");
    assert!(read(base.clone() + "identifier=\"com.example.y\"").error != "");
    assert!(read(base.clone() + "minimum_macos=\"10.15\"").error != "");
    assert!(read(base.clone() + "icon=\"../icon.png\"").error != "");
    assert!(read(base.clone() + "secret=\"x\"").error != "");
    assert!(read(base + "[bundle.resources]\n\"a\" = \"../b\"").error != "");
}
