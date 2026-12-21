# improv-wifi-busware

[Improv-Serial][improv-spec] WiFi provisioning library for ESP32-family
devices that share their serial port with regular application traffic.
Originally extracted from Busware's TUL/TUL32/CUL32/EUL32 firmware
projects, but carries no Busware-specific code — drop it into any ESP32
project that needs Improv-Serial.

[improv-spec]: https://www.improv-wifi.com/serial/

```
+----------------------+        +-----------------------+
| ESP Web Tools (web)  | <----> |  improv-wifi-busware  |
| / Improv Web Comp.   |  Improv|  (your firmware)      |
+----------------------+ Serial +-----------------------+
                                            |
                                            v
                                +-----------------------+
                                |  WiFiBackend          |
                                | (esp_wifi or Arduino) |
                                +-----------------------+
```

Key differences from the upstream [jnthas/Improv-WiFi-Library][upstream]
that motivated this fork:

| | upstream | improv-wifi-busware |
|---|---|---|
| **Transport coupling** | hard `Stream*` (Arduino) | `feedByte(uint8_t)` byte-feeder, no transport types in the public API |
| **WiFi coupling** | hard `<WiFi.h>` | pluggable `WiFiBackend`, ships `EspIdf*` and `Arduino*` |
| **ESP-IDF support** | Arduino-only | first-class IDF (`idf_component_register`, `esp_wifi_*`) |
| **Window after boot** | always-on | bounded **120 s** window, then hard silent — UART is yours again |
| **WiFi scan** | blocking 1–2 s | non-blocking, polled from `tick()` |
| **Frame robustness** | length truncation > 255 bytes, VLA, no bounds check on `WIFI_SETTINGS` parse | guarded against all of those |

[upstream]: https://github.com/jnthas/Improv-WiFi-Library

The hard 120 s post-boot shutdown is the load-bearing design choice: the
library is meant for devices whose UART continues to carry the
application's regular protocol after provisioning. Improv must not
listen forever; one Improv pass per power cycle, then out of the way.


## Try it (60 seconds)

Flash a pre-built ESP32-C6 test firmware via the browser:

```bash
git clone https://github.com/tostmann/improv-wifi-busware
cd improv-wifi-busware/html
python3 -m http.server 8000
# then open http://localhost:8000/ in Chrome / Edge / Opera
```

The landing page offers two installer buttons — one for an ESP-IDF build,
one for an Arduino-Core build of the same demo firmware. Both use the
library, both expose the Improv-Serial handshake, and both bring up a
small `hallo!` HTTP greeter on port 80 after WiFi provisioning succeeds.
Use that to verify your hardware before integrating the library into
your own firmware.

(Web Serial is locked to HTTPS or `http://localhost`. Plain HTTP from a
LAN IP will not work; the page detects this and tells the user.)


## Add it to your project

### PlatformIO (Arduino-Core)

```ini
; platformio.ini
[env:my_board]
platform  = espressif32
framework = arduino
lib_deps =
    Network
    WiFi
    https://github.com/tostmann/improv-wifi-busware.git
```

`Network` is needed because arduino-esp32 v3 split the network layer out
of `WiFi` — it must be listed explicitly, otherwise the linker fails on
`NetworkInterface::*` symbols. (The same workaround is used in
`examples/arduino-test/platformio.ini`.)

### ESP-IDF

Either add this repo as a submodule and point `EXTRA_COMPONENT_DIRS` at
the `components/` directory:

```cmake
# top-level CMakeLists.txt of your IDF project
set(EXTRA_COMPONENT_DIRS
    ${EXTRA_COMPONENT_DIRS}
    "${CMAKE_SOURCE_DIR}/path/to/improv-wifi-busware/components")
include($ENV{IDF_PATH}/tools/cmake/project.cmake)
project(your_app)
```

Then in your component `REQUIRES` list (typically `main/CMakeLists.txt`):

```cmake
idf_component_register(
    SRCS "main.cpp"
    INCLUDE_DIRS "."
    REQUIRES improv_wifi_busware
)
```

### Arduino IDE

