// Battle Lab Discord app: a Join button for Room Codes, plus the join page it opens.
// Runs as its own Worker on join.battlelab.games, free plan, no bot connection: Discord sends each command here over
// HTTP (the app's Interactions Endpoint URL = https://join.battlelab.games/interactions).
//   /host <code>               the host posts their room: "<@host> is hosting a Battle Lab game" + Join game button.
//   Apps > Join button         (right-click / long-press a message) a Join button for the Room Code(s) in it.
//   GET /<XXXX-XXXX-XXXX>      the page the button opens: hands the code to the game through battlelab://join/<code>
//                              (registered by Setup), with the code to copy and a link to the website as fallbacks.
// Room Codes are fine to post publicly (README "Playing online with friends"; strangers wait for the host's Allow).
//
// Old cards: a Join button for a room that closed long ago only confuses people, so
// cards lose their Room Code and button after CARD_EXPIRE_MIN minutes (default 60). Discord lets an app edit its reply
// to a command for 15 minutes only, so the card is posted as Rally Point's OWN message (bot token, REST) and the
// command gets a short reply only the caller sees. Each card is remembered in Workers KV (CARDS; the key sorts by post
// time, the metadata holds what the "ended" card keeps), and a Cron Trigger every 5 minutes edits the old ones.
// The bot user needs View Channel, Send Messages and Embed Links only; still no gateway connection, it can't read chat.
// Where it can't post (a server that added Rally Point before it had a bot user, a channel it can't see, no token set)
// the card goes out as the command's reply as before, and stays as it is.
// Settings: DISCORD_PUBLIC_KEY and CARD_EXPIRE_MIN (wrangler.jsonc vars), DISCORD_BOT_TOKEN (a secret the user sets
// with `wrangler secret put`; never in the repo), CARDS (KV binding).
//
// Languages: every text players see is in i18n.json, per language. Replies only the
// caller sees follow their Discord language, cards follow the server's (everyone reads the same card), the join page
// follows the browser's. The /host command's own texts come from the same file (register-commands.py).

import TEXTS from "./i18n.json" with { type: "json" };

// "ru", "pt-BR", "zh-CN", "es-419"... -> a language in i18n.json, or null.
function known(tag) {
  const t = String(tag || "").toLowerCase();
  if (Object.hasOwn(TEXTS, t)) return t;
  if (/^zh-(hant|hk|mo)\b/.test(t)) return "zh-tw";   // Traditional Chinese, as the game has it
  const base = t.split("-")[0];
  return base === "pt" ? "pt-br" : Object.hasOwn(TEXTS, base) ? base : null;
}
export const pickLang = (tag) => known(tag) || "en";

// The browser's most wanted language that we have (Accept-Language: "uk,ru;q=0.9,en;q=0.8").
export function pageLang(header) {
  const wanted = String(header || "").slice(0, 500).split(",").map((part) => {
    const [tag, q] = part.trim().split(/;\s*q=/);
    return { lang: known(tag), q: q === undefined ? 1 : Number(q) || 0 };
  }).filter((w) => w.lang && w.q > 0);
  wanted.sort((a, b) => b.q - a.q);
  return wanted.length ? wanted[0].lang : "en";
}

export const tr = (lang, key, v = {}) =>
  (TEXTS[lang] || TEXTS.en)[key].replace(/\{(\w+)\}/g, (m, k) => (k in v ? v[k] : m));

const B32 = "0123456789ABCDEFGHJKMNPQRSTVWXYZ";
const CODE_LEN = 12;
const SITE = "https://battlelab.games";
const JOIN = "https://join.battlelab.games";
const MAX_BUTTONS = 5;  // one action row

// Same rules as zt_parse_code (mod/engine/net/zt.c) and FriendsHub ParseCode: spaces and dashes don't count, small
// letters are fine, I / L read as 1 and O as 0. Returns XXXX-XXXX-XXXX, or null. Only a string of plain ASCII:
// toUpperCase would turn look-alikes such as the long s or dotless i into code letters.
export function parseCode(text) {
  if (typeof text !== "string" || /[^\x20-\x7e\t\r\n]/.test(text)) return null;
  let out = "";
  for (let c of text) {
    if (c === " " || c === "-" || c === "\t" || c === "\r" || c === "\n") continue;
    c = c.toUpperCase();
    if (c === "I" || c === "L") c = "1";
    if (c === "O") c = "0";
    if (!B32.includes(c)) return null;
    if (out.length >= CODE_LEN) return null;
    out += c;
  }
  if (out.length !== CODE_LEN) return null;
  return `${out.slice(0, 4)}-${out.slice(4, 8)}-${out.slice(8)}`;
}

