// SPDX-License-Identifier: Apache-2.0
// What an app's own Clack code can call, as crate::desktop::name(..). `bezel
// build` adds this module when bezel.toml lists clack_sources. A String that
// starts with '!' is an error message, with '?' an error that carries a JSON
// value. See docs/desktop.md.
#[axiom] extern "C" fn bezel_bridge_window_call(label: String, op: String, args: String) -> String;
#[axiom] extern "C" fn bezel_bridge_window_options(json: String) -> i64;
#[axiom] extern "C" fn bezel_bridge_emit_event(name: String, json: String) -> i64;
#[axiom] extern "C" fn bezel_bridge_emit_event_to(label: String, name: String, json: String) -> i64;
#[axiom] extern "C" fn bezel_bridge_menu_add(menu: String, id: String, title: String, accelerator: String) -> i64;
#[axiom] extern "C" fn bezel_bridge_menu_options(json: String) -> i64;
#[axiom] extern "C" fn bezel_bridge_defer() -> i64;
#[axiom] extern "C" fn bezel_bridge_resolve(ticket: i64, json: String) -> i64;
#[axiom] extern "C" fn bezel_bridge_reject(ticket: i64, message: String) -> i64;
#[axiom] extern "C" fn bezel_bridge_reject_json(ticket: i64, json: String) -> i64;
#[axiom] extern "C" fn bezel_bridge_resolve_bytes(ticket: i64, data: String) -> i64;
#[axiom] extern "C" fn bezel_bridge_emit_bytes(label: String, name: String, data: String) -> i64;
#[axiom] extern "C" fn bezel_bridge_tray(json: String) -> i64;
#[axiom] extern "C" fn bezel_bridge_activate() -> i64;
#[axiom] extern "C" fn bezel_bridge_hide() -> i64;
#[axiom] extern "C" fn bezel_bridge_dock(visible: i64) -> i64;
#[axiom] extern "C" fn bezel_bridge_caller() -> String;
#[axiom] extern "C" fn bezel_bridge_resource(name: String) -> String;
#[axiom] extern "C" fn bezel_bridge_mode() -> i64;
#[axiom] extern "C" fn bezel_bridge_quit(code: i64);

// One window operation. An empty label is the main window.
pub fn window(label: String, op: String, args: String) -> String { unsafe { bezel_bridge_window_call(label, op, args) } }
// Options of the main window, while the app starts.
pub fn window_options(json: String) -> i64 { unsafe { bezel_bridge_window_options(json) } }
pub fn emit(name: String, json: String) -> i64 { unsafe { bezel_bridge_emit_event(name, json) } }
pub fn emit_to(label: String, name: String, json: String) -> i64 { unsafe { bezel_bridge_emit_event_to(label, name, json) } }
pub fn menu(menu: String, id: String, title: String, accelerator: String) -> i64 { unsafe { bezel_bridge_menu_add(menu, id, title, accelerator) } }
pub fn menu_options(json: String) -> i64 { unsafe { bezel_bridge_menu_options(json) } }
// In a call from a page: answer it later, from any thread, with the ticket.
pub fn defer() -> i64 { unsafe { bezel_bridge_defer() } }
pub fn resolve(ticket: i64, json: String) -> i64 { unsafe { bezel_bridge_resolve(ticket, json) } }
pub fn reject(ticket: i64, message: String) -> i64 { unsafe { bezel_bridge_reject(ticket, message) } }
// A reply that rejects the call with this JSON value, and the same for a ticket.
pub fn error(json: String) -> String { "?" + json }
pub fn reject_json(ticket: i64, json: String) -> i64 { unsafe { bezel_bridge_reject_json(ticket, json) } }
// Raw bytes: the page gets an ArrayBuffer. An empty label is every window.
pub fn resolve_bytes(ticket: i64, data: String) -> i64 { unsafe { bezel_bridge_resolve_bytes(ticket, data) } }
pub fn emit_bytes(label: String, name: String, data: String) -> i64 { unsafe { bezel_bridge_emit_bytes(label, name, data) } }
// The tray item, as JSON (see docs/desktop.md); "" removes it.
pub fn tray(json: String) -> i64 { unsafe { bezel_bridge_tray(json) } }
pub fn activate() -> i64 { unsafe { bezel_bridge_activate() } }
pub fn hide_app() -> i64 { unsafe { bezel_bridge_hide() } }
pub fn dock_icon(visible: bool) -> i64 { let show = if visible { 1 } else { 0 }; unsafe { bezel_bridge_dock(show) } }
// In a call from a page: the label of its window.
pub fn caller() -> String { unsafe { bezel_bridge_caller() } }
// Path of a bundled resource, or "".
pub fn resource(name: String) -> String { unsafe { bezel_bridge_resource(name) } }
pub fn headless() -> bool { let mode = unsafe { bezel_bridge_mode() }; mode != 0 }
pub fn mirror() -> bool { let mode = unsafe { bezel_bridge_mode() }; mode == 2 }
pub fn quit(code: i64) { unsafe { bezel_bridge_quit(code); } }
