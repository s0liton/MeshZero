// SPDX-License-Identifier: GPL-3.0-only
#include "daemon/bleradio.h"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <deque>

#include <poll.h>

#include "common/util.h"

#if MESHZERO_BLUETOOTH
#include <systemd/sd-bus.h>
#endif

namespace mz {

const char* ble_radio_state_name(BleRadio::State state)
{
    switch (state) {
        case BleRadio::State::Off:
            return "off";
        case BleRadio::State::Searching:
            return "searching";
        case BleRadio::State::Connecting:
            return "connecting";
        case BleRadio::State::Pairing:
            return "pairing";
        case BleRadio::State::NeedsCode:
            return "code";
        case BleRadio::State::Ready:
            return "ready";
        case BleRadio::State::Stopped:
            return "stopped";
    }
    return "off";
}

#if MESHZERO_BLUETOOTH

namespace {

// The service every Meshtastic radio with Bluetooth offers
// (BluetoothCommon.h in the firmware).
constexpr char kServiceUuid[]   = "6ba1b218-15a8-461f-9fa8-5dcae273eafd";
constexpr char kToRadioUuid[]   = "f75c76d2-129e-4dad-a1dd-7866124401e7";
constexpr char kFromRadioUuid[] = "2c55e69e-4993-11ed-b878-0242ac120002";
constexpr char kFromNumUuid[]   = "ed9da18c-a800-4f66-a670-aa7547e34453";

constexpr char kAgentPath[] = "/org/meshzero/radioagent";
constexpr char kBluez[]     = "org.bluez";
constexpr char kDevice[]    = "org.bluez.Device1";
constexpr char kChar[]      = "org.bluez.GattCharacteristic1";

// While there is no link, the Bluetooth daemon is asked this often what it
// knows; less often once the radio has been away for a while.
constexpr uint64_t kLookEveryMs  = 1000;
constexpr uint64_t kLookSlowMs   = 5000;
constexpr uint64_t kLookSlowAfterMs = 60000;
constexpr uint64_t kRetryMs      = 5000;
// A link that stopped working is taken up again after this long, and longer
// each time it fails without anything having come through.
constexpr uint64_t kAgainMs    = 2000;
constexpr uint64_t kAgainMaxMs = 60000;
// After this many tries in a row at which the radio let nothing through, or
// at which pairing failed, it is left alone until it is picked again.
constexpr int kMaxFailures = 3;
// A read with nothing announced, in case an announcement was missed; more
// often when the radio could not be asked to announce.
constexpr uint64_t kDrainEveryMs   = 5000;
constexpr uint64_t kDrainUntoldMs  = 1000;
// Connecting waits for the radio to be heard; pairing for a code to be typed.
constexpr uint64_t kConnectTimeoutUs = 45ull * 1000 * 1000;
constexpr uint64_t kPairTimeoutUs    = 150ull * 1000 * 1000;
constexpr size_t kMaxQueued          = 256;

bool variant_is(sd_bus_message* m, const char* contents)
{
    char type            = 0;
    const char* inside   = nullptr;
    return sd_bus_message_peek_type(m, &type, &inside) > 0 && type == 'v' && inside && strcmp(inside, contents) == 0;
}

bool read_string(sd_bus_message* m, std::string& out)
{
    const char* text = nullptr;
    if (!variant_is(m, "s") || sd_bus_message_read(m, "v", "s", &text) < 0) return false;
    out = text;
    return true;
}

bool read_bool(sd_bus_message* m, bool& out)
{
    int flag = 0;
    if (!variant_is(m, "b") || sd_bus_message_read(m, "v", "b", &flag) < 0) return false;
    out = flag != 0;
    return true;
}

bool read_int16(sd_bus_message* m, int& out)
{
    int16_t value = 0;
    if (!variant_is(m, "n") || sd_bus_message_read(m, "v", "n", &value) < 0) return false;
    out = value;
    return true;
}

// Whether a list of service names has the Meshtastic one.
bool read_has_service(sd_bus_message* m, bool& out)
{
    if (!variant_is(m, "as")) return false;
    if (sd_bus_message_enter_container(m, 'v', "as") < 0 || sd_bus_message_enter_container(m, 'a', "s") < 0) return false;
    const char* uuid = nullptr;
    while (sd_bus_message_read(m, "s", &uuid) > 0) {
        if (strcasecmp(uuid, kServiceUuid) == 0) out = true;
    }
    sd_bus_message_exit_container(m);
    sd_bus_message_exit_container(m);
    return true;
}

// Walks a dictionary of properties. `each` is given the name with the message
// at the value, and says whether it read the value.
template <class F>
int each_property(sd_bus_message* m, F each)
{
    int r = sd_bus_message_enter_container(m, 'a', "{sv}");
    if (r < 0) return r;
    while ((r = sd_bus_message_enter_container(m, 'e', "sv")) > 0) {
        const char* key = nullptr;
        if ((r = sd_bus_message_read(m, "s", &key)) < 0) return r;
        if (!each(key) && (r = sd_bus_message_skip(m, "v")) < 0) return r;
        if ((r = sd_bus_message_exit_container(m)) < 0) return r;
    }
    if (r < 0) return r;
    return sd_bus_message_exit_container(m);
}

std::string upper(std::string text)
{
    for (char& c : text) {
        if (c >= 'a' && c <= 'z') c = static_cast<char>(c - 'a' + 'A');
    }
    return text;
}

bool error_is(const sd_bus_error* e, const char* name)
{
    return e && e->name && strcmp(e->name, name) == 0;
}

}  // namespace

struct BleRadio::Impl {
    sd_bus* bus = nullptr;
    std::string adapter;
    Handlers h;