// Room Codes inside a chat message. The game's Copy gives XXXX-XXXX-XXXX; a 12-character run without dashes counts
// only when it has a digit, so ordinary 12-letter words ("relationship") are not taken for codes.
export function findCodes(text) {
  const found = [];
  const re = /(?<![0-9A-Za-z-])([0-9A-Za-z]{4})(-?)([0-9A-Za-z]{4})(-?)([0-9A-Za-z]{4})(?![0-9A-Za-z-])/g;
  for (const m of String(text || "").matchAll(re)) {
    const dashed = m[2] === "-" && m[4] === "-";
    if (!dashed && (m[2] || m[4] || !/[0-9]/.test(m[0]))) continue;
    const code = parseCode(m[0]);
    if (code && !found.includes(code)) found.push(code);
  }
  return found.slice(0, MAX_BUTTONS);
}

function hexBytes(hex) {
  const b = new Uint8Array(hex.length / 2);
  for (let i = 0; i < b.length; i++) b[i] = parseInt(hex.substr(i * 2, 2), 16);
  return b;
}

// Everything that can be checked before the body is read is checked first, and the
// body is read with a cap, so an unsigned or oversized request costs no more than its headers. Discord's
// interactions are a few KB; MAX_BODY leaves plenty of room.
export const MAX_BODY = 64 * 1024;
const SIG_RE = /^[0-9a-f]{128}$/i;
const TS_RE = /^[0-9]{1,20}$/;
// Discord signs the request's time (Unix seconds) with the body. One more than this far from now is refused, so a
// captured request can't be replayed later. Discord's own clock and delivery are
// well inside it.
export const MAX_SKEW_S = 300;

// "sig" (headers missing or malformed, or a timestamp outside MAX_SKEW_S: 401), "big" (Content-Length over MAX_BODY:
// 413), or null (go on).
export function precheck(request, now = Date.now()) {
  const sig = request.headers.get("X-Signature-Ed25519");
  const ts = request.headers.get("X-Signature-Timestamp");
  if (!sig || !ts || !SIG_RE.test(sig) || !TS_RE.test(ts)) return "sig";
  if (Math.abs(now / 1000 - Number(ts)) > MAX_SKEW_S) return "sig";
  const len = request.headers.get("Content-Length");
  if (len !== null && !(/^[0-9]{1,12}$/.test(len) && Number(len) <= MAX_BODY)) return "big";
  return null;
}

// The body's bytes, or null once more than MAX_BODY arrive (a body sent without Content-Length, or a wrong one).
async function readCapped(request) {
  if (!request.body) return new Uint8Array(0);
  const reader = request.body.getReader();
  const parts = [];
  let size = 0;
  for (;;) {
    const { done, value } = await reader.read();
    if (done) break;
    size += value.byteLength;
    if (size > MAX_BODY) {
      reader.cancel().catch(() => {});
      return null;
    }
    parts.push(value);
  }
  const out = new Uint8Array(size);
  let at = 0;
  for (const p of parts) { out.set(p, at); at += p.byteLength; }
  return out;
}

// Ed25519 over the timestamp + the body's raw bytes (not decoded text, so nothing is changed before the check).
async function verified(request, bytes, publicKey) {
  const sig = request.headers.get("X-Signature-Ed25519");
  const ts = request.headers.get("X-Signature-Timestamp");
  if (!sig || !ts || !SIG_RE.test(sig) || !/^[0-9a-f]{64}$/i.test(publicKey || "")) return false;
  try {
    const key = await crypto.subtle.importKey("raw", hexBytes(publicKey), { name: "Ed25519" }, false, ["verify"]);
    const tsb = new TextEncoder().encode(ts);
    const msg = new Uint8Array(tsb.byteLength + bytes.byteLength);
    msg.set(tsb, 0);
    msg.set(bytes, tsb.byteLength);
    return await crypto.subtle.verify("Ed25519", key, hexBytes(sig), msg);
  } catch {
    return false;
  }
}

