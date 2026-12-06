// KeyNest - hardware password vault for the Waveshare ESP32-S3-LCD-1.47 (ST7789 172x320)
//
// Features: PIN lock (single BOOT button), AES-256-GCM encrypted storage, USB keyboard typing,
//           serial protocol used by the KeyNest Manager (keynest_app.py).
//
// Arduino IDE > Tools:
//   Board: ESP32S3 Dev Module        USB CDC On Boot: Enabled
//   USB Mode: USB-OTG (TinyUSB)      Flash Size: 16MB     PSRAM: OPI PSRAM
//   Partition Scheme: any 16MB scheme (the default also works)
// Library: "GFX Library for Arduino" (Moon On Our Nation)
//
// Upload tip: in TinyUSB mode the board does not reset itself for uploading.
// Unplug it, hold BOOT, plug it in, release BOOT, then upload. Replug afterwards.
//
// BUTTON (BOOT, IO0):  short press = NEXT   hold ~1 s = SELECT   hold ~2.5 s = BACK
// While you hold, the bottom line shows which action you will get when you release.

#include <Arduino_GFX_Library.h>
#include <Preferences.h>
#include "USB.h"
#include "USBHIDKeyboard.h"
#include "mbedtls/md.h"
#include "mbedtls/gcm.h"
#include "esp_random.h"

#if ARDUINO_USB_MODE
#error "Tools > USB Mode must be: USB-OTG (TinyUSB)"
#endif
#if !ARDUINO_USB_CDC_ON_BOOT
#error "Tools > USB CDC On Boot must be: Enabled"
#endif

// ===================== Board pins =====================
#define PIN_LCD_MOSI 45
#define PIN_LCD_SCLK 40
#define PIN_LCD_CS   42
#define PIN_LCD_DC   41
#define PIN_LCD_RST  39
#define PIN_LCD_BL   48       // active HIGH on this board (confirmed by test)
#define PIN_BTN       0       // BOOT button (confirmed by test)
#define PIN_RGB      38       // WS2812 RGB LED

// ===================== Settings =====================
#define FW_VERSION    "v1.0.0"
#define PIN_LEN       6       // number of PIN digits
#define PIN_RANDOM_START 0    // 0 = every PIN digit starts at 0; 1 = random start digit
#define MAX_ITEMS     64
#define PBKDF2_ITERS  20000UL   // lower this if unlocking feels too slow
#define DEBOUNCE_MS   40
#define SHORT_MAX_MS  600       // below this = NEXT
#define SELECT_MAX_MS 2000      // below this = SELECT, above = BACK
#define AUTOLOCK_MS   180000UL  // default auto-lock (changeable in Settings)
#define LED_LEVEL     40        // default LED brightness 0-255 (changeable in Settings)
#define REVEAL_WAIT_S 20        // seconds the device waits for you to approve a password read

// ===================== Colors (RGB565) =====================
#define RGB565(r, g, b) ((uint16_t)((((r) & 0xF8) << 8) | (((g) & 0xFC) << 3) | ((b) >> 3)))
// Palette shared with the PC app: dark base, three blues, green, red (+ white text)
#define C_BG      (gLight ? RGB565(245,247,250) : RGB565(21,27,38))
#define C_PANEL   (gLight ? RGB565(230,235,242) : RGB565(32,42,56))
#define C_BLUE1   RGB565(58,83,112)
#define C_BLUE2   RGB565(77,123,164)
#define C_BLUE3   (gLight ? RGB565(58,83,112) : RGB565(170,190,210))
#define C_GREEN   RGB565(47,133,101)
#define C_RED     RGB565(190,75,83)
#define C_WHITE   (gLight ? RGB565(21,27,38) : RGB565(245,247,250))
// aliases used across the code
#define C_ACCENT  C_BLUE2
#define C_ACCENT2 C_BLUE1
#define C_CYAN    C_BLUE2
#define C_GREY    C_BLUE3     // secondary text
#define C_DGREY   C_BLUE1     // dim outlines
#define C_PINK    C_RED
#define C_AMBER   C_BLUE3

// ===================== Types (all declared before the first function) =====================
enum Ev { EV_NONE, EV_NEXT, EV_SELECT, EV_BACK };
enum LedMode { LED_OFF, LED_LOCKED, LED_OPEN, LED_BUSY, LED_ERROR };
enum ActKind { A_USER, A_EMAIL, A_PASS, A_USER_PASS, A_EMAIL_PASS, A_SHOW };

struct Item {
  char name[32];
  char user[128];
  char email[64];
  char pass[128];
  char url[128], notes[256];
};

struct Req {
  bool hasId, hasName, hasUser, hasEmail, hasPass, hasI, hasEpoch, over;
  long id, i, epoch;
  char cmd[16];
  char name[32];
  char user[128];
  char email[64];
  char pass[128];
  char url[128], notes[256];
};

typedef const char* (*NameFn)(int);
typedef int (*CountFn)();

// ===================== Globals =====================
Arduino_DataBus *bus = new Arduino_ESP32SPI(PIN_LCD_DC, PIN_LCD_CS, PIN_LCD_SCLK, PIN_LCD_MOSI, GFX_NOT_DEFINED);
Arduino_GFX *gfx = new Arduino_ST7789(bus, PIN_LCD_RST, 1 /*landscape*/, true /*IPS*/, 172, 320, 34, 0, 34, 0);
USBHIDKeyboard Keyboard;

static const char MAGIC[] = "KEYNEST-OK";

static Item     gItems[MAX_ITEMS];
static int      gCount = 0;
static uint8_t  gKey[32];
static bool     gUnlocked = false;   // vault key is in RAM
static bool     gLock = false;       // request: go back to the lock screen
static bool     gDirty = false;      // PC changed the list: screens must redraw
static uint32_t gLastActivity = 0;
static long     gEpoch = 0;          // time sent by the PC (for the future TOTP feature)
static int      gOrd[MAX_ITEMS];     // display order: item indexes sorted by name
static uint32_t gGen = 0;            // bumps whenever the list changes
static uint32_t gAutolockMs = AUTOLOCK_MS;
static uint8_t  gLedLevel = LED_LEVEL;
static uint8_t gWipe = 0, gTyping = 6, gBrightness = 255;
static volatile bool gUsbLost = false;
static bool gLight = false;
static bool     gAutoEnter = true;   // press Enter after typing a login pair

static const char* gLbl[3] = {"NEXT", "SELECT", "BACK"};
static int  gHintState = 0;
static bool gStable = false, gRaw = false;
static uint32_t gRawAt = 0, gPressAt = 0;

static LedMode gLed = LED_OFF;
static uint32_t gLedLast = 0;

static char gLine[8192];
static int  gLineLen = 0;
static bool gLineOver = false;

// ===================== Small UI helpers =====================
static void T(const char* s, int x, int y, int size, uint16_t fg) {
  gfx->setTextSize(size);
  gfx->setTextColor(fg, C_BG);
  gfx->setCursor(x, y);
  gfx->print(s);
}

static void TC(const char* s, int y, int size, uint16_t fg) {
  int w = (int)strlen(s) * 6 * size;
  int x = (gfx->width() - w) / 2;
  if (x < 0) x = 0;
  T(s, x, y, size, fg);
}

static void truncCopy(char* dst, const char* src, size_t maxChars) {
  size_t n = strlen(src);
  if (n > maxChars) n = maxChars;
  memcpy(dst, src, n);
  dst[n] = 0;
}

static void setLabels(const char* a, const char* b, const char* c) {
  gLbl[0] = a; gLbl[1] = b; gLbl[2] = c;
}