    std::string address;  // the radio asked for
    bool wanted   = false;
    bool scanning = false;
    bool held     = false;  // pairing was called off here: wait to be asked again
    State state   = State::Off;
    std::string why;
    std::string name;
    std::vector<Found> found;

    // What the Bluetooth daemon last said about the radio.
    std::string path;
    bool known     = false;
    bool connected = false;
    bool paired    = false;
    bool resolved  = false;  // its services have been read
    std::string to_radio, from_radio, from_num;

    bool looking       = false;  // asked what it knows, not answered yet
    uint64_t look_ms   = 0;      // when to ask next
    uint64_t since_ms  = 0;      // since when a link is being worked on
    sd_bus_slot* busy  = nullptr;  // connecting or pairing, not answered yet
    bool pairing_call  = false;  // ... and which of the two
    uint64_t retry_ms  = 0;      // earliest next try at anything
    int io_failures    = 0;      // links in a row that let nothing through
    int pair_failures  = 0;      // pairings in a row that failed
    bool told          = true;   // the radio announces what there is to read
    bool discovering   = false;
    bool discovery_busy = false;

    // The radio's request for a code, kept until it is answered.
    sd_bus_message* code_request = nullptr;
    bool code_is_text            = false;

    std::deque<std::string> out;
    sd_bus_slot* write_slot = nullptr;
    sd_bus_slot* read_slot  = nullptr;
    bool read_again         = false;  // more was announced while a read was on its way
    uint64_t drain_ms       = 0;

    void changed()
    {
        if (h.on_change) h.on_change();
    }
    void set_state(State next)
    {
        if (next == state) return;
        state = next;
        changed();
    }
    void set_why(const std::string& text)
    {
        if (text == why) return;
        why = text;
        changed();
    }

    int call(const std::string& object, const char* iface, const char* member, sd_bus_message_handler_t reply,
             uint64_t timeout_us = 0, sd_bus_slot** slot = nullptr)
    {
        sd_bus_message* m = nullptr;
        int r             = sd_bus_message_new_method_call(bus, &m, kBluez, object.c_str(), iface, member);
        if (r >= 0) r = sd_bus_call_async(bus, slot, m, reply, this, timeout_us);
        sd_bus_message_unref(m);
        return r;
    }

    // What the Bluetooth daemon calls a device, known or not.
    std::string device_path(const std::string& of) const
    {
        std::string p = adapter + "/dev_" + of;
        for (size_t i = adapter.size(); i < p.size(); ++i) {
            if (p[i] == ':') p[i] = '_';
        }
        return p;
    }

    // Ends the link on the Bluetooth daemon's side, a connection or pairing
    // still on its way included: a radio left connected here cannot be
    // reached by anything else.
    void hang_up()
    {
        if (!bus || path.empty()) {
            busy = sd_bus_slot_unref(busy);
            return;
        }
        if (busy && pairing_call) call(path, kDevice, "CancelPairing", on_ignored_reply);
        if (busy || connected) call(path, kDevice, "Disconnect", on_ignored_reply);
        // Its answer is of no interest any more.
        busy = sd_bus_slot_unref(busy);
    }

    void drop_code_request(bool reply)
    {
        if (!code_request) return;
        if (reply) sd_bus_reply_method_errorf(code_request, "org.bluez.Error.Canceled", "Called off");
        sd_bus_message_unref(code_request);
        code_request = nullptr;
    }

    // Forgets everything about the link itself, not which radio it is to.
    void clear_link()
    {
        connected = resolved = false;
        to_radio.clear();
        from_radio.clear();
        from_num.clear();
        out.clear();
        // Answers still on their way are for a link that is no more.
        write_slot = sd_bus_slot_unref(write_slot);
        read_slot  = sd_bus_slot_unref(read_slot);
        read_again = false;
    }

    // The link went away, or stopped working: it is ended for good measure
    // and taken up again after a while.
    void lost(const std::string& reason)
    {
        const uint64_t now = now_ms();
        hang_up();
        clear_link();
        drop_code_request(true);
        // A link that keeps coming up and letting nothing through is one the
        // radio does not accept, as after it was reset and forgot this device.
        if (state == State::Ready && ++io_failures >= kMaxFailures) {
            stop_trying(reason.empty() ? "the radio lets nothing through" : reason + ". If the radio was reset, forget it here and pair again");
            return;
        }
        retry_ms = now + std::min<uint64_t>(kAgainMs << std::min(io_failures, 8), kAgainMaxMs);
        look_ms  = retry_ms;
        since_ms = now;
        why      = reason;
        state    = wanted && !address.empty() ? State::Connecting : State::Off;
        changed();
    }

    // Lets the radio go: nobody needs it, or another one was picked.
    void release()
    {
        hang_up();
        clear_link();
        drop_code_request(true);
        why.clear();
        set_state(State::Off);
    }

    // Gives up until the radio is picked again, and says why.
    void stop_trying(const std::string& reason)
    {
        held = true;
        hang_up();
        clear_link();
        drop_code_request(true);
        why   = reason;
        state = State::Stopped;
        changed();
        apply_discovery();
    }