const json = (obj, status = 200) =>
  new Response(JSON.stringify(obj), { status, headers: { "Content-Type": "application/json" } });

const NO_PINGS = { parse: [] };   // mentions render as names but never notify anyone
const EPHEMERAL = 64;

// The posts are Discord "components v2" cards (flag 1 << 15): a container with the launcher's red as its accent bar,
// a title + host + code section with Rally Point's icon as thumbnail, a separator, the Join button(s) and a small
// line under them. Link buttons can only be Discord's grey; the app emoji (Developer Portal > Emojis) marks them.
const COMPONENTS_V2 = 1 << 15;
const ACCENT = 0xc4210f;                                     // skin.h red
const THUMB = "https://join.battlelab.games/rallypoint-256.png";   // public/ (Worker static assets)
const EMOJI = { id: "1577451071587094681", name: "rallypointemoji" };

// links: { code: signed URL } from joinLinks; a code without one gets the plain page URL.
function joinButtons(codes, links, lang) {
  return {
    type: 1,
    components: codes.map((code) => ({
      type: 2, style: 5,   // link button
      label: codes.length > 1 ? tr(lang, "joinCode", { code }) : tr(lang, "join"),
      emoji: EMOJI,
      url: (links && links[code]) || `${JOIN}/${code}`,
    })),
  };
}

export function joinCard(title, lines, codes, note, links, lang = "en") {
  return {
    type: 17, accent_color: ACCENT,
    components: [
      {
        type: 9,
        components: [{ type: 10, content: `## ${title}\n${lines.join("\n")}` }],
        accessory: { type: 11, media: { url: THUMB }, description: "Rally Point" },
      },
      { type: 14, divider: true, spacing: 1 },
      joinButtons(codes, links, lang),
      { type: 10, content: `-# ${note}` },
    ],
  };
}

// The card once it has expired: same look, the title says it ended, the Room Code line and the button are gone.
export function endedCard(title, lines, expireMin, lang = "en") {
  return {
    type: 17, accent_color: ACCENT,
    components: [
      {
        type: 9,
        components: [{ type: 10, content: `## ${tr(lang, "ended", { title })}\n${lines.join("\n")}` }],
        accessory: { type: 11, media: { url: THUMB }, description: "Rally Point" },
      },
      { type: 14, divider: true, spacing: 1 },
      { type: 10, content: `-# ${tr(lang, "removed", { min: expireMin })}` },
    ],
  };
}

function card(container) {
  return json({ type: 4, data: { flags: COMPONENTS_V2, components: [container], allowed_mentions: NO_PINGS } });
}

// What the card shows (title, lines, codes) and the lines it keeps when it ends (no Room Code line).
function cardOf(title, lines, codes, keep, links, lang) {
  return { title, lines, codes, keep, lang, container: joinCard(title, lines, codes, tr(lang, "letsIn"), links, lang) };
}

function reply(content, extra = {}) {
  return json({ type: 4, data: { content, allowed_mentions: NO_PINGS, ...extra } });
}

function userId(i) {
  return (i.member && i.member.user && i.member.user.id) || (i.user && i.user.id) || "";
}

// Apps > Join button: the one message command (type 3). Its name is translated in the menu, so the type counts too.
const isJoinButton = (data) => data.name === "Join button" || data.type === 3;