static void drawFooter(int st) {
  gHintState = st;
  gfx->fillRect(8, 144, 304, 22, C_BG);
  if (st == 0) {
    gfx->setTextSize(1);
    gfx->setCursor(14, 150);
    gfx->setTextColor(C_CYAN, C_BG);   gfx->print("tap ");
    gfx->setTextColor(C_GREY, C_BG);  gfx->print(gLbl[0]);
    gfx->setTextColor(C_GREEN, C_BG);  gfx->print("    hold ");
    gfx->setTextColor(C_GREY, C_BG);  gfx->print(gLbl[1]);
    gfx->setTextColor(C_PINK, C_BG);   gfx->print("    long ");
    gfx->setTextColor(C_GREY, C_BG);  gfx->print(gLbl[2]);
  } else {
    uint16_t col = (st == 1) ? C_CYAN : (st == 2 ? C_GREEN : C_PINK);
    int w = (int)strlen(gLbl[st - 1]) * 12 + 20;
    gfx->fillRoundRect(14, 145, w, 18, 5, col);
    gfx->setTextSize(2);
    gfx->setTextColor(C_BG, col);
    gfx->setCursor(24, 146);
    gfx->print(gLbl[st - 1]);
  }
}

static uint16_t mixc(int r1, int g1, int b1, int r2, int g2, int b2, int t, int n) {
  return RGB565(r1 + (r2 - r1) * t / n, g1 + (g2 - g1) * t / n, b1 + (b2 - b1) * t / n);
}

static void drawPadlock(int x, int y, uint16_t col, bool open) {
  if (open) gfx->drawRoundRect(x + 5, y - 2, 8, 9, 3, col);   // lifted shackle
  else      gfx->drawRoundRect(x + 2, y, 8, 9, 3, col);       // closed shackle
  gfx->fillRoundRect(x, y + 6, 12, 9, 2, col);
  gfx->fillRect(x + 5, y + 9, 2, 3, C_BG);                 // keyhole
}

static void drawHeader(const char* title) {
  char buf[20];
  truncCopy(buf, title, 18);
  T(buf, 12, 10, 2, C_CYAN);
  drawPadlock(294, 10, gUnlocked ? C_GREEN : C_AMBER, gUnlocked);
  for (int i = 0; i < 30; i++) {       // blue 1 -> blue 2 -> blue 3 line
    uint16_t c = (i < 15) ? mixc(58, 83, 112, 77, 123, 164, i, 14)
                          : mixc(77, 123, 164, 170, 190, 210, i - 15, 14);
    gfx->fillRect(10 + i * 10, 31, 10, 2, c);
  }
}

// ===================== RGB LED (WS2812 on IO38) =====================
// Colors are full strength; LED_LEVEL (top of the file) sets the overall brightness.
static void ledColor(uint8_t r, uint8_t g, uint8_t b, uint32_t f256) {   // f256: 256 = full
  uint32_t k = (uint32_t)gLedLevel * f256;
  neopixelWrite(PIN_RGB, (uint8_t)((uint32_t)r * k / (255UL * 256UL)),
                         (uint8_t)((uint32_t)g * k / (255UL * 256UL)),
                         (uint8_t)((uint32_t)b * k / (255UL * 256UL)));
}

static void ledTick() {
  uint32_t now = millis();
  if (now - gLedLast < 30) return;
  gLedLast = now;
  switch (gLed) {
    case LED_LOCKED: {                         // slow blue breathing
      uint32_t t = now % 3000;
      uint32_t v = (t < 1500) ? t : 3000 - t;  // 0..1500
      ledColor(59, 130, 246, 30 + (v * 226) / 1500);
      break;
    }
    case LED_OPEN:  ledColor(46, 230, 160, 256);  break;   // steady green
    case LED_BUSY:  ledColor(165, 200, 255, 256); break;   // light blue
    case LED_ERROR: ledColor(255, 77, 94, 256);   break;   // red
    default:        ledColor(0, 0, 0, 256);       break;
  }
}

static void ledSet(LedMode m) {
  gLed = m;
  gLedLast = 0;
  ledTick();
}

static void ledSplash(uint32_t ms) {           // two slow sweeps blue 1 -> 2 -> 3
  uint32_t t0 = millis();
  while (millis() - t0 < ms) {
    uint32_t ph = (((millis() - t0) * 2000UL / ms) % 1000UL);
    int r, g, b;
    if (ph < 500) { r = 30 + (59 - 30) * ph / 500;  g = 63 + (130 - 63) * ph / 500;  b = 143 + (246 - 143) * ph / 500; }
    else          { ph -= 500; r = 59 + (165 - 59) * ph / 500; g = 130 + (200 - 130) * ph / 500; b = 246 + (255 - 246) * ph / 500; }
    ledColor(r, g, b, 256);
    delay(15);
  }
}

// ===================== Button: short / hold / long hold =====================
static Ev pollButton() {
  ledTick();
  uint32_t now = millis();
  bool raw = (digitalRead(PIN_BTN) == LOW);
  if (raw != gRaw) { gRaw = raw; gRawAt = now; }

  Ev ev = EV_NONE;
  if (gStable != gRaw && (now - gRawAt) >= DEBOUNCE_MS) {
    gStable = gRaw;
    if (gStable) {
      gPressAt = now;
    } else {
      uint32_t d = now - gPressAt;
      ev = (d < SHORT_MAX_MS) ? EV_NEXT : (d < SELECT_MAX_MS ? EV_SELECT : EV_BACK);
    }
  }

  int st = 0;
  if (gStable) {
    uint32_t d = now - gPressAt;
    st = (d < SHORT_MAX_MS) ? 1 : (d < SELECT_MAX_MS ? 2 : 3);
  }
  if (st != gHintState) drawFooter(st);
  return ev;
}

// ===================== Crypto =====================
static void fillRandom(uint8_t* b, size_t n) {
  for (size_t i = 0; i < n; i++) b[i] = (uint8_t)(esp_random() ^ micros());
}

static void hmacSha256(const uint8_t* key, size_t klen, const uint8_t* msg, size_t mlen, uint8_t out[32]) {
  mbedtls_md_hmac(mbedtls_md_info_from_type(MBEDTLS_MD_SHA256), key, klen, msg, mlen, out);
}

// PBKDF2-HMAC-SHA256, one 32-byte output block
static void pbkdf2(const char* pin, const uint8_t* salt, size_t saltLen, uint32_t iters, uint8_t out[32]) {
  const uint8_t* key = (const uint8_t*)pin;
  size_t klen = strlen(pin);
  uint8_t buf[32];
  memcpy(buf, salt, saltLen);
  buf[saltLen + 0] = 0; buf[saltLen + 1] = 0; buf[saltLen + 2] = 0; buf[saltLen + 3] = 1;
  uint8_t u[32], t[32], nx[32];
  hmacSha256(key, klen, buf, saltLen + 4, u);
  memcpy(t, u, 32);
  for (uint32_t i = 1; i < iters; i++) {
    hmacSha256(key, klen, u, 32, nx);
    memcpy(u, nx, 32);
    for (int j = 0; j < 32; j++) t[j] ^= u[j];
  }
  memcpy(out, t, 32);
}

// Persistent counter: guarantees a nonce is never reused with the same key.
static uint32_t nextCounter() {
  Preferences p;
  p.begin("keynest", false);
  uint32_t c = p.getUInt("ctr", 0) + 1;
  p.putUInt("ctr", c);
  p.end();
  return c;
}

