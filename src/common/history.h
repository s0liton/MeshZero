// SPDX-License-Identifier: GPL-3.0-only
// Text message log shared between the daemon (writer) and the UI (reader).
// One tab-separated record per line so the file survives partial writes.
#pragma once

#include <cstdint>
#include <functional>
#include <string>
#include <vector>

namespace mz {

enum class AckState : uint8_t {
    None     = 0,  // incoming message, nothing to track
    Pending  = 1,
    Acked    = 2,  // acknowledged by the destination
    Implicit = 3,  // relayed by another node (broadcasts) or acked on the destination's behalf
    Failed   = 4,
};

struct StoredMsg {
    uint32_t ts       = 0;
    uint32_t id       = 0;
    uint32_t from     = 0;
    uint32_t to       = 0;
    uint8_t channel   = 0;
    bool outgoing     = false;
    bool pki          = false;
    bool emoji        = false;
    uint32_t reply_id = 0;
    float snr         = 0;
    int rssi          = 0;
    int hops          = -1;
    AckState ack      = AckState::None;
    int ack_error     = 0;
    std::string text;

    // A reaction to another message: the text is the emoji, reply_id the target.
    bool is_tapback() const { return emoji && reply_id != 0; }
};

std::string history_dir();
// The port the Meshtastic firmware serves its API on.
constexpr uint16_t kNetRadioPort = 4403;

// Which radio MeshZero uses.
enum class RadioSource { Cap = 0, Bluetooth = 1, Net = 2 };

// Every radio has a log of its own, told apart by a tag: none for the LoRa
// cap, which keeps the log there has always been, the address for a radio on
// Bluetooth, and "net-" and its address for one on the network. Whatever else
// is kept by radio carries the same tag.
std::string radio_tag(RadioSource source, const std::string& address);

// A radio on the network: an IPv4 address, with ":port" when it is not 4403.
// False when the text is no such address.
bool parse_net_radio(const std::string& text, std::string& host, uint16_t& port);
std::string history_path(const std::string& tag = "");

class HistoryWriter {
public:
    explicit HistoryWriter(std::string path = history_path(), size_t max_bytes = 2 * 1024 * 1024);
    void append(const StoredMsg& msg);
    void append_ack(uint32_t id, AckState state, int error);

private:
    void write_line(const std::string& line);
    std::string path_;
    size_t max_bytes_;
};

// Loads the rotated file followed by the current one, applying ack records.
std::vector<StoredMsg> history_load(const std::string& path = history_path());

// Rewrites both files without the messages `drop` picks, and without the
// acknowledgements of those. Only the writer may call it. False when a file
// could not be rewritten; what was already rewritten stays so.
bool history_remove(const std::function<bool(const StoredMsg&)>& drop, const std::string& path = history_path());

}  // namespace mz