// The card a command asks for, or null (then handleInteraction's reply says why). links: see joinButtons.
export function cardFor(i, links) {
  if (!i || i.type !== 2 || !i.data) return null;
  const lang = pickLang(i.guild_locale);
  if (i.data.name === "host") {
    const opt = Array.isArray(i.data.options) ? i.data.options.find((o) => o && o.name === "code") : null;
    const code = parseCode(opt && opt.value);
    if (!code) return null;
    const host = tr(lang, "host", { who: `<@${userId(i)}>` });
    return cardOf(tr(lang, "gameOpen"), [host, tr(lang, "code", { codes: `\`${code}\`` })], [code], [host], links, lang);
  }
  if (isJoinButton(i.data)) {
    const msg = i.data.resolved && i.data.resolved.messages && i.data.resolved.messages[i.data.target_id];
    const codes = findCodes(msg && msg.content);
    if (!codes.length) return null;
    const keep = [];
    if (msg.author && msg.author.id) keep.push(tr(lang, "postedBy", { who: `<@${msg.author.id}>` }));
    if (msg.id && i.guild_id && msg.channel_id)
      keep.push(`[${tr(lang, "theirMessage")}](https://discord.com/channels/${i.guild_id}/${msg.channel_id}/${msg.id})`);
    const codeLine = tr(lang, codes.length > 1 ? "codes" : "code", { codes: codes.map((c) => `\`${c}\``).join(", ") });
    return cardOf(tr(lang, "game"), [...keep, codeLine], codes, keep, links, lang);
  }
  return null;
}

// The command's answer when the card goes out as the reply itself (no bot posting): the card, or why there is none.
export function handleInteraction(i, links) {
  if (i.type === 1) return json({ type: 1 });   // Discord's PING when the endpoint is saved
  const say = (key) => reply(tr(pickLang(i.locale), key), { flags: EPHEMERAL });
  if (i.type !== 2 || !i.data) return say("unknown");
  const c = cardFor(i, links);
  if (c) return card(c.container);
  if (i.data.name === "host") return say("badCode");
  if (isJoinButton(i.data)) return say("noCode");
  return say("unknown");
}

// ---- cards as Rally Point's own messages, and their expiry ----
const API = "https://discord.com/api/v10";
const KEY_PREFIX = "card:";
const MAX_EDITS = 40;          // per cron run; the free plan allows 50 outgoing requests per run

export function expireMinutes(env) {
  const n = parseInt(env && env.CARD_EXPIRE_MIN, 10);
  return n >= 1 && n <= 10080 ? n : 60;
}

// Seconds KV keeps a card's note: the expiry plus an hour of slack for the cron (every 5 minutes, retries on errors).
export const noteTtl = (env) => expireMinutes(env) * 60 + 3600;

// card:<post time, 13 digits>:<channel id>:<message id>; KV lists keys in order, so the oldest come first.
export const cardKey = (at, channel, message) => `${KEY_PREFIX}${String(at).padStart(13, "0")}:${channel}:${message}`;

// Discord answers 401 once the token was reset in the Developer Portal: say what to do, not just a status.
export const TOKEN_REJECTED = "rallypoint: bot token rejected (401): was it reset? Save it to the Worker again "
  + "(wrangler secret put DISCORD_BOT_TOKEN)";

function bot(env, fetchImpl, method, path, payload) {
  return fetchImpl(API + path, {
    method,
    headers: { Authorization: `Bot ${env.DISCORD_BOT_TOKEN}`, "Content-Type": "application/json",
      "User-Agent": "DiscordBot (https://battlelab.games, 1)" },
    body: payload ? JSON.stringify(payload) : undefined,
  });
}

// Discord shows "The application did not respond" when the answer takes over 3 seconds.
// The post and the KV note get these budgets; past them the command is answered
// at once and the work goes on in the background (ctx.waitUntil). The rest of the 3 seconds is the signature check
// and the network.
export const POST_MS = 2000;
export const NOTE_MS = 600;
const LATE = Symbol("late");

function within(promise, ms) {
  let t;
  const late = new Promise((res) => { t = setTimeout(() => res(LATE), ms); });
  return Promise.race([promise, late]).finally(() => clearTimeout(t));
}

// Writes the card's KV note; true when it was written.
async function remember(c, env, channel, msg, now) {
  if (!msg.id || !env.CARDS) return false;
  // The metadata is all a cron run needs (KV metadata: 1024 bytes at most). KV drops the note on its own an hour
  // after the expiry, so a card the cron can't end (token rejected, Discord down, delete quota) isn't kept forever
  // (the site's privacy line says "never more than two hours" for the default 60 minutes).
  const keep = c.keep.slice(0, 3).map((l) => l.slice(0, 200));
  try {
    await env.CARDS.put(cardKey(now, channel, msg.id), "",
      { metadata: { t: c.title, l: keep, ...(c.lang === "en" ? {} : { g: c.lang }) }, expirationTtl: noteTtl(env) });
    return true;
  } catch (e) {
    console.log(`rallypoint: card not remembered (${e}); it keeps its Room Code`);
    return false;
  }
}

