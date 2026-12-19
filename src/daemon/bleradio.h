// SPDX-License-Identifier: GPL-3.0-only
// A Meshtastic radio with Bluetooth of its own, used in the place of the
// LoRa cap: this device connects to it the way a phone app does, through the
// system's Bluetooth daemon (BlueZ).
//
// The radio takes one ToRadio message at a time and hands out FromRadio
// messages one at a time until an empty one; a counter it notifies of says
// when there is more to read.
#pragma once

#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace mz {

class BleRadio {
public:
    // Searching: not seen yet. NeedsCode: the radio shows a code, or has a
    // fixed one, that has to be typed here before it lets anybody in.
    // Stopped: it did not work out, see why(); picking the radio again is
    // what starts another try.
    enum class State { Off, Searching, Connecting, Pairing, NeedsCode, Ready, Stopped };

    // A Meshtastic radio the Bluetooth daemon has seen or knows.
    struct Found {
        std::string address;
        std::string name;
        int rssi      = 0;      // only when it was heard just now
        bool heard    = false;
        bool paired   = false;
    };

    struct Handlers {
        std::function<void(const std::string& payload)> on_from_radio;
        // The state, the reason, the code being asked for or the radios found changed.
        std::function<void()> on_change;
    };

    BleRadio();
    ~BleRadio();
    BleRadio(const BleRadio&)            = delete;
    BleRadio& operator=(const BleRadio&) = delete;

    // Whether this build can do Bluetooth at all.
    static bool supported();

    // Gets on the bus. False when the system's Bluetooth cannot be reached;
    // why() then says more.
    bool start(Handlers handlers);
    void stop();
    bool running() const;

    // The radio to hold a link to, by its Bluetooth address; empty for none.
    void set_radio(const std::string& address);
    const std::string& radio() const;
    // Whether the link is wanted right now. Without it the radio is let go.
    void set_wanted(bool wanted);
    // Looks for radios nearby, for found().
    void set_scanning(bool on);
    bool scanning() const;
    const std::vector<Found>& found() const;
    // The code the radio asks for, six digits. An empty one calls the pairing off.
    // False when that is not a code it can be given.
    bool give_code(const std::string& digits);
    // Makes the Bluetooth daemon forget the radio, its pairing included.
    void forget();
    // Lets the radio go and connects again, when it stopped answering.
    void reconnect(const char* why);

    State state() const;
    bool ready() const { return state() == State::Ready; }
    // Why there is no link, when there is none and it is not just a matter of waiting.
    const std::string& why() const;
    // What the radio calls itself, once it has been seen.
    const std::string& name() const;

    void send(const std::string& to_radio);

    // For the caller's poll loop, as with Ble.
    int fd() const;
    short events() const;
    int timeout_ms() const;
    void process();

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

const char* ble_radio_state_name(BleRadio::State state);

}  // namespace mz
