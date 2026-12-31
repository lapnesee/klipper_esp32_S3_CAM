# Klipper_ESP32

Klipper_ESP32 is an experimental wrapper for the Klipper protocol, enabling communication between Espressif ESP32 microcontrollers and the Klipper host software. This project leverages the original Klipper source code and adapts it for ESP32-based 3D printer control.

---

## ⚠️ Important Warnings

- **Experimental Software:** This project is under active development and is not considered stable. Use at your own risk.
- **No Official Support:** Klipper_ESP32 is not officially endorsed by the Klipper project. Do not request support from the main Klipper community.
- **Potential for Hardware Damage:** Incorrect configuration or usage may damage your 3D printer or electronics. Always double-check your wiring and configuration.
- **Backup Your Data:** Before flashing or updating firmware, back up your printer configuration and any important data.

---

## Prerequisites

- **ESP-IDF v5.4 or newer (tested with v5.5.7):** Install and set up the [ESP-IDF](https://github.com/espressif/esp-idf.git) development environment.
- **Klipper Firmware Source:** The Klipper source is included as a submodule.
- **Supported Hardware:** ESP32-S3-CAM boards with an ESP32-S3-WROOM-1-N16R8 module. Other boards need other settings, see below.
- **Python 3:** Required for the build process and Klipper's build scripts.

## Klipper Submodule Integration

⚠️ **Important:** Klipper is included as a Git submodule in `components/klipper/klipper/`, pinned to the unmodified upstream release `v0.14.0`. All ESP32-specific code lives outside of it, in `components/klipper/board/` and the CMake scripts. Do not move the submodule to another Klipper version without adapting that code.

This project includes the complete Klipper firmware as a Git submodule located in `components/klipper/klipper/`. The CMake build system has been specifically designed to:

1. **Extract Compile-Time Requests:** During the build process, the system automatically extracts compile-time requests from object files using a custom Python script (`extract_compile_time_requests.py`)
2. **Generate Build Artifacts:** The CMake configuration automatically creates an `out/` directory within the Klipper submodule (`components/klipper/klipper/out/`) and populates it with:
   - `klipper.bin` - The compiled firmware binary
   - `klipper.elf` - The ELF executable file
   - `compile_time_request.c` - Generated C file containing compile-time configurations
   - `compile_time_request.txt` - Text file with extracted compile-time requests
   - `klipper.dict` - Dictionary file for protocol communication

3. **Automatic Processing:** The build system mimics the original Klipper Makefile behavior by:
   - Scanning all compiled object files for `.compile_time_request` sections
   - Using `objcopy` to extract these sections
   - Running Klipper's `buildcommands.py` script to generate the final configuration files

**Note:** The `out/` folder is automatically created and managed by the CMake build system. You don't need to create it manually, and it will be populated with the necessary files after a successful build.

---

## Build Instructions

1. **Clone the Repository (with Submodules):**
    ```bash
    git clone --recursive https://github.com/lapnesee/klipper_esp32_S3_CAM
    cd klipper_esp32_S3_CAM
    ```

2. **Set Up ESP-IDF:**
    - Follow the [ESP-IDF Getting Started Guide](https://docs.espressif.com/projects/esp-idf/en/latest/esp32/get-started/) to install prerequisites and export environment variables.
    - Example (on Windows PowerShell):
      ```powershell
      $env:IDF_PATH="C:\path\to\esp-idf"
      . $env:IDF_PATH\export.ps1
      ```

3. **Configure the Project:**
    - Select the chip. This also applies the settings of the N16R8 module (`sdkconfig.defaults.esp32s3`):
      ```bash
      idf.py set-target esp32s3
      ```
    - By default, Klipper can only use GPIO 1, 2, 14, 21, 41, 42 and 47. For an ESP32-S3 board without a camera, disable "Refuse the pins used by an ESP32-S3-CAM board" in the menu below.
    - You may customize build options using:
      ```bash
      idf.py menuconfig
      ```

4. **Build the Firmware:**
    ```bash
    idf.py build
    ```

5. **Flash the Firmware:**
    - Connect your ESP32 board via USB.
    - Replace `PORT` with your device's COM port (e.g., `COM3`):
      ```bash
      idf.py -p PORT flash
      ```

6. **Configure Klipper:**
    - Set `restart_method: command` in the `[mcu]` section of the board.
    - All outputs are off (weakly pulled to ground) until Klipper turns them on, and again if the firmware crashes or restarts. Keep `value: 0` and `shutdown_value: 0`, the Klipper defaults.
    - Add an external pull-down resistor to each power output: nothing holds the pins during the first moments after a reset or when the board is not powered.
    - Thermistors: the ADC saturates at about 3.1V. Choose a pull-up resistor that keeps the voltage below it at the lowest temperature.
    - Edit `printer.cfg` to match your printer's hardware and requirements.
    - Refer to the example configs in `components/klipper/klipper/config/`.

7. **Connect and Test:**
    - Connect your printer hardware to the ESP32.
    - Power on and use your preferred G-code sender or Klipper host to communicate with the board.

---

## Camera

User guide in French: [LISEZMOI.md](LISEZMOI.md). Example of Klipper configuration: [espcam.cfg](espcam.cfg).

The camera of the board is streamed over WiFi. It runs on core 1, Klipper keeps core 0 for itself. To build without it, disable "Camera and WiFi" in `idf.py menuconfig`.

1. At the first start, the board opens its own network `ESPCAM-xxxx`. Its password is in the logs of UART0 (`Setup network ...`).
2. Connect to it and open `http://192.168.4.1/`. On a phone, turn mobile data off first. Enter the name and password of your 2.4 GHz WiFi, and choose an administrator password for the page.
3. The board joins your WiFi and writes its address in the logs (`Connected: http://...`). It never gives up if the WiFi is lost.

| Address | Content |
| --- | --- |
| `/` | Page with the video and the settings |
| `/stream` | MJPEG stream, 3 viewers at most |
| `/snapshot` | One picture |
| `/status` | State of the board, in JSON |
| `/update` | Firmware update, used by the page |

- **Everybody on your WiFi can watch the camera.** Only the settings need the password. Do not make the board reachable from the Internet.
- The page can turn the picture by 90, 180 or -90 degrees. Quarter turns are an EXIF tag in each picture: browsers obey it, some other programs ignore it.
- The page can also update the firmware with `build/klipper.bin`. The board refuses while Klipper uses it, and goes back to the previous firmware at the next restart if the new one did not reach the WiFi. This needs the bootloader of this project: flash once over USB first.
- Hold the BOOT button for 5 seconds to forget the WiFi and choose another one.
- Over a weak WiFi, the board compresses the pictures more than the settings ask (up to 30) to send more of them. The page can turn this off. `quality` in `/status` is the value in use.
- The camera disturbs the WiFi reception of the board, so it is off when nobody watches. Keep the board near the access point.

---

## Troubleshooting

- **Build Errors:** Ensure ESP-IDF is correctly installed and environment variables are set.
- **Connection Issues:** Verify the correct COM port and USB drivers.
- **Logs:** Klipper uses the native USB port. The ESP-IDF logs go to UART0 (the USB-serial port on most boards).
- **Firmware Not Responding:** Double-check wiring, power supply, and configuration files.

---

## Contributing

Contributions are welcome! Please open issues or pull requests for bug reports, feature requests, or improvements.

---

## License

See individual source files for licensing details.

---

## Acknowledgements

- [Klipper](https://www.klipper3d.org/) by Kevin O'Connor (not affiliated).
- [ESP-IDF](https://github.com/espressif/esp-idf) by Espressif.
