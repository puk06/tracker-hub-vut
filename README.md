# tracker-hub-vut

[Tracker Hub](../tracker-hub) backend for the HTC VIVE Ultimate Tracker.

This project links HTC's Ultimate Tracker SDK, starts the SDK tracker server,
and translates SDK callbacks into the Tracker Hub backend protocol. Tracker
Hub core does **not** link the SDK. This keeps the vendor library and the
VIVE Hub exclusivity rules out of the core daemon and out of WiVRn.

## Build

```sh
cmake -S . -B build \
  -DULTIMATE_TRACKER_SDK_DIR=/path/to/vive-ultimate-tracker-sdk
cmake --build build
```

The SDK library is copied next to the executable for local runs, and the
binary uses an `$ORIGIN` RPATH. For installation, install the binary and the
SDK library together in a private directory.

The SDK defaults to `../vive-ultimate-tracker-sdk` relative to this
repository.

## Run

The preferred way is to let Tracker Hub start and supervise the backend. Add
this to `$XDG_CONFIG_HOME/tracker-hub/config.toml`:

```toml
[backends.vut]
enabled = true
exec = "/path/to/tracker-hub-vut"
args = []
restart = true
```

The core sets `TRACKER_HUB_BACKEND_SOCKET` and restarts the process with
exponential backoff if it exits. Stop the core to stop the backend.

For development, run the backend manually and point it at the core's backend
socket:

```sh
./build/tracker-hub-vut --hub-socket /run/user/1000/tracker-hub/backend.sock
```

The backend socket defaults to:

1. `$TRACKER_HUB_BACKEND_SOCKET`
2. `$XDG_RUNTIME_DIR/tracker-hub/backend.sock`
3. `/tmp/tracker-hub-<uid>/backend.sock`

Options:

```text
--hub-socket PATH   Tracker Hub backend socket
--source-id ID      Source ID (default: vut:default)
-h, --help          Show help
```

## VIVE Hub exclusivity

VIVE Hub's tracker server and the SDK tracker server cannot run at the same
time because both own the tracker dongle. Close VIVE Hub before starting the
backend:

```sh
systemctl --user stop vivehub 2>/dev/null || true
pkill -f 'tracker_server --foreground' 2>/dev/null || true
```

Stop the backend before opening VIVE Hub again.

## Behaviour

- **Tracker identity:** the SDK `Add` name is used as the hardware serial.
  The global ID becomes `vut:default/<serial>`.
- **Timestamp mapping:** the SDK header documents
  `elapsed_time = GetTimestamp() - Timestamp_us`. The backend maps the SDK
  clock to `CLOCK_MONOTONIC` using a periodically refreshed offset, rather
  than assuming Unix epoch.
- **Coordinates:** the SDK's Isaac Sim axes (`+X` forward, `+Y` left, `+Z` up)
  are converted to OpenXR (`+X` right, `+Y` up, `-Z` forward). The basis
  quaternion is `(-0.5, 0.5, 0.5, 0.5)`.
- **State:** `Syncing`, `BuildMap` and `Ready` are connected states. Poses are
  reported with orientation only while the tracker is not `Ready` or when the
  SDK sets `TrackerFlag_RotationOnly`.
- **Control:** `power=off` sends `PowerOff <id>`, `pair` sends
  `Pairing <id>`, and `identify` sends `Echo <id>`. Power-on is not supported
  by the SDK; it is reported as unsupported in the log.
- **Reconnect:** if Tracker Hub disconnects, the SDK server keeps running and
  the backend resends tracker metadata when the Hub reconnects.
- **Dongle recovery:** if the SDK server cannot open the dongle or stops after
  a dongle disconnect, the backend exits with status 3. Tracker Hub then marks
  the backend unavailable instead of retrying continuously. Reconnect the
  dongle and request a re-detection with `tracker-hubctl retry vut` (or the
  GUI's re-detect button).

## Calibration

The backend reports native-frame poses only. Tracker Hub core owns calibration
groups. The VUT group is `vut:default`; one calibration transform applies to
all VUT trackers in the map.

## Licensing

The HTC SDK is licensed separately. This repository does not include the SDK.
Do not redistribute `libultimate-tracker.so` unless the SDK license permits
it. The backend source itself is GPL-3.0-or-later.

## Testing

With a real dongle and trackers:

1. Close VIVE Hub.
2. Start Tracker Hub.
3. Start `tracker-hub-vut`.
4. Run `tracker-hubctl list` and verify the serials and `connected` state.
5. Start WiVRn with `"tracker-slots": 8`.
6. Verify the trackers in the dashboard and in an OpenXR/OpenVR application.

Without hardware, `StartTrackerServer` may still start with no trackers. The
Hub side can be tested with the Rust `fake-backend` instead.