// Posts the card in the command's channel as Rally Point's own message and remembers it. Returns the reply for the
// command, or null when it could not post (the caller then sends the card as the reply, as before).
// slow: { waitUntil, postMs, noteMs }: waitUntil (the Worker's ctx.waitUntil) keeps work that ran past its budget
// going after the answer; postMs / noteMs override POST_MS / NOTE_MS (the checks use short ones).
export async function postCard(i, c, env, fetchImpl = fetch, now = Date.now(), slow = {}) {
  const channel = i.channel_id || (i.channel && i.channel.id);
  if (!env || !env.DISCORD_BOT_TOKEN || !channel) return null;
  const say = (key, v) => reply(tr(pickLang(i.locale), key, v), { flags: EPHEMERAL });
  const keepGoing = (p) => { p = p.catch(() => {}); if (slow.waitUntil) slow.waitUntil(p); };
  let post, res;
  try {
    post = bot(env, fetchImpl, "POST", `/channels/${channel}/messages`,
      { flags: COMPONENTS_V2, components: [c.container], allowed_mentions: NO_PINGS });
    res = await within(post, slow.postMs ?? POST_MS);
  } catch {
    return null;
  }
  if (res === LATE) {
    // Not sent as the reply too: the post may still land, and two cards would be worse than a short wait.
    console.log("rallypoint: post slow, answered first, still posting");
    keepGoing(post.then(async (r) => {
      if (!r.ok) { console.log(`rallypoint: slow post refused (${r.status})`); return; }
      await remember(c, env, channel, await r.json().catch(() => ({})), now);
    }));
    return say("slow");
  }
  if (!res.ok) {
    if (res.status === 401) console.log(TOKEN_REJECTED + ", card sent as the reply");
    else console.log(`rallypoint: post refused (${res.status}), card sent as the reply`);
    return null;
  }
  const min = expireMinutes(env);
  const note = res.json().catch(() => ({})).then((msg) => remember(c, env, channel, msg, now));
  let remembered = await within(note, slow.noteMs ?? NOTE_MS);
  if (remembered === LATE) {
    // The card is up; its note is still being written. Most likely it makes it: answer as if it did.
    keepGoing(note);
    remembered = true;
  }
  // Not remembered (KV's daily write quota used up, or KV down): the cron can't take the code off, so say so. The
  // button itself still stops working after the expiry (its link is signed with the post time: joinLinks).
  if (!remembered)
    return say("notNoted", { min });
  return say("posted", { min });
}

// ---- one member can't use up the free plan ----
// Every card Rally Point posts costs a KV write (about 1,000 a day across every server, wrangler.jsonc), so each
// Discord user may post a card at most once per CARD_GAP_S and CARD_LIMIT times per CARD_WINDOW_S. The record is kept
// in this Worker's memory and in the data centre's cache (Cache API: free, no daily quota). Both are best effort (a
// new Worker instance in another data centre starts empty), which is enough to stop one member's spam. A request
// with no user id is not limited.
export const CARD_GAP_S = 30;
export const CARD_LIMIT = 6;
export const CARD_WINDOW_S = 3600;
const RATE_URL = `${JOIN}/__rate/`;
const MEMORY_MAX = 5000;

// { get(id) -> post times (ms), put(id, times) }. cache: a Cache API cache, or null (memory only).
export function cacheStore(cache = globalThis.caches ? globalThis.caches.default : null, memory = new Map()) {
  return {
    async get(id) {
      let times = memory.get(id) || [];
      if (cache) {
        try {
          const r = await cache.match(RATE_URL + id);
          const c = r ? await r.json() : null;
          if (Array.isArray(c)) times = times.concat(c.filter(Number.isFinite));
        } catch { /* the cache is best effort */ }
      }
      return [...new Set(times)];
    },
    async put(id, times) {
      // Forget members whose newest card is over an hour old (Help > Privacy: never kept more than two hours).
      const cut = Math.max(...times) - CARD_WINDOW_S * 1000;
      for (const [k, v] of memory) if (!v.length || v[v.length - 1] <= cut) memory.delete(k);
      memory.delete(id);
      memory.set(id, times);
      if (memory.size > MEMORY_MAX) memory.delete(memory.keys().next().value);
      if (cache) {
        try {
          await cache.put(RATE_URL + id, new Response(JSON.stringify(times),
            { headers: { "Content-Type": "application/json", "Cache-Control": `max-age=${CARD_WINDOW_S}` } }));
        } catch { /* the cache is best effort */ }
      }
    },
  };
}
const RATE_STORE = cacheStore();

