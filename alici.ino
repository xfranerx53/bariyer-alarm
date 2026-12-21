// ALICI (tek ESP32)  |  Sürüm 4.4
// YENİ (v4.4): Kumanda: zaten açıkken A, zaten kapalıyken B tekrar kayıt/Telegram üretmez; alarm sürerken D tekrar
//            alarm yazmaz; B, henüz Firebase'e yazılmamış alarmı iptal eder (alarm tekrar "çalıyor" görünmez).
// YENİ (v4.3): Panel komutları hızlandı (7-8 sn -> ~1 sn). Firebase bağlantısı her istekte yeniden kurulmuyor,
//            açık tutuluyor (her yeni güvenli bağlantı ESP32'de 1-2 sn sürüyordu).
// YENİ (v4.2): Kumanda daha hızlı: alıcı toleransı artırıldı (zayıf/bozuk sinyal de çözülür), kumanda komutu gelince
//            ana döngü beklemeyi bırakıp Firebase'e hemen yazar.
// YENİ (v4.1): 433 MHz uzaktan kumanda (RX470C alıcı modülü). VCC -> 3V3, GND -> GND, DATA -> D33, ANT -> 17 cm tel.
//            Tuşlar panelden "Öğret" ile tanıtılır (kartın hafızasında saklanır, internet olmasa da çalışır).
//            A = Güvenlik açık, B = Güvenlik kapalı, C = Alarmı sustur, D = Alarmı başlat (panik).
//            Gerekli kütüphane: "rc-switch" (sui77) - Arduino IDE > Kütüphane Yöneticisi.
// YENİ (v4.0): Verici ESP32 kaldırıldı. Bariyerin alarm rölesi 60 m kabloyla DOĞRUDAN bu karta bağlanır:
//            Bariyer COM -> GND, Bariyer NC -> D27 (+ D27 ile 3V3 arasına 4,7 kΩ direnç, D27 ile GND arasına 100 nF kondansatör).
//            Kontak 50 ms boyunca kesintisiz açık kalırsa alarm sayılır (uzun kablodaki parazit alarm vermesin).
// Görevi: bariyer kontağını izlemek, siren rölesini çekmek,
// Firebase'e bildirmek, panelden gelen komutları (sustur, test, süre, devre dışı) uygulamak.
// YENİ (v3): Wi-Fi telefondan ayarlanır. BOOT tuşuna kart açıkken 3 saniye basınca
//            kart "Bariyer-Alici-Kurulum" adında kendi Wi-Fi ağını açar, telefondan bağlanıp
//            yeni Wi-Fi bilgisi girilir.
// v3.3-3.5:  Otomatik susturma. Panelde yazılan saniye sonra alarm, sen butona basmasan bile
//            kendiliğinden susturulur ("Alarmı sustur" otomatik basılır). Süre boşsa siren ve
//            alarm ışığı sürelerinden uzun olanı beklenir; biri süresizse otomatik susturma yoktur.
// YENİ (v3.4): Zamanlama. Panelden seçilen saat aralığı ve günlerde koruma devrededir, dışında alarm vermez.
//            Saat NTP ile alınır (Türkiye saati, UTC+3). Saat alınamazsa güvenli tarafta kalır: koruma açık.
// YENİ (v3.6): Telegram bildirimi (alarm, verici çevrimdışı, ışın uzun süre kesik, kart açıldı, susturuldu),
//            düğmeyle sustur (BOOT tuşuna kısa bas veya D14 - GND arasına düğme), nabız (healthchecks) adresi.
//            Telegram ve nabız bilgisi Firebase'deki /secret altından okunur (panelden girilir, repoda yok).
// YENİ (v3.7): Birden fazla zamanlama programı (en fazla 6; örnek: hafta içi gece ayrı, hafta sonu ayrı).
//            Programlardan herhangi biri içindeyse koruma devrededir. Panel programları Firebase'e
//            /alarm/schedules altında \"başlangıç,bitiş,günler;...\" yazısı olarak kaydeder. Bu alan yoksa
//            eski tek zamanlama alanları (schedStart/schedEnd/schedDays) kullanılır.
// Röle modülü: IN1 -> D26 (siren), IN2 -> D25 (ışık), VCC -> VIN, GND -> GND
// Siren ve ışık ayrı ayrı ayarlanır: sürekli/aralıklı, aralık süresi, en fazla süre (panelden).
// Wi-Fi ve ESP şifresi aynı klasördeki secrets.h dosyasındadır (ilk açılışta kullanılır).
#include <WiFi.h>
#include <WiFiClientSecure.h>
#include <HTTPClient.h>
#include <WebServer.h>
#include <DNSServer.h>
#include <Preferences.h>
#include <time.h>
#include <esp_system.h>
#include <RCSwitch.h>
#include "secrets.h"

const char* API_KEY = "AIzaSyDGam4xOxat4xeGIWihrkyggBBBn3Vp3mk";
const char* FW = "4.4";                 // yazılım sürümü (panelde görünür)
const char* DB_URL  = "https://bariyer-alarm-default-rtdb.europe-west1.firebasedatabase.app";

const int SIREN_PIN = 26;
const int LIGHT_PIN = 25;       // Işık rölesi (IN2)
const bool ACTIVE_LOW = true;   // Röle LOW'da çekiyorsa true
const int BTN_PIN = 0;          // Kart üzerindeki BOOT tuşu
const int LED_PIN = 2;          // Kart üzerindeki mavi LED (varsa)
const int MUTE_PIN = 14;        // Susturma düğmesi: bir ucu D14, diğer ucu GND (isteğe bağlı)

const char* AP_NAME = "Bariyer-Alici-Kurulum";

