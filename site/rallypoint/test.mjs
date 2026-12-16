// Offline checks for the Discord Worker: code parsing, code spotting, command replies, signature check, join page.
import assert from "node:assert/strict";
import worker, { parseCode, findCodes, handleInteraction, joinPage, cardFor, postCard, expireCards, cardKey, expireMinutes,
  joinLinks, linkState, TOKEN_REJECTED, noteTtl, pickLang, pageLang, tr, cacheStore, cardWait, CARD_GAP_S, CARD_LIMIT,
  CARD_WINDOW_S } from "./src/index.js";
import TEXTS from "./src/i18n.json" with { type: "json" };

assert.equal(parseCode("abcd-efgh-jkmn"), "ABCD-EFGH-JKMN");
assert.equal(parseCode("ABCD EFGH JKMN"), "ABCD-EFGH-JKMN");
assert.equal(parseCode("OILx-0000-1111"), "011X-0000-1111");
assert.equal(parseCode("ABCD-EFGH-JKMU"), null, "U is no code character");
assert.equal(parseCode("ABCD-EFGH"), null, "Friend Code is not a Room Code");
assert.equal(parseCode("ABCD-EFGH-JKMNP"), null);
assert.equal(parseCode(""), null);

assert.deepEqual(findCodes("join me 7K3Q-X9TA-22MP gl"), ["7K3Q-X9TA-22MP"]);
assert.deepEqual(findCodes("relationship construction ABCDEFGHJKMN"), [], "plain words / no digit");
assert.deepEqual(findCodes("code: 7k3qx9ta22mp"), ["7K3Q-X9TA-22MP"]);
assert.deepEqual(findCodes("friend code ABCD-EFGH only"), []);
assert.deepEqual(findCodes("a 1111-2222-3333 b 1111-2222-3333 c 4444-5555-6666"), ["1111-2222-3333", "4444-5555-6666"]);
assert.deepEqual(findCodes("x-1111-2222-3333-y"), [], "part of a longer dashed run");

const body = async (r) => JSON.parse(await r.text());
let r = await body(handleInteraction({ type: 1 }));
assert.deepEqual(r, { type: 1 });