// Seconds the user must wait before their next card; 0 = go ahead, and this post is counted.
export async function cardWait(id, store, now = Date.now()) {
  if (!id || !store) return 0;
  const since = now - CARD_WINDOW_S * 1000;
  const times = (await store.get(id)).filter((t) => t > since && t <= now).sort((a, b) => a - b);
  let wait = 0;
  if (times.length) wait = times[times.length - 1] + CARD_GAP_S * 1000 - now;
  if (times.length >= CARD_LIMIT) wait = Math.max(wait, times[times.length - CARD_LIMIT] + CARD_WINDOW_S * 1000 - now);
  if (wait > 0) return Math.ceil(wait / 1000);
  times.push(now);
  await store.put(id, times.slice(-CARD_LIMIT));
  return 0;
}

// Cron: edits every card older than the expiry into its ended form, oldest first, and forgets it. A card that is gone
// (deleted, or the bot lost the channel) or that Discord refuses to edit (any other 4xx) is forgotten too; on Discord's
// rate limit, a rejected token, a Discord error (5xx) or a network failure the rest wait for the next run.
// Returns { edited, dropped, kept }.
export async function expireCards(env, fetchImpl = fetch, now = Date.now()) {
  const out = { edited: 0, dropped: 0, kept: 0 };
  if (!env || !env.CARDS || !env.DISCORD_BOT_TOKEN) return out;
  const min = expireMinutes(env);
  const cutoff = now - min * 60000;
  const list = await env.CARDS.list({ prefix: KEY_PREFIX, limit: MAX_EDITS });
  for (const k of list.keys) {
    const [, at, channel, message] = k.name.split(":");
    if (Number(at) > cutoff) break;
    const meta = k.metadata || {};
    const lang = pickLang(meta.g);
    // A /host card was titled "... game open"; ended, it reads "... game (ended)".
    const title = !meta.t || meta.t === tr(lang, "gameOpen") ? tr(lang, "game") : meta.t;
    let res;
    try {
      res = await bot(env, fetchImpl, "PATCH", `/channels/${channel}/messages/${message}`,
        { flags: COMPONENTS_V2, components: [endedCard(title, meta.l || [], min, lang)], allowed_mentions: NO_PINGS });
    } catch {
      out.kept++;
      break;
    }
    if (res.ok) out.edited++;
    else if (res.status === 429 || res.status === 401 || res.status >= 500) {
      // Rate limit, a reset token or a Discord outage: every card would fail the same way, so the rest wait for the
      // next run.
      if (res.status === 401) console.log(TOKEN_REJECTED + ", no card ended this run");
      out.kept++;
      break;
    } else {
      // Gone (404), the bot lost the channel (403), or Discord refuses this one card (400: e.g. its thread was
      // archived): forget it and go on, so one card can't hold up every other card's expiry.
      //It keeps its Room Code; its signed Join button still stops working.
      if (res.status !== 404 && res.status !== 403) console.log(`rallypoint: card ${k.name} refused (${res.status}), forgotten`);
      out.dropped++;
    }
    try {
      await env.CARDS.delete(k.name);
    } catch (e) {
      // KV's daily delete quota, or KV down: the card is already edited (or gone); a later run edits it again
      // harmlessly and retries the delete. The cards after it still get their turn.
      console.log(`rallypoint: card ${k.name} ended but not forgotten (${e})`);
    }
  }
  if (out.edited || out.dropped || out.kept) console.log(`rallypoint: cards ended ${out.edited}, gone ${out.dropped}, waiting ${out.kept}`);
  return out;
}

