# Smart Pet Water Fountain - Telemetry & MQTT Specification

Dokumen ini mendefinisikan spesifikasi kontrak data, skema payload, dan alur komunikasi MQTT untuk integrasi dashboard, backend, dan aplikasi klien.

---

## 1. Parameter Koneksi Broker

| Parameter | Nilai Default (Cloud) | Nilai Default (Lokal) | Keterangan |
| :--- | :--- | :--- | :--- |
| **Host** | `broker.emqx.io` | `192.168.1.22` (IP Host) | Alamat broker MQTT |
| **TCP Port** | `1883` | `1883` | Port koneksi TCP untuk ESP32 |
| **WebSocket Port** | `8084` (WSS) / `8083` (WS) | `9001` (WS) | Port browser dashboard |
| **Client ID** | `petfountain_esp32_kyra` | `petfountain_esp32` | Identifier unik ESP32 |
| **Kredensial** | Anonymous (`""` / `""`) | Anonymous (`""` / `""`) | Username dan Password |

---

## 2. Struktur Topik MQTT

Semua topik menggunakan namespace prefix unik `petfountain_kyra` untuk mencegah bentrok pada broker publik:

| Topik | Arah | Frekuensi | QoS | Retained | Deskripsi |
| :--- | :--- | :--- | :--- | :--- | :--- |
| `petfountain_kyra/telemetry` | ESP32 &rarr; Broker | 2000 ms (2 detik) | 0 | `false` | Payload metrik sensor real-time |
| `petfountain_kyra/device/online` | ESP32 / Broker &rarr; All | Berbasis event | 1 | `true` | Status ketersediaan (LWT) |
| `petfountain_kyra/status` | ESP32 &rarr; Broker | Opsional | 0 | `false` | Log status operasional umum |
| `petfountain_kyra/command/#` | Klien &rarr; ESP32 | Sesuai perintah | 0 | `false` | Kanal perintah kendali masuk |

---

## 3. Spesifikasi Payload Telemetri (`petfountain_kyra/telemetry`)

### Format Data
Data dikirim dalam format JSON string un-retained:

```json
{
  "distance_cm": 4.8,
  "tds_ppm": 0.0,
  "water_status": "Air Aman & Bersih"
}
```

### Kamus Data (Data Dictionary)

| Kunci | Tipe Data | Satuan | Presisi | Rentang Nilai | Deskripsi |
| :--- | :--- | :--- | :--- | :--- | :--- |
| **`distance_cm`** | `float` | cm | 1 desimal | `0.0` - `999.0` | Jarak fisik dari sensor ultrasonik ke permukaan air. Nilai `999.0` menandakan timeout sensor. |
| **`tds_ppm`** | `float` | PPM | 1 desimal | `>= 0.0` | Nilai Total Dissolved Solids hasil kompensasi suhu dan konversi polinomial tegangan ADC. |
| **`water_status`** | `string` | - | - | Lihat Bagian 4 | Evaluasi kondisi kelayakan air minum hewan berdasarkan ambang batas fisik. |

---

## 4. Matriks Logika Evaluasi Status (`water_status`)

Logika evaluasi dieksekusi di [`src/main.cpp`](file:///home/kyra/personal/colleges/semester5/internet-of-things/smart-pet-water/src/main.cpp) menggunakan ambang batas:
- `DISTANCE_EMPTY`: `15.0 cm` (Jarak `>= 15.0 cm` berarti air di wadah menipis/habis).
- `TDS_DIRTY`: `300.0 PPM` (Nilai `>= 300.0 PPM` berarti air kotor/terkontaminasi).

| Kondisi Air (`distance_cm`) | Kualitas Air (`tds_ppm`) | Nilai `water_status` | Indikator LED | Pola Buzzer | Tindakan yang Diperlukan |
| :--- | :--- | :--- | :--- | :--- | :--- |
| `< 15.0 cm` (Penuh/Cukup) | `< 300.0 PPM` (Bersih) | `"Air Aman & Bersih"` | Hijau (`LED_GREEN`) | Mati (`ALARM_OFF`) | Tidak ada (operasi normal). |
| `>= 15.0 cm` (Rendah) | `< 300.0 PPM` (Bersih) | `"Air Mau Habis!"` | Kuning (`LED_YELLOW`) | Intermiten: 200ms bunyi, 1000ms hening | Tambahkan air ke reservoir. |
| `< 15.0 cm` (Penuh/Cukup) | `>= 300.0 PPM` (Kotor) | `"Air Kotor / Perlu Diganti!"` | Merah (`LED_RED`) | Beep Panjang: 800ms bunyi, 2000ms hening | Kuras air kotor dan bersihkan filter. |
| `>= 15.0 cm` (Rendah) | `>= 300.0 PPM` (Kotor) | `"Habis & Kotor"` | Merah (`LED_RED`) | 3x Beep Cepat: 100ms ON/OFF x3, 1500ms hening | Matikan pompa, ganti air, dan bersihkan wadah. |

---

## 5. Spesifikasi Status Ketersediaan (`petfountain_kyra/device/online`)

Topik ini menggunakan mekanisme **Last Will and Testament (LWT)** dengan flag `retained = true`:

| Nilai String | Pengirim | Kondisi Pemicu |
| :--- | :--- | :--- |
| **`"online"`** | ESP32 | Dikirim langsung saat koneksi MQTT pertama kali berhasil terbentuk. |
| **`"offline"`** | Broker MQTT | Dipublikasikan otomatis oleh broker jika koneksi TCP ESP32 putus tiba-tiba (kehilangan daya, restart, sinyal hilang). |

---

## 6. Contoh Konsumsi Data (Consumer Implementation)

### JavaScript / Browser (WebSockets)
```javascript
const client = mqtt.connect('wss://broker.emqx.io:8084/mqtt');

client.on('connect', () => {
  client.subscribe(['petfountain_kyra/telemetry', 'petfountain_kyra/device/online']);
});

client.on('message', (topic, payload) => {
  if (topic === 'petfountain_kyra/telemetry') {
    const data = JSON.parse(payload.toString());
    console.log(`Jarak: ${data.distance_cm} cm | TDS: ${data.tds_ppm} PPM | Status: ${data.water_status}`);
  }
});
```

### Python
```python
import json
import paho.mqtt.client as mqtt

def on_message(client, userdata, msg):
    if msg.topic == "petfountain_kyra/telemetry":
        data = json.loads(msg.payload.decode())
        print(f"Jarak: {data['distance_cm']} cm, TDS: {data['tds_ppm']} PPM, Status: {data['water_status']}")

client = mqtt.Client()
client.on_message = on_message
client.connect("broker.emqx.io", 1883, 60)
client.subscribe("petfountain_kyra/telemetry")
client.loop_forever()
```