// out = nonce(12) | ciphertext | tag(16). Returns total length, 0 on failure.
static size_t sealBlob(const uint8_t* k, const uint8_t* plain, size_t len, uint8_t* out) {
  uint32_t c = nextCounter();
  out[0] = c; out[1] = c >> 8; out[2] = c >> 16; out[3] = c >> 24;
  fillRandom(out + 4, 8);
  mbedtls_gcm_context g;
  mbedtls_gcm_init(&g);
  size_t total = 0;
  if (mbedtls_gcm_setkey(&g, MBEDTLS_CIPHER_ID_AES, k, 256) == 0 &&
      mbedtls_gcm_crypt_and_tag(&g, MBEDTLS_GCM_ENCRYPT, len, out, 12, NULL, 0,
                                plain, out + 12, 16, out + 12 + len) == 0) {
    total = 12 + len + 16;
  }
  mbedtls_gcm_free(&g);
  return total;
}

static bool openBlob(const uint8_t* k, const uint8_t* blob, size_t blen, uint8_t* plain, size_t* plen) {
  if (blen < 28) return false;
  size_t len = blen - 28;
  mbedtls_gcm_context g;
  mbedtls_gcm_init(&g);
  bool ok = (mbedtls_gcm_setkey(&g, MBEDTLS_CIPHER_ID_AES, k, 256) == 0) &&
            (mbedtls_gcm_auth_decrypt(&g, len, blob, 12, NULL, 0, blob + 12 + len, 16, blob + 12, plain) == 0);
  mbedtls_gcm_free(&g);
  if (ok) *plen = len;
  return ok;
}

// ===================== Saved settings =====================
static void loadSettings() {
  Preferences p;
  p.begin("keynest", true);
  uint8_t mins = p.getUChar("alk", (uint8_t)(AUTOLOCK_MS / 60000UL));
  if (mins < 1 || mins > 60) mins = (uint8_t)(AUTOLOCK_MS / 60000UL);
  gAutolockMs = (uint32_t)mins * 60000UL;
  gLedLevel = p.getUChar("led", LED_LEVEL);
  gWipe = p.getUChar("wipe",0); if(gWipe!=5 && gWipe!=10 && gWipe!=15) gWipe=0;
  gTyping=p.getUChar("typing",6); if(gTyping!=6 && gTyping!=20 && gTyping!=50) gTyping=6;
  gBrightness=p.getUChar("bright",255);
  gLight=p.getBool("light",false);
  gAutoEnter = p.getUChar("ent", 1) != 0;
  p.end();
}
static void saveSettings() {
  Preferences p;
  p.begin("keynest", false);
  p.putUChar("alk", (uint8_t)(gAutolockMs / 60000UL));
  p.putUChar("led", gLedLevel);
  p.putUChar("wipe",gWipe); p.putUChar("typing",gTyping); p.putBool("light",gLight); p.putUChar("bright",gBrightness);
  p.putUChar("ent", gAutoEnter ? 1 : 0);
  p.end();
}

// ===================== Vault storage (NVS) =====================
// A/B snapshots: write and authenticate the inactive bank before committing its pointer.
// NVS commits individual keys; the active-bank key is the only transaction commit point.
static uint8_t activeBank() {
  Preferences p; p.begin("keynest", true); uint8_t b = p.getUChar("bank", 0); p.end(); return b;
}
static const char* bankName(uint8_t b) { return b == 1 ? "knvault1" : "knvault2"; }
static bool vaultExists() {
  if (activeBank()) return true;
  Preferences p; p.begin("keynest", true); bool ok = p.getBytesLength("chk") > 0; p.end(); return ok;
}
static void rebuildOrder() {
  for (int i=0;i<gCount;i++) { int j=i-1; while(j>=0 && strcasecmp(gItems[gOrd[j]].name,gItems[i].name)>0) { gOrd[j+1]=gOrd[j]; j--; } gOrd[j+1]=i; }
}
static void touch() { gDirty=true; gGen++; rebuildOrder(); }
static uint8_t vaultSalt[16];
static bool commitVault(const uint8_t* key, const uint8_t* salt) {
  uint8_t old=activeBank(), next=old==1?2:1;
  Preferences p; if (!p.begin(bankName(next),false)) return false;
  bool ok=p.clear() && p.putBytes("salt",salt,16)==16;
  // Encrypted count and records; no plaintext account metadata in new storage.
  uint8_t header[sizeof(MAGIC)+1], blob[sizeof(Item)+28], check[sizeof(Item)];
  memcpy(header,MAGIC,sizeof(MAGIC)); header[sizeof(MAGIC)]=gCount;
  for(int i=-1;ok && i<gCount;i++) {
    char name[8]; if(i<0) strcpy(name,"chk"); else snprintf(name,sizeof(name),"e%d",i);
    const uint8_t* data=i<0?header:reinterpret_cast<const uint8_t*>(&gItems[i]);
    size_t len=i<0?sizeof(header):sizeof(Item), n=sealBlob(key,data,len,blob), got=0;
    ok=n && p.putBytes(name,blob,n)==n && p.getBytes(name,blob,sizeof(blob))==n && openBlob(key,blob,n,check,&got) && got==len && memcmp(check,data,len)==0;
  }
  memset(check,0,sizeof(check)); p.end(); if(!ok) return false;
  Preferences root; if(!root.begin("keynest",false)) return false;
  ok=root.putUChar("bank",next)==1; root.end(); if(!ok) return false;
  // Retire the old copy only after commit. This is logical deletion, not flash sanitization.
  if(old) { if(p.begin(bankName(old),false)) { p.clear(); p.end(); } }
  else if(root.begin("keynest",false)) { root.remove("chk"); root.remove("salt"); root.remove("n"); for(int i=0;i<MAX_ITEMS;i++){char k[8];snprintf(k,sizeof(k),"e%d",i);root.remove(k);} root.end(); }
  return true;
}
static bool createVault(const char* pin) {
  fillRandom(vaultSalt,16); pbkdf2(pin,vaultSalt,16,PBKDF2_ITERS,gKey); gCount=0;
  gUnlocked=commitVault(gKey,vaultSalt); return gUnlocked;
}
static bool tryUnlock(const char* pin) {
  uint8_t bank=activeBank(); Preferences p;
  if(!p.begin(bank?bankName(bank):"keynest",true)) return false;
  uint8_t blob[sizeof(Item)+28], plain[sizeof(Item)], key[32]; size_t len=0;
  bool ok=p.getBytes("salt",vaultSalt,16)==16;
  pbkdf2(pin,vaultSalt,16,PBKDF2_ITERS,key);
  size_t n=p.getBytes("chk",blob,sizeof(blob));
  ok=ok && openBlob(key,blob,n,plain,&len);
  ok=ok && (bank ? (len==sizeof(MAGIC)+1 && !memcmp(plain,MAGIC,sizeof(MAGIC))) : (len==sizeof(MAGIC)-1 && !memcmp(plain,MAGIC,len)));
  int count=ok?(bank?plain[sizeof(MAGIC)]:p.getUChar("n",0)):0;
  ok=ok && count<=MAX_ITEMS;
  for(int i=0;ok && i<count;i++) {
    char name[8]; snprintf(name,sizeof(name),"e%d",i); n=p.getBytes(name,blob,sizeof(blob));
    ok=openBlob(key,blob,n,plain,&len); if(!ok) break;
    Item& it=gItems[i]; memset(&it,0,sizeof(it));
    if(bank) { ok=len==sizeof(Item); if(ok) memcpy(&it,plain,len); }
    else { // Legacy v0.2/v0.3 record decoder; preserve all original fields.
      bool modern=len>=1 && plain[0]==0xFE; size_t h=modern?5:3;
      if(len<h){ok=false;break;}
      size_t nl=plain[modern?1:0],ul=plain[modern?2:1],el=modern?plain[3]:0,ps=plain[modern?4:2];
      ok=nl<sizeof(it.name)&&ul<sizeof(it.user)&&el<sizeof(it.email)&&ps<sizeof(it.pass)&&h+nl+ul+el+ps==len;
      if(ok){const uint8_t* q=plain+h;memcpy(it.name,q,nl);q+=nl;memcpy(it.user,q,ul);q+=ul;memcpy(it.email,q,el);q+=el;memcpy(it.pass,q,ps);}
    }
  }
  p.end(); memset(plain,0,sizeof(plain));
  if(ok){memcpy(gKey,key,32);gCount=count;gUnlocked=true;rebuildOrder();} else {memset(gItems,0,sizeof(gItems));gCount=0;}
  memset(key,0,sizeof(key)); return ok;
}
static bool changePin(const char* pin) {
  uint8_t salt[16], key[32]; fillRandom(salt,16); pbkdf2(pin,salt,16,PBKDF2_ITERS,key);
  bool ok=commitVault(key,salt); if(ok){memcpy(gKey,key,32);memcpy(vaultSalt,salt,16);} memset(key,0,32); return ok;
}
static void wipeVault() {
  Preferences p; if(p.begin("keynest",false)){p.putBool("wiping",true);p.end();}
  for(uint8_t b=1;b<=2;b++) if(p.begin(bankName(b),false)){p.clear();p.end();}
  if(p.begin("keynest",false)){p.clear();p.end();} ESP.restart();
}

