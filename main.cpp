#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <wx/wx.h>
#include <wx/timer.h>
#include <wx/tglbtn.h>
#include <wx/spinctrl.h>
#include <wx/filedlg.h>
#include <wx/dcbuffer.h>
#include <wx/graphics.h>
#include <wx/wrapsizer.h>
#include <wx/ffile.h>
#include <windows.h>
#include <algorithm>
#include <chrono>
#include <cmath>
#include <deque>
#include <functional>
#include <limits>
#include <locale>
#include <memory>
#include <sstream>
#include <string>
#include <vector>

// ---------------------------------------------------------------------------
// COM port enumeration
// ---------------------------------------------------------------------------
std::vector<wxString> EnumerateCOMPorts() {
    std::vector<wxString> ports;

    HKEY hKey;
    if (RegOpenKeyEx(HKEY_LOCAL_MACHINE, TEXT("HARDWARE\\DEVICEMAP\\SERIALCOMM"),
        0, KEY_READ, &hKey) == ERROR_SUCCESS) {
        for (DWORD index = 0;; ++index) {
            TCHAR valueName[256];
            TCHAR portName[256] = {};
            DWORD valueNameLen = 256;                            // in characters
            DWORD portNameSize = sizeof(portName) - sizeof(TCHAR); // in bytes, keep terminator
            DWORD type = 0;

            LONG rc = RegEnumValue(hKey, index, valueName, &valueNameLen,
                NULL, &type, (LPBYTE)portName, &portNameSize);
            if (rc == ERROR_NO_MORE_ITEMS) break;
            if (rc != ERROR_SUCCESS) continue;
            if (type == REG_SZ) ports.push_back(wxString(portName));
        }
        RegCloseKey(hKey);
    }

    if (ports.empty()) {
        for (int i = 1; i <= 32; ++i) {
            wxString portName = wxString::Format("COM%d", i);
            wxString fullName = wxString::Format("\\\\.\\%s", portName);
            HANDLE hPort = CreateFile(fullName.wc_str(), GENERIC_READ | GENERIC_WRITE,
                0, NULL, OPEN_EXISTING, 0, NULL);
            if (hPort != INVALID_HANDLE_VALUE) {
                ports.push_back(portName);
                CloseHandle(hPort);
            }
        }
    }

    // Natural order: COM2 < COM10
    std::sort(ports.begin(), ports.end(), [](const wxString& a, const wxString& b) {
        if (a.length() != b.length()) return a.length() < b.length();
        return a < b;
    });
    ports.erase(std::unique(ports.begin(), ports.end()), ports.end());
    return ports;
}

class PortSelectDialog : public wxDialog {
public:
    PortSelectDialog(wxWindow* parent, const std::vector<wxString>& ports)
        : wxDialog(parent, wxID_ANY, "Select COM Port", wxDefaultPosition, wxDefaultSize) {
        wxBoxSizer* sizer = new wxBoxSizer(wxVERTICAL);
        sizer->Add(new wxStaticText(this, wxID_ANY, "Select available COM port:"), 0, wxALL, 10);
        portChoice = new wxChoice(this, wxID_ANY);
        for (const auto& port : ports) portChoice->Append(port);
        if (!ports.empty()) portChoice->SetSelection(0);
        sizer->Add(portChoice, 0, wxALL | wxEXPAND, 10);
        sizer->Add(CreateButtonSizer(wxOK | wxCANCEL), 0, wxALL | wxALIGN_CENTER, 10);
        SetSizerAndFit(sizer);
    }

    wxString GetSelectedPort() const {
        if (portChoice->GetSelection() == wxNOT_FOUND) return "";
        return portChoice->GetString(portChoice->GetSelection());
    }

private:
    wxChoice* portChoice;
};

// ---------------------------------------------------------------------------
// Small helpers
// ---------------------------------------------------------------------------
namespace {

// Pause-able monotonic clock (seconds)
class Clock {
    using C = std::chrono::steady_clock;
public:
    void Reset() { base = 0; running = false; }
    void Start() { if (!running) { t0 = C::now(); running = true; } }
    void Pause() { if (running) { base += Since(); running = false; } }
    void Set(double seconds) { base = seconds; running = false; }
    double Now() const { return base + (running ? Since() : 0.0); }
private:
    double Since() const { return std::chrono::duration<double>(C::now() - t0).count(); }
    double base = 0;
    C::time_point t0;
    bool running = false;
};

double NiceStep(double range, int targetTicks) {
    if (range <= 0) return 1;
    double raw = range / targetTicks;
    double mag = std::pow(10.0, std::floor(std::log10(raw)));
    double n = raw / mag;
    double s = n < 1.5 ? 1 : n < 3 ? 2 : n < 7 ? 5 : 10;
    return s * mag;
}

bool ParseNumber(const std::string& text, double& out) {
    std::istringstream iss(text);
    iss.imbue(std::locale::classic());
    double v;
    if (!(iss >> v) || !std::isfinite(v)) return false;
    out = v;
    return true;
}

std::string Trim(const std::string& s) {
    size_t a = s.find_first_not_of(" \t\r\n");
    if (a == std::string::npos) return "";
    size_t b = s.find_last_not_of(" \t\r\n");
    return s.substr(a, b - a + 1);
}

} // namespace

