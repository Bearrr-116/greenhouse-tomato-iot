// 溫室番茄：病害早期預警（燈條自動調光版）
// 燈條第 1 顆：風險警示（綠＝低、橘＝中、紅＝高）
// 燈條後 7 顆：白光補光，天色越暗，亮越多顆也越亮，天亮就關
#include <WiFi.h>
#include <PubSubClient.h>
#include <Adafruit_SSD1306.h>
#include <Adafruit_NeoPixel.h>
#include <DHT.h>

// ===== 要改的設定 =====
const char* WIFI_SSID = "你的WiFi名稱";
const char* WIFI_PASS = "你的WiFi密碼";
const char* MQTT_HOST = "broker.emqx.io";         // 免費公用 MQTT 伺服器
const char* TOPIC     = "tomato/B11356021/data";  // 要跟 Node-RED 一樣

// 光照：看監控窗的 light，填自己量到的數字
const int LIGHT_START = 3200;
const int LIGHT_FULL  = 3900;                    // 很暗：到這個數字就最亮
const int LAMP_MIN = 6;                           // 最弱的亮度（0~255）
const int LAMP_MAX = 140;                         // 最強的亮度，不要超過 140，避免 USB 供電不夠

const bool DEMO_MODE = true;                      // 示範模式：5 分鐘代表 4 小時
const int  WET_LIMIT_MIN = DEMO_MODE ? 5 : 240;   // 「長時間潤濕」幾分鐘
const unsigned long INTERVAL_MS = DEMO_MODE ? 10000 : 60000;  // 多久量一次溫濕度
const bool USE_CHINESE = true;                    // 螢幕文字：true 中文、false 英文

// ===== 腳位 =====
#define LIGHT_PIN 34
#define LED_COUNT 8
DHT dht1(4, DHT22);                               // 上層溫濕度，接 D4
DHT dht2(16, DHT22);                              // 下層溫濕度，接 D16
Adafruit_SSD1306 oled(128, 64, &Wire, -1);        // OLED，SDA 21、SCL 22
Adafruit_NeoPixel strip(LED_COUNT, 26, NEO_GRB + NEO_KHZ800);  // 燈條，接 D26
WiFiClient wifiClient;
PubSubClient mqtt(wifiClient);

// ===== 狀態 =====
int  level = 0;              // 整體風險：0 低、1 中、2 高（看比較嚴重的那一層）
int  lv[2] = {0, 0};         // 各層風險：[0] 上層、[1] 下層
float lightAvg = -1;         // 平滑後的光照
bool lampOn = false;         // 補光燈有沒有開
int  lampV = 0;              // 補光燈亮度 0~255
int  lampNum = 0;            // 補光燈亮幾顆 0~7
int  lampPct = 0;            // 補光燈亮度 0~100%
bool isWet[2] = {false, false};             // 各層葉面是不是潤濕中
unsigned long wetStart[2] = {0, 0};         // 各層從什麼時候開始潤濕
bool wifiWasOn = false;
unsigned long lastRead = 0, lastLamp = 0, lastWifi = 0, lastMqtt = 0;

// 用 Magnus 公式算露點
float dewPoint(float t, float rh) {
  float g = (17.62 * t) / (243.12 + t) + log(rh / 100.0);
  return 243.12 * g / (17.62 - g);
}

// 連 WiFi 和 MQTT；沒連上也不會卡住，燈和 OLED 照常動
void connectAll() {
  if (WiFi.status() != WL_CONNECTED) {
    wifiWasOn = false;
    if (lastWifi == 0 || millis() - lastWifi > 20000) {
      lastWifi = millis();
      Serial.println("正在連 WiFi...");
      WiFi.disconnect();
      WiFi.begin(WIFI_SSID, WIFI_PASS);
    }
    return;
  }
  if (!wifiWasOn) { wifiWasOn = true; Serial.println("WiFi 已連線"); }
  if (!mqtt.connected() && (lastMqtt == 0 || millis() - lastMqtt > 5000)) {
    String id = "tomato-" + String((uint32_t)ESP.getEfuseMac(), HEX);
    if (mqtt.connect(id.c_str())) Serial.println("MQTT 已連線");
    lastMqtt = millis();
  }
}