Copy `components/improv_wifi_busware/` into your sketchbook's
`libraries/` folder, then `#include <ImprovWiFiLibrary.h>`.


## Use it (modern API)

The transport-neutral core is what you should reach for in new code. It
never owns the serial transport; you feed bytes to it from whatever
driver you use (`Stream`, `usb_serial_jtag_*`, UART, BLE-NUS, …).

```cpp
#include <improv_wifi/improv_wifi.h>
#include <improv_wifi/idf_backend.h>   // or arduino_backend.h

namespace ipw = improv_wifi_busware;

static void writeFn(const uint8_t* d, size_t n, void*) {
    // Forward to your serial transport. For ESP-IDF USB CDC:
    usb_serial_jtag_write_bytes(d, n, pdMS_TO_TICKS(100));
}

static void onConnected(const char* ssid, const char*, void*) {
    ESP_LOGI("app", "wifi up on '%s'", ssid);
}

static ipw::EspIdfWiFiBackend backend{};

void app_main() {
    nvs_flash_init();
    usb_serial_jtag_driver_install(&jtag_cfg);

    ipw::Config cfg;
    cfg.backend                 = &backend;
    cfg.write                   = &writeFn;
    cfg.windowMs                = 120'000;     // default; override if you must
    cfg.device.chipFamily       = ipw::ChipFamily::Esp32C6;
    cfg.device.firmwareName     = "my-firmware";
    cfg.device.firmwareVersion  = "1.0.0";
    cfg.device.deviceName       = "MyDevice";
    cfg.device.deviceUrl        = nullptr;     // -> http://<ip>, or your own, see below
    cfg.onConnected             = &onConnected;

    ipw::ImprovWiFi improv{cfg};

    while (true) {
        improv.tick(esp_timer_get_time() / 1000);

        uint8_t buf[64];
        int n = usb_serial_jtag_read_bytes(buf, sizeof(buf), pdMS_TO_TICKS(50));
        if (n > 0 && improv.isArmed()) {
            improv.feedBytes(buf, n);
        }
        // After improv.isArmed() goes false the bytes are yours again --
        // route them to your application's normal command parser.
    }
}
```

### Public API surface

```cpp
class ImprovWiFi {
    explicit ImprovWiFi(const Config& cfg);

    void feedByte(uint8_t b);                       // one byte from the wire
    void feedBytes(const uint8_t* data, size_t n);  // convenience
    void tick(uint32_t nowMs);                      // drive timer + scan
    bool isArmed() const;                           // window still open?
    uint32_t windowMsRemaining(uint32_t nowMs) const;  // 0 once expired
    bool isConnected();                             // proxy to backend
    void setDeviceInfo(const DeviceInfo& info);
};

class SerialFilter {  // optional helper, see "Coexisting with a console"
    using SinkFn = void (*)(const uint8_t* data, size_t len, void* user);
    void setSinks(SinkFn toConsole, void* consoleUser,
                  SinkFn toImprov,  void* improvUser);
    void reset();
    void feed(const uint8_t* data, size_t len);
};

struct Config {
    WiFiBackend* backend;        // required: see below
    WriteFn      write;          // required: void (*)(const uint8_t*, size_t, void*)
    void*        userCtx;        // forwarded to write/onError/onConnected
    uint32_t     windowMs;       // default 120'000
    DeviceInfo   device;         // chip family, firmware name/version, device name, optional URL
    OnErrorFn    onError;
    OnConnectFn  onConnected;
};

class WiFiBackend {  // implement your own or use the bundled ones
    virtual bool isConnected() = 0;
    virtual std::string currentIp() = 0;
    virtual bool tryConnect(const char* ssid, const char* password) = 0;

    static constexpr int kScanRunning = -1;
    static constexpr int kScanFailed  = -2;
    virtual void     startScan() = 0;
    virtual int      scanResult() = 0;            // -1 / -2 / count
    virtual ApRecord apRecord(int index) = 0;
    virtual void     clearScan() = 0;
};
```