// ---------------------------------------------------------------------------
// Graph panel
// ---------------------------------------------------------------------------
class GraphPanel : public wxPanel {
public:
    enum class State { NoPort, Running, Paused, Complete };

    std::function<void()> onStateChanged;
    std::function<void(const wxString&)> onStatus;
    std::function<void()> onViewChanged;   // scroll extent / position changed

    GraphPanel(wxWindow* parent, const wxString& comPort)
        : wxPanel(parent, wxID_ANY, wxDefaultPosition, wxDefaultSize, wxFULL_REPAINT_ON_RESIZE | wxWANTS_CHARS),
        portName(comPort), timer(this) {

        SetBackgroundStyle(wxBG_STYLE_PAINT);
        SetMinSize(wxSize(FromDIP(400), FromDIP(250)));
        Bind(wxEVT_PAINT, &GraphPanel::OnPaint, this);
        Bind(wxEVT_ERASE_BACKGROUND, [](wxEraseEvent&) {});
        Bind(wxEVT_TIMER, &GraphPanel::OnTimer, this);
        Bind(wxEVT_MOUSEWHEEL, &GraphPanel::OnMouseWheel, this);
        Bind(wxEVT_LEFT_DOWN, &GraphPanel::OnLeftDown, this);
        Bind(wxEVT_LEFT_UP, &GraphPanel::OnLeftUp, this);
        Bind(wxEVT_MOTION, &GraphPanel::OnMouseMove, this);
        Bind(wxEVT_MOUSE_CAPTURE_LOST, [this](wxMouseCaptureLostEvent&) { dragging = false; });
        Bind(wxEVT_KEY_DOWN, &GraphPanel::OnKeyDown, this);

        if (OpenSerialPort()) StartRunning();
        else state = State::NoPort;
    }

    ~GraphPanel() {
        timer.Stop();
        CloseSerialPort();
    }

    // ---- settings ----
    void SetShowCenterLine(bool show) { showCenterLine = show; Refresh(false); }

    void SetTimeWindow(int seconds) {
        timeWindowSeconds = std::max(1, seconds);
        UpdateScale(true);
        Refresh(false);
        NotifyView();
    }

    void SetAutoStop(bool enable) { autoStop = enable; UpdateScale(true); Refresh(false); }

    int GetTimeWindow() const { return timeWindowSeconds; }
    State GetState() const { return state; }
    bool HasData() const { return !data.empty(); }
    bool HasPort() const { return hSerial != INVALID_HANDLE_VALUE; }

    // ---- history scrolling ----
    bool IsFollowing() const { return following; }

    void GetScrollInfo(double& total, double& start, double& window) const {
        double vs, ve;
        GetView(vs, ve);
        total = MaxEnd();
        start = vs;
        window = timeWindowSeconds;
    }

    // Move the left edge of the visible window to `start` seconds.
    void SetViewStart(double start) {
        double maxEnd = MaxEnd();
        double end = std::min(std::max(start + timeWindowSeconds, (double)timeWindowSeconds), maxEnd);
        viewEndManual = end;
        following = end >= maxEnd - 1e-6;
        AfterViewMove();
    }

    void ScrollBy(double seconds) {
        double vs, ve;
        GetView(vs, ve);
        SetViewStart(vs + seconds);
    }

    void GoLive() {
        following = true;
        AfterViewMove();
    }

    // ---- control ----
    void PauseDataCollection() {
        if (state != State::Running) return;
        timer.Stop();
        clock.Pause();
        SetState(State::Paused);
        UpdateScale(true);
        Refresh(false);
    }

    void ResumeDataCollection() {
        if (state != State::Paused || !HasPort()) return;
        DiscardPendingSerial();   // drop whatever piled up while paused
        StartRunning();
        Refresh(false);
    }

    void StopDataCollection() {
        if (state != State::Running && state != State::Paused) return;
        timer.Stop();
        clock.Pause();
        SetState(State::Complete);
        UpdateScale(true);
        Refresh(false);
    }

    void ResetDataCollection() {
        timer.Stop();
        data.clear();
        hasLastValue = false;
        following = true;
        clock.Reset();
        if (HasPort()) {
            DiscardPendingSerial();
            StartRunning();
        }
        else {
            SetState(State::NoPort);
        }
        UpdateScale(true);
        Refresh(false);
        if (onStateChanged) onStateChanged();
        NotifyView();
    }

