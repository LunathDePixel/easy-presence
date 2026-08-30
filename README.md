# easy-presence

A daemon that pushes real Discord Rich Presence for your users, using Discord's
[Social SDK](https://discord.com/developers/docs/social-sdk) (`discordpp`).

It has two parts:

- **`daemon/`**: a long running C++ process. It holds one Discord connection per linked user
  and gives your backend a simple way to control them: link a user, update what they're doing,
  unlink them. You talk to it over a Unix socket with plain JSON messages.
- **`harness/`**: a small command line tool for testing. Point it at real access tokens and
  watch connections come up, presence get set, and everything tear down cleanly, without
  needing the daemon or a backend at all.

Your backend (token storage, refresh, whatever transport you use to talk to your users) is not
part of this repo. This repo is just the piece that talks to Discord.

## Before you start

This repo does not include Discord's Social SDK. It's a separate download tied to your own
Discord application, and Discord doesn't allow redistributing it.

1. Create or open an application in the
   [Discord Developer Portal](https://discord.com/developers/applications) and turn on Social
   SDK access.
2. Download the SDK and extract it here as `sdk/`, so you end up with:
   ```
   sdk/discord_social_sdk/include/discordpp.h
   sdk/discord_social_sdk/lib/release/libdiscord_partner_sdk.so   (Linux)
   ```
3. Install two dependencies: `nlohmann-json3-dev` (for the daemon's JSON messages) and
   `libpulse0` (a runtime dependency of Discord's SDK):
   ```
   apt-get install -y nlohmann-json3-dev libpulse0
   ```

## Building

```
make
```

This builds `daemon/daemon` and `harness/harness`. Both find the SDK's shared library at
runtime automatically, so there's nothing extra to configure.

## Running the daemon

```
DISCORD_APPLICATION_ID=your_application_id [JOIN_URL_BASE=https://yourapp.example/] ./daemon/daemon /path/to/daemon.sock
```

- `DISCORD_APPLICATION_ID` (required): your Discord application's ID.
- `JOIN_URL_BASE` (optional): adds a clickable button to Discord's presence. If a presence
  update includes a `targetId`, the button links to `JOIN_URL_BASE + targetId`. Leave this
  unset and no button is shown.
- The socket path is optional too. It defaults to `./daemon.sock`.

Once running, send it newline delimited JSON messages over that socket:

- `{"type":"link","userId":"...","accessToken":"..."}`: connect a user.
- `{"type":"presence","userId":"...","state":"...","details":"...","targetId":"...","buttonLabel":"..."}`:
  update what they're doing. `targetId` and `buttonLabel` are optional; `buttonLabel` defaults
  to `"Join"`.
- `{"type":"unlink","userId":"..."}`: clear their presence and disconnect them.

It sends messages back too:

- `{"type":"status","userId":"...","status":"...","error":"...","errorDetail":0}`
- `{"type":"tokenExpiring","userId":"..."}`
- `{"type":"invalidSession","userId":"...","error":"...","errorDetail":0}`: the connection
  dropped on its own (an expired token, a network problem), not because you asked it to. Treat
  the user as unlinked.
- `{"type":"presenceResult","userId":"...","success":true|false,"error":"..."}`
- `{"type":"error","userId":"...","message":"..."}`

## Things worth knowing

- Discord's SDK library pulls in X11, PulseAudio, and ALSA, even though it never touches voice.
  It still runs fine headless as long as `libpulse0` is installed. No display or audio server
  needed.
- `discordpp.h` is a single header library. The real code only gets compiled in once, in
  whichever file defines `DISCORDPP_IMPLEMENTATION` before including it.
- Discord's callback loop is shared across every connection in the process, not one per user.
  You only need to run it once.
- If the process gets killed instead of shutting down cleanly, Discord can keep showing that
  user's presence for a while after. Always disconnect properly when you can.
- Each connected user costs roughly 4 to 5 MB of memory, after the first one (which costs a bit
  more due to one time setup).
- Presence buttons don't show up on your own Discord client. You'll only see them if someone
  else looks at your profile. That's expected, not a bug.
