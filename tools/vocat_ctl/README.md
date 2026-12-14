# vocat_ctl

One tool for reading the board log and driving the UI over the same USB cable.
It needs Python 3 and `pyserial` (only for `monitor`).

## How it works

`monitor` opens the serial port once, writes the log file and listens on a Unix
socket. Every other subcommand connects to that socket, so nothing else opens
the port. Log lines are written as `HH:MM:SS <line>`. Screenshot and object-list
payload lines are consumed by the tool and never reach the log file.

Opening the port resets the board once, as with any serial monitor.

## Usage

```bash
python3 tools/vocat_ctl/vocat_ctl.py monitor --port /dev/serial/by-id/<board> --log board.log
```

Leave that running (add `--seconds N` to stop it automatically), then from
another shell:

```bash
python3 tools/vocat_ctl/vocat_ctl.py ping
python3 tools/vocat_ctl/vocat_ctl.py state
python3 tools/vocat_ctl/vocat_ctl.py shot home.png
python3 tools/vocat_ctl/vocat_ctl.py swipe 180 355 180 150 300
python3 tools/vocat_ctl/vocat_ctl.py wait-screen Launcher 3000
python3 tools/vocat_ctl/vocat_ctl.py tree
python3 tools/vocat_ctl/vocat_ctl.py tap-label Settings
```

Use `--socket PATH` (before the subcommand) or `VOCAT_CTL_SOCKET` when more than
one monitor runs on the machine. Each command prints one `ok ...` or `err ...`
line and exits with 0 or 1.

| Command | Effect |
| --- | --- |
| `ping` | Firmware version, ELF hash prefix, uptime. |
| `state` | Active screen, power state, free memory. |
| `wake` | Counts as user activity; wakes a dimmed screen. |
| `tap X Y [HOLD_MS]` | Press and release at a point. |
| `press X Y`, `move X Y`, `release` | Manual pointer control. A press is released automatically after 10 s. |
| `swipe X1 Y1 X2 Y2 [MS]` | Drag between two points. |
| `wait-screen NAME [MS]` | Wait until the named screen is active. |
| `tree` | Visible clickable objects: centre x, centre y, width, height, label. |
| `tap-label TEXT` | Tap the clickable object with that label. |
| `shot FILE.png` | Save what the panel currently shows. |

Coordinates are panel pixels, 0..359 on both axes.

## Step files

```bash
python3 tools/vocat_ctl/vocat_ctl.py run tools/vocat_ctl/scenarios/launcher_tour.txt --out evidence/
```

A step file has one command per line, `#` comments, and `sleep MS`. The run
stops at the first failing step. Screenshots and `steps.log` go to `--out`.

## Tests

```bash
cd tools/vocat_ctl && python3 test_vocat_ctl.py
```