static void lockNow() {
  memset(gKey, 0, sizeof(gKey));
  memset(gItems, 0, sizeof(gItems));
  gUnlocked = false;
  gCount = 0; Keyboard.releaseAll();
}

// Failed-attempt counter lives in flash so it survives unplugging.
static uint32_t loadFails() {
  Preferences p;
  p.begin("keynest", true);
  uint32_t f = p.getUInt("fails", 0);
  p.end();
  return f;
}
static void saveFails(uint32_t f) {
  Preferences p;
  p.begin("keynest", false);
  p.putUInt("fails", f);
  p.end();
}
static uint32_t failDelaySec(uint32_t f) {
  if (f < 3) return 0;
  if (f == 3) return 5;
  if (f == 4) return 30;
  if (f == 5) return 300;
  return 900;
}

// ===================== PC protocol (JSON lines over USB serial) =====================
static void skipWs(const char*& p) {
  while (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n') p++;
}

static bool jsonString(const char*& p, char* out, size_t cap, bool& over) {
  if (*p != '"') return false;
  p++;
  size_t n = 0;
  while (*p && *p != '"') {
    char c = *p++;
    if (c == '\\') {
      if (!*p) return false;
      char e = *p++;
      switch (e) {
        case '"': c = '"'; break;
        case '\\': c = '\\'; break;
        case '/': c = '/'; break;
        case 'n': c = '\n'; break;
        case 'r': c = '\r'; break;
        case 't': c = '\t'; break;
        case 'b': c = '\b'; break;
        case 'f': c = '\f'; break;
        case 'u': {
          unsigned v = 0;
          for (int k = 0; k < 4; k++) {
            char h = *p;
            if (!h) return false;
            p++;
            v <<= 4;
            if (h >= '0' && h <= '9') v |= h - '0';
            else if (h >= 'a' && h <= 'f') v |= h - 'a' + 10;
            else if (h >= 'A' && h <= 'F') v |= h - 'A' + 10;
            else return false;
          }
          if(v >= 0x80) return false;
          c = (char)v;
          break;
        }
        default: return false;
      }
    }
    if (c == 0) return false;
    if (out) {
      if (n + 1 < cap) out[n++] = c;
      else over = true;
    }
  }
  if (*p != '"') return false;
  p++;
  if (out) out[n] = 0;
  return true;
}

static bool parseReq(const char* s, Req& r) {
  memset(&r, 0, sizeof(r));
  const char* p = s;
  skipWs(p);
  if (*p != '{') return false;
  p++;
  skipWs(p);
  if (*p == '}') return true;
  while (true) {
    skipWs(p);
    char key[12];
    bool kover = false;
    if (!jsonString(p, key, sizeof(key), kover)) return false;
    skipWs(p);
    if (*p != ':') return false;
    p++;
    skipWs(p);
    if (*p == '"') {
      char* dst = NULL; size_t cap = 0; bool* has = NULL;
      if (!strcmp(key, "cmd"))       { dst = r.cmd;  cap = sizeof(r.cmd); }
      else if (!strcmp(key, "name")) { dst = r.name; cap = sizeof(r.name); has = &r.hasName; }
      else if (!strcmp(key, "user")) { dst = r.user; cap = sizeof(r.user); has = &r.hasUser; }
      else if (!strcmp(key, "email")) { dst = r.email; cap = sizeof(r.email); has = &r.hasEmail; }
      else if (!strcmp(key, "url")) { dst=r.url; cap=sizeof(r.url); }
      else if (!strcmp(key, "notes")) { dst=r.notes; cap=sizeof(r.notes); }
      else if (!strcmp(key, "pass")) { dst = r.pass; cap = sizeof(r.pass); has = &r.hasPass; }
      bool over = false;
      if (!jsonString(p, dst, cap, over)) return false;
      if (over) r.over = true;
      if (has) *has = true;
    } else {
      const char* st = p;
      while (*p && *p != ',' && *p != '}') p++;
      if (!strcmp(key, "id"))         { r.id = strtol(st, NULL, 10); r.hasId = true; }
      else if (!strcmp(key, "i"))     { char* end; r.i = strtol(st, &end, 10); const char* tail=end; skipWs(tail); if(end==st || tail!=p) return false; r.hasI = true; }
      else if (!strcmp(key, "epoch")) { r.epoch = strtol(st, NULL, 10); r.hasEpoch = true; }
    }
    skipWs(p);
    if (*p == ',') { p++; continue; }
    if (*p == '}') return true;
    return false;
  }
}

static void rBegin(const Req& r, bool ok) {
  Serial.print("{\"id\":");
  if (r.hasId) Serial.print(r.id); else Serial.print("null");
  Serial.print(ok ? ",\"ok\":true" : ",\"ok\":false");
}
static void rOk(const Req& r)  { rBegin(r, true); Serial.print("}\n"); }
static void rErr(const Req& r, const char* code) {
  rBegin(r, false);
  Serial.print(",\"err\":\"");
  Serial.print(code);
  Serial.print("\"}\n");
}
static void printJsonStr(const char* s) {
  Serial.print('"');
  for (; *s; s++) {
    unsigned char c = (unsigned char)*s;
    if (c == '"' || c == '\\') { Serial.print('\\'); Serial.print((char)c); }
    else if (c < 0x20) { char b[8]; snprintf(b, sizeof(b), "\\u%04x", c); Serial.print(b); }
    else if (c >= 0x7f) Serial.print((char)c);
    else Serial.print((char)c);
  }
  Serial.print('"');
}

// The PC asked to read passwords. Every single request needs approval on the device:
// HOLD the button to allow. A tap, a long hold or doing nothing for REVEAL_WAIT_S seconds denies.
static bool askReveal(bool bulk, int index) {
  LedMode prevLed = gLed;
  ledSet(LED_BUSY);
  setLabels("DENY", "ALLOW", "DENY");
  gfx->fillScreen(C_BG);
  drawHeader("KeyNest");
  TC("Allow the PC to read", 44, 2, C_WHITE);
  TC(bulk ? "ALL passwords?" : "One password?", 66, 2, C_WHITE);
  if(!bulk) TC(gItems[index].name, 82, 1, C_GREY);
  TC("Only if YOU just asked for it", 96, 1, C_GREY);
  drawFooter(0);
  while (gStable) { pollButton(); delay(5); }       // ignore a press that was already in progress
  uint32_t t0 = millis();
  int lastShown = -1;
  bool allow = false;
  while (!gUsbLost && !gLock && millis() - t0 < (uint32_t)REVEAL_WAIT_S * 1000UL) {
    int left = REVEAL_WAIT_S - (int)((millis() - t0) / 1000UL);
    if (left != lastShown) {
      char b[28];
      snprintf(b, sizeof(b), "Auto-deny in %2ds", left);
      T(b, 107, 112, 1, C_GREY);
      lastShown = left;
    }
    Ev e = pollButton();
    if (e == EV_SELECT) { allow = true; break; }
    if (e != EV_NONE) break;
    delay(5);
  }
  gLastActivity = millis();
  gDirty = true;                                    // screens redraw themselves
  ledSet(prevLed);
  return allow && !gUsbLost && !gLock;
}

static void handleReq(Req& r) {
  if (!strcmp(r.cmd, "hello")) {
    rBegin(r, true);
    Serial.print(",\"device\":\"KeyNest\",\"fw\":\"" FW_VERSION "\",\"locked\":");
    Serial.print(gUnlocked && !gLock && !gUsbLost ? "false" : "true");
    if(gUnlocked && !gLock && !gUsbLost) {
    Serial.print(",\"count\":");
    Serial.print(gCount);
    Serial.print(",\"max\":");
    Serial.print(MAX_ITEMS);
    }
    Serial.print("}\n");
    return;
  }
  if (!strcmp(r.cmd, "settime")) {
    if (!r.hasEpoch) { rErr(r, "bad_args"); return; }
    gEpoch = r.epoch;
    rOk(r);
    return;
  }
  if (!gUnlocked || gLock || gUsbLost) { rErr(r, "locked"); return; }
  gLastActivity = millis();      // PC work keeps the device from auto-locking

  if (!strcmp(r.cmd, "list")) {
    rBegin(r, true);
    Serial.print(",\"items\":[");
    for (int i = 0; i < gCount; i++) {
      if (i) Serial.print(',');
      Serial.print("{\"i\":");
      Serial.print(i);
      Serial.print(",\"name\":");
      printJsonStr(gItems[i].name);
      Serial.print(",\"user\":");
      printJsonStr(gItems[i].user);
      Serial.print(",\"email\":");
      printJsonStr(gItems[i].email);
      Serial.print(",\"url\":"); printJsonStr(gItems[i].url);
      Serial.print(",\"notes\":"); printJsonStr(gItems[i].notes);
      Serial.print('}');
    }
    Serial.print("]}\n");
    return;
  }
  if (!strcmp(r.cmd, "reveal") || !strcmp(r.cmd, "export")) {
    bool bulk=!strcmp(r.cmd,"export");
    if(!bulk && (!r.hasI || r.i<0 || r.i>=gCount)){rErr(r,"bad_index");return;}
    if (!askReveal(bulk,r.i)) { rErr(r, "denied"); return; }
    rBegin(r, true);
    Serial.print(",\"items\":[");
    for (int i = bulk?0:r.i; i < (bulk?gCount:r.i+1); i++) {
      if (bulk && i) Serial.print(',');
      Serial.print("{\"i\":");
      Serial.print(i);
      Serial.print(",\"pass\":");
      printJsonStr(gItems[i].pass);
      Serial.print('}');
    }
    Serial.print("]}\n");
    return;
  }
  if (!strcmp(r.cmd,"health")) {
    rBegin(r,true); Serial.print(",\"items\":[");
    for(int i=0;i<gCount;i++) { if(i)Serial.print(','); Item& it=gItems[i]; bool reused=false,duplicate=false;
      for(int j=0;j<gCount;j++) if(i!=j){if(it.pass[0] && !strcmp(it.pass,gItems[j].pass))reused=true;if(!strcasecmp(it.name,gItems[j].name)&&!strcmp(it.user,gItems[j].user)&&!strcmp(it.email,gItems[j].email))duplicate=true;}
      Serial.printf("{\"i\":%d,\"missing\":%s,\"weak\":%s,\"reused\":%s,\"duplicate\":%s}",i,it.pass[0]?"false":"true",strlen(it.pass)<12?"true":"false",reused?"true":"false",duplicate?"true":"false");
    } Serial.print("]}\n"); return;
  }
  if (!strcmp(r.cmd, "add")) {
    if (gCount >= MAX_ITEMS) { rErr(r, "full"); return; }
    if (r.over || !r.hasName || !r.name[0] || !r.hasPass) { rErr(r, "bad_args"); return; }
    Item& it = gItems[gCount];
    memset(&it, 0, sizeof(it));
    strlcpy(it.name, r.name, sizeof(it.name));
    strlcpy(it.user, r.hasUser ? r.user : "", sizeof(it.user));
    strlcpy(it.email, r.hasEmail ? r.email : "", sizeof(it.email));
    strlcpy(it.pass, r.pass, sizeof(it.pass));
    strlcpy(it.url,r.url,sizeof(it.url)); strlcpy(it.notes,r.notes,sizeof(it.notes));
    gCount++;
    if (!commitVault(gKey,vaultSalt)) {
      gCount--;
      memset(&it, 0, sizeof(it));
      rErr(r, "storage");
      return;
    }
    touch();
    rOk(r);
    return;
  }
  if (!strcmp(r.cmd, "update")) {
    if (!r.hasI || r.i < 0 || r.i >= gCount) { rErr(r, "bad_index"); return; }
    if (r.over || !r.hasName || !r.name[0]) { rErr(r, "bad_args"); return; }
    Item& it = gItems[r.i];
    Item backup = it;
    strlcpy(it.name, r.name, sizeof(it.name));
    strlcpy(it.user, r.hasUser ? r.user : "", sizeof(it.user));
    strlcpy(it.email, r.hasEmail ? r.email : "", sizeof(it.email));
    strlcpy(it.url,r.url,sizeof(it.url)); strlcpy(it.notes,r.notes,sizeof(it.notes));
    if (r.hasPass) strlcpy(it.pass, r.pass, sizeof(it.pass));
    if (!commitVault(gKey,vaultSalt)) { it = backup; rErr(r, "storage"); return; }
    touch();
    rOk(r);
    return;
  }
  if (!strcmp(r.cmd, "delete")) {
    if (!r.hasI || r.i < 0 || r.i >= gCount) { rErr(r, "bad_index"); return; }
    Item removed=gItems[r.i];
    for(int j=r.i;j<gCount-1;j++) gItems[j]=gItems[j+1];
    gCount--;
    if(!commitVault(gKey,vaultSalt)){for(int j=gCount;j>r.i;j--)gItems[j]=gItems[j-1];gItems[r.i]=removed;gCount++;rErr(r,"storage");return;}
    memset(&gItems[gCount],0,sizeof(Item));
    touch();
    rOk(r);
    return;
  }
  rErr(r, "unknown_cmd");
}

static void servicePC() {
  while (Serial.available()) {
    if(gUsbLost && gUnlocked) gLock=true;
    int c = Serial.read();
    if (c < 0) break;
    if (c == '\n') {
      Req r;
      if (gLineOver) {
        memset(&r, 0, sizeof(r));
        rErr(r, "bad_args");
      } else {
        gLine[gLineLen] = 0;
        if (parseReq(gLine, r)) handleReq(r);
        else { memset(&r, 0, sizeof(r)); rErr(r, "bad_args"); }
      }
      memset(&r,0,sizeof(r)); memset(gLine,0,sizeof(gLine));
      gLineLen = 0;
      gLineOver = false;
    } else if (c != '\r') {
      if (gLineLen < (int)sizeof(gLine) - 1) gLine[gLineLen++] = (char)c;
      else gLineOver = true;
    }
  }
}

static void waitMs(uint32_t ms) {
  uint32_t t = millis();
  while (millis() - t < ms) { servicePC(); ledTick(); delay(2); }
}

// ===================== Screens =====================
static void showMessage(const char* l1, const char* l2, uint16_t color, uint32_t ms) {
  gfx->fillScreen(C_BG);
  drawHeader("KeyNest");
  TC(l1, 70, 2, color);
  if (l2) TC(l2, 104, 1, C_GREY);
  gHintState = 0;
  if (ms) waitMs(ms);
}

static void countdown(uint32_t seconds) {
  for (uint32_t s = seconds; s > 0; s--) {
    char line[24];
    snprintf(line, sizeof(line), "Wait %us", (unsigned)s);
    showMessage(line, "Too many wrong attempts", C_RED, 1000);
  }
}

static void drawPin(const char* title, uint8_t pos, uint8_t cur) {
  const int bw = (PIN_LEN <= 4) ? 50 : 36;
  const int bh = 56;
  const int gap = (PIN_LEN <= 4) ? 16 : 8;
  const int total = PIN_LEN * bw + (PIN_LEN - 1) * gap;
  const int x0 = (gfx->width() - total) / 2;
  const int y = 60;
  gfx->fillScreen(C_BG);
  drawHeader("KeyNest");
  TC(title, 42, 1, C_GREY);
  for (uint8_t i = 0; i < PIN_LEN; i++) {
    int x = x0 + i * (bw + gap);
    if (i == pos) {                               // active digit
      gfx->fillRoundRect(x, y, bw, bh, 8, C_PANEL);
      gfx->drawRoundRect(x, y, bw, bh, 8, C_CYAN);
      gfx->drawRoundRect(x + 1, y + 1, bw - 2, bh - 2, 7, C_CYAN);
      char d[2] = { (char)('0' + cur), 0 };
      gfx->setTextSize(3);
      gfx->setTextColor(C_CYAN, C_PANEL);
      gfx->setCursor(x + (bw - 18) / 2, y + (bh - 24) / 2);
      gfx->print(d);
    } else if (i < pos) {                         // locked digit
      gfx->fillRoundRect(x, y, bw, bh, 8, C_PANEL);
      gfx->drawRoundRect(x, y, bw, bh, 8, C_BLUE1);
      gfx->fillCircle(x + bw / 2, y + bh / 2, 7, C_BLUE3);
    } else {                                      // empty
      gfx->drawRoundRect(x, y, bw, bh, 8, C_DGREY);
    }
  }
  drawFooter(0);
}

// Digit spinner. NEXT = +1, SELECT = lock the digit, BACK = delete the last digit.
// Every digit starts at 0 (set PIN_RANDOM_START to 1 for a random start digit).
static uint8_t startDigit() { return PIN_RANDOM_START ? (uint8_t)(esp_random() % 10) : 0; }
static bool enterPin(const char* title, char out[PIN_LEN + 1], bool allowCancel) {
  setLabels("+1", "OK", allowCancel ? "DEL/EXIT" : "DEL");
  uint8_t pos = 0;
  uint8_t cur = startDigit();
  char buf[PIN_LEN + 1];
  memset(buf, 0, sizeof(buf));
  bool redraw = true;
  while (true) {
    if(allowCancel && (gLock || gUsbLost)){memset(buf,0,sizeof(buf));return false;}
    servicePC();
    if (redraw) { drawPin(title, pos, cur); redraw = false; }
    Ev e = pollButton();
    if (e == EV_NEXT) {
      cur = (cur + 1) % 10;
      redraw = true;
    } else if (e == EV_SELECT) {
      buf[pos++] = '0' + cur;
      cur = startDigit();
      redraw = true;
      if (pos == ((strcmp(title,"Legacy PIN")==0)?4:PIN_LEN)) {
        buf[pos] = 0;
        memcpy(out, buf, PIN_LEN + 1);
        memset(buf, 0, sizeof(buf));
        return true;
      }
    } else if (e == EV_BACK) {
      if (pos > 0) { pos--; buf[pos] = 0; cur = startDigit(); redraw = true; }
      else if (allowCancel) { memset(buf, 0, sizeof(buf)); return false; }
    }
    delay(5);
  }
}

static void setupNewPin() {
  char a[PIN_LEN + 1], b[PIN_LEN + 1];
  ledSet(LED_LOCKED);
  while (true) {
    char ttl[32];
    snprintf(ttl, sizeof(ttl), "Create a %d-digit PIN", PIN_LEN);
    enterPin(ttl, a, false);
    enterPin("Confirm PIN", b, false);
    if (strcmp(a, b) == 0) {
      showMessage("Saving...", NULL, C_CYAN, 0);
      bool ok = createVault(a);
      memset(a, 0, sizeof(a));
      memset(b, 0, sizeof(b));
      if (ok) { showMessage("PIN saved", "No recovery if you forget it", C_GREEN, 1800); return; }
      showMessage("Storage error", "Try again", C_RED, 1500);
    } else {
      showMessage("PINs do not match", "Try again", C_RED, 1500);
    }
  }
}

static void unlockFlow() {
  uint32_t fails = loadFails();
  if(gWipe && fails>=gWipe) wipeVault();
  if (fails >= 3) countdown(failDelaySec(fails));
  char pin[PIN_LEN + 1];
  while (true) {
    ledSet(LED_LOCKED);
    char ttl[48];
    if (fails > 0 && fails < 3) {
      uint32_t left = 3 - fails;
      snprintf(ttl, sizeof(ttl), "Enter PIN - %u %s left before a wait", (unsigned)left, left == 1 ? "try" : "tries");
    } else {
      snprintf(ttl, sizeof(ttl), "Enter PIN");
    }
    enterPin(activeBank()?ttl:"Legacy PIN", pin, false);
    ledSet(LED_BUSY);
    showMessage("Checking...", NULL, C_CYAN, 0);
    fails++;
    saveFails(fails);                 // counted BEFORE checking, so pulling power does not help
    bool ok = tryUnlock(pin);
    memset(pin, 0, sizeof(pin));
    if (ok) { saveFails(0); if(!activeBank()) { gUnlocked=false; char a[PIN_LEN+1],b[PIN_LEN+1]; do { enterPin("New 6-digit PIN",a,false); enterPin("Confirm new PIN",b,false); } while(strcmp(a,b) || !changePin(a)); memset(a,0,sizeof(a));memset(b,0,sizeof(b)); gUnlocked=true; } showMessage("Unlocked", NULL, C_GREEN, 500); return; }
    ledSet(LED_ERROR);
    char l2[40] = "";
    if (fails < 3) {
      uint32_t left = 3 - fails;
      snprintf(l2, sizeof(l2), "%u %s left before a wait", (unsigned)left, left == 1 ? "try" : "tries");
    }
    showMessage("Wrong PIN", l2[0] ? l2 : NULL, C_RED, 1300);
    if(gWipe && fails>=gWipe) wipeVault();
    uint32_t d = failDelaySec(fails);
    if (d) countdown(d);
  }
}

static void checkAutolock() {
  if(gUsbLost){gUsbLost=false;if(gUnlocked)gLock=true;}
  if (gUnlocked && millis() - gLastActivity > gAutolockMs) gLock = true;
}

static void drawList(const char* title, int count, NameFn nameAt, int sel, int top) {
  gfx->fillScreen(C_BG);
  drawHeader(title);
  if (count == 0) {
    TC("(empty)", 80, 2, C_GREY);
  }
  const uint16_t dots[3] = { C_BLUE2, C_BLUE3, C_BLUE1 };
  for (int r = 0; r < 4; r++) {
    int idx = top + r;
    if (idx >= count) break;
    int y = 38 + r * 26;
    bool s = (idx == sel);
    if (s) {
      gfx->fillRoundRect(10, y - 2, 288, 24, 6, C_PANEL);
      gfx->fillRoundRect(10, y - 2, 4, 24, 2, C_CYAN);       // accent bar
    }
    gfx->fillCircle(26, y + 10, 3, dots[idx % 3]);
    char nm[24];
    truncCopy(nm, nameAt(idx), 20);
    gfx->setTextSize(2);
    gfx->setTextColor(s ? C_CYAN : C_WHITE, s ? C_PANEL : C_BG);
    gfx->setCursor(38, y + 2);
    gfx->print(nm);
  }
  if (count > 4) {                                           // scroll bar
    int th = 100 * 4 / count;
    if (th < 10) th = 10;
    int ty = 38 + (100 - th) * sel / (count - 1);
    gfx->fillRoundRect(304, 38, 3, 100, 1, C_DGREY);
    gfx->fillRoundRect(304, ty, 3, th, 1, C_ACCENT2);
  }
  drawFooter(0);
}

// Returns the chosen index, -1 for BACK, -2 when the device must lock.
static int pickFromList(const char* title, CountFn countFn, NameFn nameAt, int start) {
  setLabels("NEXT", "SELECT", "BACK");
  int sel = start, top = 0;
  bool redraw = true;
  while (true) {
    checkAutolock();
    if (gLock) return -2;
    servicePC();
    int n = countFn();
    if (gDirty) { gDirty = false; redraw = true; }
    if (sel >= n) sel = n ? n - 1 : 0;
    if (redraw) {
      if (sel < top) top = sel;
      if (sel >= top + 4) top = sel - 3;
      drawList(title, n, nameAt, sel, top);
      redraw = false;
    }
    Ev e = pollButton();
    if (e != EV_NONE) gLastActivity = millis();
    if (e == EV_NEXT) { if (n) { sel = (sel + 1) % n; redraw = true; } }
    else if (e == EV_SELECT) { if (n) return sel; }
    else if (e == EV_BACK) return -1;
    delay(5);
  }
}

// ----- list sources -----
static int         cntItems()        { return gCount; }
static const char* nmItem(int i)     { return (i >= 0 && i < gCount) ? gItems[gOrd[i]].name : ""; }   // sorted by name
static int         cntMain()         { return 3; }
static const char* nmMain(int i)     { static const char* a[] = {"Passwords", "Settings", "Lock"}; return a[i]; }

// Actions depend on which fields the account has (no empty Username/Email entries).
static uint8_t gActKind[6];
static int     gActN = 0;
static void buildActions(int idx) {
  gActN = 0;
  if (gItems[idx].user[0])  gActKind[gActN++] = A_USER;
  if (gItems[idx].email[0]) gActKind[gActN++] = A_EMAIL;
  gActKind[gActN++] = A_PASS;
  if (gItems[idx].user[0])  gActKind[gActN++] = A_USER_PASS;
  if (gItems[idx].email[0]) gActKind[gActN++] = A_EMAIL_PASS;
  gActKind[gActN++] = A_SHOW;
}
static int         cntAct()          { return gActN; }
static const char* nmAct(int i) {
  static const char* a[] = {"Username", "Email", "Password", "Username+Password", "Email+Password", "Show details"};
  return a[gActKind[i]];
}

// ----- settings list (shows the current value) -----
static const uint8_t ALK_MIN[5] = {1, 3, 5, 10, 30};
static const uint8_t LED_OPT[4] = {0, 15, 40, 90};
static int         cntSet()          { return 10; }
static const char* nmSet(int i) {
  static char b[24];
  switch (i) {
    case 0: snprintf(b, sizeof(b), "Auto-lock: %u min", (unsigned)(gAutolockMs / 60000UL)); return b;
    case 1: snprintf(b, sizeof(b), "LED: %s", gLedLevel == 0 ? "Off" : (gLedLevel <= 15 ? "Low" : (gLedLevel <= 40 ? "Medium" : "High"))); return b;
    case 2: snprintf(b, sizeof(b), "Auto-Enter: %s", gAutoEnter ? "On" : "Off"); return b;
    case 3: return "Change PIN";
    case 4: return "Wipe vault";
    case 5: snprintf(b,sizeof(b),"Auto-wipe: %u",gWipe); if(!gWipe)return "Auto-wipe: Off"; return b;
    case 6: snprintf(b,sizeof(b),"Typing: %u ms",gTyping);return b;
    case 7: return gLight?"Theme: Light":"Theme: Dark";
    case 8: snprintf(b,sizeof(b),"Display: %u%%",(unsigned)gBrightness*100/255); return b;
    default: return "Device information";
  }
}
static int         cntYesNo()        { return 2; }
static const char* nmYesNo(int i)    { static const char* a[] = {"Cancel", "YES, wipe all"}; return a[i]; }

// ----- typing over USB -----
static void typeText(const char* s) {
  for (; *s; s++) { Keyboard.write((uint8_t)*s); delay(gTyping); if(gUsbLost) break; }
}

static void doType(int idx, int kind) {
  if (idx < 0 || idx >= gCount) return;
  ledSet(LED_BUSY);
  showMessage("Typing...", NULL, C_CYAN, 0);
  Item& it = gItems[idx];
  switch (kind) {
    case A_USER:  typeText(it.user);  break;
    case A_EMAIL: typeText(it.email); break;
    case A_PASS:  typeText(it.pass);  break;
    default:                                         // login pair: first field, Tab, password
      typeText(kind == A_EMAIL_PASS ? it.email : it.user);
      if(gUsbLost) break;
      Keyboard.write(KEY_TAB);
      delay(30);
      typeText(it.pass);
      if (gAutoEnter && !gUsbLost) { delay(30); Keyboard.write(KEY_RETURN); }
      break;
  }
  Keyboard.releaseAll();
  ledSet(LED_OPEN);
  showMessage("Done", NULL, C_GREEN, 400);
}

static void drawDetails(int idx) {
  gfx->fillScreen(C_BG);
  drawHeader(gItems[idx].name);
  char u[25];
  TC("Username", 44, 1, C_GREY);
  truncCopy(u, gItems[idx].user[0] ? gItems[idx].user : "-", 24);
  TC(u, 56, 2, C_WHITE);
  TC("Email", 88, 1, C_GREY);
  truncCopy(u, gItems[idx].email[0] ? gItems[idx].email : "-", 24);
  TC(u, 100, 2, C_WHITE);
  drawFooter(0);
}

static void showDetails(int idx) {
  if (idx < 0 || idx >= gCount) return;
  setLabels("BACK", "BACK", "BACK");
  uint32_t g0 = gGen;
  drawDetails(idx);
  while (!gLock) {
    checkAutolock();
    servicePC();
    if (gGen != g0) return;                  // list changed on the PC: go back
    if (gDirty) { gDirty = false; drawDetails(idx); }   // e.g. after a password-read prompt
    Ev e = pollButton();
    if (e != EV_NONE) { gLastActivity = millis(); return; }
    delay(5);
  }
}

static void screenActions(int idx) {
  uint32_t g0 = gGen;
  while (true) {
    if (idx >= gCount) return;
    buildActions(idx);
    int a = pickFromList(gItems[idx].name, cntAct, nmAct, 0);
    if (a < 0) return;
    if (gGen != g0) return;                  // the PC edited or deleted accounts meanwhile
    int kind = gActKind[a];
    if (kind == A_SHOW) showDetails(idx); else doType(idx, kind);
    if (gLock || gGen != g0) return;
  }
}

static void screenPasswords() {
  int sel = 0;
  while (true) {
    int d = pickFromList("Passwords", cntItems, nmItem, sel);
    if (d < 0) return;
    sel = d;
    screenActions(gOrd[d]);
    if (gLock) return;
  }
}

static void drawAbout() {
  gfx->fillScreen(C_BG);
  drawHeader("About");
  char l[40];
  snprintf(l, sizeof(l), "KeyNest firmware %s", FW_VERSION);
  T(l, 14, 44, 1, C_WHITE);
  snprintf(l, sizeof(l), "Accounts: %d of %d", gCount, MAX_ITEMS);
  T(l, 14, 62, 1, C_WHITE);
  snprintf(l, sizeof(l), "Free memory: %u KB", (unsigned)(ESP.getFreeHeap() / 1024));
  T(l, 14, 80, 1, C_WHITE);
  T("AES-256-GCM, PIN + PBKDF2", 14, 98, 1, C_GREY);
  drawFooter(0);
}

static void showAbout() {
  setLabels("BACK", "BACK", "BACK");
  drawAbout();
  while (!gLock) {
    checkAutolock();
    servicePC();
    if (gDirty) { gDirty = false; drawAbout(); }
    Ev e = pollButton();
    if (e != EV_NONE) { gLastActivity = millis(); return; }
    delay(5);
  }
}

static void doChangePin() {
  char a[PIN_LEN + 1], b[PIN_LEN + 1];
  if (!enterPin("New PIN", a, true)) return;
  if (!enterPin("Confirm new PIN", b, true)) { memset(a, 0, sizeof(a)); return; }
  if (strcmp(a, b) != 0) { showMessage("PINs do not match", NULL, C_RED, 1500); memset(a, 0, sizeof(a)); memset(b, 0, sizeof(b)); return; }
  showMessage("Re-encrypting...", "Do not unplug", C_CYAN, 0);
  bool ok = changePin(a);
  memset(a, 0, sizeof(a));
  memset(b, 0, sizeof(b));
  if (ok) showMessage("PIN changed", NULL, C_GREEN, 1200);
  else showMessage("Failed", "Old PIN may still apply", C_RED, 2000);
}

static void doWipe() {
  int c = pickFromList("Wipe ALL data?", cntYesNo, nmYesNo, 0);
  if (c != 1) return;
  showMessage("Wiping...", NULL, C_RED, 0);
  wipeVault();
}

static void cycleAutolock() {
  uint8_t cur = (uint8_t)(gAutolockMs / 60000UL);
  int k = 0;
  for (int i = 0; i < 5; i++) if (ALK_MIN[i] == cur) k = i + 1;   // unknown value starts from the top
  gAutolockMs = (uint32_t)ALK_MIN[k % 5] * 60000UL;
  saveSettings();
}

static void cycleLed() {
  int k = 0;
  for (int i = 0; i < 4; i++) if (LED_OPT[i] == gLedLevel) k = i + 1;
  gLedLevel = LED_OPT[k % 4];
  saveSettings();
  ledSet(gLed);                              // apply right away
}

static int cntWipeOptions(){return 4;}
static const char* nmWipeOption(int i){static const char* options[]={"Off","5 failed attempts","10 failed attempts","15 failed attempts"};return options[i];}
static void screenSettings() {
  int sel = 0;
  while (true) {
    int c = pickFromList("Settings", cntSet, nmSet, sel);
    if (c < 0) return;
    sel = c;
    if (c == 0) cycleAutolock();
    else if (c == 1) cycleLed();
    else if (c == 2) { gAutoEnter = !gAutoEnter; saveSettings(); }
    else if (c == 3) doChangePin();
    else if (c == 4) doWipe();
    else if(c==5){int v=pickFromList("Auto-wipe threshold",cntWipeOptions,nmWipeOption,0);if(v>=0){gWipe=v*5;saveSettings();}}
    else if(c==6){gTyping=gTyping==6?20:gTyping==20?50:6;saveSettings();}
    else if(c==7){gLight=!gLight;saveSettings();}
    else if(c==8){gBrightness=gBrightness==255?64:gBrightness==64?128:255;analogWrite(PIN_LCD_BL,gBrightness);saveSettings();}
    else showAbout();
    if (gLock) return;
  }
}

static void runMenu() {
  gLastActivity = millis();
  int sel = 0;
  while (!gLock) {
    int c = pickFromList("KeyNest", cntMain, nmMain, sel);
    if (c == -2) break;
    if (c == -1) continue;            // BACK on the top menu does nothing
    sel = c;
    if (c == 0) screenPasswords();
    else if (c == 1) screenSettings();
    else gLock = true;
  }
}

// ===================== Arduino entry points =====================
static void usbEvent(void*, esp_event_base_t base, int32_t id, void*) {
  if(base==ARDUINO_USB_EVENTS && id==ARDUINO_USB_STOPPED_EVENT) gUsbLost=true;
  if(base==ARDUINO_USB_CDC_EVENTS && id==ARDUINO_USB_CDC_DISCONNECTED_EVENT) gUsbLost=true;
}
void setup() {
  pinMode(PIN_BTN, INPUT_PULLUP);
  pinMode(PIN_LCD_BL, OUTPUT);
  digitalWrite(PIN_LCD_BL, HIGH);

  gfx->begin();
  gfx->fillScreen(C_BG);

  USB.productName("KeyNest");
  USB.manufacturerName("KeyNest");
  Keyboard.begin();
  Serial.begin(115200);
  USB.onEvent(usbEvent);
  Serial.onEvent(usbEvent);
  USB.begin();

  gCount = 0;
  Preferences recovery; recovery.begin("keynest",true); bool wiping=recovery.getBool("wiping",false); recovery.end();
  if(wiping) wipeVault();
  loadSettings();
  analogWrite(PIN_LCD_BL,gBrightness);

  gfx->fillScreen(C_BG);
  const uint16_t letterCol[7] = { C_BLUE3, C_BLUE3, C_BLUE3, C_BLUE2, C_BLUE2, C_BLUE2, C_BLUE2 };
  const char* word = "KeyNest";
  int wx = (gfx->width() - 7 * 24) / 2;
  for (int i = 0; i < 7; i++) {
    char ch[2] = { word[i], 0 };
    T(ch, wx + i * 24, 52, 4, letterCol[i]);
  }
  gfx->fillRoundRect(wx, 92, 7 * 24, 3, 1, C_BLUE1);
  TC("Your passwords, safe at home", 106, 1, C_GREY);
  ledSplash(1300);
}

void loop() {
  if (!vaultExists()) setupNewPin();   // first run: leaves the vault unlocked
  if (!gUnlocked) unlockFlow();
  ledSet(LED_OPEN);
  if(gUsbLost) { gUsbLost=false; gLock=true; }
  if(!gLock) runMenu();
  lockNow();
  gLock=false; gUsbLost=false;
  ledSet(LED_LOCKED);
  showMessage("Locked", NULL, C_GREY, 600);
}
