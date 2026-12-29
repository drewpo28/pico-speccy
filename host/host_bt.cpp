// Host build: the board's Bluetooth (src/net/BtHost.cpp, BTstack over the CYW43 bus)
// has no radio here. On Linux the same interface is put over the PC's own Bluetooth,
// BlueZ on the system D-Bus (HOST_BLUEZ, needs libdbus-1-dev at build time): the menu
// searches, pairs, connects, disconnects and forgets the PC's devices. The devices
// themselves stay the desktop's: the sound of a connected headset comes through the
// audio server (SDL), a keyboard / mouse / pad through SDL's events. So there is no
// A2DP or HID code here.
// Tape in: the phone connects to the PC as an A2DP source (the audio server is the
// sink and plays it in the speakers as well). Here: an agent and "discoverable" while
// the pairing page is open, the phone's state from BlueZ, and its sound recorded from
// the phone's PipeWire node (pw-record on a pipe), into the same edge extractor the
// board feeds from its SBC decoder (BtTapeEdges.h).
// Without BlueZ (Windows, no libdbus) every call answers "nothing there".
//
// Threads: the firmware calls from the emulator thread. A poller thread reads BlueZ's
// object tree (GetManagedObjects) a few times a second while somebody asks, into a
// snapshot under s_mx; a pair + connect runs in its own thread on its own connection
// (it blocks for seconds). Short commands (discovery, disconnect, remove) go from the
// caller's thread over the poller's connection, serialised by s_qmx. Log lines from
// the threads are queued and handed to the callback on the emulator thread only.
// Lock order: s_qmx, then s_mx; no D-Bus call under s_mx.

#include "net/BtHost.h"
#include <stdint.h>

uint8_t audio_driver_running = 0;   // pwm_audio.cpp on the board (src/drivers is not built here)

#if HOST_BLUEZ
#include <dbus/dbus.h>
#include <fcntl.h>
#include <signal.h>
#include <spawn.h>
#include <sys/wait.h>
#include <unistd.h>
#include <atomic>
#include "speccy/devices/tape/BtTapeEdges.h"
#include <strings.h>
#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cstring>
#include <deque>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

extern char** environ;

