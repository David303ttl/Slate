# Getting started

## Hardware setup

![Slate connections](figures/connections.svg)

| Connector | Function |
| --- | --- |
| USB-B (device) | Computer link: MIDI (two cables), optional USB Audio, USB drive mode, firmware update |
| USB-A (host) | The FAT32 USB key |
| MIDI IN, MIDI OUT (DIN) | Notes, clock, CC, NRPN and SysEx on the DIN port |
| Audio out (two jacks) | Left and right analog outputs |
| DC in | Power supply. USB-B also powers the unit |
| Volume knob | Analog attenuation after the DAC, on the front panel. It is not read by the firmware |

1. Fit the prepared USB key in the USB-A connector.
2. Connect the two audio jacks to the audio interface or amplifier.
3. Connect DIN MIDI, USB-B, or both.
4. Power on. A normal start boots the installed application.

> **Warning** USB-A takes the key. USB-B goes to the computer. Do not connect them the other way round.

- USB cable 0, named `Slate`, carries music, CC, NRPN and SysEx. USB cable 1, named `Slate Control`, carries SysEx only and is used by Slate Editor.
- A computer lists the USB MIDI ports as `Slate` and `Slate Control`. If a DAW already holds the port, the Slate tools report the port as busy. Close the DAW or release the port.

## Install or update firmware

### Release files

The platform release archive includes:

| File | Purpose |
| --- | --- |
| `manager/SlateManager.exe` (Windows) / `manager/SlateManager` (Linux) | Standalone desktop updater and key manager |
| `bootloader/slate_bootloader_v<version>.bin` | Slate bootloader (first-time JMP3 install or recovery only) |
| `firmware/slate_firmware_v<version>.bin` | Slate synthesizer firmware |
| `Slate Capture.vst3`, `Slate Editor.vst3` | Optional DAW plug-ins |
| `docs/`, `LICENSE` | User guides (`Slate-Quickstart.pdf`, `Slate-Manual.pdf`, topic and engine PDFs) and GPL-3.0-only license |

- When using `distr/` directly after a source build, ignore `.elf`, `.map`, `inspection.json`, and `firmware/timing/` (developer diagnostics).
- When running Slate Manager from a source checkout instead of a release archive, run `.\tools\slate.ps1 setup` (Windows) or `./tools/slate.sh setup` (Linux) once, then launch `.\.toolchain\python\python.exe -I -S tools/slate_manager.py` (Windows) or `.toolchain/python/bin/python3 -I -S tools/slate_manager.py` (Linux).

### One-time USB driver setup

Slate Manager talks to the STM32 ROM bootloader (`0483:DF11`) over USB-B. Do this once per computer before using Slate Manager's **Bootloader** or **Firmware** tabs (skip this if you only update firmware from the USB key after the bootloader is installed).

- **Windows (Zadig):**
  1. Put the R5 into ROM DFU mode first (via **JMP3** during first-time install, or Maintenance → **ROM DFU**) and connect **USB-B** so Windows sees the device.
  2. Download and open **Zadig**.
  3. Enable **Options → List All Devices**.
  4. Select `STM32 BOOTLOADER` (USB ID `0483:DF11`).
  5. Set the target driver on the right to **WinUSB**, then click **Replace Driver** (or **Install Driver**).
- **Linux (`udev`):**
  1. Create `/etc/udev/rules.d/99-stm32-dfu.rules` containing:
     `SUBSYSTEM=="usb", ATTR{idVendor}=="0483", ATTR{idProduct}=="df11", MODE="0660", GROUP="plugdev"`
  2. Add your user to `plugdev` if needed (`sudo usermod -aG plugdev "$USER"`, then log out and back in), and reload rules: `sudo udevadm control --reload-rules && sudo udevadm trigger`.

### First-time install (R5 does not run Slate yet)

A stock PreenFM2 R5 must receive the **Slate bootloader** first using jumper **JMP3**, and then the **Slate firmware**.

#### Step 1: Program the Slate bootloader

1. Disconnect all USB cables and power from the R5.
2. Short jumper **JMP3** on the R5 board.
3. Connect **USB-B** from the R5 to your computer (leave **USB-A** empty).
4. On Windows, bind **WinUSB** to `STM32 BOOTLOADER` in Zadig if you have not done it before.
5. Open **Slate Manager** and select the **Bootloader** tab.
6. Click **Browse…** and select `bootloader/slate_bootloader_v<version>.bin`.
7. Click **Program bootloader**, read the confirmation dialog, and confirm.
8. Wait until Slate Manager reports `Bootloader programmed and verified`.
9. Disconnect **USB-B**, remove the **JMP3** short, and reconnect **USB-B** (or DC power).

> **Warning** Never fit or remove the **JMP3** short while the unit is powered.

Because no Slate firmware is installed yet, the R5 boots into `SLATE RECOVERY` (`NO VALID APPLICATION`) and shows the Maintenance menu (`Boot Synth INVALID`, `USB Drive`, `Firmware Update`, `ROM DFU`).

#### Step 2: Install the Slate firmware

Choose **either** Slate Manager (no USB stick needed yet) **or** the USB key:

- **Option A — With Slate Manager (over USB-B):**
  1. On the R5 Maintenance menu, turn **E1** to **ROM DFU** and press **PUSH**. At `ENTER USB RECOVERY?`, press **PUSH** on `>ENTER`.
  2. In **Slate Manager** → **Firmware** tab, click **Browse…** and select `firmware/slate_firmware_v<version>.bin`.
  3. Under **ROM DFU entry**, select **Slate is already in ROM DFU**.
  4. Click **Flash firmware** and keep USB-B connected until `Firmware update complete` appears. The R5 restarts automatically into Slate.
