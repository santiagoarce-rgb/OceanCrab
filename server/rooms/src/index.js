// Ocean Crab room server: turns a six-letter code into the host's address.
//
// It only introduces the two players. The games then talk straight to each
// other over UDP; no game traffic comes through here. Each room is a Durable
// Object named after its code, gone a minute after its host stops asking.
//
// Plain-text API (GET; the game speaks HTTP/1.0 without TLS):
//   /host?v=<version>&name=<name>&eps=<ip:port,...>&port=<udp port>
//       -> "code ABCDEF" / "token <secret>"
//   /poll?code=<code>&token=<secret>   (the host, about every second)
//       -> one "guest <id> <ip:port,...> <name>" line per guest
//   /join?code=<code>&v=<version>&name=<name>&eps=<ip:port,...>&port=<udp port>
//       -> "host <ip:port,...>" / "name <host's name>"
//   /leave?code=<code>&token=<secret>
// Errors: HTTP 4xx and "error <message for the player>".

import { DurableObject } from "cloudflare:workers";

const LETTERS = "ABCDEFGHJKLMNPQRSTUVWXYZ"; // no I or O: they look like 1 and 0
const CODE_LENGTH = 6;
const ROOM_TTL_MS = 60_000; // after the host's last poll
const GUEST_TTL_MS = 20_000;
const MAX_GUESTS = 4;
const MAX_ENDPOINTS = 6;

function reply(lines, status = 200) {
  return new Response(lines.join("\n") + "\n", {
    status,
    headers: { "content-type": "text/plain; charset=utf-8", "cache-control": "no-store" },
  });
}

const fail = (message, status = 400) => reply([`error ${message}`], status);

function randomText(alphabet, length) {
  const bytes = crypto.getRandomValues(new Uint8Array(length));
  return Array.from(bytes, (b) => alphabet[b % alphabet.length]).join("");
}

function cleanName(text) {
  return (text || "").replace(/[^\x20-\x7e]/g, "").trim().slice(0, 15) || "Player";
}

function cleanVersion(text) {
  return (text || "").replace(/[^0-9A-Za-z.+-]/g, "").slice(0, 15);
}

function isEndpoint(text) {
  const match = /^(\d{1,3})\.(\d{1,3})\.(\d{1,3})\.(\d{1,3}):(\d{1,5})$/.exec(text);
  return match !== null && match.slice(1, 5).every((n) => Number(n) <= 255) &&
         Number(match[5]) > 0 && Number(match[5]) <= 65535;
}

// The addresses the game found (public one from STUN first, then its LAN
// ones), plus the one this request came from, with the game's own port: right
// when the router keeps ports, or the port was forwarded.
function endpointsOf(url, request) {
  const list = (url.searchParams.get("eps") || "").split(",").filter(isEndpoint);
  const ip = request.headers.get("CF-Connecting-IP") || "";
  const port = Number(url.searchParams.get("port"));
  const seen = `${ip}:${port}`;
  if (isEndpoint(seen) && !list.includes(seen)) list.push(seen);
  return list.slice(0, MAX_ENDPOINTS);
}

export class Room extends DurableObject {
  async create(room) {
    if (await this.ctx.storage.get("room")) return false;
    await this.ctx.storage.put("room", { ...room, guests: [] });
    await this.ctx.storage.setAlarm(Date.now() + ROOM_TTL_MS);
    return true;
  }

  async poll(token) {
    const room = await this.ctx.storage.get("room");
    if (!room || room.token !== token) return null;
    const now = Date.now();
    room.guests = room.guests.filter((g) => now - g.at < GUEST_TTL_MS);
    await this.ctx.storage.put("room", room);
    await this.ctx.storage.setAlarm(now + ROOM_TTL_MS);
    return room.guests;
  }

  async join(guest) {
    const room = await this.ctx.storage.get("room");
    if (!room) return { error: "There is no game with that code. Check it, or ask the host for a new one." };
    if (room.version !== guest.version)
      return { error: `The host has Ocean Crab ${room.version}, and you have ${guest.version || "another version"}.` };
    const now = Date.now();
    room.guests = room.guests.filter((g) => now - g.at < GUEST_TTL_MS && g.id !== guest.id);
    if (room.guests.length >= MAX_GUESTS) return { error: "That game is full." };
    room.guests.push({ ...guest, at: now });
    await this.ctx.storage.put("room", room);
    return { host: room.endpoints, name: room.name };
  }

  async leave(token) {
    const room = await this.ctx.storage.get("room");
    if (room && room.token === token) await this.ctx.storage.deleteAll();
  }

  async alarm() {
    await this.ctx.storage.deleteAll();
  }
}

const roomOf = (env, code) => env.ROOMS.get(env.ROOMS.idFromName(code));

function codeOf(url) {
  const code = (url.searchParams.get("code") || "").toUpperCase();
  return code.length === CODE_LENGTH && [...code].every((c) => LETTERS.includes(c)) ? code : null;
}

export default {
  async fetch(request, env) {
    const url = new URL(request.url);
    switch (url.pathname) {
      case "/": return reply(["Ocean Crab room server"]);
      case "/host": {
        const endpoints = endpointsOf(url, request);
        if (endpoints.length === 0) return fail("No address to give out.");
        const room = {
          version: cleanVersion(url.searchParams.get("v")),
          name: cleanName(url.searchParams.get("name")),
          endpoints,
          token: randomText("abcdefghijklmnopqrstuvwxyz0123456789", 24),
        };
        for (let tries = 0; tries < 8; ++tries) {
          const code = randomText(LETTERS, CODE_LENGTH);
          if (await roomOf(env, code).create(room)) return reply([`code ${code}`, `token ${room.token}`]);
        }
        return fail("No free code; try again.", 503);
      }
      case "/poll": {
        const code = codeOf(url);
        const guests = code && await roomOf(env, code).poll(url.searchParams.get("token") || "");
        if (!guests) return fail("This game's code expired.", 404);
        return reply(guests.map((g) => `guest ${g.id} ${g.endpoints.join(",")} ${g.name}`));
      }
      case "/join": {
        const code = codeOf(url);
        if (!code) return fail("A game's code is six letters.");
        const endpoints = endpointsOf(url, request);
        if (endpoints.length === 0) return fail("No address to give out.");
        const answer = await roomOf(env, code).join({
          id: randomText("abcdefghijklmnopqrstuvwxyz0123456789", 8),
          version: cleanVersion(url.searchParams.get("v")),
          name: cleanName(url.searchParams.get("name")),
          endpoints,
        });
        if (answer.error) return fail(answer.error, 404);
        return reply([`host ${answer.host.join(",")}`, `name ${answer.name}`]);
      }
      case "/leave": {
        const code = codeOf(url);
        if (code) await roomOf(env, code).leave(url.searchParams.get("token") || "");
        return reply(["ok"]);
      }
      default: return fail("Not found.", 404);
    }
  },
};