// 燈條：第 1 顆＝風險顏色，後 7 顆＝補光（亮 lampNum 顆，亮度 lampV）
void showStrip() {
  uint32_t color;
  if (level == 2)      color = strip.Color(120, 0, 0);    // 高：紅
  else if (level == 1) color = strip.Color(120, 45, 0);  // 中：橘（太黃就把 45 改小）
  else                 color = strip.Color(0, 90, 0);    // 低：綠
  strip.setPixelColor(0, color);
  for (int i = 1; i < LED_COUNT; i++) {
    int v = (i <= lampNum) ? lampV : 0;
    strip.setPixelColor(i, strip.Color(v, v, v));
  }
  strip.show();
}

// 補光：依照天色調亮度
void updateLamp() {
  int sum = 0;
  for (int i = 0; i < 8; i++) sum += analogRead(LIGHT_PIN);
  float now = sum / 8.0;
  lightAvg = (lightAvg < 0) ? now : lightAvg * 0.8 + now * 0.2;        // 平滑，避免一直閃

  float dark = (lightAvg - LIGHT_START) / (float)(LIGHT_FULL - LIGHT_START);  // 0＝剛變暗，1＝很暗
  if (dark > 0.05) lampOn = true;
  if (dark < -0.05) lampOn = false;                                    // 留緩衝，不在分界附近一直開關
  dark = constrain(dark, 0.0f, 1.0f);

  int v = lampOn ? LAMP_MIN + (int)((LAMP_MAX - LAMP_MIN) * dark * dark) : 0;  // 平方讓變化看起來比較自然
  lampPct = lampOn ? max(1, (int)(v * 100L / LAMP_MAX)) : 0;

  // 亮幾顆：越暗越多（多 0.2 顆的緩衝，避免一直閃）
  int n = lampNum;
  float want = dark * (LED_COUNT - 1);
  if (!lampOn) n = 0;
  else if (n == 0 || want > n + 0.2 || want < n - 1.2) n = constrain((int)ceil(want), 1, LED_COUNT - 1);

  if (v != lampV || n != lampNum) { lampV = v; lampNum = n; showStrip(); }
}

