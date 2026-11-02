
#include <WiFi.h>
#include <ArduinoJson.h>
#include "client_protocol.h"

const char* ssid = "YOUR_SSID";
const char* password = "YOUR_PASS";

char serverIP[INET_ADDRSTRLEN] = "";

int sock = -1;

unsigned long lastSendTime = 0;
const unsigned long sendInterval = 2000;

void setup() {
    Serial.begin(9600);

    WiFi.begin(ssid, password);

    while (WiFi.status() != WL_CONNECTED) {
        delay(500);
        Serial.print(".");
    }

    Serial.println("\nWiFi connected!");

    while (find_server(serverIP) == -1) {
        Serial.println("Retrying server discovery...");
    }

    sock = tcp_client_setup(serverIP);

    if (sock == -1) {
        Serial.println("TCP connection failed!");
    }
}

void loop() {
    if (sock != -1 && millis() - lastSendTime >= sendInterval) {

        lastSendTime = millis();

        tcp_send(sock, "HELLO BAN NHO");

        tcp_recv(sock);
    }
}