    // ---- file I/O ----
    bool SaveDataToFile(const wxString& filename) {
        std::ostringstream out;
        out.imbue(std::locale::classic());
        out.precision(10);
        out << "TimeWindow:" << timeWindowSeconds << "\n";
        out << "DataPoints:" << data.size() << "\n";
        out << "Format:TimeValue\n";
        out << "Data:\n";
        for (const auto& s : data) out << s.t << " " << s.v << "\n";

        std::string text = out.str();
        wxFFile file(filename, "wb");
        if (!file.IsOpened() || file.Write(text.data(), text.size()) != text.size()) {
            wxMessageBox("Failed to write file", "Error", wxOK | wxICON_ERROR);
            return false;
        }
        file.Close();
        if (onStatus) onStatus("Saved " + filename);
        return true;
    }

    bool LoadDataFromFile(const wxString& filename) {
        wxFFile file(filename, "rb");
        wxString content;
        if (!file.IsOpened() || !file.ReadAll(&content, wxConvUTF8)) return false;

        std::istringstream in(content.ToStdString());
        std::string line;
        int loadedWindow = 60;
        int loadedSampleRate = 100;   // legacy files only stored values, not times

        while (std::getline(in, line)) {
            line = Trim(line);
            try {
                if (line.rfind("TimeWindow:", 0) == 0) loadedWindow = std::stoi(line.substr(11));
                else if (line.rfind("SampleRate:", 0) == 0) loadedSampleRate = std::stoi(line.substr(11));
            }
            catch (...) { return false; }
            if (line == "Data:") break;
        }
        if (loadedSampleRate <= 0) loadedSampleRate = 100;

        std::deque<Sample> loaded;
        size_t index = 0;
        while (std::getline(in, line)) {
            line = Trim(line);
            if (line.empty()) continue;
            std::istringstream ls(line);
            ls.imbue(std::locale::classic());
            double a, b;
            if (ls >> a) {
                if (ls >> b) loaded.push_back({ a, b });                       // "time value"
                else loaded.push_back({ index * loadedSampleRate / 1000.0, a }); // legacy: value only
                ++index;
            }
        }
        if (loaded.empty()) return false;

        timer.Stop();
        data = std::move(loaded);
        timeWindowSeconds = std::max(1, loadedWindow);
        clock.Set(data.back().t);
        lastValue = data.back().v;
        hasLastValue = true;
        following = true;
        SetState(State::Complete);
        UpdateScale(true);
        Refresh(false);
        NotifyView();
        if (onStatus) onStatus("Loaded " + filename);
        return true;
    }

private:
    struct Sample { double t; double v; };

    static constexpr int kTickMs = 15;                 // ~60 fps poll + repaint
    static constexpr size_t kMaxSamples = 2000000;
    static constexpr double kHistorySeconds = 3600.0;  // keep 1 hour of history for scrolling back

    // data
    std::deque<Sample> data;
    double lastValue = 0;
    bool hasLastValue = false;

    // serial
    HANDLE hSerial = INVALID_HANDLE_VALUE;
    wxString portName;
    std::string rxBuffer;

    // state
    wxTimer timer;
    Clock clock;
    double lastPoll = 0;
    State state = State::NoPort;
    bool showCenterLine = false;
    bool autoStop = true;
    int timeWindowSeconds = 60;

    // history scrolling
    bool following = true;        // true: view tracks the newest data
    double viewEndManual = 0;     // right edge of the view when not following
    bool dragging = false;
    int dragStartX = 0;
    double dragStartViewStart = 0;
    double plotWidthPx = 1;

    // smoothed y range
    double dispMin = 0, dispMax = 1, targetMin = 0, targetMax = 1;
    bool scaleInit = false;

    // ---- state helpers ----
    void SetState(State s) {
        state = s;
        if (onStateChanged) onStateChanged();
    }

    void StartRunning() {
        lastPoll = clock.Now();
        clock.Start();
        SetState(State::Running);
        timer.Start(kTickMs);
    }

    // ---- serial ----
    bool OpenSerialPort() {
        wxString fullName = wxString::Format("\\\\.\\%s", portName);
        hSerial = CreateFile(fullName.wc_str(), GENERIC_READ, 0, NULL, OPEN_EXISTING, 0, NULL);
        if (hSerial == INVALID_HANDLE_VALUE) {
            wxMessageBox("Failed to open " + portName, "Error", wxOK | wxICON_ERROR);
            return false;
        }

        DCB dcb = {};
        dcb.DCBlength = sizeof(DCB);
        if (!GetCommState(hSerial, &dcb)) {
            wxMessageBox("Failed to get COM port state", "Error", wxOK | wxICON_ERROR);
            CloseSerialPort();
            return false;
        }

        dcb.BaudRate = CBR_9600;
        dcb.ByteSize = 8;
        dcb.StopBits = ONESTOPBIT;
        dcb.Parity = NOPARITY;

        if (!SetCommState(hSerial, &dcb)) {
            wxMessageBox("Failed to set COM port parameters", "Error", wxOK | wxICON_ERROR);
            CloseSerialPort();
            return false;
        }

        // Non-blocking reads: ReadFile returns immediately with whatever is available,
        // so the UI thread is never stalled waiting on the port.
        COMMTIMEOUTS timeouts = {};
        timeouts.ReadIntervalTimeout = MAXDWORD;
        SetCommTimeouts(hSerial, &timeouts);
        SetupComm(hSerial, 4096, 4096);
        PurgeComm(hSerial, PURGE_RXCLEAR | PURGE_RXABORT);
        return true;
    }

