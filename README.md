# SerialProbe

*I'm a beginner, so be kind. I didn't want to use the serial monitor that comes with my IDE, and I like GUIs, so I wanted a standalone one. So I made my own: small, open source, and lightweight.*

**SerialProbe 2.1.0** is a tiny serial port probe and serial monitor for Windows. One `.exe`. No installer, no runtime, no framework, no telemetry.

## What is this

One ~145 KB file (147,968 bytes, if you like exact numbers) that does two jobs:

- Double-click it and you get a small GUI serial monitor.
- Give it an option like `-l` and it becomes a command-line port lister.

It uses only DLLs that already ship with Windows (`Msftedit.dll` is loaded from Windows on demand, only when the log box needs it). There is nothing to install and nothing to uninstall. It also does not phone home, mostly because it has no idea who to call.

## Download and run

Grab `serialprobe.exe` from the [latest release](https://github.com/BLO523/serialprobe/releases/latest). Put it anywhere and double-click it. That is the whole install guide.

Or, if you like one-liners:

PowerShell:

```powershell
irm https://github.com/BLO523/serialprobe/releases/latest/download/serialprobe.exe -OutFile "$env:LOCALAPPDATA\Microsoft\WindowsApps\serialprobe.exe"; Unblock-File "$env:LOCALAPPDATA\Microsoft\WindowsApps\serialprobe.exe"
```

cmd (Windows 10 1803+ and Windows 11 already ship `curl.exe`):

```bat
curl -L -o "%LOCALAPPDATA%\Microsoft\WindowsApps\serialprobe.exe" https://github.com/BLO523/serialprobe/releases/latest/download/serialprobe.exe
```

That drops the exe into a folder that is already on your PATH, so a new terminal can run `serialprobe -l`, `serialprobe -j`, and so on. The PowerShell line also clears the "downloaded from the internet" flag for you. For the cmd line, if SmartScreen shows "Windows protected your PC" on first run, clear the flag once with this in PowerShell (or right-click the exe -> Properties -> Unblock), then run it again:

```powershell
Unblock-File "$env:LOCALAPPDATA\Microsoft\WindowsApps\serialprobe.exe"
```

Rerun the same line to update. Delete the exe to uninstall. That is it.

If `irm` on a very old PowerShell complains about SSL/TLS, use the cmd one-liner instead.

The build is 32-bit x86. It runs on both 32-bit and 64-bit Windows 10/11 (64-bit goes through WOW64). If you want a native x64 build, see [Build](#build).

## GUI

Run with no arguments, or with `serialprobe.exe -g`. All English.

You get a short startup splash, mostly so you can watch it disappear, then a light card UI with teal accents.

- Port dropdown with friendly name and VID:PID, plus auto-refresh.
- Baud dropdown from 300 to 2000000, or type any value from 50 to 12000000.
- Open Port / Close Port, with a live receive log (RichEdit, Consolas).
- Optional timestamps, and a HEX view at 16 bytes per line.
- Text mode tries UTF-8 first, then falls back to the system ANSI code page (GBK, for example).
- Clear, Save Log (UTF-8 with BOM), and right-click Copy / Select All / Clear.
- RX and TX byte counters.
- A send bar with Text / HEX, a CRLF box (on by default, Text only), and Enter to send. Sent lines show up in blue as `[TX]`, and bad input gets a red complaint in the status bar.
- If you yank the USB cable, it notices and tells you.

The send bar accepts HEX as `AA 01 FF`, `AABB`, `AA,01`, or `0xAA 0x01`. Invalid characters or an odd number of hex digits are rejected. One send is capped at 1024 characters / 4096 bytes.

Port settings are fixed at 8N1, DTR and RTS on, no flow control. I know. We will get to that.

## CLI

Run the same exe with any option to get English command-line output:

| Option | What it does |
| --- | --- |
| `-g`, `--gui` | Opens the GUI |
| `-l`, `--list` | Lists ports as a table |
| `-j`, `--json` | Lists ports as JSON |
| `-t`, `--test` | Tries to open each port exclusively and reports `free`, `in_use`, or `error`. May reset Arduino-like boards. |
| `-w`, `--watch` | Polls every 500 ms and prints `+ added`, `- removed`, `~ changed` |
| `-h`, `--help` | Help |
| `-V`, `--version` | Version |

Exit codes: `0` if ports were found, `1` if none were found, `2` for bad arguments.

## How it got small

I got slightly obsessed with the file size. Measured numbers, in order:

| Step | Size |
| --- | ---: |
| First x64 build, static MSVC CRT, using stdio | 240,128 bytes |
| Replaced `printf` / `swprintf` with `wvsprintfA` / `wsprintfW` from user32 | 183,296 bytes |
| Built as 32-bit x86 | 155,648 bytes |
| Cut the icon from 9 sizes to 4 (16, 32, 48, 256) | 147,968 bytes |

That is about 145 KB for the whole thing. I am told this is not a personality trait.

## Build

You need Visual Studio Build Tools (MSVC) and the Windows SDK, including `rc.exe`. Then run:

```bat
build.bat
build.bat x64
```

The first is x86 (smallest). The second is a native x64 build, about 175 KB. A build takes a few seconds and drops `serialprobe.exe` in the folder.

Sources: `serialprobe.c`, `gui.c`, `serialprobe.h`, `serialprobe.rc`, `serialprobe.ico`, `serialprobe.manifest`.

## Known limitations

In the interest of honesty:

- Port settings are fixed at 8N1 with DTR/RTS on and no flow control. If your device wants something else, this is not your tool yet.
- The send feature was verified with an automated GUI test on a demo build with a simulated port, and with real port open/close on COM1. Real hardware loopback of sent bytes was not tested on this machine. It probably works. "Probably" is doing some work in that sentence.
- Text decoding is UTF-8 first, then ANSI fallback. There is no manual encoding switch.
- `-t` really opens the ports, which can reset DTR-dependent boards such as Arduino. If you only want to look, use `-l`.
- Rare custom driver ports may not enumerate. Drivers can be like that.

## License

MIT. See [LICENSE](LICENSE). Do what you like, keep the copyright notice. Go wild.

More detailed (and more technical) docs are in Chinese: [README.zh-CN.md](README.zh-CN.md).