namespace {
using Clock = std::chrono::steady_clock;
using std::chrono::milliseconds;
const char kBluez[]   = "org.bluez";
const char kDevice[]  = "org.bluez.Device1";
const char kAdapter[] = "org.bluez.Adapter1";
const char kProps[]   = "org.freedesktop.DBus.Properties";

struct BDev {
    std::string path, name, icon, modalias;
    uint8_t addr[6] = {};
    uint32_t cod = 0;
    uint16_t appearance = 0;
    bool isDev = false, hasClass = false, le = false, random = false, hid = false, audio = false;
    bool paired = false, connected = false, hasRssi = false, trusted = false;
    bool source = false;                       // an A2DP source: a phone that can play to us
    bool hasTransport = false, playing = false; // its media transport, and that it is running
    int rssi = 0, battery = -1;
};

std::mutex s_qmx;                     // the poller's connection
DBusConnection* s_q = nullptr;

std::mutex s_mx;                      // everything below
std::condition_variable s_cv;
enum { B_NONE, B_UP, B_DEAD } s_bus = B_NONE;
std::vector<BDev> s_devs;             // BlueZ's devices as of the last poll
std::string s_adapter;                // "/org/bluez/hci0"; "" = no adapter (or no bluetoothd)
std::string s_adapterName;            // what a phone sees
bool s_powered = false, s_discoverable = false;
uint32_t s_pollSeq = 0;
bool s_kick = false;
Clock::time_point s_lastUse, s_lastPoll;
std::deque<std::string> s_logQ;
BtHost::LogCb s_logCb = nullptr;

const size_t FOUND_MAX = 48;
std::vector<BtHost::Dev> s_found;     // what this search has seen (BlueZ drops the RSSI after it)
bool s_scanning = false;
Clock::time_point s_scanEnd;

// One pair + connect per kind (0 audio, 1 input, 2 the tape's phone).
struct Conn {
    bool active = false, cancelled = false, failed = false;
    Clock::time_point failedAt;   // "failed" outranks another connected device for a moment
    uint8_t addr[6] = {};
    std::string name, path;
};
Conn s_conn[3];
// The device the menu asked about last (connectedTo): the board has one audio and one
// input device, the PC any number, and disconnect / inputInfo take no address.
uint8_t s_lastQ[3][6];
bool s_haveQ[3] = { false, false, false };

// Tape in.
std::atomic<bool> s_tapeOn{false}, s_tapePair{false}, s_pairAlive{false}, s_edgeAttach{false};
void tapeCapture(const BDev* phone);   // the poller: open / close the recording

// ---- D-Bus ------------------------------------------------------------------------
DBusConnection* openBus() {
    DBusError e;
    dbus_error_init(&e);
    DBusConnection* c = dbus_bus_get_private(DBUS_BUS_SYSTEM, &e);
    if (!c) { dbus_error_free(&e); return nullptr; }
    dbus_connection_set_exit_on_disconnect(c, FALSE);
    return c;
}
void closeBus(DBusConnection* c) { dbus_connection_close(c); dbus_connection_unref(c); }

// Sends `m` (and drops it); the reply, or nullptr with "<error name>: <text>" in *err.
DBusMessage* call(DBusConnection* c, DBusMessage* m, int ms, std::string* err) {
    DBusError e;
    dbus_error_init(&e);
    DBusMessage* r = dbus_connection_send_with_reply_and_block(c, m, ms, &e);
    dbus_message_unref(m);
    if (!r) {
        if (err) *err = std::string(e.name ? e.name : "error") + ": " + (e.message ? e.message : "");
        dbus_error_free(&e);
    }
    return r;
}
bool callVoid(DBusConnection* c, const std::string& path, const char* iface, const char* method,
              int ms, std::string* err) {
    DBusMessage* r = call(c, dbus_message_new_method_call(kBluez, path.c_str(), iface, method), ms, err);
    if (r) dbus_message_unref(r);
    return r != nullptr;
}
bool setBool(DBusConnection* c, const std::string& path, const char* iface, const char* prop,
             bool on, std::string* err) {
    DBusMessage* m = dbus_message_new_method_call(kBluez, path.c_str(), kProps, "Set");
    DBusMessageIter it, v;
    const dbus_bool_t b = on;
    dbus_message_iter_init_append(m, &it);
    dbus_message_iter_append_basic(&it, DBUS_TYPE_STRING, &iface);
    dbus_message_iter_append_basic(&it, DBUS_TYPE_STRING, &prop);
    dbus_message_iter_open_container(&it, DBUS_TYPE_VARIANT, "b", &v);
    dbus_message_iter_append_basic(&v, DBUS_TYPE_BOOLEAN, &b);
    dbus_message_iter_close_container(&it, &v);
    DBusMessage* r = call(c, m, 5000, err);
    if (r) dbus_message_unref(r);
    return r != nullptr;
}
// Adapter1.SetDiscoveryFilter({"Transport": "bredr" | "auto"}).
void setFilter(DBusConnection* c, const std::string& adapter, bool classicOnly) {
    DBusMessage* m = dbus_message_new_method_call(kBluez, adapter.c_str(), kAdapter, "SetDiscoveryFilter");
    DBusMessageIter it, arr, ent, v;
    const char* key = "Transport";
    const char* val = classicOnly ? "bredr" : "auto";
    dbus_message_iter_init_append(m, &it);
    dbus_message_iter_open_container(&it, DBUS_TYPE_ARRAY, "{sv}", &arr);
    dbus_message_iter_open_container(&arr, DBUS_TYPE_DICT_ENTRY, nullptr, &ent);
    dbus_message_iter_append_basic(&ent, DBUS_TYPE_STRING, &key);
    dbus_message_iter_open_container(&ent, DBUS_TYPE_VARIANT, "s", &v);
    dbus_message_iter_append_basic(&v, DBUS_TYPE_STRING, &val);
    dbus_message_iter_close_container(&ent, &v);
    dbus_message_iter_close_container(&arr, &ent);
    dbus_message_iter_close_container(&it, &arr);
    DBusMessage* r = call(c, m, 3000, nullptr);
    if (r) dbus_message_unref(r);
}

// BlueZ's own text without the error name, for the log pane.
std::string errText(const std::string& e) {
    const size_t p = e.find(": ");
    std::string t = p == std::string::npos ? e : e.substr(p + 2);
    return t.empty() ? e : t;
}

// ---- log --------------------------------------------------------------------------
void sayQ(const std::string& line) {          // any thread
    std::lock_guard<std::mutex> lk(s_mx);
    if (s_logCb && s_logQ.size() < 64) s_logQ.push_back(line);
}
void flushLog() {                             // the emulator thread
    for (;;) {
        std::string line;
        BtHost::LogCb cb;
        {
            std::lock_guard<std::mutex> lk(s_mx);
            if (s_logQ.empty() || !s_logCb) return;
            line = s_logQ.front();
            s_logQ.pop_front();
            cb = s_logCb;
        }
        cb(line.c_str());
    }
}

// ---- the snapshot -----------------------------------------------------------------
bool sameAddr(const uint8_t* a, const uint8_t* b) { return !memcmp(a, b, 6); }
BDev* findAddr(const uint8_t* a) {            // s_mx held
    for (BDev& d : s_devs) if (sameAddr(d.addr, a)) return &d;
    return nullptr;
}
const char* vStr(DBusMessageIter* v) {
    const char* s = "";
    const int t = dbus_message_iter_get_arg_type(v);
    if (t == DBUS_TYPE_STRING || t == DBUS_TYPE_OBJECT_PATH) dbus_message_iter_get_basic(v, &s);
    return s;
}
long vInt(DBusMessageIter* v) {
    switch (dbus_message_iter_get_arg_type(v)) {
    case DBUS_TYPE_BOOLEAN: { dbus_bool_t x; dbus_message_iter_get_basic(v, &x); return x; }
    case DBUS_TYPE_UINT32:  { dbus_uint32_t x; dbus_message_iter_get_basic(v, &x); return (long)x; }
    case DBUS_TYPE_INT16:   { dbus_int16_t x; dbus_message_iter_get_basic(v, &x); return x; }
    case DBUS_TYPE_UINT16:  { dbus_uint16_t x; dbus_message_iter_get_basic(v, &x); return x; }
    case DBUS_TYPE_BYTE:    { unsigned char x; dbus_message_iter_get_basic(v, &x); return x; }
    default: return 0;
    }
}
BtHost::Dev toDev(const BDev& b) {
    BtHost::Dev d = {};
    memcpy(d.addr, b.addr, 6);
    snprintf(d.name, sizeof(d.name), "%s", b.name.c_str());
    // isAudio() reads the class of device: a headset known by its services only gets one.
    d.cod = b.audio && ((b.cod >> 8) & 0x1F) != 4 ? 0x240404u : b.cod;
    d.le = b.le;
    d.rssi = (int8_t)std::max(-127, std::min(127, b.rssi));
    d.addrType = b.random ? 1 : 0;
    d.hid = b.hid;
    return d;
}

// One pass over GetManagedObjects. s_qmx held.
void poll() {
    std::vector<BDev> devs;
    std::vector<std::pair<std::string, bool>> transports;   // device path, running
    std::string adapter, adapterName;
    bool powered = false, discoverable = false;
    DBusMessage* r = call(s_q, dbus_message_new_method_call(kBluez, "/", "org.freedesktop.DBus.ObjectManager",
                                                            "GetManagedObjects"), 3000, nullptr);
    DBusMessageIter top;
    if (r && dbus_message_iter_init(r, &top) && dbus_message_iter_get_arg_type(&top) == DBUS_TYPE_ARRAY) {
        DBusMessageIter objs;
        for (dbus_message_iter_recurse(&top, &objs);
             dbus_message_iter_get_arg_type(&objs) == DBUS_TYPE_DICT_ENTRY; dbus_message_iter_next(&objs)) {
            DBusMessageIter oe, ifs;
            dbus_message_iter_recurse(&objs, &oe);
            const std::string path = vStr(&oe);
            dbus_message_iter_next(&oe);
            BDev d;
            d.path = path;
            bool isAdapter = false, adPowered = false, adDisc = false, trActive = false;
            std::string adName, trDev;
            for (dbus_message_iter_recurse(&oe, &ifs);
                 dbus_message_iter_get_arg_type(&ifs) == DBUS_TYPE_DICT_ENTRY; dbus_message_iter_next(&ifs)) {
                DBusMessageIter ie, props;
                dbus_message_iter_recurse(&ifs, &ie);
                const std::string iface = vStr(&ie);
                dbus_message_iter_next(&ie);
                const bool dev = iface == kDevice, ad = iface == kAdapter, bat = iface == "org.bluez.Battery1";
                const bool tr = iface == "org.bluez.MediaTransport1";
                if (dev) d.isDev = true;
                if (ad) isAdapter = true;
                if (!dev && !ad && !bat && !tr) continue;
                for (dbus_message_iter_recurse(&ie, &props);
                     dbus_message_iter_get_arg_type(&props) == DBUS_TYPE_DICT_ENTRY; dbus_message_iter_next(&props)) {
                    DBusMessageIter pe, v;
                    dbus_message_iter_recurse(&props, &pe);
                    const std::string key = vStr(&pe);
                    dbus_message_iter_next(&pe);
                    if (dbus_message_iter_get_arg_type(&pe) != DBUS_TYPE_VARIANT) continue;
                    dbus_message_iter_recurse(&pe, &v);
                    if (ad) {
                        if (key == "Powered") adPowered = vInt(&v);
                        else if (key == "Discoverable") adDisc = vInt(&v);
                        else if (key == "Alias") adName = vStr(&v);
                        continue;
                    }
                    if (tr) {
                        if (key == "Device") trDev = vStr(&v);
                        else if (key == "State") trActive = !strcmp(vStr(&v), "active");
                        continue;
                    }
                    if (bat) { if (key == "Percentage") d.battery = (int)vInt(&v); continue; }
                    if (key == "Address") {
                        unsigned a[6];
                        if (sscanf(vStr(&v), "%x:%x:%x:%x:%x:%x", &a[0], &a[1], &a[2], &a[3], &a[4], &a[5]) == 6)
                            for (int i = 0; i < 6; i++) d.addr[i] = (uint8_t)a[i];
                    }
                    else if (key == "AddressType") d.random = !strcmp(vStr(&v), "random");
                    else if (key == "Alias") d.name = vStr(&v);
                    else if (key == "Icon") d.icon = vStr(&v);
                    else if (key == "Modalias") d.modalias = vStr(&v);
                    else if (key == "Class") { d.cod = (uint32_t)vInt(&v); d.hasClass = true; }
                    else if (key == "Appearance") d.appearance = (uint16_t)vInt(&v);
                    else if (key == "Paired") d.paired = vInt(&v);
                    else if (key == "Trusted") d.trusted = vInt(&v);
                    else if (key == "Connected") d.connected = vInt(&v);
                    else if (key == "RSSI") { d.rssi = (int)vInt(&v); d.hasRssi = true; }
                    else if (key == "UUIDs" && dbus_message_iter_get_arg_type(&v) == DBUS_TYPE_ARRAY) {
                        DBusMessageIter u;
                        for (dbus_message_iter_recurse(&v, &u);
                             dbus_message_iter_get_arg_type(&u) == DBUS_TYPE_STRING; dbus_message_iter_next(&u)) {
                            const char* id = vStr(&u);
                            if (!strncasecmp(id, "0000110b", 8)) d.audio = true;                    // A2DP sink
                            if (!strncasecmp(id, "0000110a", 8)) d.source = true;                   // A2DP source
                            if (!strncasecmp(id, "00001124", 8) || !strncasecmp(id, "00001812", 8)) d.hid = true;
                        }
                    }
                }
            }
            if (isAdapter && adapter.empty()) { adapter = path; powered = adPowered; discoverable = adDisc; adapterName = adName; }
            if (!trDev.empty()) transports.emplace_back(trDev, trActive);
            if (!d.isDev) continue;
            const unsigned major = (d.cod >> 8) & 0x1F;
            if (major == 4 || !d.icon.compare(0, 6, "audio-")) d.audio = true;
            if (major == 5 || !d.icon.compare(0, 6, "input-") || (d.appearance >= 0x03C0 && d.appearance <= 0x03FF))
                d.hid = true;
            d.le = !d.hasClass;
            // A nameless device's alias is its address with dashes: no name for the lists.
            if (d.name.size() == 17 && d.name[2] == '-' && d.name[14] == '-') d.name.clear();
            devs.push_back(std::move(d));
        }
    }
    if (r) dbus_message_unref(r);
    if (!adapter.empty())   // the first adapter's devices only
        devs.erase(std::remove_if(devs.begin(), devs.end(), [&](const BDev& d) {
            return d.path.compare(0, adapter.size() + 1, adapter + "/") != 0; }), devs.end());

    for (BDev& d : devs)
        for (const auto& t : transports)
            if (t.first == d.path) { d.hasTransport = true; d.playing = d.playing || t.second; }

    // The tape's phone: trusted once it is there (it reconnects and plays without an
    // agent then), and its sound recorded while the tape is on.
    {
        const BDev* phone = nullptr;
        if (s_tapeOn)
            for (BDev& d : devs)
                if (d.connected && d.source) {
                    if (!d.trusted && setBool(s_q, d.path, kDevice, "Trusted", true, nullptr)) d.trusted = true;
                    phone = &d;
                    break;
                }
        tapeCapture(phone);
    }

    bool stop = false;
    std::string stopAt;
    {
        std::lock_guard<std::mutex> lk(s_mx);
        s_devs.swap(devs);
        s_adapter = adapter;
        s_adapterName = adapterName;
        s_powered = powered;
        s_discoverable = discoverable;
        if (s_scanning) {
            for (const BDev& b : s_devs) {
                if (!b.hasRssi) continue;
                const BtHost::Dev d = toDev(b);
                auto it = std::find_if(s_found.begin(), s_found.end(),
                                       [&](const BtHost::Dev& f) { return sameAddr(f.addr, d.addr); });
                if (it != s_found.end()) *it = d;
                else if (s_found.size() < FOUND_MAX) s_found.push_back(d);
            }
            if (Clock::now() >= s_scanEnd || adapter.empty()) { s_scanning = false; stop = true; stopAt = adapter; }
        }
        s_lastPoll = Clock::now();
        s_pollSeq++;
        s_kick = false;
    }
    s_cv.notify_all();
    if (stop && !stopAt.empty()) callVoid(s_q, stopAt, kAdapter, "StopDiscovery", 3000, nullptr);
}

bool wanted() {   // s_mx held
    return s_kick || s_scanning || s_conn[0].active || s_conn[1].active || s_conn[2].active || s_tapeOn ||
           Clock::now() - s_lastUse < milliseconds(5000);
}
void pollerMain() {
    dbus_threads_init_default();
    DBusConnection* c = openBus();
    {
        std::lock_guard<std::mutex> q(s_qmx);
        s_q = c;
    }
    {
        std::lock_guard<std::mutex> lk(s_mx);
        s_bus = c ? B_UP : B_DEAD;
    }
    s_cv.notify_all();
    if (!c) return;
    for (;;) {
        {
            std::unique_lock<std::mutex> lk(s_mx);
            s_cv.wait(lk, [] { return wanted(); });
        }
        {
            std::lock_guard<std::mutex> q(s_qmx);
            poll();
        }
        std::unique_lock<std::mutex> lk(s_mx);
        s_cv.wait_for(lk, milliseconds(400), [] { return s_kick; });
    }
}

// Every call of the interface starts here: the poller is started and kept awake, a
// snapshot older than 1.5 s is refreshed first (a menu page opened after a pause), and
// the lines the threads logged go to the callback. False = no system bus.
bool use() {
    static std::once_flag once;
    std::call_once(once, [] { std::thread(pollerMain).detach(); });
    bool up;
    {
        std::unique_lock<std::mutex> lk(s_mx);
        s_lastUse = Clock::now();
        if (s_bus == B_NONE) s_cv.wait_for(lk, milliseconds(1500), [] { return s_bus != B_NONE; });
        up = s_bus == B_UP;
        if (up && Clock::now() - s_lastPoll > milliseconds(1500)) {
            const uint32_t seq = s_pollSeq;
            s_kick = true;
            s_cv.notify_all();
            s_cv.wait_for(lk, milliseconds(800), [&] { return s_pollSeq != seq; });
        }
    }
    s_cv.notify_all();
    flushLog();
    return up;
}
void say(const char* line) {   // the emulator thread, straight to the pane
    BtHost::LogCb cb;
    {
        std::lock_guard<std::mutex> lk(s_mx);
        cb = s_logCb;
    }
    if (cb) cb(line);
}

// ---- pair + connect ---------------------------------------------------------------
// The pairing agent. The desktop's own (GNOME's) answers only while its Bluetooth
// settings are open, so a Pair without one ended in "Authentication Timeout". BlueZ
// asks the agent of the client that called Pair: this one, on the connect thread's
// connection. It says yes to everything and shows what has to be typed in the log.
const char kAgentPath[] = "/picospeccy/agent";
DBusHandlerResult agentMsg(DBusConnection* c, DBusMessage* m, void*) {
    if (dbus_message_get_type(m) != DBUS_MESSAGE_TYPE_METHOD_CALL ||
        !dbus_message_has_interface(m, "org.bluez.Agent1"))
        return DBUS_HANDLER_RESULT_NOT_YET_HANDLED;
    const char* dev = "";
    const char* pin = "";
    dbus_uint32_t key = 0;
    dbus_uint16_t entered = 0;
    char line[64];
    DBusMessage* r = dbus_message_new_method_return(m);
    if (dbus_message_is_method_call(m, "org.bluez.Agent1", "RequestPinCode")) {
        const char* p = "0000";   // what a device without keys expects
        dbus_message_append_args(r, DBUS_TYPE_STRING, &p, DBUS_TYPE_INVALID);
        sayQ("PIN 0000");
    } else if (dbus_message_is_method_call(m, "org.bluez.Agent1", "RequestPasskey")) {
        dbus_message_append_args(r, DBUS_TYPE_UINT32, &key, DBUS_TYPE_INVALID);
    } else if (dbus_message_is_method_call(m, "org.bluez.Agent1", "DisplayPinCode")) {
        if (dbus_message_get_args(m, nullptr, DBUS_TYPE_OBJECT_PATH, &dev, DBUS_TYPE_STRING, &pin, DBUS_TYPE_INVALID)) {
            snprintf(line, sizeof(line), "Type %s on it, then Enter.", pin);
            sayQ(line);
        }
    } else if (dbus_message_is_method_call(m, "org.bluez.Agent1", "DisplayPasskey")) {
        if (dbus_message_get_args(m, nullptr, DBUS_TYPE_OBJECT_PATH, &dev, DBUS_TYPE_UINT32, &key,
                                  DBUS_TYPE_UINT16, &entered, DBUS_TYPE_INVALID) && entered == 0) {
            snprintf(line, sizeof(line), "Type %06u on it, then Enter.", (unsigned)key);
            sayQ(line);
        }
    } else if (dbus_message_is_method_call(m, "org.bluez.Agent1", "RequestConfirmation")) {
        if (dbus_message_get_args(m, nullptr, DBUS_TYPE_OBJECT_PATH, &dev, DBUS_TYPE_UINT32, &key, DBUS_TYPE_INVALID)) {
            snprintf(line, sizeof(line), "Code %06u: accepted.", (unsigned)key);
            sayQ(line);
        }
    }   // RequestAuthorization, AuthorizeService, Cancel, Release: an empty "yes"
    if (!dbus_message_get_no_reply(m)) dbus_connection_send(c, r, nullptr);
    dbus_message_unref(r);
    return DBUS_HANDLER_RESULT_HANDLED;
}
void agentRegister(DBusConnection* c, bool on, bool asDefault = false) {
    static const DBusObjectPathVTable vt = { nullptr, agentMsg, nullptr, nullptr, nullptr, nullptr };
    const char* path = kAgentPath;
    const char* cap = "KeyboardDisplay";
    DBusMessage* m = dbus_message_new_method_call(kBluez, "/org/bluez", "org.bluez.AgentManager1",
                                                  on ? "RegisterAgent" : "UnregisterAgent");
    if (on) {
        dbus_connection_register_object_path(c, kAgentPath, &vt, nullptr);
        dbus_message_append_args(m, DBUS_TYPE_OBJECT_PATH, &path, DBUS_TYPE_STRING, &cap, DBUS_TYPE_INVALID);
    } else dbus_message_append_args(m, DBUS_TYPE_OBJECT_PATH, &path, DBUS_TYPE_INVALID);
    DBusMessage* r = call(c, m, 3000, nullptr);
    if (r) dbus_message_unref(r);
    if (on && asDefault) {   // the one asked when the OTHER side starts the pairing (a phone)
        m = dbus_message_new_method_call(kBluez, "/org/bluez", "org.bluez.AgentManager1", "RequestDefaultAgent");
        dbus_message_append_args(m, DBUS_TYPE_OBJECT_PATH, &path, DBUS_TYPE_INVALID);
        r = call(c, m, 3000, nullptr);
        if (r) dbus_message_unref(r);
    }
}
// A call that keeps the connection dispatching while it waits (the agent's requests
// arrive inside a Pair).
bool callServing(DBusConnection* c, const std::string& path, const char* method, int ms, std::string* err) {
    DBusMessage* m = dbus_message_new_method_call(kBluez, path.c_str(), kDevice, method);
    DBusPendingCall* pc = nullptr;
    const bool sent = dbus_connection_send_with_reply(c, m, &pc, ms) && pc;
    dbus_message_unref(m);
    if (!sent) { *err = "error: not sent"; return false; }
    while (!dbus_pending_call_get_completed(pc))
        if (!dbus_connection_read_write_dispatch(c, 100)) break;
    DBusMessage* r = dbus_pending_call_steal_reply(pc);
    dbus_pending_call_unref(pc);
    if (!r) { *err = "error: the bus went away"; return false; }
    bool ok = true;
    DBusError e;
    dbus_error_init(&e);
    if (dbus_set_error_from_message(&e, r)) {
        *err = std::string(e.name ? e.name : "error") + ": " + (e.message ? e.message : "");
        dbus_error_free(&e);
        ok = false;
    }
    dbus_message_unref(r);
    return ok;
}
void connectMain(int k, std::string path, bool paired) {
    std::string err;
    bool ok = false;
    DBusConnection* c = openBus();
    if (!c) err = "no system bus";
    else {
        ok = true;
        if (!paired) {
            sayQ("Pairing...");
            agentRegister(c, true);
            ok = callServing(c, path, "Pair", 60000, &err) || err.find("AlreadyExists") != std::string::npos;
            agentRegister(c, false);
        }
        if (ok) {
            setBool(c, path, kDevice, "Trusted", true, nullptr);   // it may reconnect by itself later
            sayQ("Connecting...");
            ok = callVoid(c, path, kDevice, "Connect", 30000, &err);
        }
        // A pairing that failed leaves an LE link up for a while: not a connected device.
        if (!ok) callVoid(c, path, kDevice, "Disconnect", 5000, nullptr);
        closeBus(c);
    }
    std::unique_lock<std::mutex> lk(s_mx);
    if (ok) {   // the state the menu reads next comes from a poll: have one first
        const uint32_t seq = s_pollSeq;
        s_kick = true;
        s_cv.notify_all();
        s_cv.wait_for(lk, milliseconds(1500), [&] { return s_pollSeq != seq; });
    }
    Conn& cn = s_conn[k];
    if (!ok && !cn.cancelled && s_logCb && s_logQ.size() < 64) {
        s_logQ.push_back(errText(err));
        if (err.find("Authentication") != std::string::npos)
            s_logQ.push_back("Is it in pairing mode?");
    }
    cn.failed = !ok && !cn.cancelled;
    cn.failedAt = Clock::now();
    cn.active = false;
}
bool startConnect(int k, const uint8_t* addr, const char* name) {
    if (!use()) { say("No D-Bus system bus: Bluetooth is not available."); return false; }
    std::string path;
    bool paired = false;
    {
        std::lock_guard<std::mutex> lk(s_mx);
        if (s_conn[k].active) return false;
        if (s_adapter.empty()) path.clear();
        else if (const BDev* d = findAddr(addr)) { path = d->path; paired = d->paired; }
        else {
            char b[40];
            snprintf(b, sizeof(b), "/dev_%02X_%02X_%02X_%02X_%02X_%02X", addr[0], addr[1], addr[2], addr[3], addr[4], addr[5]);
            path = s_adapter + b;
        }
        if (!path.empty()) {
            Conn& cn = s_conn[k];
            cn = Conn();
            cn.active = true;
            memcpy(cn.addr, addr, 6);
            cn.name = name ? name : "";
            cn.path = path;
        }
    }
    if (path.empty()) { say("No Bluetooth adapter (is bluetoothd running?)."); return false; }
    std::thread(connectMain, k, path, paired).detach();
    return true;
}
bool ofKind(const BDev& d, int k) { return k == 2 ? d.source : k ? d.hid : d.audio; }
// The device a disconnect means: the one being connected, the one the menu asked about
// last if it is connected, else the first connected one of the kind.
void disconnectKind(int k) {
    if (!use()) return;
    std::string path;
    bool cancel = false;
    {
        std::lock_guard<std::mutex> lk(s_mx);
        Conn& cn = s_conn[k];
        cn.failed = false;
        if (cn.active) { cn.cancelled = true; cancel = true; path = cn.path; }
        else {
            const BDev* d = s_haveQ[k] ? findAddr(s_lastQ[k]) : nullptr;
            if (!d || !d->connected || !ofKind(*d, k)) {
                d = nullptr;
                for (const BDev& x : s_devs) if (x.connected && ofKind(x, k)) { d = &x; break; }
            }
            if (d) path = d->path;
        }
    }
    if (path.empty()) return;
    {
        std::lock_guard<std::mutex> q(s_qmx);
        if (cancel) callVoid(s_q, path, kDevice, "CancelPairing", 3000, nullptr);
        callVoid(s_q, path, kDevice, "Disconnect", 5000, nullptr);
    }
    std::lock_guard<std::mutex> lk(s_mx);
    for (BDev& x : s_devs) if (x.path == path) x.connected = false;
}
// 0 idle, 1 connecting, 2 connected, 3 failed; *name = the device.
int kindState(int k, std::string* name) {
    use();
    std::lock_guard<std::mutex> lk(s_mx);
    if (s_conn[k].active) { if (name) *name = s_conn[k].name; return 1; }
    // The answer to the attempt that just ended comes before any other device's state:
    // the menu asks right after it, and another mouse may well be connected.
    const bool failed = s_conn[k].failed;
    if (failed && Clock::now() - s_conn[k].failedAt < milliseconds(3000)) { if (name) *name = s_conn[k].name; return 3; }
    for (const BDev& d : s_devs)   // paired: the lists show those, and an LE link without a bond is no input
        if (d.connected && d.paired && ofKind(d, k)) { if (name) *name = d.name; return 2; }
    if (name) *name = s_conn[k].name;
    return failed ? 3 : 0;
}
int knownKind(int k, BtHost::Known* out, int max) {
    use();
    std::lock_guard<std::mutex> lk(s_mx);
    int n = 0;
    for (int pass = 0; pass < 2; pass++)   // the connected ones first
        for (const BDev& d : s_devs) {
            if (!d.paired || !ofKind(d, k) || d.connected != (pass == 0) || n >= max) continue;
            BtHost::Known& o = out[n++];
            memset(&o, 0, sizeof(o));
            memcpy(o.addr, d.addr, 6);
            snprintf(o.name, sizeof(o.name), "%s", d.name.c_str());
            o.le = d.le;
            o.addrType = d.random ? 1 : 0;
        }
    return n;
}

// ---- tape in ----------------------------------------------------------------------
// The recording. PipeWire shows a playing phone as a stream node
// ("bluez_input.<MAC>.<n>", Stream/Output/Audio), not as a source, so SDL's capture
// list does not have it (found 2026-12-29: sound in the speakers, nothing loading).
// pw-record takes it by node name: mono 44.1 kHz raw on a pipe, 20 ms blocks. The reader
// thread is the edge producer, the emulator thread the consumer: a single-producer
// single-consumer ring.
const int TAPE_FS = 44100;
const uint32_t RING = 4096;
std::mutex s_capMx;                    // s_capPid, s_capThread, open / close
pid_t s_capPid = 0;
std::thread s_capThread;
std::atomic<bool> s_capOpen{false};
std::string s_capTried;                // the phone whose node was not found (logged once)
bttape::EdgeExtractor s_ex;            // the reader's
uint32_t s_ring[RING];
std::atomic<uint32_t> s_ringW{0}, s_ringR{0}, s_edgeDrops{0}, s_capClock{0}, s_capPeak{0};
std::atomic<int64_t> s_signalMs{0};    // when the level was last above the noise

int64_t nowMs() {
    return std::chrono::duration_cast<milliseconds>(Clock::now().time_since_epoch()).count();
}
void capFeed(const int16_t* p, int n) {
    const bool attached = s_edgeAttach;
    for (int i = 0; i < n; i++) {
        uint32_t e;
        if (!s_ex.push(p[i], &e) || !attached) continue;
        const uint32_t w = s_ringW.load(std::memory_order_relaxed);
        if (w - s_ringR.load(std::memory_order_acquire) >= RING) { s_edgeDrops++; continue; }
        s_ring[w % RING] = e;
        s_ringW.store(w + 1, std::memory_order_release);
    }
    s_capClock.store(s_ex.samples(), std::memory_order_release);
    const int32_t pk = s_ex.peakLevel();
    s_capPeak = (uint32_t)(pk * 100 / 32768);
    if (pk > 2 * bttape::EdgeExtractor::HYST_FLOOR) s_signalMs = nowMs();
}
void capReader(int fd) {
    int16_t buf[882];   // 20 ms
    size_t have = 0;    // bytes
    for (;;) {
        const ssize_t r = read(fd, (char*)buf + have, sizeof(buf) - have);
        if (r <= 0) break;   // pw-record left: the node went away, or capClose()
        have += (size_t)r;
        const size_t n = have / 2;
        capFeed(buf, (int)n);
        if (have & 1) { ((char*)buf)[0] = ((char*)buf)[have - 1]; have = 1; } else have = 0;
    }
    close(fd);
    s_capOpen = false;
}
// Reaps a recording that ended (or ends it): s_capMx held.
void capReap(bool kill_) {
    if (!s_capPid) return;
    if (kill_) kill(s_capPid, SIGTERM);
    else if (s_capOpen) return;          // still running
    if (s_capThread.joinable()) s_capThread.join();
    waitpid(s_capPid, nullptr, 0);
    s_capPid = 0;
    s_capOpen = false;
    fprintf(stderr, "host: BT tape: recording ended\n");
}
void capClose() {
    std::lock_guard<std::mutex> lk(s_capMx);
    capReap(true);
}
// The phone's stream node, "" while it does not play.
std::string phoneNode(const BDev& phone) {
    char pre[48];
    snprintf(pre, sizeof(pre), "bluez_input.%02X_%02X_%02X_%02X_%02X_%02X", phone.addr[0], phone.addr[1],
             phone.addr[2], phone.addr[3], phone.addr[4], phone.addr[5]);
    std::string node;
    FILE* f = popen("pw-cli ls Node 2>/dev/null", "r");
    if (!f) return node;
    char line[512];
    while (fgets(line, sizeof(line), f)) {
        const char* p = strstr(line, pre);
        if (!p || !strstr(line, "node.name") || !node.empty()) continue;
        const char* e = strchr(p, '"');
        node.assign(p, e ? (size_t)(e - p) : strcspn(p, "\r\n"));
    }
    pclose(f);
    return node;
}
// Called by every poll: `phone` = the connected phone while the tape is on, else null.
void tapeCapture(const BDev* phone) {
    if (!phone) { capClose(); s_capTried.clear(); return; }
    std::lock_guard<std::mutex> lk(s_capMx);
    capReap(false);
    if (s_capPid) return;
    static unsigned tick = 0;
    if (tick++ % 3) return;            // pw-cli once in ~1.2 s while the phone is silent
    const std::string node = phoneNode(*phone);
    if (node.empty()) {   // not playing yet (or no PipeWire): keep looking, say it once
        if (s_capTried != phone->path) {
            s_capTried = phone->path;
            fprintf(stderr, "host: BT tape: no PipeWire node of \"%s\" yet (pw-cli ls Node: bluez_input...)\n",
                    phone->name.c_str());
        }
        return;
    }
    int fds[2];
    if (pipe2(fds, O_CLOEXEC) != 0) return;
    posix_spawn_file_actions_t fa;
    posix_spawn_file_actions_init(&fa);
    posix_spawn_file_actions_adddup2(&fa, fds[1], 1);
    const char* argv[] = { "pw-record", "--target", node.c_str(), "--rate", "44100", "--channels", "1",
                           "--format", "s16", "--latency", "20ms", "--raw", "-", nullptr };
    pid_t pid = 0;
    const int rc = posix_spawnp(&pid, "pw-record", &fa, nullptr, (char* const*)argv, environ);
    posix_spawn_file_actions_destroy(&fa);
    close(fds[1]);
    if (rc != 0) {
        close(fds[0]);
        if (s_capTried != phone->path) {
            s_capTried = phone->path;
            fprintf(stderr, "host: BT tape: pw-record did not start: %s\n", strerror(rc));
            sayQ("pw-record did not start:");
            sayQ("the tape needs PipeWire's tools.");
        }
        return;
    }
    s_capTried.clear();
    s_ex.reset();
    s_ringR = 0; s_ringW = 0; s_edgeDrops = 0; s_capClock = 0; s_capPeak = 0; s_signalMs = 0;
    s_capPid = pid;
    s_capOpen = true;
    s_capThread = std::thread(capReader, fds[0]);
    fprintf(stderr, "host: BT tape: recording %s (pw-record, 44100 Hz mono)\n", node.c_str());
}

// The pairing page is open: the PC is visible and this process answers the pairing the
// phone starts (the default agent), until the page closes.
void pairingMain() {
    DBusConnection* c = openBus();
    std::string adapter, name;
    bool wasDisc;
    {
        std::lock_guard<std::mutex> lk(s_mx);
        adapter = s_adapter;
        name = s_adapterName;
        wasDisc = s_discoverable;
    }
    if (c && !adapter.empty()) {
        agentRegister(c, true, true);
        setBool(c, adapter, kAdapter, "Pairable", true, nullptr);
        setBool(c, adapter, kAdapter, "Discoverable", true, nullptr);
        sayQ("Here it is \"" + name + "\" (this PC).");
        while (s_tapePair) dbus_connection_read_write_dispatch(c, 200);
        if (!wasDisc) setBool(c, adapter, kAdapter, "Discoverable", false, nullptr);
        agentRegister(c, false);
    }
    if (c) closeBus(c);
    s_pairAlive = false;
}
const BDev* tapePhone() {   // s_mx held
    for (const BDev& d : s_devs) if (d.connected && d.source) return &d;
    return nullptr;
}
}  // namespace

