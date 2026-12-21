# Troubleshooting

| Symptom | Cause | Action |
| --- | --- | --- |
| `!` in column 15 of row 1 | A rejected edit | Read the page: values are unchanged. Retry when `BUSY` is gone |
| `BUSY` | A save, load, engine switch or other job is running | Wait. A competing request is rejected |
| Engine switch rejected | FM or Wavetable already runs on the other timbre | Change the other timbre first |
| `* RAM ONLY  RESELECT` on a Wavetable page | The key changed while a lane still plays earlier audio | Select the bank again |
| Wavetable or FM operator silent | Its bank is absent on the key, or an FM operator uses a MORPH bank | Copy the bank to `SLATE/WAVES`. FM operators need a SINGLE bank |
| `INVALID ROUTE` on a MOD route | The destination does not apply to the engine or algorithm | Choose another destination |
| `ENGINE MISMATCH` on PERF MORPH | Program B uses another engine | Load a B with the same engine |
| `--` in a value | The field does not apply in the current mode | Change the controlling field |
| No Programs listed, save fails | No key, or the key is not FAT32 | Fit a FAT32 key. Check the layout in [Prepare the USB key](02-setup.md#prepare-the-usb-key) |
| Program names or banks empty | Factory content not installed | See [Install the factory content](02-setup.md#install-the-factory-content) |
| Slate Editor shows no device | Cable 1 `Slate Control` not found | Connect USB-B. Close other programs that hold the port |
| MIDI port is busy | Another application holds the port | Close the DAW or release the port |
| Slate Capture is silent | USB Audio is OFF, the DAW is not at 48 kHz, or a second instance is active | Enable USB Audio, set 48 kHz, keep one instance |
| MIDI ports reappear after switching USB Audio | Changing USB Audio reconnects USB | Wait for the ports, then reselect them in the DAW |
| Notes do nothing | The mode is not OFF, or the receive channel differs | Check SEQ MODE and Setup → MIDI → RECEIVE `CHAN` |
| Both timbres clip | MIX sums A and B | Lower Timbre Level or Master gain |
| Maintenance menu opens at power-on with a reason | The installed application failed validation | Install firmware from the Maintenance menu or with Slate Manager. The bootloader never starts a partial image |

## Recovery

| Situation | Path |
| --- | --- |
| Application fails to start | Maintenance menu → **Firmware Update** from `SLATE/FW000001.BIN`, or **ROM DFU** and Slate Manager **Firmware** (`Slate is already in ROM DFU`) |
| Bootloader missing or damaged | Slate Manager **Bootloader** tab with **JMP3** shorted (requires WinUSB via Zadig on Windows or udev rule on Linux). See [First-time install](02-setup.md#first-time-install-r5-does-not-run-slate-yet) |
| Stuck notes | TOOLS → Panic, or PANIC in Slate Editor |

- ROM DFU confirms before it runs. TOOLS → Recovery asks for a separate confirmation.
- A failed firmware install returns to the Maintenance menu. Retry from the key or use ROM DFU.