    void CloseSerialPort() {
        if (hSerial != INVALID_HANDLE_VALUE) {
            CloseHandle(hSerial);
            hSerial = INVALID_HANDLE_VALUE;
        }
    }

    void DiscardPendingSerial() {
        rxBuffer.clear();
        if (HasPort()) PurgeComm(hSerial, PURGE_RXCLEAR | PURGE_RXABORT);
    }

    void HandleSerialLost() {
        timer.Stop();
        clock.Pause();
        CloseSerialPort();
        SetState(State::Complete);
        UpdateScale(true);
        if (onStatus) onStatus("Serial port disconnected");
        Refresh(false);
    }

    // Reads everything available, splits into lines, parses numbers.
    void PollSerial(double now) {
        if (!HasPort()) return;

        char buf[512];
        DWORD n = 0;
        do {
            if (!ReadFile(hSerial, buf, sizeof(buf), &n, NULL)) {
                HandleSerialLost();
                return;
            }
            rxBuffer.append(buf, n);
        } while (n == sizeof(buf));

        std::vector<double> values;
        size_t start = 0, nl;
        while ((nl = rxBuffer.find('\n', start)) != std::string::npos) {
            double v;
            if (ParseNumber(Trim(rxBuffer.substr(start, nl - start)), v)) values.push_back(v);
            start = nl + 1;
        }
        rxBuffer.erase(0, start);
        if (rxBuffer.size() > 256) rxBuffer.clear();   // garbage without newline

        if (!values.empty()) {
            bool wasEmpty = data.empty();
            // spread timestamps across the interval since the last poll
            double dt = (now - lastPoll) / values.size();
            double t = lastPoll;
            for (double v : values) {
                t += dt;
                if (!data.empty() && t < data.back().t) t = data.back().t;
                data.push_back({ t, v });
            }
            lastValue = values.back();
            hasLastValue = true;

            while (data.size() > 2 && data[1].t < now - kHistorySeconds) data.pop_front();
            while (data.size() > kMaxSamples) data.pop_front();

            if (wasEmpty && onStateChanged) onStateChanged();
        }
        lastPoll = now;
    }

    void OnTimer(wxTimerEvent&) {
        if (state != State::Running) return;

        double now = clock.Now();
        PollSerial(now);
        if (state != State::Running) return;   // port may have been lost

        if (autoStop && now >= timeWindowSeconds) {
            timer.Stop();
            clock.Set(timeWindowSeconds);
            SetState(State::Complete);
            UpdateScale(true);
            if (onStatus) onStatus(wxString::Format("Auto-stopped after %ds", timeWindowSeconds));
            Refresh(false);
            NotifyView();
            return;
        }

        UpdateScale(false);
        Refresh(false);
        NotifyView();
    }

    // ---- mouse / keyboard scrolling ----
    void OnMouseWheel(wxMouseEvent& e) {
        double steps = (double)e.GetWheelRotation() / e.GetWheelDelta();
        ScrollBy(-steps * timeWindowSeconds * 0.1);   // wheel up = back in time
    }

    void OnLeftDown(wxMouseEvent& e) {
        SetFocus();
        if (!HasCapture()) CaptureMouse();
        dragging = true;
        dragStartX = e.GetX();
        double vs, ve;
        GetView(vs, ve);
        dragStartViewStart = vs;
        SetCursor(wxCursor(wxCURSOR_SIZEWE));
    }

    void OnLeftUp(wxMouseEvent&) {
        dragging = false;
        if (HasCapture()) ReleaseMouse();
        SetCursor(wxNullCursor);
    }

    void OnMouseMove(wxMouseEvent& e) {
        if (!dragging || !e.LeftIsDown()) return;
        double dx = e.GetX() - dragStartX;
        SetViewStart(dragStartViewStart - dx / plotWidthPx * timeWindowSeconds);
    }

    void OnKeyDown(wxKeyEvent& e) {
        switch (e.GetKeyCode()) {
        case WXK_LEFT:  ScrollBy(-timeWindowSeconds * 0.1); break;
        case WXK_RIGHT: ScrollBy(timeWindowSeconds * 0.1); break;
        case WXK_HOME:  SetViewStart(0); break;
        case WXK_END:   GoLive(); break;
        default: e.Skip(); break;
        }
    }

