# Lead-Acid Battery State-of-Charge Predictor (ESP32 + Edge Impulse)

On-device machine learning that estimates the **state of charge (SoC)** of a 12 V lead-acid battery from voltage, current and temperature, running on a **Heltec WiFi LoRa 32 V3 (ESP32-S3)**. The regression model was trained in [Edge Impulse](https://studio.edgeimpulse.com/public/1181409/latest) and is deployed as a C++ library inside a PlatformIO firmware.

At boot, a 12 V lead-acid battery has no coulomb-counter history, so the remaining capacity is unknown. This project replaces the usual voltage-lookup table with a small neural network that reads a short window of electrical and thermal measurements and predicts SoC (0–100 %), which the firmware then converts to remaining mAh and shows on the onboard OLED.

Link to project on Edge Impulse Platform: https://studio.edgeimpulse.com/public/1181409/latest
Link to this project on Github: https://github.com/claudinoac/lead-battery-predictor-esp32-edge-impulse

---

## Highlights

| | |
|---|---|
| **Task** | Regression: battery SoC, 0–100 % |
| **Inputs** | Voltage (IR-compensated), current, temperature |
| **Sampling** | 0.2 Hz (one reading every 5 s) |
| **Model input** | 4 readings × 3 features = 12 values |
| **Model** | Keras regression (Raw data block → dense NN), TFLite |
| **Test accuracy** | 95.8 % (as reported by Edge Impulse, float32) |
| **On-device** (int8, Heltec V3) | ~1 ms inference · ~1.6 KB peak RAM · ~23 KB flash |
| **Target** | Heltec WiFi LoRa 32 V3 (ESP32-S3) |
| **Edge Impulse project** | [studio.edgeimpulse.com/public/1181409/latest](https://studio.edgeimpulse.com/public/1181409/latest) |

Performance figures are Edge Impulse's estimates for the Heltec V3 target.

---

## How it works

```
 ┌────────────┐   I²C    ┌──────────────────────────────────────────────┐
 │  INA219    │─────────▶│                Heltec V3 (ESP32-S3)          │
 │  V / I     │          │                                              │
 └────────────┘          │  every 5 s:                                  │
 ┌────────────┐  GPIO38  │   1. read V, I (INA219) and T (DHT22)        │
 │  DHT22     │─────────▶│   2. V_comp = V + I·R_int  (R_int ≈ 1.41 Ω)  │
 │  temp      │          │   3. push [V_comp, I, T] into sliding window │
 └────────────┘          │   4. run_classifier() → SoC %                │
                         │   5. remaining = SoC × 10 811.4 mAh          │
                         │   6. show on OLED / log over serial          │
                         └──────────────────────────────────────────────┘
```

1. **Sensing.** An INA219 measures battery voltage and load current over I²C; a DHT22 measures ambient temperature.
2. **IR compensation.** Under load, terminal voltage sags because of the battery's internal resistance. The firmware adds back `I × 1.41 Ω` to approximate open-circuit voltage before feeding the model.
3. **Sliding window.** The last 4 samples (20 s of data) of `[V_comp, current_mA, temp_C]` are kept in a 12-float buffer, shifted on each new reading.
4. **Inference.** The Edge Impulse SDK runs the TFLite model and returns a single regression value, which is clamped to 0–100 %.
5. **Capacity.** SoC is converted to remaining capacity using a measured usable capacity of **10 811.4 mAh** (from a full discharge to 10.5 V cut-off).

The first inference after boot is the "cold-boot" estimate, made with no history. Later inferences use the full sliding window.

---

## Dataset

Data was logged from a real 12 V lead-acid battery discharged under different loads. Edge Impulse shows **1,255 samples / ~12 h 11 m** of data in total.

| File | Duration | Load | Label |
|---|---|---|---|
| `final_dataset/train_soc.csv` | ~10 h (7,206 rows) | ~75 mA – 1.26 A | SoC %, 100 → 0 |
| `final_dataset/test_soc_300ma.csv` | ~2.2 h (1,572 rows) | 0.2 mA – 0.93 A | SoC % |

CSV format (5 s interval):

```csv
timestamp,voltage,current,temperature,label
0,12.9133,307.3,23.2,100.0
5000,12.8592,310.05,23.2,100.0
```

- `timestamp`: ms since start
- `voltage`: V
- `current`: mA
- `temperature`: °C
- `label`: target value

### Other experiments (`experiments/`)

Earlier label formulations kept for reference:

- `*_soc.csv`: SoC in % (the one used by the final model)
- `*_lead_mah.csv`, `*_cold_boot.csv`, `test_low_load.csv`: remaining capacity in mAh as the target (some include a `power` column)
- `validation.csv` / `validation.json`: validation run labelled with remaining runtime in minutes. The JSON is in [Edge Impulse data acquisition format](https://docs.edgeimpulse.com/reference/data-acquisition-format).

`raw_data/` holds the raw sensor exports (per-sensor JSON and a merged file) used to build the datasets.

---

## Hardware

| Component | Purpose | Connection |
|---|---|---|
| Heltec WiFi LoRa 32 **V3** | MCU, OLED, LoRa radio | — |
| INA219 | Battery voltage and current | I²C: SDA **GPIO41**, SCL **GPIO42** |
| DHT22 | Temperature | Data: **GPIO38** |
| Onboard SSD1306 OLED (128×64) | Display | SDA 17, SCL 18, RST 21, Vext 36 |
| 12 V lead-acid battery + load | Device under test | Through the INA219 shunt |

> ⚠️ The INA219 is rated for 26 V on the bus. Make sure the shunt is placed on the high side and sized for your maximum load current.

---

## Repository layout

```
.
├── final_dataset/          # Train / test CSVs uploaded to Edge Impulse
├── experiments/            # Alternative labels and validation runs
├── raw_data/               # Raw sensor exports
└── firmware/               # PlatformIO project
    ├── platformio.ini
    ├── src/main.cpp        # Sensing, sliding window, inference, display
    ├── utils/env_loader.py # Injects .env values as ENV_* macros
    └── lib/
        ├── bat_predictor/  # Edge Impulse exported C++ library (model + SDK)
        ├── ina219/         # INA219 wrapper
        ├── dht_sensor/     # DHT11/22 wrapper
        ├── oled/           # U8g2 OLED wrapper
        ├── wifi/, mqtt/    # Wi-Fi + MQTT telemetry (currently disabled in main)
        ├── lora/           # RadioLib LoRa wrapper
        └── ads1115/, voltmeter/, amperimeter/   # Alternative analog front-ends
```

---

## Getting started

### Prerequisites

- [PlatformIO](https://platformio.org/) (VS Code extension or CLI)
- Python 3 (used by the pre-build script)
- Heltec WiFi LoRa 32 V3 board and the hardware listed above

### 1. Clone

```bash
git clone https://github.com/claudinoac/lead-battery-predictor-esp32-edge-impulse.git
cd lead-battery-predictor-esp32-edge-impulse/firmware
```

### 2. Create `firmware/.env`

`utils/env_loader.py` runs before every build, reads `.env` and exposes each key as an `ENV_<KEY>` macro. The firmware expects all of these to be defined, even if networking is unused:

```dotenv
WIFI_SSID=your-ssid
WIFI_PASS=your-password
WIFI_AP_SSID=battery-monitor
WIFI_AP_PWD=changeme123

BROKER_ADDR=mqtt.example.com
BROKER_PORT=8883
BROKER_USER=user
BROKER_PASS=pass
BROKER_CLIENT_ID=battery-monitor-01
BROKER_TOPIC=battery/telemetry

DHT_TEMP_ID=dht-temp
VOLTMETER_ID=voltmeter
AMPERIMETER_ID=amperimeter
WATTMETER_ID=wattmeter
```

`.env` is already in `.gitignore`.

### 3. Build and flash

```bash
pio run -t upload
pio device monitor        # 115200 baud
```

Example serial output (your values will differ):

```
Metereolog Battery monitor Starting...
Cold-boot ML estimate with V=12.84, I=310.05, T=23.20: 96.41% (10423.18 mAh)
ML estimate with V=12.83, I=309.80, T=23.20: 96.35% (10416.70 mAh)
...
```

The OLED shows the compensated voltage, current, SoC / remaining mAh and temperature.

---

## Retraining or updating the model

1. Open the public project: <https://studio.edgeimpulse.com/public/1181409/latest> and **Clone** it into your account.
2. Upload new CSVs (same `timestamp,voltage,current,temperature,label` format) via **Data acquisition → Upload data**.
3. Keep the impulse at **0.2 Hz** with the **Raw data** processing block and the **Regression** learning block, or experiment with your own.
4. Go to **Deployment → Arduino library**, build and download the zip.
5. Replace the contents of `firmware/lib/bat_predictor/` with the new library. If the project name changes, update the include in `main.cpp` (`#include "lead-battery_inferencing.h"`).
6. If you use a different battery, update `USABLE_CAPACITY_MAH` and the internal-resistance factor (`1.41`) in `main.cpp`.

---

## Notes and limitations

- The model was trained on **one battery** at roughly room temperature (~23 °C). Expect reduced accuracy on batteries of a different capacity, age or chemistry (AGM / gel / flooded) without retraining.
- The 1.41 Ω internal-resistance factor was tuned for this battery and will change as the battery ages.
- Wi-Fi/MQTT telemetry and LoRa drivers are included but turned off in the current `main.cpp`.
- The committed `lib/bat_predictor` export uses the float32 TFLite engine. The int8 size/latency numbers above come from Edge Impulse's estimates for the quantized model.

---

## License

The Edge Impulse project and the exported SDK in `firmware/lib/bat_predictor/` are released under the **BSD 3-Clause** license (see `firmware/lib/bat_predictor/src/edge-impulse-sdk/LICENSE`). TensorFlow Lite components are under Apache 2.0.

## Acknowledgements

- [Edge Impulse](https://edgeimpulse.com/) for training and deployment tooling
- [Heltec Automation](https://heltec.org/) for the WiFi LoRa 32 V3
- Libraries: Adafruit INA219, DHTNew, U8g2, ArduinoJson, PubSubClient, RadioLib
