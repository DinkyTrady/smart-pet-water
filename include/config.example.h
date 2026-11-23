#ifndef CONFIG_EXAMPLE_H
#define CONFIG_EXAMPLE_H

// WiFi Configuration (2.4 GHz Wi-Fi)
#define WIFI_SSID "YOUR_2.4GHZ_WIFI_SSID"
#define WIFI_PASSWORD "YOUR_WIFI_PASSWORD"

// MQTT Configuration (Public Cloud Broker or Local IP)
#define MQTT_SERVER "broker.emqx.io"
#define MQTT_PORT 1883
#define MQTT_USER ""
#define MQTT_PASSWORD ""

#define MQTT_CLIENT_ID "petfountain_esp32_unique_id"

// MQTT Topics (Use a unique prefix to avoid collisions on public brokers)
#define TOPIC_PREFIX "petfountain_yourname"

#define TOPIC_TELEMETRY TOPIC_PREFIX "/telemetry"
#define TOPIC_STATUS    TOPIC_PREFIX "/status"
#define TOPIC_COMMAND   TOPIC_PREFIX "/command/#"
#define TOPIC_ONLINE    TOPIC_PREFIX "/device/online"

#endif // CONFIG_EXAMPLE_H