    void NotifyView() { if (onViewChanged) onViewChanged(); }

    void AfterViewMove() {
        UpdateScale(true);
        Refresh(false);
        NotifyView();
    }

    double MaxEnd() const { return std::max(clock.Now(), (double)timeWindowSeconds); }

    // ---- view / scale ----
    void GetView(double& start, double& end) const {
        double maxEnd = MaxEnd();
        end = following ? maxEnd
            : std::max((double)timeWindowSeconds, std::min(viewEndManual, maxEnd));
        start = end - timeWindowSeconds;
    }

    std::deque<Sample>::const_iterator FirstVisible(double viewStart) const {
        auto it = std::lower_bound(data.begin(), data.end(), viewStart,
            [](const Sample& s, double t) { return s.t < t; });
        if (it != data.begin()) --it;   // keep one point before the edge so the line enters cleanly
        return it;
    }

    // Eases the y-range toward the visible data so autoscaling doesn't jump.
    void UpdateScale(bool snap) {
        double vs, ve;
        GetView(vs, ve);

        double mn = std::numeric_limits<double>::max();
        double mx = std::numeric_limits<double>::lowest();
        for (auto it = FirstVisible(vs); it != data.end(); ++it) {
            if (it->t > ve) break;
            mn = std::min(mn, it->v);
            mx = std::max(mx, it->v);
        }

        if (mn > mx) { targetMin = 0; targetMax = 1; }
        else {
            if (mx - mn < 1e-9) { mn -= 0.5; mx += 0.5; }
            double pad = (mx - mn) * 0.08;
            targetMin = mn - pad;
            targetMax = mx + pad;
        }

        if (snap || !scaleInit) {
            dispMin = targetMin;
            dispMax = targetMax;
            scaleInit = true;
        }
        else {
            const double k = 0.2;
            dispMin += (targetMin - dispMin) * k;
            dispMax += (targetMax - dispMax) * k;
        }
    }

