# StreamOffload (`RFS0`)

`RunRFS0` runs on Linux for mono `RFM0` and stereo `RFS1` at 44.1, 48, 88.2
or 96 kHz. The Windows shell reports `PROJECT_LATENCY=512` at every rate.
Gain trims only the wet signal. With no daemon, an unmuted instance starts
with 512 silent frames, then plays the dry input delayed by 512 samples.

For wet audio, use a Mode B capable `acceld` test daemon implementing the
[firmware SHM v2 ABI](../../../include/native/wsg_compute_abi.h). At ELF load,
the plugin maps a 3,936,256-byte `WsgArena` at `/dev/shm/openwsg_accel_v2`.
Set `OPENWSG_ACCEL_ARENA` before loading to override the path. A missing or
wrong-sized file requires reloading the ELF after the file is ready.

The plugin requests one Mode B CPU slot per channel. Each slot has separate
2,048-sample input and wet rings. The daemon publishes `session_id` and
`heartbeat_mono_ns` (monotonic nanoseconds). The plugin treats a heartbeat
unchanged for more than 200 ms of audio as stale. Stereo uses the smaller
`wet_cursor` so both channels switch together.

[The stream contract](plugin.yaml) reserves a 192-frame hop (`H`), 16 frames
of lookahead (`L`) and a 64-frame crossfade (`K`) within the 512-sample
delay (`D`). For arbitrary block phases, `Fmax = floor((D-H-L-K+1)/2) = 120`
frames per callback. Larger blocks, full input rings and late wet audio
select delayed dry. Mute and user bypass suspend active lanes.

Use [layout.h](layout.h) to encode 5 Coefs words (`wet_trim`, `rate`, `mode`,
`epoch`, `binding_epoch`) and zero-initialize 2,338 States words. Rebuild the
example shell and DSP together. `epoch` resets DSP history; `binding_epoch`
tags the telemetry pair independently. Offsets below count 32-bit words
from the start of States.

| Word range | Contents |
|---|---|
| `[0,96)` | Stream control |
| `[96,2144)` | Dry delay lines |
| `[2144,2272)` | Cached wet tails |
| `[2272,2288)` | WSGC v1 compute status |
| `[2288,2338)` | WSGT v1 meters and bypass flags |

The shell requests WSGT first, then WSGC. Read both with their seqlock
helpers and match the sequence and epoch before using the pair. WSGC
distinguishes unavailable compute (`2`), quota rejection (`3`), flap lock
(`4`) and pause (`5`). WSGT reports the bypass reason.
