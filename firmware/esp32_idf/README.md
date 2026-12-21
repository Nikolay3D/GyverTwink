# GyverTwink for native ESP-IDF

This target is a native ESP-IDF application for the classic ESP32. It does not
use the Arduino framework. It drives a WS2812/WS2812-compatible string through
RMT GPIO19 and exposes the GyverTwink UDP protocol on port 8888.

On first boot, connect to Wi-Fi `GyverTwink` with password `12345678`. The
device runs an access point at `192.168.4.1`; launch the existing GyverTwink
app while the phone/computer is connected to that network.

To configure the home network, select the controller in the app, open settings,
and choose **Set up home Wi-Fi**. Enter the network name and password. The ESP32
stores them in NVS and starts its Wi-Fi station while keeping the setup access
point available. Connect the phone back to the home Wi-Fi and search again; the
app identifies the controller by its MAC-based ID and uses the discovered IP.

Build and flash from this directory after sourcing ESP-IDF's `export.sh`:

```sh
idf.py set-target esp32
idf.py build
idf.py -p /dev/ttyUSB0 -b 115200 flash
```

The LED count defaults to 50 and can be changed through the app (maximum 500).
An optional momentary button connects between GPIO21 and GND. The firmware
enables the internal pull-up, so no external resistor is needed. A single click
toggles power, a double click selects the next effect, and holding the button
changes brightness; each hold reverses the brightness direction.

Firmware updates use two OTA app partitions. Flash the first OTA-enabled build
over USB once. Later, connect the phone to `GyverTwink`, discover the controller
in the app, select **Update firmware**, and choose `build/gyvertwink_native.bin`.
The app sends the image to the ESP32 over HTTP on the local Wi-Fi network.
After the upload response, the app polls `/health` and reports when the ESP32's
HTTP service is back after reboot.

The home Wi-Fi screen and current firmware changes are in source. The APK linked
from the repository root predates the latest home Wi-Fi screen; rebuild the app
from `processing/GyverTwink` to use that screen.

Core state and effect rendering are separated from NVS persistence, Wi-Fi setup,
UDP transport, and the RMT LED driver. NVS keys and the saved effect/map blob
layout remain unchanged in this refactor.

Connect ESP32 GND to the LED supply GND. A 3.3 V to 5 V logic-level shifter
such as 74AHCT125 is recommended for the data line.