    // ---- painting ----
    void OnPaint(wxPaintEvent&) {
        wxAutoBufferedPaintDC dc(this);
        const wxColour colBg(255, 255, 255), colText(60, 60, 60), colGrid(222, 222, 222),
            colAxis(120, 120, 120), colLine(30, 100, 220);
        dc.SetBackground(wxBrush(colBg));
        dc.Clear();

        std::unique_ptr<wxGraphicsContext> gc(wxGraphicsContext::Create(dc));
        if (!gc) return;
        gc->SetAntialiasMode(wxANTIALIAS_DEFAULT);
        gc->SetFont(GetFont(), colText);

        int w, h;
        GetClientSize(&w, &h);
        const double L = FromDIP(64), R = FromDIP(22), T = FromDIP(36), B = FromDIP(34);
        const double pw = w - L - R, ph = h - T - B;
        if (pw < 20 || ph < 20) return;
        plotWidthPx = pw;

        double vs, ve;
        GetView(vs, ve);
        const double span = ve - vs;
        const double yMin = dispMin;
        const double yRange = std::max(dispMax - dispMin, 1e-12);
        auto X = [&](double t) { return L + (t - vs) / span * pw; };
        auto Y = [&](double v) { return T + ph - (v - yMin) / yRange * ph; };

        double tw, th, descent, lead;

        // y grid + labels
        double yStep = NiceStep(yRange, 6);
        int decimals = std::max(0, (int)std::ceil(-std::log10(yStep) - 1e-9));
        decimals = std::min(decimals, 6);
        gc->SetPen(wxPen(colGrid, 1));
        for (double v = std::ceil(yMin / yStep) * yStep; v <= yMin + yRange + yStep * 1e-6; v += yStep) {
            double y = Y(v);
            gc->StrokeLine(L, y, L + pw, y);
            wxString label = wxString::Format("%.*f", decimals, v);
            gc->GetTextExtent(label, &tw, &th, &descent, &lead);
            gc->DrawText(label, L - tw - FromDIP(6), y - th / 2);
        }

        // x grid + labels
        static const double steps[] = { 0.5, 1, 2, 5, 10, 15, 30, 60, 120, 300 };
        double xStep = steps[sizeof(steps) / sizeof(steps[0]) - 1];
        for (double s : steps) if (span / s <= 10) { xStep = s; break; }
        for (double t = std::ceil(vs / xStep) * xStep; t <= ve + 1e-9; t += xStep) {
            double x = X(t);
            gc->SetPen(wxPen(colGrid, 1));
            gc->StrokeLine(x, T, x, T + ph);
            wxString label = wxString::Format("%gs", t);
            gc->GetTextExtent(label, &tw, &th, &descent, &lead);
            gc->DrawText(label, x - tw / 2, T + ph + FromDIP(6));
        }

        // center line
        if (showCenterLine) {
            wxPen pen(wxColour(220, 0, 0), 1, wxPENSTYLE_SHORT_DASH);
            gc->SetPen(pen);
            gc->StrokeLine(L, T + ph / 2, L + pw, T + ph / 2);
        }

        // data
        if (data.size() >= 2) {
            gc->Clip(L, T, pw, ph);

            wxGraphicsPath line = gc->CreatePath();
            wxGraphicsPath fill = gc->CreatePath();
            bool first = true;
            double lastX = 0, lastY = 0;
            for (auto it = FirstVisible(vs); it != data.end(); ++it) {
                double x = X(it->t), y = Y(it->v);
                if (first) {
                    line.MoveToPoint(x, y);
                    fill.MoveToPoint(x, T + ph);
                    fill.AddLineToPoint(x, y);
                    first = false;
                }
                else {
                    line.AddLineToPoint(x, y);
                    fill.AddLineToPoint(x, y);
                }
                lastX = x; lastY = y;
                if (it->t > ve) break;
            }
            if (!first) {
                fill.AddLineToPoint(lastX, T + ph);
                fill.CloseSubpath();
                gc->SetBrush(wxBrush(wxColour(colLine.Red(), colLine.Green(), colLine.Blue(), 35)));
                gc->SetPen(*wxTRANSPARENT_PEN);
                gc->FillPath(fill);

                wxPen pen(colLine, std::max(2, FromDIP(2)));
                pen.SetJoin(wxJOIN_ROUND);
                pen.SetCap(wxCAP_ROUND);
                gc->SetPen(pen);
                gc->SetBrush(*wxTRANSPARENT_BRUSH);
                gc->StrokePath(line);

                if (state == State::Running) {
                    gc->SetBrush(wxBrush(colLine));
                    gc->SetPen(wxPen(colBg, 2));
                    double r = FromDIP(4);
                    gc->DrawEllipse(lastX - r, lastY - r, 2 * r, 2 * r);
                }
            }
            gc->ResetClip();
        }
        else {
            wxString msg = state == State::NoPort ? "No serial port connected" : "Waiting for data...";
            gc->SetFont(GetFont(), wxColour(150, 150, 150));
            gc->GetTextExtent(msg, &tw, &th, &descent, &lead);
            gc->DrawText(msg, L + (pw - tw) / 2, T + (ph - th) / 2);
        }

        // frame
        gc->SetPen(wxPen(colAxis, 1));
        gc->SetBrush(*wxTRANSPARENT_BRUSH);
        gc->DrawRectangle(L, T, pw, ph);

        // status line
        wxColour statusCol;
        wxString status;
        double now = clock.Now();
        switch (state) {
        case State::Running:
            statusCol = wxColour(0, 150, 60);
            status = autoStop ? wxString::Format("Collecting  %.1fs / %ds", now, timeWindowSeconds)
                : wxString::Format("Collecting  %.1fs", now);
            break;
        case State::Paused:
            statusCol = wxColour(230, 120, 0);
            status = wxString::Format("Paused  %.1fs", now);
            break;
        case State::Complete:
            statusCol = wxColour(200, 0, 0);
            status = wxString::Format("Complete  (%.1fs)", now);
            break;
        default:
            statusCol = wxColour(130, 130, 130);
            status = "Idle";
            break;
        }
        if (!following) status += "  (viewing history - End = back to live)";
        double r = FromDIP(5);
        gc->SetBrush(wxBrush(statusCol));
        gc->SetPen(*wxTRANSPARENT_PEN);
        gc->GetTextExtent(status, &tw, &th, &descent, &lead);
        gc->DrawEllipse(L, FromDIP(10) + th / 2 - r, 2 * r, 2 * r);
        gc->SetFont(GetFont(), statusCol);
        gc->DrawText(status, L + 2 * r + FromDIP(6), FromDIP(10));

        if (hasLastValue) {
            wxString val = wxString::Format("Value: %.*f", decimals, lastValue);
            gc->SetFont(GetFont(), colText);
            gc->GetTextExtent(val, &tw, &th, &descent, &lead);
            gc->DrawText(val, L + pw - tw, FromDIP(10));
        }
    }
};

