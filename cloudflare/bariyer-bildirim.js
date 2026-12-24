/* =====================================================================================
   BARİYER ALARM — TELEFON BİLDİRİM SUNUCUSU (Cloudflare Worker, ücretsiz plan)  · v2
   Uygulama/panel KAPALIYKEN de telefona bildirim gönderir (standart Web Push).
   Yayın: fabrika-sevkiyat deposundaki «Bariyer bildirim sunucusu» iş akışı (Cloudflare hesabı aynı).
   Gereken bağlantı: «KV» adında KV namespace (iş akışı kendisi kurar). VAPID anahtarları ilk
   çalışmada üretilip KV'de saklanır.
   Uçlar:
     GET  /         -> durum + kayıtlı telefon sayısı
     GET  /vapid    -> açık imza anahtarı
     POST /abone    -> bu telefonu kaydet {sub, cihaz}           (Firebase giriş jetonu)
     POST /sil      -> bu telefonun kaydını sil {endpoint}       (Firebase giriş jetonu)
     POST /gonder   -> tüm kayıtlı telefonlara {b, m, tag}        (Firebase giriş jetonu; alarm kutusu kullanır)
     POST /sina     -> tüm telefonlara deneme bildirimi           (Firebase giriş jetonu)
   Güvenlik: Firebase ID token Google'ın açık anahtarlarıyla doğrulanır (proje bariyer-alarm).
   ===================================================================================== */
const PROJE = "bariyer-alarm";
const IZINLI_SITELER = ["https://xfranerx53.github.io"];
const VAPID_SUB = "https://xfranerx53.github.io/bariyer-alarm/";
/* v2: yalnız bu hesaplar (veritabanı kurallarıyla AYNI: database.rules.json) */
const IZINLI_HESAPLAR = ["ferhatbostan53@gmail.com", "esp@bariyer.com"];

