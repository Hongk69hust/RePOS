/*
  RePOS — Sender (ESP8266 Key-Switch + Light Sleep Edition)
  This part allows you to send a signal to Receiver to toggle the relay (turn it on or off).
  Author: Chu Xuan Hong (Chu Xuan Hong)
*/
#include <ESP8266WiFi.h>
#include <user_interface.h>
extern "C" {
  #include <espnow.h>
}

#define BUTTON_PIN   14   // D5 = GPIO14 (active LOW, internal pull-up)
#define WIFI_CHANNEL 8    // Must match Router 2.4GHz & Receiver ESP-NOW channel

// Broadcast address for reliable delivery across 40MHz routers
const uint8_t receiverMAC[] = {
  0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF
};

// Must match ESPNOW_SECRET[8] on ESP32 Receiver
const uint8_t SECRET_TOKEN[8] = {
  0x52, 0x45, 0x50, 0x32, 0x9A, 0x4F, 0x71, 0xC8
};

volatile bool wakeDetected = false;
volatile bool sendFinished = false;
volatile uint8_t sendStatus = 1;
volatile bool earlyPressLatched = false;

void ICACHE_RAM_ATTR onEarlyPressISR() {
  earlyPressLatched = true;
}

void wakeCallback() {
  wakeDetected = true;
}

void sendCallback(uint8_t *mac, uint8_t status) {
  sendStatus = status;
  sendFinished = true;
}

void waitButtonRelease() {
  while (digitalRead(BUTTON_PIN) == LOW) {
    delay(5);
  }
  delay(30);
}

void sleepUntilButton() {
  Serial.flush();
  wakeDetected = false;
  WiFi.disconnect();
  WiFi.mode(WIFI_OFF);
  delay(1);

  wifi_fpm_set_sleep_type(LIGHT_SLEEP_T);
  wifi_fpm_open();
  gpio_pin_wakeup_enable(
    GPIO_ID_PIN(BUTTON_PIN),
    GPIO_PIN_INTR_LOLEVEL
  );
  wifi_fpm_set_wakeup_cb(wakeCallback);
  wifi_fpm_do_sleep(0xFFFFFFF);
  delay(10);
  wifi_fpm_close();
}

bool sendCommand() {
  WiFi.persistent(false);
  WiFi.mode(WIFI_STA);
  WiFi.disconnect();
  wifi_set_channel(WIFI_CHANNEL);

  if (esp_now_init() != 0) {
    Serial.println(F("[ERR] esp_now_init failed"));
    WiFi.mode(WIFI_OFF);
    return false;
  }

  esp_now_set_self_role(ESP_NOW_ROLE_CONTROLLER);
  esp_now_register_send_cb(sendCallback);

  if (esp_now_add_peer(
        (uint8_t*)receiverMAC,
        ESP_NOW_ROLE_SLAVE,
        WIFI_CHANNEL,
        NULL,
        0
      ) != 0) {
    Serial.println(F("[ERR] esp_now_add_peer failed"));
    esp_now_deinit();
    WiFi.mode(WIFI_OFF);
    return false;
  }

  bool success = false;
  for (int attempt = 0; attempt < 2 && !success; attempt++) {
    sendFinished = false;
    sendStatus = 1;
    int result = esp_now_send(
      (uint8_t*)receiverMAC,
      (uint8_t*)SECRET_TOKEN,
      sizeof(SECRET_TOKEN)
    );
    if (result == 0) {
      unsigned long start = millis();
      while (!sendFinished && (millis() - start < 120)) {
        delay(1);
      }
      success = (sendFinished && sendStatus == 0);
    }
    if (!success) delay(15);
  }

  Serial.printf("[ESP-NOW] MAC=%s | Send=%s | ch=%u\n",
                WiFi.macAddress().c_str(),
                success ? "OK" : "FAIL",
                (unsigned)wifi_get_channel());

  esp_now_deinit();
  WiFi.disconnect();
  WiFi.mode(WIFI_OFF);
  return success;
}

void setup() {
  pinMode(BUTTON_PIN, INPUT_PULLUP);
  attachInterrupt(digitalPinToInterrupt(BUTTON_PIN), onEarlyPressISR, FALLING);

  Serial.begin(115200);
  Serial.println(F("\nRePOS - Sender Ready"));

  // Handle press that occurred immediately after turning the key switch
  if (earlyPressLatched || digitalRead(BUTTON_PIN) == LOW) {
    delay(25);
    if (earlyPressLatched || digitalRead(BUTTON_PIN) == LOW) {
      earlyPressLatched = false;
      detachInterrupt(digitalPinToInterrupt(BUTTON_PIN));
      sendCommand();
      waitButtonRelease();
    }
  }
  detachInterrupt(digitalPinToInterrupt(BUTTON_PIN));
}

void loop() {
  sleepUntilButton();
  if (digitalRead(BUTTON_PIN) == LOW) {
    delay(30);
    if (digitalRead(BUTTON_PIN) == LOW) {
      sendCommand();
      waitButtonRelease();
    }
  }
}