// ---------------------------------------------------------------------------
// Main frame
// ---------------------------------------------------------------------------
class MyFrame : public wxFrame {
public:
    MyFrame(const wxString& port)
        : wxFrame(nullptr, wxID_ANY, "Live Graph with Dynamic Time Window",
            wxDefaultPosition, wxSize(960, 620)) {

        CreateStatusBar(2);
        int widths[] = { -1, 160 };
        SetStatusWidths(2, widths);
        SetStatusText("Port: " + port, 1);

        wxPanel* root = new wxPanel(this);
        wxBoxSizer* frameSizer = new wxBoxSizer(wxVERTICAL);
        frameSizer->Add(root, 1, wxEXPAND);
        SetSizer(frameSizer);

        wxBoxSizer* mainSizer = new wxBoxSizer(wxVERTICAL);
        wxWrapSizer* controlSizer = new wxWrapSizer(wxHORIZONTAL);

        pauseBtn = new wxButton(root, wxID_ANY, "Pause");
        resumeBtn = new wxButton(root, wxID_ANY, "Resume");
        stopBtn = new wxButton(root, wxID_ANY, "Stop");
        resetBtn = new wxButton(root, wxID_ANY, "Reset");
        saveBtn = new wxButton(root, wxID_ANY, "Save Data");
        loadBtn = new wxButton(root, wxID_ANY, "Load Data");
        toggleCenterLineBtn = new wxToggleButton(root, wxID_ANY, "Center Line");
        autoStopCheck = new wxCheckBox(root, wxID_ANY, "Auto-stop");
        liveBtn = new wxButton(root, wxID_ANY, "Go Live");
        liveBtn->SetToolTip("Jump back to the newest data (End)");
        autoStopCheck->SetValue(true);
        autoStopCheck->SetToolTip("Stop automatically when the time window is full.\n"
            "Unchecked: the graph scrolls continuously.");

        timeWindowLabel = new wxStaticText(root, wxID_ANY, "Time Window (s):");
        timeWindowCtrl = new wxSpinCtrl(root, wxID_ANY, "60", wxDefaultPosition, wxDefaultSize,
            wxSP_ARROW_KEYS, 10, 600, 60);

        const int flags = wxALL | wxALIGN_CENTER_VERTICAL;
        controlSizer->Add(pauseBtn, 0, flags, 4);
        controlSizer->Add(resumeBtn, 0, flags, 4);
        controlSizer->Add(stopBtn, 0, flags, 4);
        controlSizer->Add(resetBtn, 0, flags, 4);
        controlSizer->Add(saveBtn, 0, flags, 4);
        controlSizer->Add(loadBtn, 0, flags, 4);
        controlSizer->Add(liveBtn, 0, flags, 4);
        controlSizer->Add(toggleCenterLineBtn, 0, flags, 4);
        controlSizer->Add(autoStopCheck, 0, flags, 4);
        controlSizer->Add(timeWindowLabel, 0, flags, 4);
        controlSizer->Add(timeWindowCtrl, 0, flags, 4);

        graphPanel = new GraphPanel(root, port);

        mainSizer->Add(controlSizer, 0, wxEXPAND | wxALL, 4);
        mainSizer->Add(graphPanel, 1, wxEXPAND | wxLEFT | wxRIGHT, 8);
        viewScroll = new wxScrollBar(root, wxID_ANY, wxDefaultPosition, wxDefaultSize, wxSB_HORIZONTAL);
        mainSizer->Add(viewScroll, 0, wxEXPAND | wxLEFT | wxRIGHT | wxBOTTOM, 8);
        root->SetSizer(mainSizer);

        graphPanel->onStateChanged = [this]() { UpdateButtons(); };
        graphPanel->onStatus = [this](const wxString& msg) { SetStatusText(msg, 0); };
        graphPanel->onViewChanged = [this]() { UpdateScrollbar(); };

        liveBtn->Bind(wxEVT_BUTTON, [this](wxCommandEvent&) { graphPanel->GoLive(); });

        std::function<void(wxScrollEvent&)> onScroll = [this](wxScrollEvent& e) {
            sbPos = e.GetPosition();   // so UpdateScrollbar doesn't fight the drag
            graphPanel->SetViewStart(e.GetPosition() / 10.0);
        };
        viewScroll->Bind(wxEVT_SCROLL_TOP, onScroll);
        viewScroll->Bind(wxEVT_SCROLL_BOTTOM, onScroll);
        viewScroll->Bind(wxEVT_SCROLL_LINEUP, onScroll);
        viewScroll->Bind(wxEVT_SCROLL_LINEDOWN, onScroll);
        viewScroll->Bind(wxEVT_SCROLL_PAGEUP, onScroll);
        viewScroll->Bind(wxEVT_SCROLL_PAGEDOWN, onScroll);
        viewScroll->Bind(wxEVT_SCROLL_THUMBTRACK, onScroll);
        viewScroll->Bind(wxEVT_SCROLL_THUMBRELEASE, onScroll);
        viewScroll->Bind(wxEVT_SCROLL_CHANGED, onScroll);

        pauseBtn->Bind(wxEVT_BUTTON, [this](wxCommandEvent&) { graphPanel->PauseDataCollection(); });
        resumeBtn->Bind(wxEVT_BUTTON, [this](wxCommandEvent&) { graphPanel->ResumeDataCollection(); });
        stopBtn->Bind(wxEVT_BUTTON, [this](wxCommandEvent&) { graphPanel->StopDataCollection(); });
        resetBtn->Bind(wxEVT_BUTTON, [this](wxCommandEvent&) {
            SetStatusText("", 0);
            graphPanel->ResetDataCollection();
            });

        saveBtn->Bind(wxEVT_BUTTON, [this](wxCommandEvent&) {
            wxFileDialog dlg(this, "Save data file", "", "",
                "Graph Data files (*.gdat)|*.gdat", wxFD_SAVE | wxFD_OVERWRITE_PROMPT);
            if (dlg.ShowModal() == wxID_CANCEL) return;
            graphPanel->SaveDataToFile(dlg.GetPath());
            });

        loadBtn->Bind(wxEVT_BUTTON, [this](wxCommandEvent&) {
            wxFileDialog dlg(this, "Open data file", "", "",
                "Graph Data files (*.gdat)|*.gdat", wxFD_OPEN | wxFD_FILE_MUST_EXIST);
            if (dlg.ShowModal() == wxID_CANCEL) return;
            if (!graphPanel->LoadDataFromFile(dlg.GetPath())) {
                wxMessageBox("Failed to load data file", "Error", wxOK | wxICON_ERROR);
                return;
            }
            timeWindowCtrl->SetValue(graphPanel->GetTimeWindow());
            });

        toggleCenterLineBtn->Bind(wxEVT_TOGGLEBUTTON, [this](wxCommandEvent& e) {
            graphPanel->SetShowCenterLine(e.IsChecked());
            });

        autoStopCheck->Bind(wxEVT_CHECKBOX, [this](wxCommandEvent& e) {
            graphPanel->SetAutoStop(e.IsChecked());
            });

        // wxEVT_SPINCTRL fires for arrows/Enter, wxEVT_TEXT for typed values
        timeWindowCtrl->Bind(wxEVT_SPINCTRL, [this](wxSpinEvent&) {
            graphPanel->SetTimeWindow(timeWindowCtrl->GetValue());
            });
        timeWindowCtrl->Bind(wxEVT_TEXT, [this](wxCommandEvent&) {
            graphPanel->SetTimeWindow(timeWindowCtrl->GetValue());
            });

        UpdateButtons();
        UpdateScrollbar();
        SetMinSize(wxSize(FromDIP(520), FromDIP(380)));
        Layout();
    }

private:
    GraphPanel* graphPanel;
    wxButton* pauseBtn;
    wxButton* resumeBtn;
    wxButton* stopBtn;
    wxButton* resetBtn;
    wxButton* saveBtn;
    wxButton* loadBtn;
    wxToggleButton* toggleCenterLineBtn;
    wxCheckBox* autoStopCheck;
    wxButton* liveBtn;
    wxScrollBar* viewScroll;
    int sbPos = -1, sbThumb = -1, sbRange = -1;
    wxSpinCtrl* timeWindowCtrl;
    wxStaticText* timeWindowLabel;