const enc = new TextEncoder();
function b64u(buf) { const b = new Uint8Array(buf); let s = ""; for (let i = 0; i < b.length; i++) s += String.fromCharCode(b[i]); return btoa(s).replace(/\+/g, "-").replace(/\//g, "_").replace(/=+$/, ""); }
function b64uDec(s) { s = String(s).replace(/-/g, "+").replace(/_/g, "/"); while (s.length % 4) s += "="; const t = atob(s), o = new Uint8Array(t.length); for (let i = 0; i < t.length; i++) o[i] = t.charCodeAt(i); return o; }
function birlestir(...p) { const n = p.reduce((a, x) => a + x.length, 0), o = new Uint8Array(n); let i = 0; for (const x of p) { o.set(x, i); i += x.length; } return o; }
async function hmac(anahtar, veri) { const k = await crypto.subtle.importKey("raw", anahtar, { name: "HMAC", hash: "SHA-256" }, false, ["sign"]); return new Uint8Array(await crypto.subtle.sign("HMAC", k, veri)); }
function cors(origin) {
  const ok = IZINLI_SITELER.includes(origin) || /^http:\/\/(localhost|127\.0\.0\.1)(:\d+)?$/.test(origin || "");
  return { "Access-Control-Allow-Origin": ok ? origin : IZINLI_SITELER[0], "Access-Control-Allow-Methods": "GET,POST,OPTIONS", "Access-Control-Allow-Headers": "Authorization,Content-Type", "Access-Control-Max-Age": "86400", "Vary": "Origin" };
}
function cevap(veri, durum, origin) { return new Response(typeof veri === "string" ? veri : JSON.stringify(veri), { status: durum || 200, headers: Object.assign({ "Content-Type": typeof veri === "string" ? "text/plain; charset=utf-8" : "application/json" }, cors(origin)) }); }

/* ---------------- Firebase giriş jetonu ---------------- */
let JWKS = null, JWKS_T = 0;
async function anahtarlar() {
  if (JWKS && Date.now() - JWKS_T < 3600e3) return JWKS;
  const r = await fetch("https://www.googleapis.com/service_accounts/v1/jwk/securetoken@system.gserviceaccount.com");
  if (!r.ok) throw new Error("Google anahtarları alınamadı");
  JWKS = (await r.json()).keys || []; JWKS_T = Date.now(); return JWKS;
}
async function jetonDogrula(jeton) {
  const p = String(jeton || "").split(".");
  if (p.length !== 3) throw new Error("jeton yok");
  const bas = JSON.parse(new TextDecoder().decode(b64uDec(p[0]))), yuk = JSON.parse(new TextDecoder().decode(b64uDec(p[1])));
  if (bas.alg !== "RS256") throw new Error("jeton türü");
  const jwk = (await anahtarlar()).find(k => k.kid === bas.kid);
  if (!jwk) { JWKS = null; throw new Error("jeton anahtarı bulunamadı"); }
  const k = await crypto.subtle.importKey("jwk", { kty: "RSA", n: jwk.n, e: jwk.e, alg: "RS256", ext: true }, { name: "RSASSA-PKCS1-v1_5", hash: "SHA-256" }, false, ["verify"]);
  const ok = await crypto.subtle.verify("RSASSA-PKCS1-v1_5", k, b64uDec(p[2]), enc.encode(p[0] + "." + p[1]));
  const simdi = Math.floor(Date.now() / 1000);
  if (!ok || yuk.aud !== PROJE || yuk.iss !== "https://securetoken.google.com/" + PROJE || !(yuk.exp > simdi) || yuk.iat > simdi + 300 || !yuk.sub) throw new Error("jeton geçersiz");
  if (!IZINLI_HESAPLAR.includes(String(yuk.email || "").toLowerCase())) throw new Error("yetkisiz hesap");
  return yuk.sub;
}

/* ---------------- VAPID ---------------- */
let VAPID = null;
async function vapid(env) {
  if (VAPID) return VAPID;
  let v = await env.KV.get("vapid", "json");
  if (!v) {
    const kp = await crypto.subtle.generateKey({ name: "ECDSA", namedCurve: "P-256" }, true, ["sign", "verify"]);
    v = { jwk: await crypto.subtle.exportKey("jwk", kp.privateKey), pub: b64u(await crypto.subtle.exportKey("raw", kp.publicKey)) };
    await env.KV.put("vapid", JSON.stringify(v));
  }
  VAPID = { pub: v.pub, key: await crypto.subtle.importKey("jwk", v.jwk, { name: "ECDSA", namedCurve: "P-256" }, false, ["sign"]) };
  return VAPID;
}
async function vapidBaslik(env, endpoint) {
  const V = await vapid(env), u = new URL(endpoint);
  const bas = b64u(enc.encode(JSON.stringify({ typ: "JWT", alg: "ES256" })));
  const yuk = b64u(enc.encode(JSON.stringify({ aud: u.protocol + "//" + u.host, exp: Math.floor(Date.now() / 1000) + 12 * 3600, sub: VAPID_SUB })));
  const imza = await crypto.subtle.sign({ name: "ECDSA", hash: "SHA-256" }, V.key, enc.encode(bas + "." + yuk));
  return "vapid t=" + bas + "." + yuk + "." + b64u(imza) + ", k=" + V.pub;
}

/* ---------------- Web Push şifreleme (RFC 8291, aes128gcm) ---------------- */
async function sifrele(sub, metin) {
  const uaPub = b64uDec(sub.keys.p256dh), auth = b64uDec(sub.keys.auth);
  const kp = await crypto.subtle.generateKey({ name: "ECDH", namedCurve: "P-256" }, true, ["deriveBits"]);
  const asPriv = kp.privateKey, asPub = new Uint8Array(await crypto.subtle.exportKey("raw", kp.publicKey));
  const uaKey = await crypto.subtle.importKey("raw", uaPub, { name: "ECDH", namedCurve: "P-256" }, false, []);
  const ecdh = new Uint8Array(await crypto.subtle.deriveBits({ name: "ECDH", public: uaKey }, asPriv, 256));
  const salt = crypto.getRandomValues(new Uint8Array(16));
  const prkKey = await hmac(auth, ecdh);
  const ikm = await hmac(prkKey, birlestir(enc.encode("WebPush: info\0"), uaPub, asPub, new Uint8Array([1])));
  const prk = await hmac(salt, ikm);
  const cek = (await hmac(prk, birlestir(enc.encode("Content-Encoding: aes128gcm\0"), new Uint8Array([1])))).slice(0, 16);
  const nonce = (await hmac(prk, birlestir(enc.encode("Content-Encoding: nonce\0"), new Uint8Array([1])))).slice(0, 12);
  const k = await crypto.subtle.importKey("raw", cek, { name: "AES-GCM" }, false, ["encrypt"]);
  const sif = new Uint8Array(await crypto.subtle.encrypt({ name: "AES-GCM", iv: nonce }, k, birlestir(enc.encode(metin), new Uint8Array([2]))));
  return birlestir(salt, new Uint8Array([0, 0, 16, 0]), new Uint8Array([asPub.length]), asPub, sif);
}
async function pushGonder(env, sub, veri) {
  const govde = await sifrele(sub, JSON.stringify(veri));
  const r = await fetch(sub.endpoint, { method: "POST", body: govde, headers: { "Content-Encoding": "aes128gcm", "Content-Type": "application/octet-stream", "TTL": "86400", "Urgency": "high", "Authorization": await vapidBaslik(env, sub.endpoint) } });
  return r.status;
}

/* ---------------- abone listesi (KV: tek anahtar «abone» = {endpoint: {sub, uid, cihaz, z}}) ---------------- */
const aboneOku = async env => (await env.KV.get("abone", "json")) || {};
const aboneYaz = (env, A) => env.KV.put("abone", JSON.stringify(A));
async function herkeseGonder(env, veri) {
  const A = await aboneOku(env), E = Object.keys(A);
  let ok = 0, silindi = 0;
  const S = await Promise.all(E.map(e => pushGonder(env, A[e].sub, veri).catch(() => 0)));
  S.forEach((s, i) => { if (s >= 200 && s < 300) ok++; else if (s === 404 || s === 410) { delete A[E[i]]; silindi++; } });
  if (silindi) await aboneYaz(env, A);
  return { gonderilen: ok, kayitli: E.length - silindi };
}

export default {
  async fetch(req, env) {
    const origin = req.headers.get("Origin") || "", url = new URL(req.url), yol = url.pathname;
    if (req.method === "OPTIONS") return new Response(null, { status: 204, headers: cors(origin) });
    try {
      if (req.method === "GET" && yol === "/") return cevap("Bariyer bildirim sunucusu çalışıyor ✓ (kayıtlı telefon: " + Object.keys(await aboneOku(env)).length + ")", 200, origin);
      if (req.method === "GET" && yol === "/vapid") return cevap({ pub: (await vapid(env)).pub }, 200, origin);
      if (req.method !== "POST") return cevap({ hata: "bulunamadı" }, 404, origin);
      const uid = await jetonDogrula((req.headers.get("Authorization") || "").replace(/^Bearer\s+/i, "")).catch(() => null);
      if (!uid) return cevap({ hata: "giriş gerekli" }, 401, origin);
      const g = await req.json().catch(() => ({}));
      if (yol === "/abone") {
        const s = g.sub;
        if (!s || !s.endpoint || !/^https:\/\//.test(s.endpoint) || !s.keys || !s.keys.p256dh || !s.keys.auth) return cevap({ hata: "abonelik eksik" }, 400, origin);
        const A = await aboneOku(env);
        A[s.endpoint] = { sub: { endpoint: s.endpoint, keys: { p256dh: s.keys.p256dh, auth: s.keys.auth } }, uid, cihaz: String(g.cihaz || "").slice(0, 40), z: Date.now() };
        await aboneYaz(env, A);
        return cevap({ ok: true, kayitli: Object.keys(A).length }, 200, origin);
      }
      if (yol === "/sil") {
        const A = await aboneOku(env);
        if (A[g.endpoint]) { delete A[g.endpoint]; await aboneYaz(env, A); }
        return cevap({ ok: true }, 200, origin);
      }
      if (yol === "/gonder") {
        const veri = { b: String(g.b || "Bariyer Alarm").slice(0, 120), m: String(g.m || "").slice(0, 400), tag: String(g.tag || "bariyer").slice(0, 40), z: Date.now() };
        return cevap(Object.assign({ ok: true }, await herkeseGonder(env, veri)), 200, origin);
      }
      if (yol === "/sina") {
        const veri = { b: "🔔 Bariyer Alarm", m: "Deneme bildirimi: telefon bildirimleri çalışıyor.", tag: "test", test: true, z: Date.now() };
        return cevap(Object.assign({ ok: true }, await herkeseGonder(env, veri)), 200, origin);
      }
      return cevap({ hata: "bulunamadı" }, 404, origin);
    } catch (e) { return cevap({ hata: String(e && e.message || e) }, 500, origin); }
  }
};