// 螢幕用的中文字，每個字是 16×16 的小圖，順序要跟 ZH_LIST 一樣
const char ZH_LIST[] = "上下層低中高風險潤濕分時無資料";
const uint8_t ZH_FONT[][32] PROGMEM = {
  {0x00,0x00,0x01,0x80,0x01,0x00,0x01,0x00,0x01,0x00,0x01,0x00,0x01,0x08,0x01,0xFC,0x01,0x00,0x01,0x00,0x01,0x00,0x01,0x00,0x01,0x00,0x01,0x02,0x7F,0xFF,0x00,0x00},  // 上
  {0x00,0x00,0x00,0x02,0x7F,0xFF,0x01,0x00,0x01,0x00,0x01,0x80,0x01,0x60,0x01,0x18,0x01,0x08,0x01,0x00,0x01,0x00,0x01,0x00,0x01,0x00,0x01,0x00,0x01,0x00,0x01,0x00},  // 下
  {0x00,0x00,0x20,0x04,0x3F,0xFE,0x20,0x04,0x3F,0xFC,0x22,0x10,0x21,0x20,0x2F,0xFC,0x29,0x54,0x2F,0xFC,0x20,0x00,0x23,0xF8,0x22,0x08,0x43,0xF8,0x42,0x08,0x43,0xF8},  // 層
  {0x00,0x00,0x0C,0x0C,0x09,0x1E,0x09,0xF0,0x11,0x10,0x11,0x10,0x31,0x12,0x51,0xFF,0x11,0x08,0x11,0x08,0x11,0x69,0x11,0x89,0x11,0x05,0x10,0x25,0x17,0xF3,0x10,0x01},  // 低
  {0x00,0x00,0x00,0xC0,0x00,0x80,0x00,0x80,0x20,0x82,0x3F,0xFF,0x20,0x82,0x20,0x82,0x20,0x82,0x20,0x82,0x3F,0xFE,0x20,0x82,0x00,0x80,0x00,0x80,0x00,0x80,0x00,0x80},  // 中
  {0x00,0x00,0x01,0x00,0x00,0x82,0x7F,0xFF,0x00,0x00,0x0F,0xF0,0x08,0x10,0x0F,0xF0,0x20,0x02,0x3F,0xFF,0x20,0x02,0x27,0xE2,0x24,0x22,0x27,0xE2,0x20,0x0E,0x20,0x04},  // 高
  {0x00,0x00,0x20,0x08,0x3F,0xFC,0x20,0x08,0x20,0x48,0x2F,0xE8,0x21,0x08,0x2F,0xE8,0x29,0x28,0x29,0x28,0x2F,0xE9,0x21,0x09,0x41,0x25,0x41,0xF5,0x5E,0x13,0x48,0x01},  // 風
  {0x00,0x00,0x48,0x30,0x7C,0x20,0x48,0x50,0x48,0x88,0x51,0x74,0x52,0x03,0x49,0xDC,0x49,0x54,0x45,0xDC,0x44,0x00,0x44,0xCC,0x78,0x88,0x50,0xC8,0x41,0x56,0x42,0x22},  // 險
  {0x00,0x00,0x24,0x51,0x17,0xDF,0x14,0x51,0x07,0xDF,0x44,0x51,0x27,0xDF,0x24,0x01,0x04,0xF9,0x14,0x21,0x14,0xF9,0x24,0x21,0x25,0xFD,0x44,0x01,0x44,0x07,0x44,0x02},  // 潤
  {0x00,0x00,0x21,0xFE,0x11,0x02,0x11,0xFE,0x01,0x02,0x41,0xFE,0x20,0x84,0x21,0x29,0x03,0x5A,0x10,0x84,0x11,0x4A,0x23,0xAD,0x20,0x00,0x42,0x92,0x42,0x49,0x44,0x49},  // 濕
  {0x00,0x00,0x00,0x40,0x01,0xE0,0x0C,0x40,0x08,0x20,0x08,0x20,0x10,0x18,0x10,0x07,0x2F,0xFA,0x42,0x08,0x02,0x08,0x02,0x08,0x04,0x08,0x04,0x08,0x08,0xF0,0x30,0x20},  // 分
  {0x00,0x00,0x00,0x30,0x48,0x22,0x7B,0xFF,0x48,0x20,0x48,0x24,0x49,0xFE,0x78,0x08,0x48,0x0A,0x4B,0xFF,0x48,0x08,0x79,0x08,0x48,0x88,0x00,0x88,0x00,0x38,0x00,0x10},  // 時
  {0x00,0x00,0x18,0x00,0x10,0x04,0x1F,0xFE,0x20,0x00,0x5B,0x6C,0x12,0x48,0x7F,0xFF,0x12,0x48,0x12,0x4A,0x7F,0xFF,0x00,0x00,0x12,0x24,0x12,0x24,0x21,0x12,0x21,0x12},  // 無
  {0x00,0x00,0x00,0x40,0x38,0x7F,0x00,0x91,0x01,0x10,0x7C,0x6C,0x01,0x83,0x0F,0xFC,0x08,0x04,0x0F,0xFC,0x08,0x04,0x0F,0xFC,0x08,0x04,0x0F,0xFC,0x04,0x08,0x38,0x07},  // 資
  {0x00,0x00,0x0C,0x8C,0x08,0x68,0x4B,0x28,0x2A,0x08,0x2C,0x08,0x08,0x88,0x7F,0x68,0x08,0x28,0x2C,0x0A,0x2A,0x0F,0x2A,0xF8,0x48,0x08,0x08,0x08,0x08,0x08,0x08,0x08},  // 料
};