    void UpdateScrollbar() {
        if (!graphPanel || !viewScroll) return;
        double total, start, win;
        graphPanel->GetScrollInfo(total, start, win);
        int range = std::max(1, (int)std::ceil(total * 10));
        int thumb = std::min(range, std::max(1, (int)std::lround(win * 10)));
        int pos = std::max(0, std::min(range - thumb, (int)std::lround(start * 10)));
        if (range != sbRange || thumb != sbThumb || pos != sbPos) {
            viewScroll->SetScrollbar(pos, thumb, range, std::max(1, thumb));
            sbRange = range; sbThumb = thumb; sbPos = pos;
        }
        viewScroll->Enable(range > thumb);
        liveBtn->Enable(!graphPanel->IsFollowing());
    }

    void UpdateButtons() {
        if (!graphPanel) return;
        using S = GraphPanel::State;
        S s = graphPanel->GetState();
        pauseBtn->Enable(s == S::Running);
        resumeBtn->Enable(s == S::Paused && graphPanel->HasPort());
        stopBtn->Enable(s == S::Running || s == S::Paused);
        resetBtn->Enable(graphPanel->HasPort() || graphPanel->HasData());
        saveBtn->Enable(graphPanel->HasData());
    }
};

class MyApp : public wxApp {
public:
    bool OnInit() override {
        auto ports = EnumerateCOMPorts();
        if (ports.empty()) {
            wxMessageBox("No COM ports found. Please check:\n"
                "1. Device Manager for available ports\n"
                "2. If using USB adapter, ensure drivers are installed\n"
                "3. Try running as Administrator",
                "Error", wxOK | wxICON_ERROR);
            return false;
        }

        PortSelectDialog dlg(nullptr, ports);
        if (dlg.ShowModal() != wxID_OK || dlg.GetSelectedPort().IsEmpty()) return false;

        MyFrame* frame = new MyFrame(dlg.GetSelectedPort());
        frame->Show(true);
        return true;
    }
};

wxIMPLEMENT_APP(MyApp);