    // ---- looking for radios ------------------------------------------
    void apply_discovery()
    {
        if (!bus || discovery_busy) return;
        // For the radio asked for, only until it has been seen: looking and
        // connecting at once do not go well together on small adapters.
        const bool want = scanning || (wanted && !address.empty() && !known && !held);
        if (want == discovering) return;
        discovery_busy = true;
        if (!want) {
            if (call(adapter, "org.bluez.Adapter1", "StopDiscovery", on_discovery_stopped) < 0) discovery_busy = false;
            return;
        }
        // A powered-off adapter refuses everything else.
        sd_bus_call_method_async(bus, nullptr, kBluez, adapter.c_str(), "org.freedesktop.DBus.Properties", "Set",
                                 on_ignored_reply, this, "ssv", "org.bluez.Adapter1", "Powered", "b", 1);
        sd_bus_call_method_async(bus, nullptr, kBluez, adapter.c_str(), "org.bluez.Adapter1", "SetDiscoveryFilter",
                                 on_ignored_reply, this, "a{sv}", 2, "UUIDs", "as", 1, kServiceUuid, "Transport", "s",
                                 "le");
        if (call(adapter, "org.bluez.Adapter1", "StartDiscovery", on_discovery_started) < 0) discovery_busy = false;
    }
    static int on_discovery_started(sd_bus_message* m, void* ud, sd_bus_error*)
    {
        Impl* self           = static_cast<Impl*>(ud);
        self->discovery_busy = false;
        const sd_bus_error* e = sd_bus_message_get_error(m);
        // Somebody else on this connection's behalf already has it going.
        self->discovering = !e || error_is(e, "org.bluez.Error.InProgress");
        if (!self->discovering && (self->scanning || self->state == State::Searching)) {
            self->set_why(std::string("cannot look for radios: ") + (e->message ? e->message : "unknown error"));
        }
        // What is wanted may have changed while the answer was on its way.
        if (self->discovering) self->apply_discovery();
        return 0;
    }
    static int on_discovery_stopped(sd_bus_message*, void* ud, sd_bus_error*)
    {
        Impl* self           = static_cast<Impl*>(ud);
        self->discovery_busy = false;
        self->discovering    = false;
        self->apply_discovery();
        return 0;
    }

    void look()
    {
        const uint64_t now = now_ms();
        looking = true;
        look_ms = now + (scanning || now - since_ms < kLookSlowAfterMs ? kLookEveryMs : kLookSlowMs);
        if (call("/", "org.freedesktop.DBus.ObjectManager", "GetManagedObjects", on_objects) < 0) looking = false;
    }

    // Everything the Bluetooth daemon knows, as a{oa{sa{sv}}}: the radio asked
    // for, the Meshtastic radios around, and the radio's characteristics.
    static int on_objects(sd_bus_message* m, void* ud, sd_bus_error*)
    {
        Impl* self    = static_cast<Impl*>(ud);
        self->looking = false;
        if (sd_bus_message_is_method_error(m, nullptr)) {
            self->set_why("the system's Bluetooth service is not answering");
            return 0;
        }
        struct Seen {
            std::string path, uuid;
        };
        std::vector<Seen> chars;
        std::vector<Found> list;
        bool known = false, connected = false, paired = false, resolved = false;
        std::string radio_path, radio_name;

        if (sd_bus_message_enter_container(m, 'a', "{oa{sa{sv}}}") < 0) return 0;
        while (sd_bus_message_enter_container(m, 'e', "oa{sa{sv}}") > 0) {
            const char* object = nullptr;
            if (sd_bus_message_read(m, "o", &object) < 0) return 0;
            if (sd_bus_message_enter_container(m, 'a', "{sa{sv}}") < 0) return 0;
            while (sd_bus_message_enter_container(m, 'e', "sa{sv}") > 0) {
                const char* iface = nullptr;
                if (sd_bus_message_read(m, "s", &iface) < 0) return 0;
                if (strcmp(iface, kDevice) == 0) {
                    Found f;
                    bool meshtastic = false, is_connected = false, is_resolved = false;
                    const int r = each_property(m, [&](const char* key) {
                        if (strcmp(key, "Address") == 0) return read_string(m, f.address);
                        if (strcmp(key, "Alias") == 0) return read_string(m, f.name);
                        if (strcmp(key, "Paired") == 0) return read_bool(m, f.paired);
                        if (strcmp(key, "Connected") == 0) return read_bool(m, is_connected);
                        if (strcmp(key, "ServicesResolved") == 0) return read_bool(m, is_resolved);
                        if (strcmp(key, "UUIDs") == 0) return read_has_service(m, meshtastic);
                        if (strcmp(key, "RSSI") == 0) return f.heard = read_int16(m, f.rssi);
                        return false;
                    });
                    if (r < 0) return 0;
                    f.address = upper(f.address);
                    if (!self->address.empty() && f.address == self->address) {
                        known      = true;
                        connected  = is_connected;
                        paired     = f.paired;
                        resolved   = is_resolved;
                        radio_path = object;
                        radio_name = f.name;
                    }
                    if (meshtastic) list.push_back(std::move(f));
                } else if (strcmp(iface, kChar) == 0) {
                    Seen c;
                    c.path      = object;
                    const int r = each_property(m, [&](const char* key) {
                        return strcmp(key, "UUID") == 0 && read_string(m, c.uuid);
                    });
                    if (r < 0) return 0;
                    chars.push_back(std::move(c));
                } else if (sd_bus_message_skip(m, "a{sv}") < 0) {
                    return 0;
                }
                if (sd_bus_message_exit_container(m) < 0) return 0;
            }
            if (sd_bus_message_exit_container(m) < 0 || sd_bus_message_exit_container(m) < 0) return 0;
        }

        bool news = false;
        if (self->scanning) {
            news = list.size() != self->found.size();
            for (size_t i = 0; !news && i < list.size(); ++i) {
                const Found &a = list[i], &b = self->found[i];
                news = a.address != b.address || a.name != b.name || a.paired != b.paired || a.heard != b.heard ||
                       abs(a.rssi - b.rssi) > 5;
            }
            if (news) self->found = std::move(list);
        }
        if (!radio_name.empty() && radio_name != self->name) {
            self->name = radio_name;
            news       = true;
        }
        // Ready is left by being told so, not by what is listed here.
        if (self->state != State::Ready) {
            self->known     = known;
            self->connected = connected;
            self->paired    = paired;
            self->resolved  = resolved;
            self->path      = radio_path;
            self->to_radio.clear();
            self->from_radio.clear();
            self->from_num.clear();
            const std::string under = radio_path + "/";
            for (const Seen& c : chars) {
                if (!known || c.path.compare(0, under.size(), under) != 0) continue;
                if (strcasecmp(c.uuid.c_str(), kToRadioUuid) == 0) self->to_radio = c.path;
                if (strcasecmp(c.uuid.c_str(), kFromRadioUuid) == 0) self->from_radio = c.path;
                if (strcasecmp(c.uuid.c_str(), kFromNumUuid) == 0) self->from_num = c.path;
            }
        }
        if (news) self->changed();
        self->step();
        return 0;
    }