`feedByte()` and `feedBytes()` take any byte stream: bytes outside an
Improv frame are dropped, and a byte that breaks a partial match is
checked as the start of a new frame — so a frame that directly follows
a stray `I` or a partial magic such as `IMP` is still answered. Bytes
that follow a frame cut off after its version byte, however, are read
as the rest of that frame, so a frame right behind it can still be
lost.

The bundled backends:

- **`EspIdfWiFiBackend`** (`<improv_wifi/idf_backend.h>`): `esp_wifi_*`,
  `esp_event`, `esp_netif`. Initializes WiFi/netif/event-loop idempotently
  if the application has not done so yet.
- **`ArduinoWiFiBackend`** (`<improv_wifi/arduino_backend.h>`): wraps
  `<WiFi.h>` / `<ESP8266WiFi.h>`. Uses the non-blocking
  `WiFi.scanNetworks(true, ...)` + `WiFi.scanComplete()` flavour so a
  scan does not stall the application loop.

Roll your own backend if you manage WiFi differently (existing connection
manager, captive portal, BLE-NUS bridge, …) — implementing five virtual
methods is enough.

### Legacy API (for drop-in replacement of jnthas's lib)

If you have existing code written against
[jnthas/Improv-WiFi-Library][upstream]:

```cpp
#include "ImprovWiFiLibrary.h"

ImprovWiFi improvSerial(&Serial);

void setup() {
    Serial.begin(115200);
    improvSerial.setDeviceInfo(
        ImprovTypes::CF_ESP32_C6,
        "MyFirmware", "1.0.0", "MyDevice");
    improvSerial.onImprovConnected(onConnected);
}
void loop() { improvSerial.handleSerial(); }
```

…this still works. The `ImprovWiFi(Stream*)` class is preserved as a thin
Arduino-only facade over the new core; only your `lib_deps` line needs
to change.


## Lifecycle contract (read this before debugging)

The library opens its provisioning window **unconditionally** on every
boot, regardless of the device's WiFi state. The window:

1. Opens immediately when the application calls `tick()` for the first
   time (the lib uses *your* clock, not `millis()`, so it is hardened
   against `millis()` instability at construction time).
2. Stays open for `Config::windowMs` (default 120 s) of monotonic time.
   Successful provisioning does **not** shorten it — ESP Web Tools
   continues querying `GET_DEVICE_INFO` after the WiFi credentials are
   accepted, and we let it.
3. After expiry: the library is **hard-silent** on the wire. `feedByte`
   becomes a no-op, no `CURRENT_STATE`/`ERROR_STATE`/`RPC_RESPONSE`
   frames are written. The application owns the UART again until the
   next reboot.

The window is *unconditional* on purpose: even a device that is already
provisioned and currently connected to WiFi opens its window on every
power cycle, so a user can re-provision (move to a new SSID, rotate
PSK, …) by simply unplugging and re-plugging the device — no factory
reset, no dedicated button, no console command.


## USB reset guard (ESP32-C6)

Separate from Improv itself, but on the same path: flashing a chip with a
USB-Serial-JTAG port ends with a hard reset over that port, and Improv
follows right after.  Such a reset is a core reset that does not reset the
modem subsystem.  On the ESP32-C6 the Wi-Fi station afterwards found no
access point in about 8 % of these resets and stayed deaf until the next
restart; a software restart cured it.

```c
#include "busware/usb_reset_guard.h"

void app_main(void)          // or setup()
{
    busware_usb_reset_guard();   // first statement, before Wi-Fi starts
    ...
}
```

After a USB reset the guard restarts the chip once by software (about
0.3 s), except while an OTA image awaits its confirmation.
`busware_usb_reset_guard_was_usb()` tells the restarted firmware that the
original reset came over USB.  On by default for the ESP32-C6 only; other
targets with USB-Serial-JTAG enable it with Kconfig
`BUSWARE_USB_RESET_GUARD` (ESP-IDF) or `-DBUSWARE_USB_RESET_GUARD=1`
(Arduino).  Without USB-Serial-JTAG, and on the ESP8266, it does nothing.


## Coexisting with a user-facing console (`SerialFilter`)