const int RF_PIN = 33;                   // 433 MHz alıcı DATA
RCSwitch rf;
Preferences rfPrefs;
volatile unsigned long rfCode[4] = {0, 0, 0, 0};   // A, B, C, D tuşlarının kodları (0 = öğretilmedi)
volatile int rfLearn = 0;            // panelden: 1-4 = o tuşu öğrenmeyi bekle
volatile bool rfLearnDone = false;   // öğrenildi, Firebase'e yazılacak
volatile int rfArmCmd = -1;          // kumandadan: 1 = güvenlik aç, 0 = kapat (Firebase'e yazılacak)
volatile bool rfMuteLog = false;     // kumandayla susturuldu
volatile bool alarmByRemote = false; // son alarm kumandadan (panik)
const int BEAM_PIN = 27;                 // bariyer NC kontağı (COM -> GND)
const unsigned long BEAM_DEBOUNCE = 50;  // kontak bu kadar ms kesintisiz açık kalırsa gerçek kesinti sayılır
const unsigned long BEAM_COOLDOWN = 3000;// iki alarm arası en az 3 sn

Preferences prefs;
WebServer server(80);
DNSServer dns;
String wifiSsid = "", wifiPass = "";
volatile bool portalMode = false;
volatile unsigned long restartAt = 0;
unsigned long lastRetry = 0;

String idToken = "";
unsigned long tokenTime = 0;

volatile bool armed = true;          // Firebase'den okunur; okunamazsa etkin sayılır
volatile bool sirenOn = false;
volatile bool fbPending = false;     // Firebase'e yazılacak alarm var
volatile bool offPending = false;    // süre dolduğu için Firebase'e "siren kapalı" yazılacak
volatile bool vSeen = true;          // bariyer durumu değişti, panele hemen yazılsın
volatile uint8_t vContact = 0;       // 1 = bariyer kontağı açık
volatile unsigned long testUntil = 0;
unsigned long lastStatus = 0, lastMacPrint = 0;
volatile int sirenSeconds = 60;      // panelden ayarlanır, 0 = susturana kadar
volatile bool autoMuteOn = true;      // otomatik susturma açık mı (panelden)
volatile int autoMuteSeconds = 0;    // otomatik susturma süresi, 0 = siren/ışık sürelerine göre (panelden)
// Bildirim ve izleme
String tgToken = "", tgChat = "", pingUrl = "";
bool secretsLoaded = false, bootPending = true;
const int TG_Q = 6;
String tgQueue[TG_Q];
int tgCount = 0, tgFails = 0;
volatile unsigned long lastBeatMs = 0;       // vericiden son kalp atışı
volatile unsigned long contactSince = 0;     // ışın kesik görünmeye başladığı an (0 = sağlam)
volatile bool alarmNotifyPending = false;    // alarm geldi, Telegram'a haber verilecek
volatile uint8_t muteKind = 0;               // 0 = otomatik susturma, 1 = düğme
volatile int beamWarnMin = 10;               // ışın bu kadar dakika kesik kalırsa uyar, 0 = kapalı
bool vOffNotified = false, beamNotified = false;
bool evBoot = false, evVerOff = false, evVerOn = false, evBeam = false;   // Firebase olay kaydı bekleyenler
unsigned long lastSecretRead = 0, lastPing = 0, lastAlarmTg = 0;
volatile bool schedOn = false;       // zamanlama açık mı (panelden)
volatile int schedStartMin = 0;      // koruma başlangıcı (gün başından dakika)
volatile int schedEndMin = 0;        // koruma bitişi (başlangıçla aynıysa 24 saat)
volatile int schedDays = 127;        // gün maskesi: bit0 = Pazartesi ... bit6 = Pazar
volatile bool schedActiveNow = true; // şu an zamanlamaya göre koruma devrede mi
const int MAX_SCHED = 6;             // en fazla program sayısı (panelle aynı)
volatile int schedCnt = 0;           // panelden gelen program sayısı (0 = eski tek zamanlama alanları geçerli)
volatile int schedA[MAX_SCHED], schedB[MAX_SCHED], schedD[MAX_SCHED];   // her programın başlangıç, bitiş, gün maskesi
volatile unsigned long alarmSeq = 0; // kabul edilen her yeni alarmda artar (otomatik susturma sayacını yeniler)
volatile bool mutePending = false;   // otomatik susturuldu, Firebase'e yazılacak

// Siren ve ışık ayarları (ikisi birbirinden bağımsız, panelden gelir)
volatile bool sirenRepeat = true;        // bariyer tekrar kesilirse siren yeniden çalsın (panelden)
volatile unsigned long rxAlarms = 0;     // vericiden alınan toplam alarm mesajı sayısı
volatile unsigned long ignoredAlarms = 0;// 'tekrar çalma' kapalıyken yok sayılan alarmlar
volatile bool alarmActive = false;       // alarm verildi ve henüz susturulmadı (siren süresi dolsa da sürer)
volatile bool sirenBlink = false;        // false = sürekli, true = aralıklı
volatile unsigned long sirenMs = 1000;   // aralıklı modda çalma/susma süresi (ms)
volatile bool lightManual = false;       // panelden "Işığı aç"
volatile bool lightBlink = false;        // false = sürekli, true = aralıklı
volatile bool lightWithAlarm = true;     // alarmda ışık kendiliğinden yansın
volatile unsigned long lightMs = 1000;   // aralıklı modda yanma/sönme süresi (ms)
volatile int lightSeconds = 0;           // alarmda ışık en fazla kaç sn yansın, 0 = alarm sürdüğü sürece

// ---------------------------------------------------------------- röle
void relay(int pin, bool on) { digitalWrite(pin, (on != ACTIVE_LOW) ? HIGH : LOW); }

// ---------------------------------------------------------------- zamanlama
// Tek bir program şu an içinde mi? (a = başlangıç, b = bitiş: gün başından dakika, d = gün maskesi)
bool inWindow(int a, int b, int d, int day, int prev, int m) {
  if (a == b) return (d >> day) & 1;               // başlangıç = bitiş: seçili günlerde 24 saat
  if (a < b) return ((d >> day) & 1) && m >= a && m < b;
  return (((d >> day) & 1) && m >= a) || (((d >> prev) & 1) && m < b);   // gece yarısını aşan aralık
}