// 在 (x, y) 畫中文字，回傳下一個字的 x；invert＝反白
int drawZh(int x, int y, const char* text, bool invert) {
  for (int i = 0; text[i]; i += 3) {                // UTF-8 的中文字一個佔 3 個位元組
    for (int k = 0; ZH_LIST[k]; k += 3) {
      if (memcmp(text + i, ZH_LIST + k, 3) != 0) continue;
      oled.drawBitmap(x, y, ZH_FONT[k / 3], 16, 16,
                      invert ? SSD1306_BLACK : SSD1306_WHITE, invert ? SSD1306_WHITE : SSD1306_BLACK);
      break;
    }
    x += 16;
  }
  return x;
}

// 中文畫面：左欄上層、右欄下層（x0 是那一欄的左邊，每欄寬 62），高風險會反白
void showLayerZh(int x0, const char* name, int lvl, float t, float h, int wetMin, bool ok) {
  oled.setTextSize(1);
  drawZh(x0 + 15, 0, name, false);
  if (!ok) { drawZh(x0 + 7, 17, "無資料", false); return; }

  // 風險等級
  if (lvl == 2) oled.fillRect(x0, 17, 62, 17, SSD1306_WHITE);
  drawZh(x0 + 7, 17, lvl == 2 ? "高風險" : lvl == 1 ? "中風險" : "低風險", lvl == 2);

  // 溫度、濕度
  oled.setCursor(x0, 38);
  oled.printf("%.1f", t);
  int x = oled.getCursorX();
  oled.drawRect(x, 38, 3, 3, SSD1306_WHITE);        // 度的小圈圈
  oled.setCursor(x + 4, 38);
  oled.print("C");
  oled.setCursor(x0 + (h >= 99.5 ? 38 : 44), 38);
  oled.printf("%.0f%%", h);

  // 葉面潤濕多久，放在欄位中間；100 分鐘以上改用小時，不然放不下
  bool useHour = (wetMin >= 100);
  int num = useHour ? wetMin / 60 : wetMin;
  x = drawZh(x0 + (num >= 10 ? 0 : 3), 48, "潤濕", false);
  oled.setCursor(x + 1, 52);
  oled.print(num);
  drawZh(oled.getCursorX() + 1, 48, useHour ? "時" : "分", false);
}

// 英文畫面：TOP＝上層、BTM＝下層；LOW 低、MID 中、HIGH 高
void showLayer(int y, const char* name, int lvl, float t, float h, int wetMin, bool ok) {
  const char* text = (lvl == 2) ? "HIGH!" : (lvl == 1) ? "MID" : "LOW";
  oled.setTextSize(2);
  oled.setCursor(0, y);
  oled.printf("%s %s", name, ok ? text : "ERR");
  oled.setTextSize(1);
  oled.setCursor(0, y + 17);
  if (ok) oled.printf("%.1fC %.0f%% Wet %dm", t, h, wetMin);
  else    oled.print("sensor no data");
}

void showOLED(float t1, float h1, int wet1, bool ok1, float t2, float h2, int wet2, bool ok2, float d1, float d2) {
  oled.clearDisplay();
  oled.setTextColor(SSD1306_WHITE);
  oled.setTextWrap(false);
  if (USE_CHINESE) {
    showLayerZh(0,  "上層", lv[0], t1, h1, wet1, ok1);
    showLayerZh(66, "下層", lv[1], t2, h2, wet2, ok2);
    oled.drawFastVLine(63, 0, 64, SSD1306_WHITE);
    oled.display();
    return;
  }
  showLayer(0,  "TOP", lv[0], t1, h1, wet1, ok1);
  showLayer(28, "BTM", lv[1], t2, h2, wet2, ok2);
  oled.setCursor(0, 56);
  oled.printf("Dew %.1fC Lamp %d%%", (h1 >= h2) ? d1 : d2, lampPct);
  oled.display();
}

// 判斷某一層的風險（i：0 上層、1 下層），潤濕分鐘數放進 wetMin
int judge(int i, float t, float h, float dew, int &wetMin) {
  bool wetNow = (t - dew <= 2 || h >= 90);         // 溫度和露點差 ≤ 2°C，或濕度 ≥ 90%
  if (wetNow && !isWet[i]) wetStart[i] = millis();
  isWet[i] = wetNow;
  wetMin = wetNow ? (millis() - wetStart[i]) / 60000 : 0;

  // 兩個條件
  bool highHum = (h >= 85);                        // 高濕
  bool longWet = (wetMin >= WET_LIMIT_MIN);        // 長時間潤濕
  int count = highHum + longWet;
  if (lv[i] == 2 && h >= 80) return 2;             // 已經是高風險，濕度低於 80% 才解除
  return count;                                    // 0 低、1 中、2 高
}