namespace BtHost {
void setLog(LogCb cb) {
    std::lock_guard<std::mutex> lk(s_mx);
    s_logCb = cb;
    s_logQ.clear();   // nothing queued for the old pane reaches the new one
}

bool scanBegin(int seconds, bool classicOnly) {
    if (!use()) { say("No D-Bus system bus: Bluetooth is not available."); return false; }
    std::string adapter;
    bool powered;
    {
        std::lock_guard<std::mutex> lk(s_mx);
        adapter = s_adapter;
        powered = s_powered;
    }
    if (adapter.empty()) { say("No Bluetooth adapter (is bluetoothd running?)."); return false; }
    std::string err;
    {
        std::lock_guard<std::mutex> q(s_qmx);
        if (!powered && !setBool(s_q, adapter, kAdapter, "Powered", true, &err)) {
            say("The PC's Bluetooth is off and did not switch on:");
            say(errText(err).c_str());
            return false;
        }
        setFilter(s_q, adapter, classicOnly);
        if (!callVoid(s_q, adapter, kAdapter, "StartDiscovery", 5000, &err) &&
            err.find("InProgress") == std::string::npos) {
            say(errText(err).c_str());
            return false;
        }
    }
    {
        std::lock_guard<std::mutex> lk(s_mx);
        s_found.clear();
        s_scanning = true;
        s_scanEnd = Clock::now() + std::chrono::seconds(seconds);
    }
    s_cv.notify_all();
    return true;
}
bool scanBusy() {
    use();
    std::lock_guard<std::mutex> lk(s_mx);
    return s_scanning;
}
void scanStop() {
    std::string adapter;
    {
        std::lock_guard<std::mutex> lk(s_mx);
        if (!s_scanning) return;
        s_scanning = false;
        adapter = s_adapter;
    }
    if (adapter.empty()) return;
    std::lock_guard<std::mutex> q(s_qmx);
    callVoid(s_q, adapter, kAdapter, "StopDiscovery", 3000, nullptr);
}
// dev() hands out a pointer: into a copy the emulator thread owns, refreshed by devCount().
static Dev s_out[FOUND_MAX];
static int s_outN = 0;
int devCount() {
    use();
    std::lock_guard<std::mutex> lk(s_mx);
    s_outN = (int)s_found.size();
    for (int i = 0; i < s_outN; i++) s_out[i] = s_found[i];
    return s_outN;
}
int  found() { return devCount(); }
const Dev* dev(int i) { return i >= 0 && i < s_outN ? &s_out[i] : nullptr; }
bool isAudio(const Dev& d) { return !d.le && ((d.cod >> 8) & 0x1F) == 4; }
bool isHid(const Dev& d) { return d.hid || ((d.cod >> 8) & 0x1F) == 5; }

// "Added" = paired with the PC, whoever paired it.
int  known(bool input, Known* out, int max) { return knownKind(input ? 1 : 0, out, max); }
bool isKnown(bool input, const uint8_t* addr) {
    use();
    std::lock_guard<std::mutex> lk(s_mx);
    const BDev* d = findAddr(addr);
    return d && d->paired && ofKind(*d, input ? 1 : 0);
}
bool connectedTo(bool input, const uint8_t* addr) {
    use();
    const int k = input ? 1 : 0;
    std::lock_guard<std::mutex> lk(s_mx);
    memcpy(s_lastQ[k], addr, 6);
    s_haveQ[k] = true;
    if (s_conn[k].active && sameAddr(s_conn[k].addr, addr)) return true;
    const BDev* d = findAddr(addr);
    return d && d->connected && d->paired;
}

// "Streaming" = an audio device is connected to the PC: the audio server plays into it.
AudioState audioState() {
    static const AudioState m[] = { A_IDLE, A_CONNECTING, A_STREAMING, A_FAILED };
    return m[kindState(0, nullptr)];
}
const char* audioName() {
    static std::string n;
    kindState(0, &n);
    return n.c_str();
}
bool audioConnect(const uint8_t* addr, const char* name) { return startConnect(0, addr, name); }
void audioDisconnect() { disconnectKind(0); }
bool remembered(uint8_t* addr, char* name, int cap) {
    Known kn;
    if (knownKind(0, &kn, 1) != 1) return false;
    memcpy(addr, kn.addr, 6);
    snprintf(name, cap, "%s", kn.name);
    return true;
}
// Removes the device from the PC (its pairing with the desktop goes too).
void forget(const uint8_t* addr) {
    if (!use()) return;
    std::string adapter, path;
    {
        std::lock_guard<std::mutex> lk(s_mx);
        adapter = s_adapter;
        if (const BDev* d = findAddr(addr)) path = d->path;
    }
    if (adapter.empty() || path.empty()) return;
    {
        std::lock_guard<std::mutex> q(s_qmx);
        DBusMessage* m = dbus_message_new_method_call(kBluez, adapter.c_str(), kAdapter, "RemoveDevice");
        const char* p = path.c_str();
        dbus_message_append_args(m, DBUS_TYPE_OBJECT_PATH, &p, DBUS_TYPE_INVALID);
        DBusMessage* r = call(s_q, m, 5000, nullptr);
        if (r) dbus_message_unref(r);
    }
    std::lock_guard<std::mutex> lk(s_mx);
    s_devs.erase(std::remove_if(s_devs.begin(), s_devs.end(), [&](const BDev& d) { return d.path == path; }),
                 s_devs.end());
}

InputState inputState() {
    static const InputState m[] = { I_IDLE, I_CONNECTING, I_READY, I_FAILED };
    return m[kindState(1, nullptr)];
}
const char* inputName() {
    static std::string n;
    kindState(1, &n);
    return n.c_str();
}
bool inputConnect(const Dev& d) { return startConnect(1, d.addr, d.name); }
void inputDisconnect() { disconnectKind(1); }
// Of the device connectedTo(true, ...) asked about last.
const InputInfo* inputInfo() {
    static InputInfo ii;
    use();
    std::lock_guard<std::mutex> lk(s_mx);
    const BDev* d = s_haveQ[1] ? findAddr(s_lastQ[1]) : nullptr;
    if (!d || !d->connected) return nullptr;
    memset(&ii, 0, sizeof(ii));
    const char* kind = d->icon == "input-keyboard" ? "keyboard" : d->icon == "input-mouse" ? "mouse" :
                       d->icon == "input-gaming" ? "gamepad" : d->icon == "input-tablet" ? "tablet" : "";
    snprintf(ii.kind, sizeof(ii.kind), "%s", kind);
    ii.battery = (int8_t)d->battery;
    snprintf(ii.model, sizeof(ii.model), "%s", d->modalias.c_str());   // "usb:v054Cp09CCd0100"
    return &ii;
}
bool audioInfo(AudioInfo&) { return false; }   // the codec is the audio server's business
bool inputRemembered(uint8_t* addr, char* name, int cap) {
    Known kn;
    if (knownKind(1, &kn, 1) != 1) return false;
    memcpy(addr, kn.addr, 6);
    snprintf(name, cap, "%s", kn.name);
    return true;
}
void bootTick() {}              // the desktop reconnects its devices itself
bool streaming() { return false; }
void pump() { flushLog(); }     // once per frame: no bus traffic, the poller is not woken
const char* stateStr() {
    if (!use()) return "off (no D-Bus system bus)";
    std::lock_guard<std::mutex> lk(s_mx);
    if (s_adapter.empty()) return "off (no adapter in BlueZ)";
    return s_powered ? "up (the PC's, BlueZ)" : "off (the PC's adapter is off)";
}
// ── Tape in: the phone plays to the PC ────────────────────────────────────────────
bool tapeListen(bool on) {
    if (!on) {
        const bool was = s_tapeOn.exchange(false);
        s_tapePair = false;
        s_edgeAttach = false;
        capClose();
        if (was) disconnectKind(2);   // as on the board: not listening, no phone
        return true;
    }
    if (!use()) { say("No D-Bus system bus: Bluetooth is not available."); return false; }
    std::string adapter;
    bool powered;
    {
        std::lock_guard<std::mutex> lk(s_mx);
        adapter = s_adapter;
        powered = s_powered;
    }
    if (adapter.empty()) { say("No Bluetooth adapter (is bluetoothd running?)."); return false; }
    if (!powered) {
        std::string err;
        std::lock_guard<std::mutex> q(s_qmx);
        if (!setBool(s_q, adapter, kAdapter, "Powered", true, &err)) {
            say("The PC's Bluetooth is off and did not switch on:");
            say(errText(err).c_str());
            return false;
        }
    }
    s_tapeOn = true;
    s_cv.notify_all();
    return true;
}
void tapePairing(bool on) {
    if (!on) { s_tapePair = false; return; }
    s_tapePair = true;
    if (!s_pairAlive.exchange(true)) std::thread(pairingMain).detach();
}
bool tapeConnect(const uint8_t* addr, const char* name) {
    if (!tapeListen(true)) return false;
    return startConnect(2, addr, name);
}
bool tapeConnecting() {
    std::lock_guard<std::mutex> lk(s_mx);
    return s_conn[2].active;
}
bool tapeConnectedTo(const uint8_t* addr) {
    use();
    if (!s_tapeOn) return false;
    std::lock_guard<std::mutex> lk(s_mx);
    const BDev* d = findAddr(addr);
    return d && d->connected && d->source;
}
int  tapeKnown(Known* out, int max) { return knownKind(2, out, max); }
uint8_t tapePeakPct() { return s_capOpen ? (uint8_t)s_capPeak.load() : 0; }
// Streaming = the phone's sound is being recorded and its transport runs (BlueZ says
// so; when it shows no transport, a signal in the last 5 s stands in for it).
TapeState tapeState() {
    if (!s_tapeOn) return T_OFF;
    use();
    std::lock_guard<std::mutex> lk(s_mx);
    const BDev* d = tapePhone();
    if (!d) return T_LISTEN;
    if (!s_capOpen) return T_CONNECTED;
    const bool run = d->hasTransport ? d->playing : nowMs() - s_signalMs.load() < 5000;
    return run ? T_STREAMING : T_CONNECTED;
}
const char* tapeName() {
    static std::string n;
    std::lock_guard<std::mutex> lk(s_mx);
    if (const BDev* d = tapePhone()) n = d->name;
    else if (!s_conn[2].name.empty()) n = s_conn[2].name;
    return n.c_str();
}
// The codec is the audio server's: only the rate and the level are known (bitpool 0).
bool tapeInfo(TapeInfo& t) {
    if (!s_capOpen) return false;
    memset(&t, 0, sizeof(t));
    t.fs = TAPE_FS;
    t.peakPct = tapePeakPct();
    return true;
}
void tapeEdgeAttach(bool on) {
    if (on) s_ringR.store(s_ringW.load());   // what was heard before the deck started is not tape
    s_edgeAttach = on;
}
int  tapeEdgesAvail() { return (int)(s_ringW.load(std::memory_order_acquire) - s_ringR.load(std::memory_order_relaxed)); }
bool tapeEdgePop(uint32_t& e) {
    const uint32_t r = s_ringR.load(std::memory_order_relaxed);
    if (r == s_ringW.load(std::memory_order_acquire)) return false;
    e = s_ring[r % RING];
    s_ringR.store(r + 1, std::memory_order_release);
    return true;
}
uint32_t tapeSampleClockQ8() { return s_capClock.load(std::memory_order_acquire) << 8; }
int  tapeSampleRate() { return s_capOpen ? TAPE_FS : 0; }
uint32_t tapeEdgeDrops() { return s_edgeDrops; }
}

