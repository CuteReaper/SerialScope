# Live Serial Data Graph

A Windows desktop application written in C++ using **wxWidgets**. It reads numeric values from a serial (COM) port and displays them on a live, time-based graph.

## Features

<img width="1172" height="760" alt="Screenshot 2026-12-12 232425" src="https://github.com/user-attachments/assets/d5a9df1b-d744-4da5-8205-b4ce3331a119" />

- Detects available Windows COM ports and asks you to select one when the application starts.
- Reads serial data at **9600 baud, 8 data bits, no parity, 1 stop bit (8N1)**.
- Displays incoming values against elapsed time.
- Automatically adjusts the vertical graph scale to the visible data.
- Lets you pause, resume, stop, and reset data collection.
- Supports an adjustable graph time window (10–600 seconds; default 60 seconds).
- Optional auto-stop when the selected time window is reached.
- Optional horizontal centre line.
- Allows scrolling back through recorded history and returning to live data.
- Saves and loads graph data in `.gdat` files.

## Requirements

- Windows (the program uses the Windows API for COM-port access and enumeration).
- A C++ compiler, such as Microsoft Visual C++ (Visual Studio).
- wxWidgets, including the GUI, timer, drawing, file-dialog, and related libraries used by the source.
- A serial device connected to the computer, with its driver installed and a COM port assigned.

> This source file does not include a project or build configuration. You must configure your compiler to use your installed wxWidgets headers and libraries.

## Build with Visual Studio

1. Install Visual Studio with the **Desktop development with C++** workload.
2. Download and build/install a wxWidgets version compatible with your Visual Studio compiler and architecture (for example, x64).
3. Create a **Windows Desktop Application** or an empty C++ project.
4. Add `main.cpp` to the project.
5. Configure the project to use the wxWidgets include directory and library directory:
   - **C/C++ → General → Additional Include Directories**: add the wxWidgets `include` directory and the appropriate `msvc` setup/header directory for your wxWidgets build.
   - **Linker → General → Additional Library Directories**: add the directory containing the wxWidgets libraries built for your compiler configuration and architecture.
   - **Linker → Input → Additional Dependencies**: link the wxWidgets libraries required by your wxWidgets build. The exact library names depend on the wxWidgets version and whether you built Debug or Release, and static or shared libraries.
6. Select the matching configuration (Debug/Release) and platform (x64/Win32) for both wxWidgets and your application.
7. Build and run the project.

The application uses `wxIMPLEMENT_APP`, so build it as a **Windows GUI application**, not as a console-only program.

## Serial data format

The application expects the device to send **one numeric value per line**, using ASCII text and a line feed (`\n`) to mark the end of each value. A carriage return before the line feed is also accepted.

Example serial output:

```text
23.5
23.7
24.1
24.0
```

Use these serial settings on the transmitting device:

| Setting | Required value |
|---|---:|
| Baud rate | 9600 |
| Data bits | 8 |
| Parity | None |
| Stop bits | 1 |
| Data format | One number per line |

Values must be valid finite numbers. Text that cannot be parsed as a number is ignored. Do not send labels or units on the same line as a value.

## Using the application

1. Connect your serial device and make sure its driver is installed.
2. Close other applications that may already be using the same COM port (for example, a serial monitor).
3. Start the program and select the correct COM port in the selection dialog.
4. Once the port opens successfully, data collection starts automatically.
5. Use the controls as needed:

| Control | Purpose |
|---|---|
| **Pause** | Temporarily pauses collection. Incoming data accumulated while paused is discarded when collection resumes. |
| **Resume** | Continues collection after pausing. |
| **Stop** | Ends the current collection session while keeping the collected data available. |
| **Reset** | Clears the graph data and starts a new collection session if the serial port is available. |
| **Save Data** | Saves the collected samples to a `.gdat` file. |
| **Load Data** | Loads a previously saved `.gdat` file for viewing. |
| **Go Live** | Moves the graph view to the newest data. |
| **Center Line** | Shows or hides a horizontal centre reference line. |
| **Auto-stop** | When enabled, collection stops after the selected time window. When disabled, collection continues and the graph follows the latest data. |
| **Time Window (s)** | Changes the visible time span, from 10 to 600 seconds. |

### Navigating graph history

- Use the mouse wheel to scroll backward or forward through the recorded timeline.
- Click and drag horizontally inside the graph to move through history.
- Use the horizontal scrollbar below the graph for navigation.
- Press **Home** to view the beginning of the timeline.
- Press **End** or click **Go Live** to return to the newest data.

## Saved data files

The application saves data as plain-text `.gdat` files. The file contains the selected time window, a data format marker, and timestamp/value pairs. The loader also supports an older value-only format that uses a stored sample rate to reconstruct timestamps.

Keep the `.gdat` extension when saving so the files are easy to identify.

## Troubleshooting

### No COM ports found

- Check **Device Manager → Ports (COM & LPT)** to confirm that Windows detects the device.
- Install the correct USB-to-serial or device driver.
- Disconnect and reconnect the device, then restart the application.

### Failed to open a COM port

- Confirm that you selected the correct port.
- Close any other program using that port.
- Check that the device is connected and recognized by Windows.

### The graph is waiting for data

- Confirm that the device is transmitting data.
- Check that it uses **9600 baud, 8N1**.
- Send one valid numeric value per line, ending each line with `\n`.
- Avoid sending text headers, units, or other non-numeric content.

### Serial port disconnected

Check the cable, device power, and driver. Restart the application and select the port again.

## Technical notes

- The serial interface is implemented with the Windows API (`CreateFile`, `ReadFile`, and related functions).
- The graph is drawn with wxWidgets graphics and buffered painting.
- Serial polling is driven by a wxWidgets timer at approximately 15 ms intervals.
- The application retains up to one hour of history, subject to a maximum of 2,000,000 samples.
- The source currently has no configurable baud-rate control; the baud rate is fixed at 9600.

## License

No license information is included in the supplied source file. Add a license before distributing or publishing the project if you intend to specify reuse terms.
