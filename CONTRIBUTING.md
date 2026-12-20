# Contributing

Bezel is a [Pareto Cybernetics](https://paretocybernetics.com) project,
licensed under Apache-2.0. By contributing you agree your work is released
under the same license.

## Layout of the platform layer

| Path | What it is |
| --- | --- |
| `platform/bezel_platform.h` | The C11 ABI, plus the code every backend shares (asset table, path rules, JSON reader, IPC dispatch) behind `BEZEL_PLATFORM_IMPLEMENTATION`. |
| `platform/macos/bezel_macos.m` | AppKit + WKWebView. |
| `platform/linux/bezel_linux.c` | GTK 3 + WebKit2GTK. |
| `platform/windows/bezel_win.c` | Win32 + WebView2, plain C. |
| `runtime/bezel.js` | The page-side bridge, under 2 KB. |

## Build

macOS (11 or later):

```sh
clang -O2 -fobjc-arc -Wall -Wextra -Wno-unused-parameter -Iplatform \
  -c platform/macos/bezel_macos.m -o bezel_macos.o
# link with: -framework Cocoa -framework WebKit -framework JavaScriptCore \
#            -framework UniformTypeIdentifiers
```

Linux:

```sh
cc -O2 -Wall -Wextra -Wno-unused-parameter -Iplatform \
  $(pkg-config --cflags gtk+-3.0 webkit2gtk-4.1) \
  -c platform/linux/bezel_linux.c -o bezel_linux.o
# link with: $(pkg-config --libs gtk+-3.0 webkit2gtk-4.1)
```

Windows (WebView2 SDK headers from the `Microsoft.Web.WebView2` NuGet package):

```bat
cl /O2 /W4 /Iplatform /I<sdk>\build\native\include /c platform\windows\bezel_win.c
rem link with: WebView2LoaderStatic.lib user32.lib gdi32.lib shell32.lib
rem            shlwapi.lib comdlg32.lib ole32.lib uuid.lib
```

All three must build with no warnings.

## Test

Every change to the platform layer must pass a headless round trip on each
platform it touches: register an HTML page at `bezel://app/index.html`, set an
IPC handler, then

```c
bezel_run(&cfg /* headless = 1 */, NULL,
          "await window.bezel.invoke('ping', {n: 21})",
          "/tmp/shot.png", 10000);
```

must print the handler's reply on stdout, write a valid PNG, and return 0.
Also check the failure paths: an eval that throws returns 1, a deadline that
passes with work pending returns 3, and a request for
`bezel://app/a/..%2f..%2fx` gets status 400.

## Rules

- **Keep the three backends in step.** A change to the ABI or to behavior
  lands in all three, or the gap is written down in that backend's header
  comment and in `SECURITY.md` if it affects the security model.
- **Shared logic goes in the header**, not in three copies.
- **The ABI is C.** Fixed-width integers, pointers and UTF-8 strings only.
  Returned strings are freed with `bezel_free`.
- **No listening sockets, ever.** Assets and IPC stay in-process.
- **New page-facing powers need a capability bit** that is off by default.
- **`runtime/bezel.js` stays under 2 KB, dependency-free, and free of `"` and
  `\`** so it embeds cleanly. After editing it, refresh the copy in the
  header:

  ```sh
  python3 - <<'PY'
  import pathlib, re
  js = pathlib.Path('runtime/bezel.js').read_text()
  assert '"' not in js and '\\' not in js and len(js.encode()) < 2048
  lit = '\n'.join('    "%s\\n"' % line for line in js.rstrip('\n').split('\n'))
  p = pathlib.Path('platform/bezel_platform.h')
  p.write_text(re.sub(
      r'(static const char bezel__runtime_js\[\] =\n).*?(;\n/\* END runtime/bezel\.js \*/)',
      lambda m: m.group(1) + lit + m.group(2), p.read_text(), flags=re.S))
  PY
  ```

- Do not commit secrets, build output or screenshots.

## Reporting security problems

See `SECURITY.md`. Do not file them as public issues.