    // ---- getting to a working link -----------------------------------
    void step()
    {
        if (!bus) return;
        if (!wanted || address.empty()) {
            // After giving up the radio was let go already, and why still counts.
            if (!held && (state != State::Off || connected || busy)) release();
            apply_discovery();
            return;
        }
        apply_discovery();
        if (state == State::Ready || busy || held) return;
        // A code is being typed: what the Bluetooth daemon lists may still
        // say the link is not quite up, but taking the state back to
        // connecting would close the question while it is still open. If
        // the link really ends, lost() calls the pairing off.
        if (code_request) return;
        if (!known) {
            set_state(State::Searching);
            return;
        }
        const uint64_t now = now_ms();
        if (!connected) {
            set_state(State::Connecting);
            // Not while still looking around, unless that was asked for.
            if (now < retry_ms || (!scanning && (discovering || discovery_busy))) return;
            pairing_call = false;
            if (call(path, kDevice, "Connect", on_connected, kConnectTimeoutUs, &busy) < 0) busy = nullptr;
            return;
        }
        if (!paired) {
            if (now < retry_ms) return;
            set_state(State::Pairing);
            pairing_call = true;
            if (call(path, kDevice, "Pair", on_paired, kPairTimeoutUs, &busy) < 0) busy = nullptr;
            return;
        }
        if (!resolved) {
            set_state(State::Connecting);
            return;
        }
        if (to_radio.empty() || from_radio.empty() || from_num.empty()) {
            set_state(State::Connecting);
            set_why("it does not offer the Meshtastic service");
            return;
        }
        // A link that just failed is given a moment before it is used again.
        if (now < retry_ms) {
            set_state(State::Connecting);
            return;
        }
        told = true;
        call(from_num, kChar, "StartNotify", on_notify_started);
        why.clear();
        pair_failures = 0;
        drain_ms      = now + kDrainEveryMs;
        set_state(State::Ready);
    }

    static int on_connected(sd_bus_message* m, void* ud, sd_bus_error*)
    {
        Impl* self = static_cast<Impl*>(ud);
        self->busy = sd_bus_slot_unref(self->busy);
        const sd_bus_error* e = sd_bus_message_get_error(m);
        self->look_ms = 0;
        if (!e || error_is(e, "org.bluez.Error.AlreadyConnected")) return 0;
        // The radio's entry was just removed, as when it was forgotten and
        // picked again: it is looked for afresh, at once.
        if (error_is(e, "org.freedesktop.DBus.Error.UnknownMethod") ||
            error_is(e, "org.freedesktop.DBus.Error.UnknownObject")) {
            self->known = false;
            self->path.clear();
            self->retry_ms = 0;
            self->look_ms  = 0;
            return 0;
        }
        // The Bluetooth daemon connecting by itself at the same moment is no
        // failure; it only has to be left to it for a moment.
        if (error_is(e, "org.bluez.Error.InProgress")) {
            self->retry_ms = now_ms() + kAgainMs;
        } else {
            self->retry_ms = now_ms() + kRetryMs;
            self->set_why(std::string("cannot connect: ") + (e->message && e->message[0] ? e->message : "no answer"));
        }
        self->look_ms = self->retry_ms;
        return 0;
    }

    static int on_paired(sd_bus_message* m, void* ud, sd_bus_error*)
    {
        Impl* self = static_cast<Impl*>(ud);
        self->busy = sd_bus_slot_unref(self->busy);
        const sd_bus_error* e = sd_bus_message_get_error(m);
        // The radio asked for it first: that pairing is the one to wait for,
        // and the code it asked for is still to be typed.
        if (e && error_is(e, "org.bluez.Error.InProgress")) {
            self->retry_ms = now_ms() + kRetryMs;
            return 0;
        }
        self->drop_code_request(false);
        self->retry_ms = now_ms() + kRetryMs;
        self->look_ms  = 0;
        if (!e || error_is(e, "org.bluez.Error.AlreadyExists")) {
            self->retry_ms = 0;
            if (self->state == State::NeedsCode) self->set_state(State::Pairing);
            return 0;
        }
        std::string reason;
        if (error_is(e, "org.bluez.Error.AuthenticationFailed")) {
            reason = "the code was not accepted";
        } else if (error_is(e, "org.bluez.Error.AuthenticationCanceled")) {
            reason = "pairing was called off";
        } else if (error_is(e, "org.bluez.Error.AuthenticationTimeout")) {
            reason = "the code was not typed in time";
        } else {
            reason = std::string("cannot pair: ") + (e->message && e->message[0] ? e->message : "no answer");
        }
        // Not for ever: each try makes a radio with a screen show a new code.
        if (++self->pair_failures >= kMaxFailures) {
            self->pair_failures = 0;
            self->stop_trying(reason);
            return 0;
        }
        self->why   = reason;
        self->state = State::Connecting;
        self->changed();
        return 0;
    }