#else   // no BlueZ: nothing there

namespace BtHost {
void setLog(LogCb) {}
bool scanBegin(int, bool) { return false; }
bool scanBusy() { return false; }
void scanStop() {}
int  found() { return 0; }
int  devCount() { return 0; }
const Dev* dev(int) { return nullptr; }
bool isAudio(const Dev&) { return false; }
bool isHid(const Dev&) { return false; }
int  known(bool, Known*, int) { return 0; }
bool isKnown(bool, const uint8_t*) { return false; }
bool connectedTo(bool, const uint8_t*) { return false; }
AudioState audioState() { return A_IDLE; }
const char* audioName() { return ""; }
bool audioConnect(const uint8_t*, const char*) { return false; }
void audioDisconnect() {}
bool remembered(uint8_t*, char*, int) { return false; }
void forget(const uint8_t*) {}
InputState inputState() { return I_IDLE; }
const char* inputName() { return ""; }
bool inputConnect(const Dev&) { return false; }
void inputDisconnect() {}
const InputInfo* inputInfo() { return nullptr; }
bool audioInfo(AudioInfo&) { return false; }
bool inputRemembered(uint8_t*, char*, int) { return false; }
void bootTick() {}
bool streaming() { return false; }
void pump() {}
const char* stateStr() { return "off (no radio on the host)"; }
// Tape in (A2DP sink): no radio, never listening.
bool tapeListen(bool) { return false; }
void tapePairing(bool) {}
bool tapeConnect(const uint8_t*, const char*) { return false; }
bool tapeConnecting() { return false; }
bool tapeConnectedTo(const uint8_t*) { return false; }
int  tapeKnown(Known*, int) { return 0; }
uint8_t tapePeakPct() { return 0; }
TapeState tapeState() { return T_OFF; }
const char* tapeName() { return ""; }
bool tapeInfo(TapeInfo&) { return false; }
void tapeEdgeAttach(bool) {}
int  tapeEdgesAvail() { return 0; }
bool tapeEdgePop(uint32_t&) { return false; }
uint32_t tapeSampleClockQ8() { return 0; }
int  tapeSampleRate() { return 0; }
uint32_t tapeEdgeDrops() { return 0; }
}

#endif  // HOST_BLUEZ
