# KeyNest

A small hardware password manager built around the **Waveshare ESP32-S3-LCD-1.47**.

**version:** `v1.0.0`

The device stores account data in an encrypted vault, unlocks with a PIN, and can type selected credentials into a computer or phone as a USB keyboard. The **KeyNest Manager** desktop app manages accounts over USB.

> This is a hobby project, not independently security-audited. Read [Security and limitations](#security-and-limitations) before using it with real accounts.

## Screenshots

<h3 align="center">Desktop Application</h3>

<p align="center">
  <img src="docs/images/GUI-Preview.png" alt="KeyNest GUI" width="600">
</p>

<h3 align="center">ESP32-S3 Hardware</h3>

<p align="center">
  <img src="docs/images/Hardware-Preview.jpg" alt="KeyNest Hardware" width="600">
</p>

## Features

- PIN-protected vault with AES-256-GCM encryption and a PIN-derived key (PBKDF2-HMAC-SHA256).
- Failed-PIN delays and optional automatic wipe after a configurable number of failed attempts.
- USB keyboard typing for usernames, email addresses, passwords, or a login pair.
- Account management on the desktop: add, edit, delete, search, and sort.
- Device settings for auto-lock, display/LED brightness, typing delay, theme, auto-Enter, and PIN changes.
- Password generator and local password-health checks.
- Individual password reveal and password-protected ZIP export, each requiring physical approval on the device.
- A simulator for trying the desktop app without connecting the hardware.

## Hardware and pinout

The project targets the **Waveshare ESP32-S3-LCD-1.47** board. The board reference image below shows its pin labels and supported functions.

<p align="center">
  <img src="docs/images/ESP32-S3-LCD-1.47-Details.jpg" alt="Waveshare ESP32-S3-LCD-1.47 pinout and board details" width="600">
</p>

For the display and board specifications, refer to the [Waveshare product documentation](https://www.waveshare.com/wiki/ESP32-S3-LCD-1.47).

## Repository layout

```text
firmware/KeyNest/KeyNest.ino                  ESP32 firmware (Arduino)
pc-app/keynest_app.py                         Desktop GUI (CustomTkinter)
pc-app/keynest_link.py                        USB serial protocol client
tools/keynest_sim.py                          Local simulator for the desktop app
tools/ESP32S3-LCD-1.43_HW_Test/                Board/display hardware test sketch
docs/images/ESP32-S3-LCD-1.47-Details.jpg      Board pinout reference image
docs/PROTOCOL.md                              USB serial protocol documentation
```

## Build and upload the firmware

1. Install the Arduino IDE and the **ESP32** board package (3.x).
2. Install **GFX Library for Arduino** through the Arduino Library Manager.
3. Select **ESP32S3 Dev Module** and configure:
   - USB CDC On Boot: `Enabled`
   - USB Mode: `USB-OTG (TinyUSB)`
   - Flash Size: `16MB`
   - PSRAM: `OPI PSRAM`
4. Unplug the board, hold **BOOT**, reconnect it, release **BOOT**, and upload. Reconnect the board after uploading.
5. On first start, create your PIN. There is no PIN recovery process.

## Run the desktop Manager

```bash
cd pc-app
pip install -r requirements.txt
python keynest_app.py
```

Connect the unlocked KeyNest device over USB. The Manager detects compatible ESP32-S3 USB serial ports and connects to the device.

### Try the simulator (no hardware required)

In a separate terminal, run:

```bash
python tools/keynest_sim.py
```

In KeyNest Manager, choose **Simulator** and connect. In the simulator terminal, enter `unlock 123456`. When a reveal or export request is made, enter `allow` or `deny` to simulate physical approval. Exports are saved as AES-256-encrypted ZIP files; the app asks you to create and confirm a separate archive passphrase. The simulator uses demo data in memory; it does **not** reproduce the firmware's encrypted storage or hardware security behavior.

### Build a Windows executable

```bash
pip install pyinstaller
cd pc-app
pyinstaller --noconsole --onefile --collect-all customtkinter keynest_app.py
```

The executable is created in `pc-app/dist/`. Distribute packaged builds through GitHub Releases rather than committing generated executables to the source repository.

## Security and limitations

- **No cloud service is required.** The desktop Manager communicates with the board over USB serial. The simulator listens on the computer's loopback interface (`127.0.0.1:5555`).
- Vault records are encrypted in device storage using AES-256-GCM. This does not protect credentials after they are revealed or typed into a compromised computer.
- The default PIN is six digits. If an attacker obtains a flash dump, the PIN may be guessed offline; on-device failed-attempt delays do not protect against offline guessing. Consider the security implications before storing important credentials.
- Enable ESP32 flash encryption and disable download mode only if you understand the board-specific setup and irreversible consequences. Consult Espressif's official documentation before changing these settings.
- Password reveal and export require confirmation on the physical device. The desktop app writes the account list directly into a ZIP archive encrypted with WinZip AES-256; it does not save a separate plaintext TXT/CSV export. Use a unique, long archive passphrase (20+ random characters recommended), store it separately, and remember that anyone with the archive password can read the exported credentials. Use 7-Zip or another utility that supports AES-encrypted ZIP archives to open it. The archive password cannot be recovered if lost.
- A logical vault wipe is not a guarantee of physical flash sanitization.
- This project has not undergone an independent security audit. Do not treat it as a substitute for a professionally reviewed password manager.

## License

KeyNest is licensed under the **PolyForm Noncommercial License 1.0.0**. Noncommercial use, modification, and redistribution are permitted under its terms. Commercial use, including selling the software or a modified version, is not permitted without separate permission from the copyright holder. See [LICENSE](LICENSE) and the [official license text](https://polyformproject.org/licenses/noncommercial/1.0.0).

Third-party libraries and tools remain subject to their own licenses.

## Credits

- **Author:** Ahmed-Y-Wardany
- **Hardware:** Waveshare ESP32-S3-LCD-1.47