// 量溫濕度、判斷風險、送資料
void measure() {
  float t1 = dht1.readTemperature(), h1 = dht1.readHumidity();
  float t2 = dht2.readTemperature(), h2 = dht2.readHumidity();
  bool ok1 = !(isnan(t1) || isnan(h1)), ok2 = !(isnan(t2) || isnan(h2));
  // 其中一顆讀不到，先用另一顆代替（只能測試用，不能當報告的資料）
  if (isnan(t1) || isnan(h1)) { t1 = t2; h1 = h2; Serial.println("注意：DHT1 讀不到，暫用 DHT2 代替"); }
  else if (isnan(t2) || isnan(h2)) { t2 = t1; h2 = h1; Serial.println("注意：DHT2 讀不到，暫用 DHT1 代替"); }
  if (isnan(t1) || isnan(h1) || isnan(t2) || isnan(h2)) {
    Serial.println("溫濕度讀取失敗，檢查接線");
    return;
  }

  // 上下層分開算露點、判斷風險
  float d1 = dewPoint(t1, h1), d2 = dewPoint(t2, h2);
  int wet1, wet2;
  lv[0] = judge(0, t1, h1, d1, wet1);
  lv[1] = judge(1, t2, h2, d2, wet2);

  // 整體：看比較嚴重、比較濕的那一層
  float dew = (h1 >= h2) ? d1 : d2;
  int wetMin = max(wet1, wet2);
  int prev = level;
  level = max(lv[0], lv[1]);
  bool changed = (level != prev);
  showStrip();
  showOLED(t1, h1, wet1, ok1, t2, h2, wet2, ok2, d1, d2);

  // 用 MQTT 送給 Node-RED（lamp：0 關 1 開；bright：亮度 %；lv1、lv2：上下層風險）
  char json[320];
  snprintf(json, sizeof(json),
    "{\"t1\":%.1f,\"h1\":%.0f,\"t2\":%.1f,\"h2\":%.0f,\"light\":%d,\"dew\":%.1f,"
    "\"wet\":%d,\"level\":%d,\"prev\":%d,\"changed\":%d,\"lamp\":%d,\"bright\":%d,"
    "\"lv1\":%d,\"lv2\":%d,\"wet1\":%d,\"wet2\":%d}",
    t1, h1, t2, h2, (int)lightAvg, dew, wetMin, level, prev, changed, lampOn, lampPct,
    lv[0], lv[1], wet1, wet2);
  if (!mqtt.publish(TOPIC, json)) mqtt.disconnect();   // 送不出去就馬上重連
  Serial.println(json);
}

void setup() {
  Serial.begin(115200);
  dht1.begin();
  dht2.begin();
  oled.begin(SSD1306_SWITCHCAPVCC, 0x3C);
  strip.begin();
  // 開機測試警示燈：紅 → 橘 → 綠，各 1 秒
  level = 2; showStrip(); delay(1000);
  level = 1; showStrip(); delay(1000);
  level = 0; showStrip(); delay(1000);
  WiFi.mode(WIFI_STA);
  WiFi.setSleep(false);                             // 關掉 WiFi 省電，連線比較穩
  mqtt.setServer(MQTT_HOST, 1883);
  mqtt.setBufferSize(512);
  mqtt.setKeepAlive(20);                            // 20 秒沒回應就檢查連線
  mqtt.setSocketTimeout(5);
}

void loop() {
  connectAll();
  mqtt.loop();
  if (millis() - lastLamp >= 100) { lastLamp = millis(); updateLamp(); }     // 燈條每 0.1 秒更新
  if (lastRead == 0 || millis() - lastRead >= INTERVAL_MS) { lastRead = millis(); measure(); }
}