    static int on_notify_started(sd_bus_message* m, void* ud, sd_bus_error*)
    {
        Impl* self = static_cast<Impl*>(ud);
        // Without announcements, what the radio has is asked for more often.
        if (sd_bus_message_is_method_error(m, nullptr)) self->told = false;
        return 0;
    }

    // ---- pairing: what the Bluetooth daemon asks of us ----------------
    // Only the radio that was picked, and only while a link to it is being
    // made: this agent answers for every pairing nobody else answers for. The
    // radio may ask to pair before this side does.
    bool pairing_with(const char* device) const
    {
        const bool making = state == State::Connecting || state == State::Pairing || state == State::NeedsCode;
        return making && wanted && !held && device && !path.empty() && path == device;
    }
    static int on_request_code(sd_bus_message* m, void* ud, sd_bus_error* error)
    {
        Impl* self         = static_cast<Impl*>(ud);
        const char* device = nullptr;
        const int r        = sd_bus_message_read(m, "o", &device);
        if (r < 0) return r;
        if (!self->pairing_with(device)) return sd_bus_error_set(error, "org.bluez.Error.Rejected", "Not pairing now");
        if (self->code_request) self->set_why("asked for a code again");
        self->drop_code_request(true);
        self->code_request = sd_bus_message_ref(m);
        self->code_is_text = strcmp(sd_bus_message_get_member(m), "RequestPinCode") == 0;
        // Whichever side started it, this is pairing from here on.
        self->state = State::Pairing;
        self->set_state(State::NeedsCode);
        // Answered once the code has been typed.
        return 1;
    }
    // A radio that asks for no code only wants a yes, which picking it was.
    static int on_confirm(sd_bus_message* m, void* ud, sd_bus_error* error)
    {
        Impl* self         = static_cast<Impl*>(ud);
        const char* device = nullptr;
        const int r        = sd_bus_message_read(m, "o", &device);
        if (r < 0) return r;
        if (!self->pairing_with(device)) return sd_bus_error_set(error, "org.bluez.Error.Rejected", "Not pairing now");
        return sd_bus_reply_method_return(m, "");
    }
    static int on_agent_ok(sd_bus_message* m, void*, sd_bus_error*)
    {
        return sd_bus_reply_method_return(m, "");
    }
    static int on_authorize_service(sd_bus_message* m, void* ud, sd_bus_error* error)
    {
        Impl* self         = static_cast<Impl*>(ud);
        const char* device = nullptr;
        const char* uuid   = nullptr;
        const int r        = sd_bus_message_read(m, "os", &device, &uuid);
        if (r < 0) return r;
        if (!device || self->path.empty() || self->path != device) {
            return sd_bus_error_set(error, "org.bluez.Error.Rejected", "Not the radio in use");
        }
        return sd_bus_reply_method_return(m, "");
    }
    static int on_agent_cancel(sd_bus_message* m, void* ud, sd_bus_error*)
    {
        Impl* self = static_cast<Impl*>(ud);
        if (self->code_request) self->set_why("the Bluetooth service called the code off");
        self->drop_code_request(false);
        if (self->state == State::NeedsCode) self->set_state(State::Pairing);
        return sd_bus_reply_method_return(m, "");
    }

    // ---- what the Bluetooth daemon tells us ----------------------------
    static int on_properties_changed(sd_bus_message* m, void* ud, sd_bus_error*)
    {
        Impl* self        = static_cast<Impl*>(ud);
        const char* iface = nullptr;
        const char* path  = sd_bus_message_get_path(m);
        if (!path || sd_bus_message_read(m, "s", &iface) < 0) return 0;
        if (strcmp(iface, kChar) == 0 && self->state == State::Ready && self->from_num == path) {
            bool value = false;
            each_property(m, [&](const char* key) {
                if (strcmp(key, "Value") == 0) value = true;
                return false;
            });
            if (value) self->need_read();
        } else if (strcmp(iface, kDevice) == 0 && !self->path.empty() && self->path == path) {
            bool gone = false;
            each_property(m, [&](const char* key) {
                bool on = true;
                if (strcmp(key, "Connected") != 0 || !read_bool(m, on)) return false;
                gone = !on;
                return true;
            });
            if (gone && self->state == State::Ready) {
                // Out of reach is nobody's fault: nothing is counted against the link.
                self->io_failures = 0;
                self->state       = State::Connecting;
                self->lost("the radio went out of reach");
            } else if (gone && self->code_request) {
                // The code would be for a link that is no more.
                self->drop_code_request(true);
                self->why   = "the link ended while pairing";
                self->state = State::Connecting;
                self->look_ms = 0;
                self->changed();
            } else if (now_ms() >= self->retry_ms) {
                self->look_ms = 0;
            }
        } else if (strcmp(iface, "org.bluez.Adapter1") == 0 && self->adapter == path) {
            // Switched off, or the search was ended for us: it has to be asked for again.
            each_property(m, [&](const char* key) {
                bool on = true;
                if ((strcmp(key, "Discovering") != 0 && strcmp(key, "Powered") != 0) || !read_bool(m, on)) return false;
                if (!on) self->discovering = false;
                return true;
            });
        }
        return 0;
    }
    // The Bluetooth daemon restarted: it has forgotten everything we registered.
    static int on_bluez_owner(sd_bus_message* m, void* ud, sd_bus_error*)
    {
        Impl* self = static_cast<Impl*>(ud);
        const char *name = nullptr, *before = nullptr, *after = nullptr;
        if (sd_bus_message_read(m, "sss", &name, &before, &after) < 0) return 0;
        self->discovering = self->discovery_busy = false;
        self->busy    = sd_bus_slot_unref(self->busy);
        self->looking = false;
        self->known   = false;
        if (after && after[0]) self->register_agent();
        if (self->state != State::Off && self->state != State::Stopped) {
            // Not the radio's doing: nothing is counted against the link.
            self->state = State::Connecting;
            self->lost("the system's Bluetooth service restarted");
        }
        return 0;
    }
    static int on_ignored_reply(sd_bus_message*, void*, sd_bus_error*)
    {
        return 0;
    }

