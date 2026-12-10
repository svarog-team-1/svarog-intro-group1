#include "WiFi.h"
#include "HammingCode.h"
#include <WebSocketsServer.h>

static constexpr int SERIAL_BAUD = 115200;
static constexpr int UART_BAUD   = 115200;

// Default UART2 pins on ESP32 (GPIO 16 = RX2, GPIO 17 = TX2)
static constexpr int RX_GPIO = -1;
static constexpr int TX_GPIO = -1;

const char* ssid = "esp32";
const uint16_t PORT = 400;

WebSocketsServer webSocket = WebSocketsServer(PORT);

static constexpr int BUFSIZE = 10;
static TelemetryPacket batch[BUFSIZE];
static int batchCount = 0;
static uint32_t droppedPackets = 0;
static uint32_t lastLogMs = 0;

HardwareSerial ESPSerial(2);

void processUART() {
    // Drain complete 10-byte packets from UART until buffer is full or < 10 bytes remain
    while (ESPSerial.available() >= PACKET_BYTES && batchCount < BUFSIZE) {
        TelemetryPacket pkt;
        size_t ok = ESPSerial.readBytes((uint8_t*)&pkt, PACKET_BYTES);
        if (ok != PACKET_BYTES) {
            break;
        }

        if (!decodeAndCorrect(&pkt)) {
            droppedPackets++;
            continue;
        }

        batch[batchCount++] = pkt;

        // Broadcast immediately once 10 valid packets (100 bytes) are collected
        if (batchCount == BUFSIZE) {
            webSocket.broadcastBIN((uint8_t*)batch, sizeof(TelemetryPacket) * BUFSIZE);
            batchCount = 0;
        }
    }
}

void webSocketEvent(uint8_t num, WStype_t type, uint8_t* payload, size_t length) {
    switch (type) {
        case WStype_CONNECTED: {
            IPAddress ip = webSocket.remoteIP(num);
            Serial.printf("[%u] Connected from %d.%d.%d.%d url: %s\n", num, ip[0], ip[1], ip[2], ip[3], payload);
            webSocket.sendTXT(num, "Connected");
        } break;
        case WStype_TEXT:
            Serial.printf("[%u] get Text: %s\n", num, payload);
            break;
        case WStype_BIN:
            Serial.printf("[%u] get binary length: %u\n", num, length);
            break;
        default:
            break;
    }
}

void setup() {
    Serial.begin(SERIAL_BAUD);

    // Increase RX hardware/ring buffer slightly to absorb Wi-Fi jitter
    ESPSerial.setRxBufferSize(512);
    ESPSerial.begin(UART_BAUD, SERIAL_8N1, RX_GPIO, TX_GPIO);

    Serial.print("Setting AP (Access Point)...");
    WiFi.softAP(ssid);
    IPAddress IP = WiFi.softAPIP();
    Serial.print("AP IP address: ");
    Serial.println(IP);

    webSocket.begin();
    webSocket.onEvent(webSocketEvent);
}

void loop() {
    webSocket.loop();
    processUART();

    // Rate-limited error reporting (max once per second) so Serial never stalls UART
    if (droppedPackets > 0 && millis() - lastLogMs >= 1000) {
        lastLogMs = millis();
        Serial.printf("WARN: Dropped %lu corrupted UART packets\n", (unsigned long)droppedPackets);
        droppedPackets = 0;
    }
}