Most Busware products expose a CLI / REPL / vendor binary protocol on the
same serial line that Improv-Serial uses. Naïve "feed every RX byte to
both Improv and the console" routing is **not enough**: the moment the
host sends `IMPROV<…>\n`, a line-oriented console will typically reply
with something like

```
? (IMPROV<garbage> is unknown)
```

That reply contains the literal `IMPROV` magic, which then trips up any
strict Improv parser on the host (ESP Web Tools, `tools/improv_client.py`)
into trying to decode the noise as a malformed Improv frame. Subsequent
valid responses from the device are dropped while the host is mid-discard.

The library ships a small reusable state machine that solves this cleanly:

```cpp
#include <improv_wifi/serial_filter.h>

ipw::SerialFilter   filter;
ipw::ImprovWiFi     improv{cfg};
StreamBufferHandle_t lib_rx_buf = xStreamBufferCreate(256, 1);

filter.setSinks(
    /*toConsole=*/ [](const uint8_t* d, size_t n, void* u) {
        // forward to your CLI / line-buffer / fntab dispatcher
        my_console_feed(d, n);
    },
    /*consoleUser=*/ nullptr,
    /*toImprov=*/ [](const uint8_t* d, size_t n, void* u) {
        xStreamBufferSend(static_cast<StreamBufferHandle_t>(u), d, n, 0);
    },
    /*improvUser=*/ lib_rx_buf
);

// In your transport's RX-task:
filter.feed(rx_buf, n);

// In a separate Improv-task:
while (improv.isArmed()) {
    improv.tick(now_ms());
    uint8_t buf[64];
    size_t got = xStreamBufferReceive(lib_rx_buf, buf, sizeof(buf), 100);
    if (got) improv.feedBytes(buf, got);
}
```

The filter routes every byte to exactly one sink:

* bytes that are **not** part of an Improv frame go to the console;
* bytes that **are** part of a fully-matched Improv frame go to the lib;
* a stray `I` followed by a non-`M` is held back, then flushed to the
  console as a single block — so a user who literally types `I<enter>`
  on the console still sees their `I` echoed normally;
* if the byte that breaks the match is itself an `I`, it is held back as
  the start of a new match — so a frame that directly follows a stray `I`
  or a partial magic such as `IMP` still reaches the lib.

Outside the Improv window, simply stop calling `filter.feed()` (or detach
the filter from the transport) and the console gets the raw byte stream
back. Reusing the filter across boots is supported via `reset()`.


## Examples

Two minimal but complete example firmwares ship in `examples/`. Both
target ESP32-C6 and use the same `<improv_wifi/...>` source tree:

- **`examples/idf-test/`** — pure ESP-IDF, consumed via
  `EXTRA_COMPONENT_DIRS`. The path firmware-stacks like CULFW32 follow.
- **`examples/arduino-test/`** — Arduino-Core via PlatformIO, consumed
  via `lib_deps = symlink://../../components/improv_wifi_busware`.
  The path projects like ip4knx follow.

Both:
- print `hallo from improv-wifi-busware (idf|arduino)` at boot,
- accept Improv-Serial provisioning during the 120 s window,
- serve a `<h1>hallo!</h1>` page on port 80 once WiFi is up,
- and answer a single-character probe (`?`) with
  `STATUS armed=<0|1> ms_left=<N>` so scripts can verify arm state
  out-of-band. `ms_left` is the live countdown reported by
  `ImprovWiFi::windowMsRemaining()`; `0` once the window has closed.

Build:

```bash
# ESP-IDF
cd examples/idf-test
. $IDF_PATH/export.sh
idf.py set-target esp32c6        # one-time
idf.py -p /dev/ttyACM0 build flash

# Arduino-Core (PlatformIO)
cd examples/arduino-test
pio run -e c6_arduino -t upload --upload-port /dev/ttyACM0
```


## Testing

Two host-side scripts live under `tools/` for use against a flashed
device, no browser needed:

- **`tools/improv_client.py`** — one-shot Improv-Serial client.

  ```bash
  tools/improv_client.py --port /dev/ttyACM0 --info
  tools/improv_client.py --port /dev/ttyACM0 --scan
  tools/improv_client.py --port /dev/ttyACM0 --validate \
                         --ssid 'MyWiFi' --password 'Secret123'
  ```

  The client opens the port with a DTR/RTS toggle that **resets the
  device** by default. The very first request after that race usually
  hits the chip mid-boot and times out. Two ways out:

  - pass `--no-reset` (recommended for repeated calls in a script);
  - pass `--boot-marker '<your firmware banner>'` so the client waits
    for a known line before talking. Pick something your firmware
    deterministically emits late in boot — e.g. CULFW32 prints
    `improv-serial armed for 120000 ms` exactly when the lib is ready,
    so `--boot-marker 'improv-serial armed'` is reliable there.

- **`tools/test_lifecycle.py`** — regression test for the bounded-window
  contract. Resets the device, probes Improv at t=5 s and t=70 s
  (expects responses), then probes at t=135 s (expects silence). Total
  runtime ~150 s; run after any change to the timer or the parser.

  ```bash
  tools/test_lifecycle.py --port /dev/ttyACM0
  ```

- **`tests/test_serial_filter.cpp`** — host-side C++ unit test for the
  `SerialFilter` state machine. Exercises clean frames, byte-by-byte
  feed, partial-magic hold-back, the console-echo bug the filter was
  built to defeat, null sinks, `reset()`, max-len payloads, stray
  bytes between frames, and frames that directly follow a partial
  magic. No hardware required — runs in milliseconds:

  ```bash
  g++ -std=c++17 -Wall -Wextra -O2 \
      -I components/improv_wifi_busware/include \
      components/improv_wifi_busware/src/serial_filter.cpp \
      tests/test_serial_filter.cpp \
      -o /tmp/test_serial_filter && /tmp/test_serial_filter
  ```

- **`tests/test_parser.cpp`** — host-side C++ unit test for the frame
  parser behind `feedByte()`/`feedBytes()`. Sends a request alone and
  behind stray bytes, a partial magic (`I`, `IMP`, …), a bare `IMPROV`
  or a request cut off before its checksum, at once and byte by byte,
  then after a request with a bad checksum, and twice back to back:

  ```bash
  g++ -std=c++17 -Wall -Wextra -O2 \
      -I components/improv_wifi_busware/include \
      components/improv_wifi_busware/src/improv_wifi.cpp \
      tests/test_parser.cpp \
      -o /tmp/test_parser && /tmp/test_parser
  ```

- **`tests/test_network_state.cpp`** — host-side C++ unit test for Get
  Network State (RPC 0x07): flags and device URL with Wi-Fi and a wired
  interface, online and offline, the URL length limit, and no answer
  once the window has closed:

  ```bash
  g++ -std=c++17 -Wall -Wextra -O2 \
      -I components/improv_wifi_busware/include \
      components/improv_wifi_busware/src/improv_wifi.cpp \
      tests/test_network_state.cpp \
      -o /tmp/test_network_state && /tmp/test_network_state
  ```

Always pass `--port` explicitly to the on-device scripts. Auto-detect on
multi-board lab hosts will frequently pick the wrong device.


## Repository layout

```
improv-wifi-busware/
├── components/
│   └── improv_wifi_busware/         the library payload
│       ├── include/
│       │   ├── ImprovTypes.h        legacy Arduino types (jnthas-compat)
│       │   ├── ImprovWiFiLibrary.h  legacy Arduino class facade
│       │   └── improv_wifi/         modern transport-neutral API
│       │       ├── improv_wifi.h
│       │       ├── types.h
│       │       ├── wifi_backend.h
│       │       ├── arduino_backend.h
│       │       └── idf_backend.h
│       ├── src/
│       │   ├── improv_wifi.cpp      core (no platform deps)
│       │   ├── backend_idf.cpp      ESP-IDF backend
│       │   ├── backend_arduino.cpp  Arduino backend
│       │   └── arduino_facade.cpp   legacy class wrapper
│       ├── CMakeLists.txt           ESP-IDF (idf_component_register)
│       ├── library.json             PlatformIO
│       └── library.properties       Arduino IDE
├── examples/
│   ├── idf-test/                    minimal ESP-IDF demo
│   └── arduino-test/                minimal Arduino-Core demo
├── tools/
│   ├── improv_client.py             host-side Improv-Serial client
│   └── test_lifecycle.py            regression test for the 120 s contract
├── tests/
│   ├── test_network_state.cpp       host-side unit test for RPC 0x07
│   ├── test_parser.cpp              host-side unit test for the parser
│   └── test_serial_filter.cpp       host-side unit test for SerialFilter
├── html/                            ESP Web Tools landing page
└── README.md
```