    void register_agent()
    {
        // KeyboardDisplay: this side can type the code a radio shows.
        sd_bus_call_method_async(bus, nullptr, kBluez, "/org/bluez", "org.bluez.AgentManager1", "RegisterAgent",
                                 on_ignored_reply, this, "os", kAgentPath, "KeyboardDisplay");
        if (wanted) request_default_agent();
    }
    // For a pairing the radio asks for by itself, right after connecting,
    // which goes to the default agent and no other. Only while this radio is
    // in use: a mere search must not take it from phones pairing with the cap.
    void request_default_agent()
    {
        sd_bus_call_method_async(bus, nullptr, kBluez, "/org/bluez", "org.bluez.AgentManager1", "RequestDefaultAgent",
                                 on_ignored_reply, this, "o", kAgentPath);
    }

    // ---- the link itself -----------------------------------------------
    void need_read()
    {
        if (read_slot) {
            read_again = true;
        } else {
            start_read();
        }
    }
    void start_read()
    {
        if (state != State::Ready || read_slot) return;
        sd_bus_message* m = nullptr;
        int r             = sd_bus_message_new_method_call(bus, &m, kBluez, from_radio.c_str(), kChar, "ReadValue");
        if (r >= 0) r = sd_bus_message_append(m, "a{sv}", 0);
        if (r >= 0) r = sd_bus_call_async(bus, &read_slot, m, on_read, this, 0);
        sd_bus_message_unref(m);
        if (r < 0) lost("cannot read from the radio");
    }
    static int on_read(sd_bus_message* m, void* ud, sd_bus_error*)
    {
        Impl* self       = static_cast<Impl*>(ud);
        self->read_slot  = sd_bus_slot_unref(self->read_slot);
        const sd_bus_error* e = sd_bus_message_get_error(m);
        if (e) {
            self->lost(std::string("cannot read from the radio: ") + (e->message ? e->message : "no answer"));
            return 0;
        }
        const void* data = nullptr;
        size_t len       = 0;
        if (sd_bus_message_read_array(m, 'y', &data, &len) < 0) len = 0;
        if (len == 0) {
            // That was all of it, unless more was announced meanwhile.
            if (self->read_again) {
                self->read_again = false;
                self->start_read();
            }
            return 0;
        }
        const std::string payload(static_cast<const char*>(data), len);
        self->io_failures = 0;
        if (self->h.on_from_radio) self->h.on_from_radio(payload);
        self->start_read();
        return 0;
    }

    void start_write()
    {
        if (state != State::Ready || write_slot || out.empty()) return;
        const std::string& payload = out.front();
        sd_bus_message* m          = nullptr;
        int r = sd_bus_message_new_method_call(bus, &m, kBluez, to_radio.c_str(), kChar, "WriteValue");
        if (r >= 0) r = sd_bus_message_append_array(m, 'y', payload.data(), payload.size());
        // "request": the radio confirms each message, so none is lost unnoticed.
        if (r >= 0) r = sd_bus_message_append(m, "a{sv}", 1, "type", "s", "request");
        if (r >= 0) r = sd_bus_call_async(bus, &write_slot, m, on_written, this, 0);
        sd_bus_message_unref(m);
        if (r < 0) lost("cannot write to the radio");
    }
    static int on_written(sd_bus_message* m, void* ud, sd_bus_error*)
    {
        Impl* self       = static_cast<Impl*>(ud);
        self->write_slot = sd_bus_slot_unref(self->write_slot);
        const sd_bus_error* e = sd_bus_message_get_error(m);
        if (e) {
            self->lost(std::string("cannot write to the radio: ") + (e->message ? e->message : "no answer"));
            return 0;
        }
        if (!self->out.empty()) self->out.pop_front();
        self->start_write();
        // The answer to what was written is often ready before it is announced.
        self->need_read();
        return 0;
    }

