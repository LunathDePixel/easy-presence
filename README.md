# easy-presence

A small backend service that pushes real Discord Rich Presence for linked users, built on
Discord's [Social SDK](https://discord.com/developers/docs/social-sdk) (`discordpp`).

It is split into two pieces:

- **`daemon/`**: a persistent C++ process that holds one `discordpp::Client` per linked user,
  multiplexed through a single shared callback loop, and exposes a small JSON-over-Unix-socket
  protocol (`link` / `presence` / `unlink`) for a backend to drive.
- **`harness/`**: a standalone CLI test tool used to validate the SDK directly against real
  tokens (connect N clients from the command line, watch status transitions, confirm
  presence/teardown behavior) without needing the daemon or a backend at all.

The actual application-backend integration (OAuth token storage/refresh, transport wiring, the
disconnect/idle lifecycle) is not in this repo. It lives in the consuming application's own
backend, which talks to the daemon over its Unix socket.

## Prerequisites

This repo does not vendor Discord's Social SDK. It is a proprietary download gated behind
your own Discord application, and its license does not permit redistribution.

1. Create or select an application at the
   [Discord Developer Portal](https://discord.com/developers/applications) and get Social SDK
   access enabled for it.
2. Download the SDK bundle for your platform and extract it here as `sdk/`, so you end up with:
   ```
   sdk/discord_social_sdk/include/discordpp.h
   sdk/discord_social_sdk/lib/release/libdiscord_partner_sdk.so   (Linux)
   ```
3. Install `nlohmann-json3-dev` (used by the daemon's IPC protocol) and the SDK's runtime
   dependency `libpulse0`:
   ```
   apt-get install -y nlohmann-json3-dev libpulse0
   ```

## Building

```
make
```

Produces `daemon/daemon` and `harness/harness`. Both link against
`sdk/discord_social_sdk/lib/release/libdiscord_partner_sdk.so` via an rpath, so they run in place
without extra `LD_LIBRARY_PATH` setup.

## Running the daemon

```
DISCORD_APPLICATION_ID=your_application_id [JOIN_URL_BASE=https://yourapp.example/] ./daemon/daemon /path/to/daemon.sock
```

- `DISCORD_APPLICATION_ID` (required): your Discord application's ID.
- `JOIN_URL_BASE` (optional): if set, every presence update that includes a `targetId` gets a
  rich presence button linking to `JOIN_URL_BASE + targetId`. Leave unset to omit the button
  entirely.
- The socket path defaults to `./daemon.sock` if not passed as the first argument.

It listens on that Unix socket for newline-delimited JSON messages:

- `{"type":"link","userId":"...","accessToken":"..."}`: creates or refreshes a user's session.
- `{"type":"presence","userId":"...","state":"...","details":"...","targetId":"...","buttonLabel":"..."}`:
  sets rich presence. `targetId` and `buttonLabel` are optional; `buttonLabel` defaults to
  `"Join"`, and the button is only added when both `targetId` and `JOIN_URL_BASE` are set.
- `{"type":"unlink","userId":"..."}`: clears presence and disconnects that user's session.

And emits events back:

- `{"type":"status","userId":"...","status":"...","error":"...","errorDetail":0}`
- `{"type":"tokenExpiring","userId":"..."}`
- `{"type":"invalidSession","userId":"...","error":"...","errorDetail":0}`: the client dropped
  without an intentional `unlink` (revoked or expired token, network failure). The consuming
  backend should treat the user as unlinked and drop its own bookkeeping.
- `{"type":"presenceResult","userId":"...","success":true|false,"error":"..."}`
- `{"type":"error","userId":"...","message":"..."}`

## Notes from getting this working

- `libdiscord_partner_sdk.so` pulls in X11, PulseAudio, and ALSA client libraries even though it
  never touches voice. It still `dlopen`s and runs fully headless as long as `libpulse0` is
  installed. No running audio daemon or X server is needed.
- The `discordpp.h` header is a single header library: the actual implementations are gated
  behind `#define DISCORDPP_IMPLEMENTATION` before including it in exactly one translation unit.
- `discordpp::RunCallbacks()` is a global, process wide function, not a per `Client` method. One
  pump loop services every session in the process.
- An abrupt process kill, as opposed to an explicit `Disconnect()`, leaves Discord holding the
  session open for longer than you would expect. Always prefer the graceful shutdown path
  (`ClearRichPresence()` then `Disconnect()`, waited out via the status callback) over just
  terminating the process.
- Measured overhead per connected `Client` in one process: about 4 to 5 MB RSS after the first
  one (the first pays a larger one time subsystem init cost).
- Rich Presence buttons never render in your own Discord client, only when someone else views
  your profile. Do not mistake that for a bug.