r = await body(handleInteraction({ type: 2, member: { user: { id: "42" } }, data: { name: "host", options: [{ name: "code", value: "7k3q x9ta 22mp" }] } }));
// card: container (17) > [section (9) with text (10) + thumbnail (11), separator (14), action row (1), note (10)]
const parts = (d) => d.components[0].components;
const buttons = (d) => parts(d).find((c) => c.type === 1).components;
const text = (d) => parts(d)[0].components[0].content;
assert.equal(r.type, 4);
assert.equal(r.data.flags, 1 << 15, "components v2, public (no ephemeral bit)");
assert.equal(r.data.content, undefined, "v2 messages carry no content");
assert.equal(r.data.components[0].type, 17);
assert.equal(r.data.components[0].accent_color, 0xc4210f);
assert.match(text(r.data), /^## Battle Lab game open\nHost: <@42>\nRoom Code: `7K3Q-X9TA-22MP`$/);
assert.equal(parts(r.data)[0].accessory.media.url, "https://join.battlelab.games/rallypoint-256.png");
assert.equal(buttons(r.data)[0].url, "https://join.battlelab.games/7K3Q-X9TA-22MP");
assert.equal(buttons(r.data)[0].style, 5);
assert.equal(buttons(r.data)[0].emoji.name, "rallypointemoji");
assert.deepEqual(r.data.allowed_mentions, { parse: [] });

r = await body(handleInteraction({ type: 2, data: { name: "host", options: [{ name: "code", value: "nope" }] } }));
assert.equal(r.data.flags, 64);

r = await body(handleInteraction({ type: 2, guild_id: "1", data: { name: "Join button", target_id: "9",
  resolved: { messages: { 9: { id: "9", channel_id: "5", author: { id: "77" }, content: "hosting 1111-2222-3333 and 4444-5555-6666" } } } } }));
assert.match(text(r.data), /Posted by <@77>/);
assert.match(text(r.data), /discord\.com\/channels\/1\/5\/9/);
assert.equal(buttons(r.data).length, 2);
assert.equal(buttons(r.data)[1].label, "Join 4444-5555-6666");

r = await body(handleInteraction({ type: 2, data: { name: "Join button", target_id: "9", resolved: { messages: { 9: { content: "hi" } } } } }));
assert.equal(r.data.flags, 64);

// ---- cards as Rally Point's own messages + expiry ----
// A fake KV (sorted list, metadata) and a fake Discord that records each call.
function fakeKV() {
  const m = new Map();
  return {
    m,
    async put(k, v, o) { m.set(k, { v, meta: o && o.metadata, ttl: o && o.expirationTtl }); },
    async delete(k) { m.delete(k); },
    async list({ prefix, limit }) {
      const keys = [...m.keys()].filter((k) => k.startsWith(prefix)).sort().slice(0, limit)
        .map((name) => ({ name, metadata: m.get(name).meta }));
      return { keys, list_complete: true };
    },
  };
}
function fakeDiscord(status = 200, id = "555") {
  const calls = [];
  const f = async (url, init) => {
    calls.push({ url, method: init.method, auth: init.headers.Authorization, body: init.body && JSON.parse(init.body) });
    const st = typeof status === "function" ? status(calls.length) : status;
    return new Response(JSON.stringify({ id }), { status: st });
  };
  f.calls = calls;
  return f;
}
const hostI = { type: 2, channel_id: "c1", member: { user: { id: "42" } }, data: { name: "host", options: [{ name: "code", value: "7K3Q-X9TA-22MP" }] } };
const T0 = 1796000000000;
let kv = fakeKV(), dc = fakeDiscord();
let env = { DISCORD_BOT_TOKEN: "tok", CARDS: kv, CARD_EXPIRE_MIN: "60" };
let posted = await postCard(hostI, cardFor(hostI), env, dc, T0);
r = await body(posted);
assert.equal(r.data.flags, 64, "the command's own reply is only for the caller");
assert.match(r.data.content, /^Posted\. The Room Code and Join button come off after 60 minutes\.$/);
assert.equal(dc.calls.length, 1);
assert.equal(dc.calls[0].method, "POST");
assert.equal(dc.calls[0].url, "https://discord.com/api/v10/channels/c1/messages");
assert.equal(dc.calls[0].auth, "Bot tok");
assert.equal(dc.calls[0].body.flags, 1 << 15);
assert.deepEqual(dc.calls[0].body.allowed_mentions, { parse: [] });
assert.equal(buttons(dc.calls[0].body)[0].url, "https://join.battlelab.games/7K3Q-X9TA-22MP", "the posted card is the same card");
assert.deepEqual([...kv.m.keys()], [cardKey(T0, "c1", "555")]);
assert.deepEqual(kv.m.get(cardKey(T0, "c1", "555")).meta, { t: "Battle Lab game open", l: ["Host: <@42>"] }, "no Room Code kept");
// KV forgets the note by itself an hour after the expiry.
assert.equal(kv.m.get(cardKey(T0, "c1", "555")).ttl, 60 * 60 + 3600, "expirationTtl = expiry*60 + 3600");
assert.equal(noteTtl({ CARD_EXPIRE_MIN: "2" }), 2 * 60 + 3600, "follows CARD_EXPIRE_MIN");

// Fallbacks: no token, no channel, Discord refuses (no bot user in that server) -> null, the reply carries the card.
assert.equal(await postCard(hostI, cardFor(hostI), { CARDS: fakeKV() }, fakeDiscord(), T0), null);
assert.equal(await postCard({ ...hostI, channel_id: undefined }, cardFor(hostI), env, fakeDiscord(), T0), null);
assert.equal(await postCard(hostI, cardFor(hostI), { DISCORD_BOT_TOKEN: "tok", CARDS: fakeKV() }, fakeDiscord(403), T0), null);
assert.equal(expireMinutes({}), 60);
assert.equal(expireMinutes({ CARD_EXPIRE_MIN: "2" }), 2);
assert.equal(expireMinutes({ CARD_EXPIRE_MIN: "0" }), 60);

// Join button cards keep "Posted by" and the message link, not the codes.
const jbI = { type: 2, guild_id: "1", channel_id: "c2", data: { name: "Join button", target_id: "9",
  resolved: { messages: { 9: { id: "9", channel_id: "5", author: { id: "77" }, content: "hosting 1111-2222-3333" } } } } };
assert.deepEqual(cardFor(jbI).keep, ["Posted by <@77>", "[Their message](https://discord.com/channels/1/5/9)"]);

// Expiry: nothing before 60 min; after, the card is edited (title ended, no code, no button) and forgotten.
dc = fakeDiscord();
let out = await expireCards(env, dc, T0 + 59 * 60000);
assert.deepEqual(out, { edited: 0, dropped: 0, kept: 0 });
assert.equal(dc.calls.length, 0);
await postCard(jbI, cardFor(jbI), env, fakeDiscord(200, "666"), T0 + 30 * 60000);
out = await expireCards(env, dc, T0 + 61 * 60000);
assert.deepEqual(out, { edited: 1, dropped: 0, kept: 0 }, "only the old card");
assert.equal(dc.calls[0].method, "PATCH");
assert.equal(dc.calls[0].url, "https://discord.com/api/v10/channels/c1/messages/555");
const ended = dc.calls[0].body;
assert.equal(ended.flags, 1 << 15);
assert.equal(ended.components[0].accent_color, 0xc4210f);
assert.match(text(ended), /^## Battle Lab game \(ended\)\nHost: <@42>$/, "an ended /host card isn't 'game open (ended)'");
assert.equal(parts(ended).find((c) => c.type === 1), undefined, "no Join button");
assert.doesNotMatch(JSON.stringify(ended), /7K3Q|join\.battlelab\.games\/[0-9A-Z]/, "no Room Code, no join link");
assert.match(JSON.stringify(ended), /Room Code removed after 60 minutes/);
// In every language an ended /host card drops "open" (its "game" title + "ended"); a Join-button card keeps its title.
for (const lang of Object.keys(TEXTS)) {
  const lkv = fakeKV(), ldc = fakeDiscord(), g = lang === "en" ? {} : { g: lang };
  await lkv.put(cardKey(T0, "c1", "1"), "", { metadata: { t: TEXTS[lang].gameOpen, l: ["Host: <@42>"], ...g } });
  await lkv.put(cardKey(T0 + 1, "c1", "2"), "", { metadata: { t: "Custom title", l: [], ...g } });
  await expireCards({ ...env, CARDS: lkv }, ldc, T0 + 61 * 60000);
  const want = TEXTS[lang].ended.replace("{title}", TEXTS[lang].game);
  assert.equal(text(ldc.calls[0].body).split("\n")[0], `## ${want}`, `${lang}: ended /host card title`);
  assert.equal(text(ldc.calls[1].body).split("\n")[0], `## ${TEXTS[lang].ended.replace("{title}", "Custom title")}`, `${lang}: other title kept`);
}
assert.equal(kv.m.size, 1, "edited card forgotten, the newer one kept");
// The newer card: Discord rate limit -> kept for the next run; then a deleted message (404) -> forgotten.
out = await expireCards(env, fakeDiscord(429), T0 + 95 * 60000);
assert.deepEqual(out, { edited: 0, dropped: 0, kept: 1 });
assert.equal(kv.m.size, 1);
// A reset bot token (401): the card is kept, and the log says what to do.
{
  const logs = [], log = console.log;
  console.log = (m) => logs.push(String(m));
  try {
    out = await expireCards(env, fakeDiscord(401), T0 + 95 * 60000);
    assert.equal(await postCard(hostI, cardFor(hostI), env, fakeDiscord(401), T0), null, "401: card falls back to the reply");
  } finally { console.log = log; }
  assert.deepEqual(out, { edited: 0, dropped: 0, kept: 1 });
  assert.equal(kv.m.size, 1);
  assert.equal(logs.filter((m) => m.startsWith(TOKEN_REJECTED)).length, 2, "both paths name the token: " + logs.join(" | "));
  assert.match(TOKEN_REJECTED, /wrangler secret put DISCORD_BOT_TOKEN/);
}
out = await expireCards(env, fakeDiscord(404), T0 + 95 * 60000);
assert.deepEqual(out, { edited: 0, dropped: 1, kept: 0 });
assert.equal(kv.m.size, 0);
dc = fakeDiscord();
await expireCards(env, dc, T0);
assert.equal(dc.calls.length, 0, "no cards, no calls");

// A card Discord refuses to edit for good (400: e.g. its thread was archived) is forgotten and the next card still
// ends in the same run; a Discord error (500) or a failed request keeps the rest for the next run.
{
  const kv2 = fakeKV(), env2 = { DISCORD_BOT_TOKEN: "tok", CARDS: kv2, CARD_EXPIRE_MIN: "60" };
  await postCard(hostI, cardFor(hostI), env2, fakeDiscord(200, "801"), T0);
  await postCard(hostI, cardFor(hostI), env2, fakeDiscord(200, "802"), T0 + 60000);
  const logs = [], log = console.log;
  console.log = (m) => logs.push(String(m));
  let d;
  try {
    d = fakeDiscord((n) => (n === 1 ? 400 : 200));
    out = await expireCards(env2, d, T0 + 62 * 60000);
  } finally { console.log = log; }
  assert.deepEqual(out, { edited: 1, dropped: 1, kept: 0 }, "the stuck card no longer holds up the next one");
  assert.deepEqual(d.calls.map((c) => c.url.split("/").pop()), ["801", "802"]);
  assert.equal(kv2.m.size, 0, "both forgotten");
  assert.ok(logs.some((m) => /refused \(400\), forgotten/.test(m)), "the refusal is logged: " + logs.join(" | "));
  await postCard(hostI, cardFor(hostI), env2, fakeDiscord(200, "803"), T0);
  await postCard(hostI, cardFor(hostI), env2, fakeDiscord(200, "804"), T0 + 60000);
  d = fakeDiscord(500);
  out = await expireCards(env2, d, T0 + 62 * 60000);
  assert.deepEqual(out, { edited: 0, dropped: 0, kept: 1 }, "500: the run stops, both kept");
  assert.equal(d.calls.length, 1);
  assert.equal(kv2.m.size, 2);
  out = await expireCards(env2, async () => { throw new Error("network"); }, T0 + 62 * 60000);
  assert.deepEqual(out, { edited: 0, dropped: 0, kept: 1 }, "network failure: both kept");
  assert.equal(kv2.m.size, 2);
}

// signature: unsigned POST refused; signed with a fresh key accepted
let res = await worker.fetch(new Request("https://join.battlelab.games/interactions", { method: "POST", body: "{\"type\":1}" }), { DISCORD_PUBLIC_KEY: "00".repeat(32) });
assert.equal(res.status, 401);
const kp = await crypto.subtle.generateKey({ name: "Ed25519" }, true, ["sign", "verify"]);
const pub = Buffer.from(await crypto.subtle.exportKey("raw", kp.publicKey)).toString("hex");
const ts = String(Math.floor(Date.now() / 1000)), payload = "{\"type\":1}";
const sig = Buffer.from(await crypto.subtle.sign("Ed25519", kp.privateKey, new TextEncoder().encode(ts + payload))).toString("hex");
const signed = (p) => new Request("https://join.battlelab.games/interactions", { method: "POST", body: p, headers: { "X-Signature-Ed25519": sig, "X-Signature-Timestamp": ts } });
res = await worker.fetch(signed(payload), { DISCORD_PUBLIC_KEY: pub });
assert.equal(res.status, 200);
assert.deepEqual(await res.json(), { type: 1 });
res = await worker.fetch(signed("{\"type\":2}"), { DISCORD_PUBLIC_KEY: pub });
assert.equal(res.status, 401, "body changed after signing");
// A correctly signed request from 10 minutes ago (a replay) is refused; one 4 minutes old still passes.
for (const [age, want] of [[600, 401], [240, 200]]) {
  const t = String(Number(ts) - age);
  const s = Buffer.from(await crypto.subtle.sign("Ed25519", kp.privateKey, new TextEncoder().encode(t + payload))).toString("hex");
  res = await worker.fetch(new Request("https://join.battlelab.games/interactions", { method: "POST", body: payload,
    headers: { "X-Signature-Ed25519": s, "X-Signature-Timestamp": t } }), { DISCORD_PUBLIC_KEY: pub });
  assert.equal(res.status, want, `signed ${age} s ago`);
}
// Through the Worker: a signed /host with the bot token posts (global fetch stubbed) and answers "Posted"; without
// the token the card is the reply, as before.
const signAny = async (p) => new Request("https://join.battlelab.games/interactions", { method: "POST", body: p, headers: {
  "X-Signature-Ed25519": Buffer.from(await crypto.subtle.sign("Ed25519", kp.privateKey, new TextEncoder().encode(ts + p))).toString("hex"),
  "X-Signature-Timestamp": ts } });
const realFetch = globalThis.fetch;
dc = fakeDiscord();
globalThis.fetch = dc;
kv = fakeKV();
res = await worker.fetch(await signAny(JSON.stringify(hostI)), { DISCORD_PUBLIC_KEY: pub, DISCORD_BOT_TOKEN: "tok", CARDS: kv });
globalThis.fetch = realFetch;
r = await res.json();
assert.equal(r.data.flags, 64);
assert.equal(dc.calls.length, 1);
assert.equal(kv.m.size, 1);
res = await worker.fetch(await signAny(JSON.stringify(hostI)), { DISCORD_PUBLIC_KEY: pub });
r = await res.json();
assert.equal(r.data.flags, 1 << 15, "no token: the card is the reply");

// pages
res = await worker.fetch(new Request("https://join.battlelab.games/7k3q-x9ta-22mp"), {});
assert.equal(res.status, 200);
let html = await res.text();
assert.match(html, /href="battlelab:\/\/join\/7K3Q-X9TA-22MP"/);
res = await worker.fetch(new Request("https://join.battlelab.games/%3Cscript%3E"), {});
assert.equal(res.status, 404);
assert.doesNotMatch(await res.text(), /<script>/);
res = await worker.fetch(new Request("https://join.battlelab.games/%E0%A4%A"), {});
assert.equal(res.status, 404, "bad escape");
res = await worker.fetch(new Request("https://join.battlelab.games/"), {});
assert.equal(res.status, 302);
assert.match(joinPage(null), /isn't a Room Code/);
// Every join page (open, ended, changed, no code) carries the headers that keep it from being framed, scripted from
// elsewhere, cached or indexed. The page's own script and style must be allowed.
{
  const henv = { DISCORD_BOT_TOKEN: "tok", CARD_EXPIRE_MIN: "60" }, HC = "7K3Q-X9TA-22MP";
  const open = (await joinLinks([HC], henv, Date.now()))[HC];
  const ended = (await joinLinks([HC], henv, Date.now() - 61 * 60000))[HC];
  const changed = open.slice(0, -22) + "A".repeat(22);
  for (const [what, url, want] of [["open", open, 200], ["ended", ended, 410], ["changed", changed, 410],
    ["no code", "https://join.battlelab.games/nope", 404]]) {
    res = await worker.fetch(new Request(url), henv);
    assert.equal(res.status, want, `${what} page`);
    const h = (n) => res.headers.get(n);
    assert.equal(h("Content-Type"), "text/html; charset=utf-8", `${what} page: type`);
    const csp = Object.fromEntries(h("Content-Security-Policy").split(";").map((d) => d.trim().split(/ +/)).map(([k, ...v]) => [k, v.join(" ")]));
    assert.deepEqual(csp, { "default-src": "'none'", "script-src": "'self'", "style-src": "'self'", "img-src": "https://battlelab.games",
      "base-uri": "'none'", "form-action": "'none'", "frame-ancestors": "'none'" }, `${what} page: Content-Security-Policy`);
    assert.equal(h("X-Content-Type-Options"), "nosniff", `${what} page`);
    assert.equal(h("Referrer-Policy"), "no-referrer", `${what} page: the Room Code never leaves in a Referer`);
    assert.equal(h("Cache-Control"), "no-store", `${what} page`);
    assert.equal(h("X-Robots-Tag"), "noindex", `${what} page`);
    const page = await res.text();
    assert.doesNotMatch(page, /<script(?![^>]*\ssrc="\/join\.js")|<style|\son[a-z]+=|\sstyle=/i, `${what} page: nothing inline, the policy would block it`);
  }
}
// The menu path the game really has: Multiplayer opens the Friends hub with Join with Room Code.
assert.match(joinPage("ABCD-EFGH-JKMN"), /Multiplayer, then Join with Room Code/);
assert.doesNotMatch(joinPage("ABCD-EFGH-JKMN"), /Online,/);
// ---- signed Join links, KV failures ----
const lenv = { DISCORD_BOT_TOKEN: "tok", CARD_EXPIRE_MIN: "60" };
const C = "7K3Q-X9TA-22MP";
const links = await joinLinks([C], lenv, T0);
assert.match(links[C], /^https:\/\/join\.battlelab\.games\/7K3Q-X9TA-22MP\?t=1796000000&s=[A-Za-z0-9_-]{22}$/);
assert.equal(await joinLinks([C], {}, T0), null, "no key: plain links");
const q = (u) => new URL(u).searchParams;
assert.equal(await linkState(C, q(links[C]), lenv, T0 + 59 * 60000), "open", "fresh link accepted");
assert.equal(await linkState(C, q(links[C]), lenv, T0 + 61 * 60000), "ended", "old link refused");
assert.equal(await linkState(C, q(`${C}?x=1`.replace(/^/, "https://join.battlelab.games/")), lenv, T0), "ended", "no time (posted before the change)");
const edited = links[C].replace("t=1796000000", "t=1796003000");
assert.equal(await linkState(C, q(edited), lenv, T0 + 61 * 60000), "bad", "edited time refused");
assert.equal(await linkState("1111-2222-3333", q(links[C]), lenv, T0), "bad", "signature of another code");
assert.equal(await linkState(C, q(links[C]), { ...lenv, DISCORD_BOT_TOKEN: "new" }, T0), "bad", "other key");
assert.equal(await linkState(C, q(links[C]), { LINK_SECRET: "x", ...lenv }, T0), "bad", "LINK_SECRET wins over the token");
const future = await joinLinks([C], lenv, T0 + 3600000);
assert.equal(await linkState(C, q(future[C]), lenv, T0), "bad", "signed but far in the future");
assert.equal(await linkState(C, q("https://join.battlelab.games/x?t=abc&s=zz"), lenv, T0), "bad", "malformed");
assert.equal(await linkState(C, q("https://join.battlelab.games/x"), {}, T0), "open", "no key: any link opens");
// The page, through the Worker (real clock): fresh opens, timeless is "ended" (410), edited is refused.
const now = Date.now();
const live = (await joinLinks([C], lenv, now))[C];
res = await worker.fetch(new Request(live), lenv);
assert.equal(res.status, 200);
assert.match(await res.text(), /href="battlelab:\/\/join\/7K3Q-X9TA-22MP"/);
res = await worker.fetch(new Request("https://join.battlelab.games/7K3Q-X9TA-22MP"), lenv);
assert.equal(res.status, 410);
html = await res.text();
assert.match(html, /This game has ended/);
assert.doesNotMatch(html, /battlelab:\/\/|7K3Q/, "no code, no open link on the ended page");
res = await worker.fetch(new Request((await joinLinks([C], lenv, now - 61 * 60000))[C]), lenv);
assert.equal(res.status, 410, "an hour-old button");
res = await worker.fetch(new Request(live.slice(0, -1) + (live.endsWith("A") ? "B" : "A")), lenv);
assert.equal(res.status, 410);
assert.match(await res.text(), /has been changed/);
// Cards carry the signed link: the reply card and the posted card.
r = await body(handleInteraction(hostI, links));
assert.equal(buttons(r.data)[0].url, links[C]);
dc = fakeDiscord();
await postCard(hostI, cardFor(hostI, links), { ...lenv, CARDS: fakeKV() }, dc, T0);
assert.equal(buttons(dc.calls[0].body)[0].url, links[C]);
// Through the Worker with a token: the posted card's button is signed with the post time.
dc = fakeDiscord();
globalThis.fetch = dc;
res = await worker.fetch(await signAny(JSON.stringify(hostI)), { DISCORD_PUBLIC_KEY: pub, DISCORD_BOT_TOKEN: "tok", CARDS: fakeKV() },
  { rateStore: cacheStore(null, new Map()) });
globalThis.fetch = realFetch;
assert.equal(await linkState(C, q(buttons(dc.calls[0].body)[0].url), lenv), "open");

// One member can't use up the free plan: a card per CARD_GAP_S, CARD_LIMIT an hour.
{
  const st = cacheStore(null, new Map());
  assert.equal(await cardWait("7", st, T0), 0, "first card");
  assert.equal(await cardWait("7", st, T0 + 1000), CARD_GAP_S - 1, "too soon after the first");
  assert.equal(await cardWait("8", st, T0 + 1000), 0, "another member isn't held up");
  assert.equal(await cardWait("", st, T0 + 1000), 0, "no user id: not limited");
  let t = T0;
  for (let k = 1; k < CARD_LIMIT; k++) { t += CARD_GAP_S * 1000; assert.equal(await cardWait("7", st, t), 0, `card ${k + 1}`); }
  const w = await cardWait("7", st, t + CARD_GAP_S * 1000);
  assert.ok(w > CARD_GAP_S && w <= CARD_WINDOW_S, `over the hourly limit: ${w} s`);
  assert.equal(await cardWait("7", st, T0 + CARD_WINDOW_S * 1000 + 1), 0, "the oldest card left the hour");
  // A refused try isn't counted.
  const st2 = cacheStore(null, new Map());
  await cardWait("9", st2, T0);
  for (let k = 1; k < 20; k++) await cardWait("9", st2, T0 + k * 1000);
  assert.equal(await cardWait("9", st2, T0 + CARD_GAP_S * 1000), 0, "spamming during the gap doesn't extend it");
  // The Cache API copy is read back (a new Worker instance in the same data centre).
  const fakeCache = { m: new Map(), async match(u) { const v = this.m.get(u); return v ? new Response(v) : undefined; },
    async put(u, resp) { this.m.set(u, await resp.text()); } };
  await cardWait("10", cacheStore(fakeCache, new Map()), T0);
  assert.equal(await cardWait("10", cacheStore(fakeCache, new Map()), T0 + 1000), CARD_GAP_S - 1, "remembered through the cache");
  // Memory forgets a member an hour after their newest card.
  const mem = new Map();
  await cardWait("12", cacheStore(null, mem), T0);
  await cardWait("13", cacheStore(null, mem), T0 + CARD_WINDOW_S * 1000 + 1);
  assert.deepEqual([...mem.keys()], ["13"], "an hour-old member is forgotten");
  const brokenCache ={ async match() { throw new Error("down"); }, async put() { throw new Error("down"); } };
  assert.equal(await cardWait("11", cacheStore(brokenCache, new Map()), T0), 0, "a broken cache never refuses a card");
  // Through the Worker: the second /host within the gap gets the private "wait" reply and posts nothing.
  const rs = { rateStore: cacheStore(null, new Map()) };
  dc = fakeDiscord();
  globalThis.fetch = dc;
  const benv = { DISCORD_PUBLIC_KEY: pub, DISCORD_BOT_TOKEN: "tok", CARDS: fakeKV() };
  await worker.fetch(await signAny(JSON.stringify(hostI)), benv, rs);
  res = await worker.fetch(await signAny(JSON.stringify({ ...hostI, locale: "de" })), benv, rs);
  globalThis.fetch = realFetch;
  r = await res.json();
  assert.equal(dc.calls.length, 1, "the second card isn't posted");
  assert.equal(r.data.flags, 64, "only the caller sees it");
  assert.equal(r.data.content, tr("de", "tooFast", { min: 1 }));
  // Without the bot token the card is the reply (no KV write, no Discord request): not limited.
  for (let k = 0; k < 3; k++) {
    res = await worker.fetch(await signAny(JSON.stringify(hostI)), { DISCORD_PUBLIC_KEY: pub }, rs);
    assert.equal((await res.json()).data.flags, 1 << 15, "reply card, not limited");
  }
}

// The join page's style and script are static assets (no Worker run); the page links them.
{
  const fs = await import("node:fs");
  for (const f of ["join.css", "join.js"]) {
    assert.ok(fs.readFileSync(new URL(`./public/${f}`, import.meta.url), "utf8").length > 200, `public/${f}`);
    assert.ok(joinPage("ABCD-EFGH-JKMN").includes(`"/${f}"`), `the page links /${f}`);
  }
  assert.match(fs.readFileSync(new URL("./public/join.js", import.meta.url), "utf8"), /getElementById\("open"\)/);
  assert.match(fs.readFileSync(new URL("./wrangler.jsonc", import.meta.url), "utf8"), /"assets": \{ "directory": "\.\/public" \}/);
}

// KV put fails (daily write quota): posted, and the reply says honestly that the code stays.
const kvFull = { ...fakeKV(), async put() { throw new Error("KV put() limit exceeded for the day"); } };
r = await body(await postCard(hostI, cardFor(hostI, links), { ...lenv, CARDS: kvFull }, fakeDiscord(), T0));
assert.equal(r.data.flags, 64);
assert.match(r.data.content, /^Posted, but Rally Point couldn't note the card down, so the Room Code stays on it\. When your game is over, a moderator can delete the card\. The Join button stops working after 60 minutes\.$/);
r = await body(await postCard(hostI, cardFor(hostI), { DISCORD_BOT_TOKEN: "tok" }, fakeDiscord(), T0));
assert.match(r.data.content, /^Posted, but/, "no KV binding: same honest reply");

// KV delete fails: the card is still edited and the next card still gets its turn (no stall).
kv = fakeKV();
const delEnv = { ...lenv, CARDS: kv };
await postCard(hostI, cardFor(hostI), delEnv, fakeDiscord(200, "701"), T0);
await postCard(hostI, cardFor(hostI), delEnv, fakeDiscord(200, "702"), T0 + 1000);
kv.delete = async () => { throw new Error("KV delete() limit exceeded for the day"); };
dc = fakeDiscord();
out = await expireCards(delEnv, dc, T0 + 61 * 60000);
assert.deepEqual(out, { edited: 2, dropped: 0, kept: 0 }, "both cards edited despite the failed deletes");
assert.deepEqual(dc.calls.map((c) => c.url.split("/").pop()), ["701", "702"]);

// ---- refused before the body is read ----
// A body that records whether anyone read it.
function watchedBody(text) {
  const st = { read: false };
  const stream = new ReadableStream({ pull(c) { st.read = true; c.enqueue(new TextEncoder().encode(text)); c.close(); } }, { highWaterMark: 0 });
  return { st, stream };
}
const goodSig = "ab".repeat(64);
const tries = [
  ["no headers", {}, 401],
  ["no timestamp", { "X-Signature-Ed25519": goodSig }, 401],
  ["short signature", { "X-Signature-Ed25519": "abc", "X-Signature-Timestamp": ts }, 401],
  ["letters in the timestamp", { "X-Signature-Ed25519": goodSig, "X-Signature-Timestamp": "12x4" }, 401],
  ["timestamp 1", { "X-Signature-Ed25519": goodSig, "X-Signature-Timestamp": "1" }, 401],
  ["timestamp 6 minutes old", { "X-Signature-Ed25519": goodSig, "X-Signature-Timestamp": String(Number(ts) - 360) }, 401],
  ["timestamp 6 minutes ahead", { "X-Signature-Ed25519": goodSig, "X-Signature-Timestamp": String(Number(ts) + 360) }, 401],
  ["oversized", { "X-Signature-Ed25519": goodSig, "X-Signature-Timestamp": ts, "Content-Length": String(64 * 1024 + 1) }, 413],
  ["bad length", { "X-Signature-Ed25519": goodSig, "X-Signature-Timestamp": ts, "Content-Length": "-5" }, 413],
];
for (const [what, headers, want] of tries) {
  const w = watchedBody("{\"type\":1}");
  const req = new Request("https://join.battlelab.games/interactions", { method: "POST", body: w.stream, duplex: "half", headers });
  res = await worker.fetch(req, { DISCORD_PUBLIC_KEY: pub });
  assert.equal(res.status, want, what);
  assert.equal(w.st.read, false, `${what}: body not read`);
}
// No Content-Length but more than 64 KB arrives: refused once the cap is passed.
{
  let sent = 0;
  const chunk = new Uint8Array(16 * 1024);
  const stream = new ReadableStream({ pull(c) { if (sent >= 10) { c.close(); return; } sent++; c.enqueue(chunk); } });
  const req = new Request("https://join.battlelab.games/interactions", { method: "POST", body: stream, duplex: "half",
    headers: { "X-Signature-Ed25519": goodSig, "X-Signature-Timestamp": ts } });
  res = await worker.fetch(req, { DISCORD_PUBLIC_KEY: pub });
  assert.equal(res.status, 413, "streamed body over the cap");
  assert.ok(sent < 10, "stopped reading at the cap");
}
// A valid signed PING still answers (also streamed, with no Content-Length).
{
  const w = watchedBody(payload);
  res = await worker.fetch(new Request("https://join.battlelab.games/interactions", { method: "POST", body: w.stream, duplex: "half",
    headers: { "X-Signature-Ed25519": sig, "X-Signature-Timestamp": ts } }), { DISCORD_PUBLIC_KEY: pub });
  assert.equal(res.status, 200);
  assert.deepEqual(await res.json(), { type: 1 });
  assert.equal(w.st.read, true, "the probe does see a read");
}
// Signed, but not UTF-8 / not JSON: 400.
{
  const bsig = Buffer.from(await crypto.subtle.sign("Ed25519", kp.privateKey, Buffer.concat([Buffer.from(ts), Buffer.from([0x7b, 0xff, 0x7d])]))).toString("hex");
  res = await worker.fetch(new Request("https://join.battlelab.games/interactions", { method: "POST", body: new Uint8Array([0x7b, 0xff, 0x7d]),
    headers: { "X-Signature-Ed25519": bsig, "X-Signature-Timestamp": ts } }), { DISCORD_PUBLIC_KEY: pub });
  assert.equal(res.status, 400, "signed but not UTF-8");
}

// Signed bodies of an unexpected shape never cause an exception: no JSON object = 400, an
// object with odd fields = the normal "no Room Code" answer, which only the caller sees.
for (const body of ["null", "[]", "42", "\"x\""]) {
  res = await worker.fetch(await signAny(body), { DISCORD_PUBLIC_KEY: pub });
  assert.equal(res.status, 400, `odd body ${body}`);
}
for (const [body, want] of [
  ['{"type":2,"data":{"name":"host","options":{"name":"code"}}}', /^That doesn't look like a Room Code/],
  ['{"type":2,"data":{"name":"host","options":[null,7]}}', /^That doesn't look like a Room Code/],
  ['{"type":2,"data":{"name":"Join button","target_id":"1","resolved":{"messages":{"1":{"content":5}}}}}', /^No Room Code in that message/],
  ['{"type":2,"data":{"name":"Join button","target_id":"1","resolved":{"messages":{"1":null}}}}', /^No Room Code in that message/]]) {
  res = await worker.fetch(await signAny(body), { DISCORD_PUBLIC_KEY: pub });
  assert.equal(res.status, 200, `odd body ${body}`);
  r = await res.json();
  assert.equal(r.data.flags, 64, `odd body ${body}: only the caller sees the answer`);
  assert.match(r.data.content, want, `odd body ${body}`);
}
// Look-alikes and non-strings are no Room Code (long s, dotless i, ligatures; numbers and arrays).
for (const t of ["ſBCD-EFGH-JKMN", "ıBCD-EFGH-JKMN", "ﬅBC-EFGH-JKMN", "ﬆBC-EFGH-JKMN", "ABCD-EFGH-JKMñ"])
  assert.equal(parseCode(t), null, `look-alike ${JSON.stringify(t)}`);
assert.equal(parseCode(123456789012), null, "a number is no Room Code");
assert.equal(parseCode(["ABCD-EFGH-JKMN"]), null, "an array is no Room Code");
assert.equal(parseCode(undefined), null);

// A slow Discord or KV never holds the answer past its budget (Discord gives
// up after 3 seconds and the player would run /host again: two cards).
{
  const pause = (ms) => new Promise((res) => setTimeout(res, ms));
  const later = [];
  const slow = { waitUntil: (p) => later.push(p), postMs: 50, noteMs: 50 };
  const slowDiscord = (ms, id) => { const f = fakeDiscord(200, id); return async (u, init) => { await pause(ms); return f(u, init); }; };
  // Discord slow: the caller hears at once (no second card as the reply), the post and its note finish afterwards.
  let skv = fakeKV(), t = Date.now();
  let rr = await body(await postCard(hostI, cardFor(hostI), { DISCORD_BOT_TOKEN: "tok", CARDS: skv }, slowDiscord(300, "901"), T0, slow));
  assert.ok(Date.now() - t < 250, "slow Discord: answered within the budget, not after the post");
  assert.equal(rr.type, 4);
  assert.equal(rr.data.flags, 64, "slow Discord: the answer is only for the caller");
  assert.match(rr.data.content, /^Discord is slow right now.*Don't post it again yet/, "slow Discord: says wait, not failed");
  assert.equal(later.length, 1, "slow Discord: the post goes on in the background");
  await Promise.all(later);
  assert.deepEqual([...skv.m.keys()], [cardKey(T0, "c1", "901")], "slow Discord: the card is noted down once it is posted");
  // KV slow: the card is up, the answer says so in time, the note is still written.
  later.length = 0;
  const slowKV = fakeKV(), put = slowKV.put;
  slowKV.put = async (...a) => { await pause(300); return put(...a); };
  t = Date.now();
  rr = await body(await postCard(hostI, cardFor(hostI), { DISCORD_BOT_TOKEN: "tok", CARDS: slowKV }, fakeDiscord(200, "902"), T0, slow));
  assert.ok(Date.now() - t < 250, "slow KV: answered within the budget");
  assert.match(rr.data.content, /^Posted\. /, "slow KV: the card is up, said so");
  assert.equal(later.length, 1, "slow KV: the note goes on in the background");
  await Promise.all(later);
  assert.deepEqual([...slowKV.m.keys()], [cardKey(T0, "c1", "902")], "slow KV: the note is written afterwards");
  // Discord slow and then refusing: nothing is noted, nothing throws.
  later.length = 0;
  const refusing = fakeDiscord(500);
  const skv2 = fakeKV();
  rr = await body(await postCard(hostI, cardFor(hostI), { DISCORD_BOT_TOKEN: "tok", CARDS: skv2 },
    async (u, init) => { await pause(100); return refusing(u, init); }, T0, slow));
  assert.match(rr.data.content, /^Discord is slow right now/);
  await Promise.all(later);
  assert.equal(skv2.m.size, 0, "slow then refused: no note");
  // Fast as usual: the budgets change nothing.
  later.length = 0;
  rr = await body(await postCard(hostI, cardFor(hostI), { DISCORD_BOT_TOKEN: "tok", CARDS: fakeKV() }, fakeDiscord(200, "903"), T0, slow));
  assert.match(rr.data.content, /^Posted\. The Room Code/);
  assert.equal(later.length, 0, "fast: nothing left in the background");
}

// ---- languages ----
{
  const holes = (t) => (t.match(/\{\w+\}/g) || []).sort().join();
  const ticks = (t) => (t.match(/`[^`]*`/g) || []).join();
  for (const [lang, t] of Object.entries(TEXTS)) {
    assert.deepEqual(Object.keys(t), Object.keys(TEXTS.en), `${lang}: the same texts as English`);
    for (const [k, v] of Object.entries(t)) {
      assert.equal(holes(v), holes(TEXTS.en[k]), `${lang}.${k}: the same {parts}`);
      assert.equal(ticks(v), ticks(TEXTS.en[k]), `${lang}.${k}: the same code samples`);
      assert.doesNotMatch(v, /[<>"&]/, `${lang}.${k}: no HTML (it goes into the join page as it is)`);
    }
    assert.ok(t.cmdHost.length <= 100 && t.cmdCode.length <= 100 && t.cmdJoin.length <= 32, `${lang}: Discord's length limits`);
    for (const st of ["open", "ended", "bad"]) assert.doesNotMatch(joinPage("ABCD-EFGH-JKMN", st, lang), /undefined|\{\w+\}/);
    assert.doesNotMatch(joinPage(null, "open", lang), /undefined|\{\w+\}/);
  }
  assert.deepEqual(["ru", "zh-CN", "zh-TW", "zh-Hant-HK", "zh-HK", "es-419", "pt-BR", "en-GB", "ja", "constructor", undefined].map(pickLang),
    ["ru", "zh", "zh-tw", "zh-tw", "zh-tw", "es", "pt-br", "en", "en", "en", "en"]);
  assert.equal(pageLang("uk,ru;q=0.9,en;q=0.8"), "ru");
  assert.equal(pageLang("en-US,en;q=0.9,de;q=0.8"), "en", "an English browser that also lists German stays English");
  assert.equal(pageLang("de;q=0.5, fr"), "fr");
  assert.equal(pageLang("ko;q=0"), "en");
  assert.equal(pageLang(null), "en");
  // A Polish player on a Russian server: the card is Russian, the reply only they see is Polish, and the card ends in Russian.
  const i = { ...hostI, locale: "pl", guild_locale: "ru" };
  const lkv = fakeKV(), ldc = fakeDiscord(200, "777"), lenv = { DISCORD_BOT_TOKEN: "tok", CARDS: lkv };
  const rr = await body(await postCard(i, cardFor(i), lenv, ldc, T0));
  assert.equal(rr.data.content, tr("pl", "posted", { min: 60 }));
  assert.equal(buttons(ldc.calls[0].body)[0].label, TEXTS.ru.join);
  await expireCards(lenv, ldc, T0 + 61 * 60000);
  assert.match(text(ldc.calls[1].body), new RegExp(`^## ${TEXTS.ru.game} \\(завершена\\)\nХост: <@42>$`));
  const bad = await body(handleInteraction({ type: 2, locale: "fr", data: { name: "host", options: [] } }));
  assert.equal(bad.data.content, TEXTS.fr.badCode);
  const page = await worker.fetch(new Request("https://join.battlelab.games/ABCD-EFGH-JKMN", { headers: { "Accept-Language": "ru" } }), {});
  const html = await page.text();
  assert.match(html, /<html lang="ru">/);
  assert.match(html, /href="https:\/\/battlelab\.games\/ru\/"/);
}

console.log("discord worker: all checks passed");