    static const sd_bus_vtable* agent_vtable();
};

const sd_bus_vtable* BleRadio::Impl::agent_vtable()
{
    static const sd_bus_vtable table[] = {
        SD_BUS_VTABLE_START(0),
        SD_BUS_METHOD("Release", "", "", on_agent_cancel, SD_BUS_VTABLE_UNPRIVILEGED),
        SD_BUS_METHOD("RequestPinCode", "o", "s", on_request_code, SD_BUS_VTABLE_UNPRIVILEGED),
        SD_BUS_METHOD("RequestPasskey", "o", "u", on_request_code, SD_BUS_VTABLE_UNPRIVILEGED),
        SD_BUS_METHOD("DisplayPinCode", "os", "", on_agent_ok, SD_BUS_VTABLE_UNPRIVILEGED),
        SD_BUS_METHOD("DisplayPasskey", "ouq", "", on_agent_ok, SD_BUS_VTABLE_UNPRIVILEGED),
        SD_BUS_METHOD("RequestConfirmation", "ou", "", on_confirm, SD_BUS_VTABLE_UNPRIVILEGED),
        SD_BUS_METHOD("RequestAuthorization", "o", "", on_confirm, SD_BUS_VTABLE_UNPRIVILEGED),
        SD_BUS_METHOD("AuthorizeService", "os", "", on_authorize_service, SD_BUS_VTABLE_UNPRIVILEGED),
        SD_BUS_METHOD("Cancel", "", "", on_agent_cancel, SD_BUS_VTABLE_UNPRIVILEGED),
        SD_BUS_VTABLE_END,
    };
    return table;
}

BleRadio::BleRadio() : impl_(std::make_unique<Impl>()) {}
BleRadio::~BleRadio()
{
    stop();
}

bool BleRadio::supported()
{
    return true;
}

bool BleRadio::start(Handlers handlers)
{
    stop();
    Impl& s = *impl_;
    s.h     = std::move(handlers);
    s.why.clear();
    const char* adapter = getenv("MESHZERO_BT_ADAPTER");
    s.adapter           = adapter && adapter[0] ? adapter : "/org/bluez/hci0";
    // MESHZERO_BT_BUS=user: the user's bus, where a test can play the
    // Bluetooth daemon's part.
    const char* which = getenv("MESHZERO_BT_BUS");
    int r = which && strcmp(which, "user") == 0 ? sd_bus_open_user(&s.bus) : sd_bus_open_system(&s.bus);
    if (r < 0) {
        s.why = std::string("cannot reach the system bus: ") + strerror(-r);
        s.bus = nullptr;
        return false;
    }
    r = sd_bus_add_object_vtable(s.bus, nullptr, kAgentPath, "org.bluez.Agent1", Impl::agent_vtable(), &s);
    if (r >= 0) {
        r = sd_bus_match_signal(s.bus, nullptr, kBluez, nullptr, "org.freedesktop.DBus.Properties", "PropertiesChanged",
                                Impl::on_properties_changed, &s);
    }
    if (r >= 0) {
        r = sd_bus_add_match(s.bus, nullptr,
                             "type='signal',sender='org.freedesktop.DBus',interface='org.freedesktop.DBus',"
                             "member='NameOwnerChanged',arg0='org.bluez'",
                             Impl::on_bluez_owner, &s);
    }
    if (r < 0) {
        s.why = std::string("cannot set up Bluetooth: ") + strerror(-r);
        stop();
        return false;
    }
    s.register_agent();
    s.look_ms = 0;
    return true;
}

void BleRadio::stop()
{
    Impl& s = *impl_;
    if (!s.bus) return;
    s.hang_up();
    s.clear_link();
    s.drop_code_request(true);
    // Closing the connection ends the search and takes the pairing agent with it.
    sd_bus_flush_close_unref(s.bus);
    s.bus         = nullptr;
    s.discovering = s.discovery_busy = false;
    s.looking     = false;
    s.known       = false;
    s.found.clear();
    s.state = State::Off;
}

bool BleRadio::running() const
{
    return impl_->bus != nullptr;
}

void BleRadio::set_radio(const std::string& address)
{
    Impl& s                = *impl_;
    const std::string next = upper(address);
    // Picking the same radio again is asking for another try.
    s.retry_ms      = 0;
    s.look_ms       = 0;
    s.since_ms      = now_ms();
    s.io_failures   = 0;
    s.pair_failures = 0;
    if (next == s.address) {
        if (s.held) {
            s.held = false;
            s.why.clear();
            s.set_state(State::Off);
            if (s.bus) s.step();
        }
        return;
    }
    s.held = false;
    if (s.bus) s.release();
    s.address = next;
    s.known   = false;
    s.path.clear();
    s.name.clear();
    if (s.bus) s.step();
}

const std::string& BleRadio::radio() const
{
    return impl_->address;
}

void BleRadio::set_wanted(bool wanted)
{
    Impl& s = *impl_;
    if (wanted == s.wanted) return;
    s.wanted   = wanted;
    s.look_ms  = 0;
    s.since_ms = now_ms();
    // Somebody needing the radio again is a reason for another try.
    if (wanted && s.held) {
        s.held          = false;
        s.io_failures   = 0;
        s.pair_failures = 0;
        s.retry_ms      = 0;
        s.why.clear();
        s.set_state(State::Off);
    }
    if (wanted && s.bus) s.request_default_agent();
    if (s.bus) s.step();
}

void BleRadio::set_scanning(bool on)
{
    Impl& s = *impl_;
    if (on == s.scanning) return;
    s.scanning = on;
    s.look_ms  = 0;
    if (!on) s.found.clear();
    if (s.bus) s.apply_discovery();
    s.changed();
}

bool BleRadio::scanning() const
{
    return impl_->scanning;
}

const std::vector<BleRadio::Found>& BleRadio::found() const
{
    return impl_->found;
}

bool BleRadio::give_code(const std::string& digits)
{
    Impl& s = *impl_;
    if (!s.code_request) return false;
    if (digits.empty()) {
        // Not tried again until the radio is picked once more.
        s.stop_trying("pairing was called off");
        return true;
    }
    // A passkey is six digits at most; an older kind of code may be longer.
    if (digits.find_first_not_of("0123456789") != std::string::npos || digits.size() > (s.code_is_text ? 16u : 6u)) {
        return false;
    }
    if (s.code_is_text) {
        sd_bus_reply_method_return(s.code_request, "s", digits.c_str());
    } else {
        sd_bus_reply_method_return(s.code_request, "u", static_cast<uint32_t>(strtoul(digits.c_str(), nullptr, 10)));
    }
    s.drop_code_request(false);
    s.set_state(State::Pairing);
    return true;
}

void BleRadio::forget()
{
    Impl& s = *impl_;
    if (!s.bus || s.address.empty()) return;
    // Also when the Bluetooth daemon has not been asked about it yet.
    const std::string path = s.path.empty() ? s.device_path(s.address) : s.path;
    s.busy = sd_bus_slot_unref(s.busy);
    sd_bus_call_method_async(s.bus, nullptr, kBluez, s.adapter.c_str(), "org.bluez.Adapter1", "RemoveDevice",
                             Impl::on_ignored_reply, &s, "o", path.c_str());
    s.clear_link();
    s.drop_code_request(true);
    s.known = s.paired = false;
    s.held             = false;
    s.path.clear();
    s.why.clear();
    s.set_state(State::Off);
}

void BleRadio::reconnect(const char* why)
{
    Impl& s = *impl_;
    if (!s.bus || s.state == State::Off || s.state == State::Stopped) return;
    s.connected = true;  // as far as hanging up goes
    s.lost(why);
}

BleRadio::State BleRadio::state() const
{
    return impl_->state;
}

const std::string& BleRadio::why() const
{
    return impl_->why;
}

const std::string& BleRadio::name() const
{
    return impl_->name;
}

void BleRadio::send(const std::string& to_radio)
{
    Impl& s = *impl_;
    if (s.state != State::Ready || s.out.size() >= kMaxQueued) return;
    s.out.push_back(to_radio);
    s.start_write();
}

int BleRadio::fd() const
{
    return impl_->bus ? sd_bus_get_fd(impl_->bus) : -1;
}

short BleRadio::events() const
{
    if (!impl_->bus) return 0;
    const int e = sd_bus_get_events(impl_->bus);
    return e < 0 ? static_cast<short>(POLLIN) : static_cast<short>(e);
}

int BleRadio::timeout_ms() const
{
    if (!impl_->bus) return -1;
    uint64_t until = 0;
    if (sd_bus_get_timeout(impl_->bus, &until) < 0 || until == UINT64_MAX) return -1;
    timespec ts{};
    clock_gettime(CLOCK_MONOTONIC, &ts);
    const uint64_t now = static_cast<uint64_t>(ts.tv_sec) * 1000000ull + static_cast<uint64_t>(ts.tv_nsec) / 1000;
    return until <= now ? 0 : static_cast<int>((until - now) / 1000 + 1);
}

void BleRadio::process()
{
    Impl& s = *impl_;
    if (!s.bus) return;
    for (int guard = 0; guard < 256; ++guard) {
        const int r = sd_bus_process(s.bus, nullptr);
        if (r < 0) {
            // The bus itself is gone; the owner starts over when it next looks.
            const std::string reason = std::string("lost the system bus: ") + strerror(-r);
            stop();
            s.why = reason;
            s.changed();
            return;
        }
        if (r == 0) break;
    }
    const uint64_t now = now_ms();
    const bool linking = s.wanted && !s.address.empty() && s.state != State::Ready && !s.held;
    if ((linking || s.scanning) && !s.looking && now >= s.look_ms) s.look();
    if (s.state == State::Ready && now >= s.drain_ms) {
        s.drain_ms = now + (s.told ? kDrainEveryMs : kDrainUntoldMs);
        s.need_read();
    }
    sd_bus_flush(s.bus);
}

#else  // no Bluetooth in this build

struct BleRadio::Impl {
    std::string why = "this build has no Bluetooth support";
    std::string none;
    std::vector<Found> found;
};

BleRadio::BleRadio() : impl_(std::make_unique<Impl>()) {}
BleRadio::~BleRadio() = default;
bool BleRadio::supported()
{
    return false;
}
bool BleRadio::start(Handlers)
{
    return false;
}
void BleRadio::stop() {}
bool BleRadio::running() const
{
    return false;
}
void BleRadio::set_radio(const std::string&) {}
const std::string& BleRadio::radio() const
{
    return impl_->none;
}
void BleRadio::set_wanted(bool) {}
void BleRadio::set_scanning(bool) {}
bool BleRadio::scanning() const
{
    return false;
}
const std::vector<BleRadio::Found>& BleRadio::found() const
{
    return impl_->found;
}
bool BleRadio::give_code(const std::string&)
{
    return false;
}
void BleRadio::forget() {}
void BleRadio::reconnect(const char*) {}
BleRadio::State BleRadio::state() const
{
    return State::Off;
}
const std::string& BleRadio::why() const
{
    return impl_->why;
}
const std::string& BleRadio::name() const
{
    return impl_->none;
}
void BleRadio::send(const std::string&) {}
int BleRadio::fd() const
{
    return -1;
}
short BleRadio::events() const
{
    return 0;
}
int BleRadio::timeout_ms() const
{
    return -1;
}
void BleRadio::process() {}

#endif

}  // namespace mz
