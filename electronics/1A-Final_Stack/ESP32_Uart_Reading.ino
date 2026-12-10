#include <Arduino.h>

#define RX_PIN 20 // Super Mini "RX" -> STM32 PA9 (TX)
#define TX_PIN 21 // Super Mini "TX" -> STM32 PA10 (RX)

void setup() {
  // Requires "USB CDC On Boot: Enabled" in Arduino IDE Tools menu
  Serial.begin(115200);
  
  // Wait up to 2 seconds for USB Serial Monitor to connect so you see the ready message
  unsigned long start = millis();
  while (!Serial && (millis() - start < 2000)) {
    delay(10);
  }

  // Initialize UART1 on GPIO 20 (RX) and GPIO 21 (TX)
  Serial1.begin(9600, SERIAL_8N1, RX_PIN, TX_PIN);
  Serial1.setTimeout(100);

  Serial.println("========================================");
  Serial.println("ESP32-C3 Super Mini: Serial Bridge Ready");
  Serial.println("Listening for STM32F411 on GPIO 20 (RX)...");
  Serial.println("========================================");
}

void loop() {
  if (Serial1.available()) {
    String data = Serial1.readStringUntil('\n');
    data.trim(); // Remove trailing \r or whitespace

    if (data.length() > 0) {
      Serial.println(data);
    }
  }
}
