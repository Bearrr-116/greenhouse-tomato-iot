// 接線測試程式（DHT22 版，燒到實體板子用）
// 一次測 OLED、溫濕度 x2、光敏電阻、燈條
#include <Adafruit_SSD1306.h>
#include <Adafruit_NeoPixel.h>
#include <DHT.h>

#define DHT_TYPE  DHT22   // 溫濕度感測器型號
#define LED_COUNT 8   // 測試用，只會亮前 8 顆

DHT dht1(4, DHT_TYPE);    // 溫濕度 #1（上層）DATA -> D4
DHT dht2(16, DHT_TYPE);   // 溫濕度 #2（下層）DATA -> D16
Adafruit_SSD1306 oled(128, 64, &Wire, -1);                      // SDA -> D21, SCL -> D22
Adafruit_NeoPixel strip(LED_COUNT, 26, NEO_GRB + NEO_KHZ800);  // DIN -> D26
int step = 0;

void setup() {
  Serial.begin(115200);
  dht1.begin();
  dht2.begin();
  oled.begin(SSD1306_SWITCHCAPVCC, 0x3C);
  strip.begin();
  strip.setBrightness(40);
}

void loop() {
  float t1 = dht1.readTemperature(), h1 = dht1.readHumidity();
  float t2 = dht2.readTemperature(), h2 = dht2.readHumidity();
  int light = analogRead(34);  // 光敏模組 AO -> D34

  oled.clearDisplay();
  oled.setTextColor(SSD1306_WHITE);
  oled.setTextSize(1);
  oled.setCursor(0, 0);
  oled.println("== WIRING TEST ==");
  if (isnan(h1)) oled.println("DHT#1 (D4):  FAIL");
  else oled.printf("DHT#1 %.1fC %.0f%%\n", t1, h1);
  if (isnan(h2)) oled.println("DHT#2 (D16): FAIL");
  else oled.printf("DHT#2 %.1fC %.0f%%\n", t2, h2);
  oled.printf("Light (D34): %d\n", light);
  oled.display();

  Serial.printf("DHT1 %.1fC %.0f%% | DHT2 %.1fC %.0f%% | Light %d\n", t1, h1, t2, h2, light);

  uint32_t colors[] = { strip.Color(255, 0, 0), strip.Color(0, 255, 0), strip.Color(0, 0, 255) };
  for (int i = 0; i < LED_COUNT; i++) strip.setPixelColor(i, colors[step % 3]);
  strip.show();
  step++;

  delay(2000);
}