The library lives one level deep in `components/` so the repo can grow
tooling, examples and tests around it without polluting what consumers
vendor.


## Compatibility

Tested end-to-end on ESP32-C6 (ESP-IDF 5.5 + arduino-esp32 3.x).
Should compile without modification on ESP32 / ESP32-S2 / ESP32-S3 /
ESP32-C3 — the protocol is platform-agnostic, only the bundled WiFi
backends pull in target-specific WiFi headers. ESP8266 is supported
through the Arduino-Core backend (`<ESP8266WiFi.h>`) but has not been
tested in this repo.

Get Network State (RPC `0x07`) follows the Improv-Serial spec: one RPC
result with the network flags as a decimal string (`0x01` online, `0x02`
Wi-Fi, `0x04` Ethernet), then the device URL while the device is online.
ESP Web Tools 10.5 and later poll it every 2.5 s on their dashboard.
Releases before this change answered `0x07` with `ERROR_NONE` as a
non-spec "Identify"; ESP Web Tools then kept timing out.


## License

MIT. See [`LICENSE`](LICENSE). Original Improv-WiFi-Library © 2023
Jonathas Amaral Barbosa ([@jnthas][upstream-author]); refactor and
Busware-specific work © 2026 Dirk Tostmann / Busware. The Improv-Serial
protocol itself is © Open Home Foundation, see [improv-wifi.com][improv-spec].

[upstream-author]: https://github.com/jnthas

## The device URL as the way to a password

`device.deviceUrl` is what a client such as ESP Web Tools offers as "Visit device".
`{LOCAL_IPV4}` in it is replaced by the current address, and the text is read each
time it is sent, so it may change at run time. A URL fragment reaches the browser but
is not sent to the device, and only somebody at the serial port gets to see the URL:

```cpp
cfg.device.deviceUrl = "http://{LOCAL_IPV4}/#setup=<one-time code>";
```

A device can use that to set or reset its admin password: the page reads the code from
the fragment and sends it back with the new password. Holding the device is the proof.

## Ethernet

A device with a wired interface counts as connected while that interface has
an address: Get Current State (`0x02`) reports it as provisioned with the
wired URL, so a client offers "Visit device" and does not insist on Wi-Fi
settings. A Wi-Fi provisioning attempt still reports its own result. With the
IDF backend:

```cpp
ipw::EspIdfWiFiBackend::Options opts;
opts.wiredNetifKey = "ETH_DEF";
ipw::EspIdfWiFiBackend backend{opts};
```

Get Network State (RPC `0x07`) reports the same interface: "supports
Ethernet" whenever it exists, "online" and the device URL once it has an
address. With that, ESP Web Tools 10.5 and later offer the online dashboard
options for a device that has no Wi-Fi settings.

On the Arduino facade the `WiFi` class knows nothing about a wired
interface such as a W5500, so the application reports it; from then on both
`0x02` and `0x07` treat it as above. The facade's own `isConnected()` keeps
meaning Wi-Fi:

```cpp
static bool wiredInterface(char* ip, size_t len) {
    if (!ethPresent) return false;                 // no wired interface on this board
    const IPAddress a = ETH.localIP();
    snprintf(ip, len, "%s", a == IPAddress(0, 0, 0, 0) ? "" : a.toString().c_str());
    return true;
}
improvSerial.setWiredInterface(wiredInterface);
```