bool computeSched() {
  if (!schedOn) return true;
  time_t t = time(nullptr);
  if (t < 1700000000) return true;                 // saat henüz alınamadı: güvenli taraf (koruma açık)
  struct tm tmv; localtime_r(&t, &tmv);
  int day = (tmv.tm_wday + 6) % 7;                 // 0 = Pazartesi
  int prev = (day + 6) % 7;
  int m = tmv.tm_hour * 60 + tmv.tm_min;
  int n = schedCnt;
  if (n <= 0) return inWindow(schedStartMin, schedEndMin, schedDays, day, prev, m);   // eski tek zamanlama
  for (int i = 0; i < n && i < MAX_SCHED; i++)     // programlardan biri içindeyse koruma devrede
    if (inWindow(schedA[i], schedB[i], schedD[i], day, prev, m)) return true;
  return false;
}

// Panelden gelen "başlangıç,bitiş,günler;başlangıç,bitiş,günler;..." yazısını okur.
// Alan yoksa veya hiç geçerli program çıkmazsa schedCnt = 0 olur (eski tek zamanlama kullanılır).
void parseSchedules(const String& r) {
  int a[MAX_SCHED], b[MAX_SCHED], d[MAX_SCHED], n = 0;
  int k = r.indexOf("\"schedules\":\"");
  if (k >= 0) {
    int p = k + 13;                                // "schedules":" ifadesinden sonrası
    int e = r.indexOf('"', p);
    if (e > p) {
      String s = r.substring(p, e);
      int pos = 0;
      while (pos < (int)s.length() && n < MAX_SCHED) {
        int semi = s.indexOf(';', pos);
        if (semi < 0) semi = s.length();
        String part = s.substring(pos, semi);
        int c1 = part.indexOf(',');
        int c2 = (c1 >= 0) ? part.indexOf(',', c1 + 1) : -1;
        if (c1 > 0 && c2 > c1) {
          int va = part.substring(0, c1).toInt();
          int vb = part.substring(c1 + 1, c2).toInt();
          int vd = part.substring(c2 + 1).toInt();
          if (va < 0) va = 0; if (va > 1439) va = 1439;
          if (vb < 0) vb = 0; if (vb > 1439) vb = 1439;
          a[n] = va; b[n] = vb; d[n] = vd & 127; n++;
        }
        pos = semi + 1;
      }
    }
  }
  for (int i = 0; i < n; i++) { schedA[i] = a[i]; schedB[i] = b[i]; schedD[i] = d[i]; }
  schedCnt = n;                                    // sayı en son yazılır
}

// ---------------------------------------------------------------- bariyer kontağı (kablolu)
void triggerAlarm() {
  rxAlarms++;
  if (armed && schedActiveNow) {
    if (!alarmActive || sirenRepeat) { sirenOn = true; alarmActive = true; fbPending = true; alarmSeq++; alarmNotifyPending = true; }
    else ignoredAlarms++;     // aynı alarm içinde tekrar kesinti: siren yeniden çalmaz
  }
}
// Kontağı 5 ms'de bir okur. Uzun kablodaki kısa parazitler (50 ms'den kısa) yok sayılır.
void beamTask(void*) {
  pinMode(BEAM_PIN, INPUT_PULLUP);
  bool stable = digitalRead(BEAM_PIN) == HIGH;   // true = kontak açık (ışın kesik / kablo kopuk)
  unsigned long changeAt = 0, lastAlarmAt = 0;
  bool pendingAlarm = false;
  vContact = stable; if (stable) contactSince = millis();
  for (;;) {
    bool raw = digitalRead(BEAM_PIN) == HIGH;
    unsigned long now = millis();
    if (raw != stable) {
      if (!changeAt) changeAt = now;
      if (now - changeAt >= BEAM_DEBOUNCE) {
        stable = raw; changeAt = 0;
        vContact = stable; vSeen = true;
        if (stable) { if (!contactSince) contactSince = now; pendingAlarm = true; }
        else contactSince = 0;
      }
    } else changeAt = 0;
    if (pendingAlarm && (lastAlarmAt == 0 || now - lastAlarmAt > BEAM_COOLDOWN)) {
      pendingAlarm = false; lastAlarmAt = now;
      Serial.println("ISIN KESILDI!");
      triggerAlarm();
    }
    lastBeatMs = now;
    vTaskDelay(5 / portTICK_PERIOD_MS);
  }
}

// ---------------------------------------------------------------- bildirim (Telegram) ve düğme
String nowStr() {
  time_t t = time(nullptr);
  if (t < 1700000000) return "";
  struct tm tmv; localtime_r(&t, &tmv);
  char b[24]; strftime(b, sizeof(b), "%d.%m %H:%M", &tmv);
  return String(b);
}