- **Option B — From a FAT32 USB key (standalone):**
  1. On a computer, format a USB stick as **FAT32** (512-byte sectors, single MBR partition or superfloppy) and create a `SLATE` folder at its root. *(Or fit a blank FAT32 stick in **USB-A**, select **USB Drive** on the R5 Maintenance menu, connect **USB-B**, create `SLATE/`, eject on the computer, and press **MENU/BACK**.)*
  2. Copy `firmware/slate_firmware_v<version>.bin` into that folder and rename it to `SLATE/FW000001.BIN` (any slot `FW000001.BIN`–`FW000032.BIN` works).
  3. Fit the USB stick into **USB-A** on the R5.
  4. On the R5 Maintenance menu, turn **E1** to **Firmware Update** and press **PUSH**.
  5. Turn **E1** to select `FW000001.BIN` and press **PUSH**. The bootloader installs, verifies readback, and starts Slate.

### Updating Slate later

Once the Slate bootloader and firmware are installed, you do not need **JMP3** again for normal updates.

#### With Slate Manager

1. Connect **USB-B** with Slate running normally (close any DAW or tool holding the `Slate` MIDI port).
2. Open **Slate Manager** → **Firmware** tab.
3. Click **Browse…** and select `firmware/slate_firmware_v<version>.bin`. The tab checks the file and displays its size, sectors, and SHA-256 (or why it was rejected).
4. Under **ROM DFU entry**, choose **Reset the running Slate through MIDI port** and select the `Slate` port (click **Refresh** if needed).
5. Click **Flash firmware** and keep USB-B connected until it finishes.

- If Slate cannot boot or the MIDI port is unavailable, hold **MENU/BACK** at power-on (or open **TOOLS → Recovery**), select **ROM DFU**, and choose **Slate is already in ROM DFU** in Slate Manager.
- Slate Manager erases and writes only the application sectors, verifies exact readback, and preserves the bootloader.
- One compatible ROM DFU device must enumerate within 10 s. Session logs and snapshots are saved under `%LOCALAPPDATA%\Slate Manager\sessions` (Windows) or `~/Slate Manager/sessions` (Linux).

#### From the USB key

1. Copy the new `firmware/slate_firmware_v<version>.bin` to `SLATE/FW000001.BIN` (any number `1–32`) on your FAT32 USB key (on a computer, or via Maintenance → **USB Drive**).
2. Hold **MENU/BACK** while powering on (or open **TOOLS → Recovery**) to open the Maintenance menu.
3. Turn **E1** to **Firmware Update** and press **PUSH**.
4. Turn **E1** to select `FW000001.BIN` and press **PUSH**. The install runs, verifies, and restarts.

| Maintenance menu | Function |
| --- | --- |
| Boot Synth | Start the installed application |
| USB Drive | Expose the fitted USB-A key to the computer over USB-B |
| Firmware Update | Install a `SLATE/FWnnnnnn.BIN` file from the USB-A key |
| ROM DFU | Enter the STM32 ROM bootloader after a confirmation |

> **Note** **TOOLS → Recovery** opens the same Maintenance menu after a confirmation. Use Slate Manager's **Bootloader** tab with **JMP3** only to install the bootloader the first time or to recover a damaged bootloader.

## Prepare the USB key

| Item | Requirement |
| --- | --- |
| File system | FAT32, one MBR partition or a superfloppy, 512-byte sectors |
| Root folder | `SLATE` |

```text
SLATE/
  CONFIG.SLT            System Config
  PROJ/Pppp/            Project folders P000–P127
  WAVES/Wnnn.BIN        Wavetable banks W000–W255
  FWnnnnnn.BIN          Firmware files FW000001.BIN–FW000032.BIN
```

### Install the factory content

Factory content is the `P000` Project folder (Programs and Patterns) and the `WAVES` wavetable banks (the factory-content release archive or `banks/SLATE/` in the repository).

1. Back up the key.
2. Copy `P000` to `SLATE/PROJ/P000`. It replaces the whole Project folder.
3. Copy the wavetable banks to `SLATE/WAVES/`. A replaced bank changes every Project that uses its number.

Copy on a computer with the key fitted there, or with the key fitted in the R5:

1. Hold **MENU/BACK** while powering on. The Maintenance menu opens.
2. Select **USB Drive**. Keep **USB-B** disconnected while the screen shows `Waiting for USB key`, then connect **USB-B**.
3. Copy the `PROJ/P000` and `WAVES/` folders into `SLATE/` on the new drive.
4. Eject the drive safely on the computer.
5. Press **MENU/BACK** on the R5 and select **Boot Synth**.

- Factory bank and pattern catalogs: [Factory Programs and Patterns](33-ref-limits.md#factory-programs).

## Install VST3 plug-ins

Copy `Slate Capture.vst3` and `Slate Editor.vst3` into your DAW's VST3 scan folder (for example `%LOCALAPPDATA%\Programs\Common\VST3` on Windows) and rescan plug-ins. Both appear as VST3 instruments under vendor `David303ttl`.

- **Slate Capture:** records 48 kHz stereo USB Audio in real time (`MIX` or `SPLIT` buses). Enable **TOOLS → Setup → USB Audio → ON** on Slate, set the DAW to 48 kHz, and route MIDI separately.
- **Slate Editor:** live parameter editor, DAW automation, and USB key library browser over USB cable 1 (`Slate Control`). Opening a DAW project never overwrites Slate until **Restore DAW State** is clicked.

Full tool reference: [Desktop tools](07-desktop-tools.md#desktop-tools).

Once firmware and the factory USB key are ready, continue with [First 10 minutes with the box](03-first-10-minutes.md#first-10-minutes-with-the-box).