// ---- signed Join links ----
// A card's edit can fail for good (KV's free daily write quota is about 1,000 cards across every server, and a card
// that isn't noted down is never edited), so the button's link carries its own post time, signed so it can't be
// changed: join.battlelab.games/<code>?t=<post time, seconds>&s=<HMAC-SHA256 of "<code>.<t>", first 16 bytes,
// base64url>. The page refuses a link older than CARD_EXPIRE_MIN ("This game has ended"), and a link with no time
// (a button posted before this change) the same way. Key: the secret LINK_SECRET if set, else one derived from
// DISCORD_BOT_TOKEN (already a secret; resetting it ends every live link, which only costs links younger than the
// expiry). With neither set the links stay plain and the page takes any code, as before.
const LINK_SKEW_S = 300;   // a post time this far in the future still counts (clocks); beyond that it was edited

function b64url(bytes) {
  let s = "";
  for (const b of bytes) s += String.fromCharCode(b);
  return btoa(s).replace(/\+/g, "-").replace(/\//g, "_").replace(/=+$/, "");
}

async function linkKey(env) {
  const secret = env && (env.LINK_SECRET || env.DISCORD_BOT_TOKEN);
  if (!secret) return null;
  return crypto.subtle.importKey("raw", new TextEncoder().encode(`rallypoint-join-link:${secret}`),
    { name: "HMAC", hash: "SHA-256" }, false, ["sign"]);
}

async function linkSig(key, code, t) {
  const mac = new Uint8Array(await crypto.subtle.sign("HMAC", key, new TextEncoder().encode(`${code}.${t}`)));
  return b64url(mac.slice(0, 16));
}

// { code: signed URL } for a card's codes, or null when there is no key (plain links).
export async function joinLinks(codes, env, now = Date.now()) {
  const key = await linkKey(env);
  if (!key) return null;
  const t = Math.floor(now / 1000);
  const out = {};
  for (const code of codes) out[code] = `${JOIN}/${code}?t=${t}&s=${await linkSig(key, code, t)}`;
  return out;
}

// What the join page does with a link: "open" (fresh, or no key set), "ended" (older than the expiry, or no time at
// all), "bad" (time or signature edited).
export async function linkState(code, params, env, now = Date.now()) {
  const key = await linkKey(env);
  if (!key) return "open";
  const t = params.get("t"), s = params.get("s");
  if (t === null && s === null) return "ended";
  if (!/^[0-9]{1,12}$/.test(t || "") || !/^[A-Za-z0-9_-]{22}$/.test(s || "")) return "bad";
  const want = await linkSig(key, code, Number(t));
  let diff = 0;
  for (let k = 0; k < 22; k++) diff |= want.charCodeAt(k) ^ s.charCodeAt(k);
  if (diff) return "bad";
  const nowS = Math.floor(now / 1000);
  if (Number(t) > nowS + LINK_SKEW_S) return "bad";
  return nowS - Number(t) > expireMinutes(env) * 60 ? "ended" : "open";
}

const esc = (s) => String(s).replace(/[&<>"']/g, (c) => ({ "&": "&amp;", "<": "&lt;", ">": "&gt;", '"': "&quot;", "'": "&#39;" })[c]);

const PAGE_HEADERS = {
  "Content-Type": "text/html; charset=utf-8",
  "Content-Security-Policy": "default-src 'none'; script-src 'self'; style-src 'self'; img-src " + SITE + "; base-uri 'none'; form-action 'none'; frame-ancestors 'none'",
  "X-Content-Type-Options": "nosniff",
  "Referrer-Policy": "no-referrer",
  "Cache-Control": "no-store",
  "X-Robots-Tag": "noindex",
};

// The texts come from i18n.json and go in as they are (test.mjs checks they hold no HTML); anything else is escaped.
export function joinPage(code, state = "open", lang = "en") {
  const t = (key, v) => tr(lang, key, v);
  const site = `<a href="${SITE}/${lang === "en" ? "" : lang + "/"}">battlelab.games</a>`;
  const noGame = `<p class="small">${t("pNoGame")} ${site}</p>`;
  const page = (title, body) => `<!doctype html>
<html lang="${lang === "zh" ? "zh-Hans" : lang === "zh-tw" ? "zh-Hant" : lang === "pt-br" ? "pt-BR" : lang}"><head><meta charset="utf-8"><meta name="viewport" content="width=device-width, initial-scale=1">
<title>${title}</title><link rel="stylesheet" href="/join.css"></head>
<body><main>${body}</main></body></html>`;
  if (!code)
    return page(t("pNotCode"), `<h1>${t("pNotCodeH")}</h1>
<p class="small">${t("pNotCodeP", { site })}</p>`);
  if (state !== "open")
    return page(t("pEnded"), `<h1>${t("pEnded")}</h1>
<p class="small">${t(state === "ended" ? "pOld" : "pChanged")} ${t("pAskHost")}</p>
${noGame}`);
  const c = esc(code);
  return page(t("pTitle", { code: c }), `<h1>${t("pJoining")}</h1>
<p class="code" id="code">${c}</p>
<p><a class="btn" id="open" href="battlelab://join/${c}" data-code="${c}">${t("pOpen")}</a></p>
<p class="small">${t("pAllow")}</p>
<p class="note" id="help" hidden><strong>${t("pNothing")}</strong> ${t("pHelp")}</p>
<h2>${t("pDidnt")}</h2>
<p class="small">${t("pSteps")} <button id="copy" type="button">${t("pCopy")}</button> <span id="copied" class="small" data-ok="${t("pCopied")}" data-fail="${t("pCopyFail")}"></span></p>
${noGame}<script src="/join.js"></script>`);
}

// The page's style and script are public/join.css and public/join.js: static assets, served without running the
// Worker, so fetching them costs none of the free plan's daily requests.

export default {
  async scheduled(event, env, ctx) {
    ctx.waitUntil(expireCards(env));
  },
  async fetch(request, env, ctx) {
    const url = new URL(request.url);
    if (url.pathname === "/interactions") {
      if (request.method !== "POST") return new Response("Method not allowed", { status: 405 });
      const pre = precheck(request);
      if (pre === "sig") return new Response("Bad signature", { status: 401 });
      if (pre === "big") return new Response("Too large", { status: 413 });
      const bytes = await readCapped(request);
      if (!bytes) return new Response("Too large", { status: 413 });
      if (!(await verified(request, bytes, env.DISCORD_PUBLIC_KEY))) return new Response("Bad signature", { status: 401 });
      let i;
      try { i = JSON.parse(new TextDecoder("utf-8", { fatal: true }).decode(bytes)); } catch { return new Response("Bad request", { status: 400 }); }
      if (!i || typeof i !== "object" || Array.isArray(i)) return new Response("Bad request", { status: 400 });
      // A signed body of an unexpected shape gets a 400, never an uncaught exception.
      try {
        const found = cardFor(i);
        const links = found ? await joinLinks(found.codes, env) : null;
        const c = found && cardFor(i, links);
        if (c && env.DISCORD_BOT_TOKEN) {
          // Only cards Rally Point posts itself cost KV writes and Discord requests; a reply card costs neither.
          const wait = await cardWait(userId(i), (ctx && ctx.rateStore) || RATE_STORE);
          if (wait > 0)
            return reply(tr(pickLang(i.locale), "tooFast", { min: Math.ceil(wait / 60) }), { flags: EPHEMERAL });
        }
        if (c) {
          const posted = await postCard(i, c, env, fetch, Date.now(),
            { waitUntil: ctx && ctx.waitUntil ? (p) => ctx.waitUntil(p) : null });
          if (posted) return posted;
        }
        return handleInteraction(i, links);
      } catch (e) {
        console.log(`rallypoint: request not understood (${e && e.name})`);
        return new Response("Bad request", { status: 400 });
      }
    }
    if (request.method !== "GET" && request.method !== "HEAD") return new Response("Method not allowed", { status: 405 });
    if (url.pathname === "/" || url.pathname === "") return Response.redirect(SITE + "/", 302);
    let raw = url.pathname.replace(/^\/(join\/)?/, "").replace(/\/$/, "");
    try { raw = decodeURIComponent(raw); } catch { raw = ""; }
    const code = parseCode(raw);
    const state = code ? await linkState(code, url.searchParams, env) : "open";
    const status = !code ? 404 : state === "open" ? 200 : 410;
    return new Response(joinPage(code, state, pageLang(request.headers.get("Accept-Language"))), { status, headers: PAGE_HEADERS });
  },
};
