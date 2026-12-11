# Room server

What makes online co-op's room codes work. The host gets a six-letter code, the other player types
it, and this server tells each game where the other one is. The two games then connect straight to
each other over UDP; no game traffic comes through here, so it fits easily in Cloudflare's free plan.

How the games find each other is in `profiles/spongebob/host/spongebob_rooms.hpp`. Some networks
(mobile data, some schools and offices) never allow a direct connection: those players join by
address over a VPN such as Tailscale, as before.

## Put it online (free, about five minutes)

You need [Node.js](https://nodejs.org) and a free [Cloudflare](https://dash.cloudflare.com/sign-up)
account; no credit card.

```bash
cd server/rooms
npm install
npx wrangler login
npx wrangler deploy
```

`wrangler deploy` prints the address, like `https://oceancrab-rooms.<your-account>.workers.dev`.
Change `https` to `http` (the game speaks plain HTTP: nothing secret goes through it) and either:

- build the game with `-DOCEANCRAB_ROOM_SERVER=http://...` (the project's own server,
  `http://oceancrab-rooms.oceancrab-rooms.workers.dev`, is the default; `off` builds without codes), or
- point one copy at it: `[Coop] RoomServer = http://...` in `SpongebobNative.ini`, or
  `PSPRECOMP_COOP_ROOMS=http://...` (`RoomServer = off` turns codes off).

## Try it without deploying

```bash
npx wrangler dev --port 8787
PSPRECOMP_COOP_ROOMS=http://127.0.0.1:8787 PSPRECOMP_COOP=host ./SpongeBobNative     # prints the code
PSPRECOMP_COOP_ROOMS=http://127.0.0.1:8787 PSPRECOMP_COOP=join:ABCDEF ./SpongeBobNative
```

## API

Plain-text GET requests, answered with `<key> <value>` lines; errors are an HTTP 4xx and
`error <message for the player>`. See the top of `src/index.js`.

## What it costs

A host waiting asks once a second; a join is two requests. The free plan's 100,000 requests a day
are about 25 hours of hosts waiting. Past the limit, new codes fail until midnight UTC: nothing is
charged, and players can still join by address. Rooms are Durable Objects (the SQLite kind, which
the free plan has) and disappear a minute after the host stops asking.