String urlEnc(const String& s) {
  String o; o.reserve(s.length() * 3);
  const char* hex = "0123456789ABCDEF";
  for (size_t i = 0; i < s.length(); i++) {
    uint8_t c = (uint8_t)s[i];
    if ((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '-' || c == '_' || c == '.' || c == '~') o += (char)c;
    else { o += '%'; o += hex[c >> 4]; o += hex[c & 15]; }
  }
  return o;
}

String jstr(const String& r, const char* key) {       // {"anahtar":"değer"} içinden değeri al
  String k = String("\"") + key + "\":\"";
  int i = r.indexOf(k);
  if (i < 0) return "";
  i += k.length();
  int j = r.indexOf('"', i);
  if (j < 0) return "";
  String v = r.substring(i, j);
  v.replace("\\/", "/");
  return v;
}

void tgPop() { for (int i = 1; i < tgCount; i++) tgQueue[i - 1] = tgQueue[i]; if (tgCount > 0) tgCount--; }

void notify(const String& msg) {                      // Telegram kuyruğuna ekle (sadece ana döngüden çağrılır)
  if (secretsLoaded && (tgToken == "" || tgChat == "")) return;
  if (tgCount >= TG_Q) tgPop();                       // kuyruk doluysa en eskiyi at
  tgQueue[tgCount++] = msg;
}

bool tgSendNow(const String& msg) {
  if (tgToken == "" || tgChat == "" || WiFi.status() != WL_CONNECTED) return false;
  WiFiClientSecure c; c.setInsecure();
  HTTPClient h; h.setTimeout(8000);
  h.begin(c, "https://api.telegram.org/bot" + tgToken + "/sendMessage?chat_id=" + urlEnc(tgChat) + "&text=" + urlEnc(msg));
  int code = h.GET();
  h.end();
  Serial.printf("Telegram: %d\n", code);
  return code == 200;
}

void tgFlush() {                                      // her turda en fazla bir mesaj gönder
  if (tgCount == 0 || tgToken == "" || tgChat == "") return;
  if (tgSendNow(tgQueue[0])) { tgFails = 0; tgPop(); }
  else if (++tgFails >= 3) { tgFails = 0; tgPop(); }  // 3 denemede gitmediyse bu mesajı bırak
}

const char* bootReason() {
  switch (esp_reset_reason()) {
    case ESP_RST_POWERON: return "elektrik verildi";
    case ESP_RST_BROWNOUT: return "voltaj düştü";
    case ESP_RST_SW: return "yeniden başlatıldı";
    case ESP_RST_PANIC: case ESP_RST_INT_WDT: case ESP_RST_TASK_WDT: case ESP_RST_WDT: return "yazılım hatası";
    default: return "başka bir neden";
  }
}

void doMute();
// ---------------------------------------------------------------- 433 MHz kumanda
void rfLoad() {
  rfPrefs.begin("rf", false);
  for (int i = 0; i < 4; i++) rfCode[i] = rfPrefs.getULong((String("k") + i).c_str(), 0);
}
void rfHandle(unsigned long v) {
  if (rfLearn >= 1 && rfLearn <= 4) {                 // öğrenme modu: gelen kodu o tuşa kaydet
    int k = rfLearn - 1;
    for (int i = 0; i < 4; i++) if (i != k && rfCode[i] == v) { rfCode[i] = 0; rfPrefs.putULong((String("k") + i).c_str(), 0); }
    rfCode[k] = v; rfPrefs.putULong((String("k") + k).c_str(), v);
    rfLearn = 0; rfLearnDone = true;
    Serial.printf("KUMANDA: %c tusu ogrenildi (kod %lu)\n", 'A' + k, v);
    return;
  }
  int k = -1;
  for (int i = 0; i < 4; i++) if (rfCode[i] && rfCode[i] == v) k = i;
  if (k < 0) { Serial.printf("KUMANDA: bilinmeyen kod %lu\n", v); return; }
  Serial.printf("KUMANDA: %c tusu\n", 'A' + k);
  if (k == 0) { if (!armed || rfArmCmd == 0) { armed = true; rfArmCmd = 1; } }
  else if (k == 1) {
    bool ringing = sirenOn || alarmActive;
    if (armed || ringing || rfArmCmd == 1) { armed = false; rfArmCmd = 0; }
    if (ringing) { testUntil = 0; sirenOn = false; alarmActive = false; fbPending = false; alarmByRemote = false; }
  }
  else if (k == 2) { if (sirenOn || alarmActive) { doMute(); rfMuteLog = true; } }
  else if (k == 3 && alarmActive) { /* alarm zaten çalıyor */ }
  else if (k == 3) { rxAlarms++; sirenOn = true; alarmActive = true; fbPending = true; alarmSeq++; alarmNotifyPending = true; alarmByRemote = true; }
}
void rfTask(void*) {
  rfLoad();
  rf.enableReceive(digitalPinToInterrupt(RF_PIN));
  rf.setReceiveTolerance(80);          // varsayılan 60; uzak/zayıf sinyalde kodu daha kolay çözer
  unsigned long lastV = 0, lastT = 0;
  for (;;) {
    if (rf.available()) {
      unsigned long v = rf.getReceivedValue();
      rf.resetAvailable();
      unsigned long now = millis();
      if (v != 0 && rf.getReceivedBitlength() >= 12) {
        if (v != lastV || now - lastT > 1000) rfHandle(v);   // basılı tutunca tekrar tekrar uygulanmasın
        lastV = v; lastT = now;
      }
    }
    vTaskDelay(2 / portTICK_PERIOD_MS);
  }
}

void doMute() {                                       // düğmeyle sustur (internet olmasa da çalışır)
  if (sirenOn || alarmActive) {
    testUntil = 0;
    sirenOn = false; alarmActive = false;
    muteKind = 1; mutePending = true;
  }
}

// ---------------------------------------------------------------- Wi-Fi bilgisi (kalıcı hafıza)
void loadCreds() {
  prefs.begin("wifi", false);
  if (!prefs.getBool("cfg", false)) {          // hiç kurulum yapılmadı: secrets.h bilgisi
    wifiSsid = WIFI_SSID; wifiPass = WIFI_PASS;
  } else {                                      // telefondan kurulum yapıldı (veya sıfırlandı)
    wifiSsid = prefs.getString("ssid", "");
    wifiPass = prefs.getString("pass", "");
  }
}

void resetWifi() {
  Serial.println("WIFI SIFIRLANDI: kurulum moduna geciliyor");
  prefs.putBool("cfg", true);
  prefs.putString("ssid", "");
  prefs.putString("pass", "");
  digitalWrite(LED_PIN, HIGH);
  delay(800);
  ESP.restart();
}

// BOOT tuşunu ve LED'i ayrı bir görevde izler (ağ işlemleri sırasında da kaçırmaz)
void uiTask(void*) {
  pinMode(BTN_PIN, INPUT_PULLUP);
  pinMode(MUTE_PIN, INPUT_PULLUP);
  pinMode(LED_PIN, OUTPUT);
  unsigned long down = 0, blink = 0, mdown = 0;
  bool led = false, mDone = false;
  for (;;) {
    if (digitalRead(BTN_PIN) == LOW) {
      if (!down) down = millis();
      digitalWrite(LED_PIN, HIGH);
      if (millis() - down > 3000) resetWifi();
    } else {
      if (down && millis() - down >= 60 && millis() - down < 1500) doMute();   // BOOT tuşuna kısa basış = sustur
      down = 0;
      if (portalMode) {
        if (millis() - blink > 250) { blink = millis(); led = !led; digitalWrite(LED_PIN, led); }
      } else digitalWrite(LED_PIN, LOW);
    }
    // harici susturma düğmesi (D14 - GND)
    if (digitalRead(MUTE_PIN) == LOW) {
      if (!mdown) mdown = millis();
      if (!mDone && millis() - mdown >= 60) { mDone = true; doMute(); }
    } else { mdown = 0; mDone = false; }
    vTaskDelay(50 / portTICK_PERIOD_MS);
  }
}

// Siren ve ışık rölelerini ayrı bir görev yönetir: ağ işlemleri sırasında bile
// yanıp sönme düzgün kalır ve alarm gelince röle hemen çeker.
void outputTask(void*) {
  bool prevAlarm = false, prevSiren = false, prevAuto = false;
  unsigned long alarmStart = 0, sirenStartT = 0, autoStart = 0, seenSeq = 0, lastSched = 0;
  for (;;) {
    unsigned long now = millis();
    bool testActive = (long)(testUntil - now) > 0;

    // Zamanlama (saniyede bir)
    if (now - lastSched > 1000) { lastSched = now; schedActiveNow = computeSched(); }

    // Otomatik susturma: panelde yazılan süre (boşsa siren/ışık sürelerinden uzun olanı) dolunca alarm kendiliğinden susturulur
    int autoSec = 0;
    {
      if (autoMuteOn) {
        if (autoMuteSeconds > 0) autoSec = autoMuteSeconds;
        else {
          int sl = sirenSeconds, ll = lightWithAlarm ? lightSeconds : 0;
          bool unlimited = (sl <= 0) || (lightWithAlarm && ll <= 0);
          if (!unlimited) autoSec = sl > ll ? sl : ll;
        }
      }
    }
    if (alarmActive && (!prevAuto || alarmSeq != seenSeq)) autoStart = now;   // yeni alarm: sayaç baştan
    prevAuto = alarmActive; seenSeq = alarmSeq;
    if (alarmActive && autoSec > 0 && now - autoStart >= (unsigned long)autoSec * 1000UL) {
      muteKind = 0;
      mutePending = true;     // önce bayrak, sonra kapat (ana döngü araya girip geri açmasın)
      alarmActive = false;
      sirenOn = false;
      prevAuto = false;
    }

    // Siren süre sınırı (20 ms hassasiyet, internet olmasa da çalışır)
    if (sirenOn && !prevSiren) sirenStartT = now;
    prevSiren = sirenOn;
    if (sirenOn && sirenSeconds > 0 && now - sirenStartT >= (unsigned long)sirenSeconds * 1000UL) {
      offPending = true;      // önce bayrak, sonra kapat (ana döngü araya girip geri açmasın)
      sirenOn = false;
      prevSiren = false;
    }

    // SIREN
    bool sOut = sirenOn || testActive;
    if (sOut && sirenBlink) { unsigned long ms = sirenMs < 100 ? 100 : sirenMs; sOut = ((now / ms) % 2) == 0; }
    relay(SIREN_PIN, sOut);

    // IŞIK
    if (alarmActive && !prevAlarm) alarmStart = now;
    prevAlarm = alarmActive;
    bool aLight = false;
    if (lightWithAlarm) {
      if (alarmActive) aLight = (lightSeconds <= 0) || (now - alarmStart <= (unsigned long)lightSeconds * 1000UL);
      if (testActive) aLight = true;
    }
    bool lOut = lightManual || aLight;
    if (lOut && lightBlink) { unsigned long ms = lightMs < 100 ? 100 : lightMs; lOut = ((now / ms) % 2) == 0; }
    relay(LIGHT_PIN, lOut);

    vTaskDelay(20 / portTICK_PERIOD_MS);
  }
}

// ---------------------------------------------------------------- kurulum sayfası
String esc(String s) {
  s.replace("&", "&amp;"); s.replace("<", "&lt;"); s.replace(">", "&gt;"); s.replace("\"", "&quot;");
  return s;
}

String portalPage(const String& msg) {
  String h = F("<!DOCTYPE html><html lang=tr><head><meta charset=utf-8><meta name=viewport content='width=device-width,initial-scale=1'>"
    "<title>Bariyer Kurulum</title><style>body{font-family:system-ui,sans-serif;background:#eef1f4;margin:0;padding:18px;color:#14202b}"
    ".c{max-width:420px;margin:0 auto;background:#fff;border-radius:16px;padding:20px}h1{font-size:1.2rem;margin-top:0}"
    "select,input,button{width:100%;padding:13px;margin:6px 0;font-size:1rem;border:1px solid #cfd6dd;border-radius:10px;box-sizing:border-box}"
    "button{background:#14202b;color:#fff;border:0;font-weight:700}a{color:#14202b}.m{color:#c62828;font-weight:600}small{color:#5d6b78}</style></head>"
    "<body><div class=c><h1>Alıcı Wi-Fi Kurulumu</h1>");
  if (msg != "") h += "<p class=m>" + msg + "</p>";
  h += F("<form method=POST action=/save><label><small>Wi-Fi ağını seç</small></label><select name=s>");
  WiFi.disconnect();                 // süren bağlanma denemesi taramayı bozmasın
  int n = WiFi.scanNetworks();
  for (int i = 0; i < n; i++) {
    String name = WiFi.SSID(i);
    if (name == "") continue;
    h += "<option value=\"" + esc(name) + "\">" + esc(name) + " (" + String(WiFi.RSSI(i)) + " dBm)</option>";
  }
  WiFi.scanDelete();
  h += F("</select><label><small>Listede yoksa ağ adını elle yaz</small></label><input name=m placeholder='Ağ adı (isteğe bağlı)'>"
         "<label><small>Wi-Fi şifresi</small></label><input name=p type=password placeholder='Şifre'>"
         "<button>Kaydet</button></form><p><a href=/>Listeyi yenile</a></p>"
         "<small>Not: Kart sadece 2.4 GHz ağlara bağlanır, 5 GHz ağlar görünmez.</small></div></body></html>");
  return h;
}

void handleSave() {
  String s = server.arg("m"); s.trim();
  if (s == "") s = server.arg("s");
  String p = server.arg("p");
  if (s == "") { server.send(200, "text/html; charset=utf-8", portalPage("Ağ adı boş olamaz.")); return; }
  prefs.putBool("cfg", true);
  prefs.putString("ssid", s);
  prefs.putString("pass", p);
  Serial.println("Yeni Wi-Fi kaydedildi: " + s);
  server.send(200, "text/html; charset=utf-8",
    F("<!DOCTYPE html><html lang=tr><head><meta charset=utf-8><meta name=viewport content='width=device-width,initial-scale=1'></head>"
      "<body style='font-family:system-ui;padding:24px'><h2>Kaydedildi</h2><p>Kart yeniden başlıyor. Telefonunu normal Wi-Fi ağına geri bağla. "
      "Yaklaşık 30 saniye sonra panelde Alıcı \"Çevrimiçi\" görünmeli.</p></body></html>"));
  restartAt = millis() + 2500;
}

void startPortal() {
  Serial.println("KURULUM MODU: telefonundan 'Bariyer-Alici-Kurulum' agina baglan (sifresiz)");
  WiFi.mode(WIFI_AP_STA);
  WiFi.disconnect();
  WiFi.softAP(AP_NAME, NULL, 1);          // şifresiz (açık) ağ
  delay(300);
  dns.start(53, "*", WiFi.softAPIP());
  server.on("/", HTTP_GET, []() { server.send(200, "text/html; charset=utf-8", portalPage("")); });
  server.on("/save", HTTP_POST, handleSave);
  server.onNotFound([]() { server.sendHeader("Location", "http://192.168.4.1/", true); server.send(302, "text/plain", ""); });
  server.begin();
  portalMode = true;
  lastRetry = millis();
}

// ---------------------------------------------------------------- Wi-Fi / Firebase
bool connectWifi(unsigned long ms) {
  if (wifiSsid == "") return false;
  Serial.println("WiFi baglaniyor: " + wifiSsid);
  WiFi.begin(wifiSsid.c_str(), wifiPass.c_str());
  unsigned long t = millis();
  while (WiFi.status() != WL_CONNECTED && millis() - t < ms) delay(250);
  return WiFi.status() == WL_CONNECTED;
}

bool signIn() {
  WiFiClientSecure c; c.setInsecure();
  HTTPClient h;
  h.begin(c, String("https://identitytoolkit.googleapis.com/v1/accounts:signInWithPassword?key=") + API_KEY);
  h.addHeader("Content-Type", "application/json");
  String body = String("{\"email\":\"") + ESP_EMAIL + "\",\"password\":\"" + ESP_PASS + "\",\"returnSecureToken\":true}";
  int code = h.POST(body);
  String res = h.getString();
  h.end();
  if (code != 200) { Serial.printf("Giris hatasi %d\n", code); return false; }
  int i = res.indexOf("\"idToken\": \"");
  if (i < 0) return false;
  i += 12;
  idToken = res.substring(i, res.indexOf("\"", i));
  tokenTime = millis();
  Serial.println("Firebase girisi OK");
  return true;
}

void ensureAuth() {
  if (portalMode) return;
  if (WiFi.status() != WL_CONNECTED && wifiSsid != "") {
    if (connectWifi(15000)) Serial.printf("WiFi OK, kanal: %d\n", WiFi.channel());
  }
  if (WiFi.status() == WL_CONNECTED && (idToken == "" || millis() - tokenTime > 3000000UL)) signIn();
}

// Firebase bağlantısı açık tutulur (sadece ana döngüden kullanılır)
WiFiClientSecure dbc;
HTTPClient dbh;
bool dbcInit = false;
int dbReq(const char* method, const String& path, const String& json, String* out) {
  if (!dbcInit) { dbc.setInsecure(); dbcInit = true; }
  dbh.setReuse(true);
  dbh.setTimeout(6000);
  if (!dbh.begin(dbc, String(DB_URL) + path + ".json?auth=" + idToken)) { dbc.stop(); return -1; }
  if (json.length()) dbh.addHeader("Content-Type", "application/json");
  int code = dbh.sendRequest(method, json);
  if (code == 200) { if (out) *out = dbh.getString(); else dbh.getString(); }
  if (code == 401) idToken = "";
  dbh.end();
  if (code < 0) dbc.stop();                    // bağlantı koptu: sonraki istekte yeniden kurulur
  return code;
}
String dbGet(const String& path) {
  String r = "";
  if (dbReq("GET", path, "", &r) != 200) return "";
  return r;
}
bool dbSend(const char* method, const String& path, const String& json) {
  return dbReq(method, path, json, nullptr) == 200;
}

bool dbPatch(const String& path, const String& json) { return dbSend("PATCH", path, json); }
bool dbPost(const String& path, const String& json) { return dbSend("POST", path, json); }

bool logEvent(const char* type, const char* by) {
  return dbPost("/log", String("{\"type\":\"") + type + "\",\"by\":\"" + by + "\",\"t\":{\".sv\":\"timestamp\"}}");
}

// ---------------------------------------------------------------- başlangıç
void setup() {
  Serial.begin(115200);
  lastBeatMs = millis();
  digitalWrite(SIREN_PIN, ACTIVE_LOW ? HIGH : LOW);
  digitalWrite(LIGHT_PIN, ACTIVE_LOW ? HIGH : LOW);
  pinMode(SIREN_PIN, OUTPUT);
  pinMode(LIGHT_PIN, OUTPUT);
  relay(SIREN_PIN, false);
  relay(LIGHT_PIN, false);

  configTime(3 * 3600, 0, "pool.ntp.org", "time.google.com");   // Türkiye saati (UTC+3)
  loadCreds();
  WiFi.mode(WIFI_STA);
  xTaskCreate(beamTask, "beam", 3072, NULL, 2, NULL);
  xTaskCreate(rfTask, "rf", 4096, NULL, 2, NULL);
  xTaskCreate(uiTask, "ui", 4096, NULL, 1, NULL);
  xTaskCreate(outputTask, "out", 4096, NULL, 1, NULL);

  Serial.printf("ALICI yazilim v%s\n", FW);
  Serial.print("ALICI MAC: ");
  Serial.println(WiFi.macAddress());

  if (wifiSsid == "") {
    startPortal();
  } else if (connectWifi(20000)) {
    Serial.printf("WiFi OK, kanal: %d\n", WiFi.channel());
    signIn();
  } else {
    Serial.println("WiFi baglanamadi, kurulum moduna geciliyor");
    startPortal();
  }
}

void loop() {
  if (restartAt && millis() > restartAt) ESP.restart();

  // ---- Kurulum modu: telefon sayfası + kayıtlı ağı arka planda tekrar dene
  if (portalMode) {
    dns.processNextRequest();
    server.handleClient();
    if (wifiSsid != "" && WiFi.softAPgetStationNum() == 0 && millis() - lastRetry > 30000) {
      lastRetry = millis();
      WiFi.begin(wifiSsid.c_str(), wifiPass.c_str());     // modem sonradan açılırsa kendiliğinden döner
    }
    if (WiFi.status() == WL_CONNECTED && !sirenOn) {
      Serial.println("Kayitli aga baglandi, yeniden baslatiliyor");
      delay(500);
      ESP.restart();
    }
    delay(5);
    return;
  }

  // ---- Normal çalışma
  if (millis() - lastMacPrint > 30000) {
    lastMacPrint = millis();
    Serial.printf("ALICI MAC: %s  kanal:%d  sinyal:%d dBm\n", WiFi.macAddress().c_str(), WiFi.channel(), WiFi.RSSI());
  }

  ensureAuth();

  // Alarm geldi: Telegram'a hemen haber ver (Firebase işlemlerinden önce)
  if (alarmNotifyPending) {
    alarmNotifyPending = false;
    if (lastAlarmTg == 0 || millis() - lastAlarmTg > 20000) {     // art arda mesaj yağmasın
      lastAlarmTg = millis();
      String t = nowStr();
      notify(String("🚨 ALARM! Bariyer ışını kesildi") + (t != "" ? String(" (") + t + ")" : String("")) + ". Siren çalıyor.");
    }
  }
  tgFlush();

  if (idToken != "") {
    // 0) Bildirim ayarlarını (Telegram, nabız adresi) 60 sn'de bir oku
    if (lastSecretRead == 0 || millis() - lastSecretRead > 60000) {
      String sr = dbGet("/secret");
      if (sr != "") {
        if (sr == "null") { tgToken = ""; tgChat = ""; pingUrl = ""; }
        else { tgToken = jstr(sr, "token"); tgChat = jstr(sr, "chatId"); pingUrl = jstr(sr, "url"); }
        secretsLoaded = true;
        lastSecretRead = millis();
        if (bootPending) {
          bootPending = false; evBoot = true;
          notify(String("🔌 Alıcı açıldı (") + bootReason() + "). Elektrik kesilmiş olabilir; sistem yeniden çalışıyor.");
        }
      }
    }
    // 1) Bekleyen alarmı Firebase'e bildir
    if (fbPending) {
      Serial.printf("ALARM! Firebase'e yaziliyor (alinan toplam: %lu, yok sayilan: %lu)\n", rxAlarms, ignoredAlarms);
      if (dbPatch("/alarm", "{\"triggered\":true,\"siren\":true,\"lastTrigger\":{\".sv\":\"timestamp\"}}")) {
        fbPending = false;
        logEvent("alarm", alarmByRemote ? "kumanda" : "bariyer");
        alarmByRemote = false;
      }
    }
    // 2) Süre dolduysa Firebase'e "siren kapalı" yaz
    if (offPending) {
      if (dbPatch("/alarm", "{\"siren\":false}")) { offPending = false; logEvent("timeout", "alici"); }
    }
    // 2b) Otomatik susturuldu: Firebase'de de alarmı temizle (bu arada yeni alarm geldiyse yazma)
    if (mutePending) {
      if (alarmActive) mutePending = false;
      else if (dbPatch("/alarm", "{\"siren\":false,\"triggered\":false}")) {
        mutePending = false;
        if (muteKind == 1 && rfMuteLog) { rfMuteLog = false; logEvent("mute", "kumanda"); notify("🔇 Alarm kumandayla susturuldu."); }
        else if (muteKind == 1) { logEvent("mute", "alici-buton"); notify("🔇 Alarm alıcı düğmesiyle susturuldu."); }
        else { logEvent("automute", "alici"); notify("🔇 Alarm kendiliğinden susturuldu (otomatik susturma)."); }
      }
    }
    // 2c) Bekleyen olay kayıtları (kart açıldı, verici durumu, ışın)
    if (evBoot)   { if (logEvent("boot", "alici")) evBoot = false; }
    if (evVerOff) { if (logEvent("verici_offline", "alici")) evVerOff = false; }
    if (evVerOn)  { if (logEvent("verici_online", "alici")) evVerOn = false; }
    if (evBeam)   { if (logEvent("beam_stuck", "alici")) evBeam = false; }
    // 2d) Kumanda: güvenlik aç/kapat ve öğrenilen tuşu Firebase'e yaz
    if (rfArmCmd >= 0) {
      int c = rfArmCmd;
      if (dbPatch("/alarm", c ? "{\"armed\":true}" : "{\"armed\":false,\"siren\":false,\"triggered\":false}")) {
        rfArmCmd = -1; logEvent(c ? "arm" : "disarm", "kumanda");
        notify(c ? "🛡️ Güvenlik kumandayla açıldı." : "🔓 Güvenlik kumandayla kapatıldı.");
      }
    }
    if (rfLearnDone) {
      if (dbPatch("/alarm", "{\"rfLearn\":0}")) rfLearnDone = false;
      lastStatus = 0;                                  // öğrenilen tuşlar panele hemen yazılsın
    }
    // 3) Panel durumunu oku
    String r = dbGet("/alarm");
    if (r != "") {
      if (rfArmCmd < 0) armed = r.indexOf("\"armed\":true") >= 0;   // kumanda komutu yazılmadan üzerine yazma
      int rl = r.indexOf("\"rfLearn\":");
      if (!rfLearnDone) rfLearn = (rl >= 0) ? r.substring(rl + 10).toInt() : 0;
      bool fbSiren = r.indexOf("\"siren\":true") >= 0;
      int i = r.indexOf("\"sirenSeconds\":");
      sirenSeconds = (i >= 0) ? r.substring(i + 15).toInt() : 60;
      autoMuteOn = r.indexOf("\"autoMuteOn\":false") < 0;
      int am = r.indexOf("\"autoMuteSeconds\":");
      autoMuteSeconds = (am >= 0) ? r.substring(am + 18).toInt() : 0;
      int bw = r.indexOf("\"beamWarnMin\":");
      beamWarnMin = (bw >= 0) ? r.substring(bw + 14).toInt() : 10;
      if (r.indexOf("\"tgTest\":true") >= 0) {
        notify("✅ Test mesajı: Telegram bildirimi çalışıyor.");
        dbPatch("/alarm", "{\"tgTest\":false}");
      }
      schedOn = r.indexOf("\"schedOn\":true") >= 0;
      int z = r.indexOf("\"schedStart\":");
      schedStartMin = (z >= 0) ? r.substring(z + 13).toInt() : 0;
      z = r.indexOf("\"schedEnd\":");
      schedEndMin = (z >= 0) ? r.substring(z + 11).toInt() : 0;
      z = r.indexOf("\"schedDays\":");
      schedDays = (z >= 0) ? (r.substring(z + 12).toInt() & 127) : 127;
      parseSchedules(r);
      sirenRepeat = r.indexOf("\"sirenRepeat\":false") < 0;
      sirenBlink = r.indexOf("\"sirenMode\":\"blink\"") >= 0;
      int k = r.indexOf("\"sirenMs\":");
      long sms = (k >= 0) ? r.substring(k + 10).toInt() : 1000;
      if (sms < 100) sms = 100;
      if (sms > 60000) sms = 60000;
      sirenMs = sms;
      int q = r.indexOf("\"lightSeconds\":");
      lightSeconds = (q >= 0) ? r.substring(q + 15).toInt() : 0;
      lightManual = r.indexOf("\"lightOn\":true") >= 0;
      lightBlink = r.indexOf("\"lightMode\":\"blink\"") >= 0;
      lightWithAlarm = r.indexOf("\"lightAlarm\":false") < 0;
      int j = r.indexOf("\"lightMs\":");
      long lms = (j >= 0) ? r.substring(j + 10).toInt() : 1000;
      if (lms < 100) lms = 100;
      if (lms > 60000) lms = 60000;
      lightMs = lms;
      if (r.indexOf("\"test\":true") >= 0) {
        int tsec = (sirenSeconds > 0) ? (sirenSeconds > 10 ? 10 : (int)sirenSeconds) : 3;
        testUntil = millis() + (unsigned long)tsec * 1000UL;
        Serial.printf("PANEL TESTI: siren %d sn\n", tsec);
        dbPatch("/alarm", "{\"test\":false}");
      }
      bool fbTrig = r.indexOf("\"triggered\":true") >= 0;
      if (!fbPending && !offPending && !mutePending) { sirenOn = fbSiren; alarmActive = fbTrig; }   // yazılmamış yerel alarmın üzerine yazma
      Serial.println(sirenOn ? "SIREN ACIK" : "siren kapali");
    }
    // 4) Cihaz durumunu panele bildir (20 sn'de bir)
    if (lastStatus == 0 || vSeen || millis() - lastStatus > 20000) {   // ışın durumu değişince hemen
      vSeen = false;
      String j = String("{\"alici\":{\"lastSeen\":{\".sv\":\"timestamp\"},\"rssi\":") + WiFi.RSSI() + ",\"fw\":\"" + FW + "\",\"wired\":true,\"rf\":\"" + (rfCode[0] ? "1" : "0") + (rfCode[1] ? "1" : "0") + (rfCode[2] ? "1" : "0") + (rfCode[3] ? "1" : "0") + "\",\"contact\":" + (vContact ? "true" : "false") + "}}";
      if (dbPatch("/status", j)) lastStatus = millis(); else vSeen = true;
    }
  }
  
  // Işın izleme (Firebase'e bağlı değil): ışın uzun süre kesik kalırsa uyar
  {
    unsigned long nm = millis();
    unsigned long cs = contactSince;
    if (!cs) beamNotified = false;
    else if (!beamNotified && beamWarnMin > 0 && nm - cs > (unsigned long)beamWarnMin * 60000UL) {
      beamNotified = true; evBeam = true;
      notify(String("⚠️ Bariyer ışını ") + (int)beamWarnMin + " dakikadır kesik görünüyor. Kablo kopmuş, bariyer kaymış veya önünde engel olabilir.");
    }
  }

  // Nabız: dış bir izleme servisine (ör. healthchecks.io) dakikada bir "yaşıyorum" bilgisi
  if (pingUrl != "" && WiFi.status() == WL_CONNECTED && millis() - lastPing > 60000) {
    lastPing = millis();
    WiFiClientSecure pc; pc.setInsecure();
    HTTPClient ph; ph.setTimeout(6000);
    if (ph.begin(pc, pingUrl)) { ph.GET(); ph.end(); }
  }

  // 1 sn bekle; ama kumanda/alarm/susturma gelirse beklemeyi hemen bırak
  for (int i = 0; i < 50; i++) {
    if (rfArmCmd >= 0 || fbPending || mutePending || rfLearnDone || vSeen) break;
    delay(20);
  }
}
