// SPDX-License-Identifier: GPL-3.0-only
// A Meshtastic radio used over Bluetooth instead of the cap: its settings page,
// the list of radios found, and the page that asks for the radio's code.
#include "common/history.h"
#include "common/util.h"
#include "ui/app.h"

namespace mz {
namespace {

// The service stops looking by itself after a minute.
constexpr uint64_t kRescanMs = 30000;
constexpr size_t kCodeDigits = 6;

std::string radio_label(const std::string& name, const std::string& address)
{
    return ui::clean(name.empty() ? address : name, true);
}

std::string status_text(const Mesh& m)
{
    const std::string& s = m.ext_state;
    if (s == "ready") return "connected";
    if (s == "searching") return "looking for it";
    if (s == "connecting") return "connecting";
    if (s == "pairing") return "pairing";
    if (s == "code") return "waiting for its code";
    if (s == "stopped") return "not connected";
    return m.ext_addr.empty() ? "no radio picked" : "idle";
}

// ------------------------------------------------------------- the radios found

class FindScreen : public Screen {
public:
    explicit FindScreen(App& a) : Screen(a)
    {
        list_  = std::make_unique<ui::ListView>(root, 0, 0, kContentW, kContentH);
        empty_ = ui::label(root,
                           "Looking for Meshtastic radios...\n\nTurn the radio on and keep it close. If a phone is "
                           "connected to it, disconnect the phone first.",
                           ui::c_dim());
        lv_obj_set_width(empty_, kContentW - 24);
        lv_label_set_long_mode(empty_, LV_LABEL_LONG_WRAP);
        lv_obj_set_style_text_align(empty_, LV_TEXT_ALIGN_CENTER, 0);
        lv_obj_align(empty_, LV_ALIGN_CENTER, 0, 0);
    }
    ~FindScreen() override { mesh.scan_radios(false); }
    std::string title() const override { return LV_SYMBOL_LEFT " Find radios"; }
    std::string hint() const override { return "Enter pick   Esc back"; }

    void refresh() override
    {
        const uint64_t now = now_ms();
        if (now >= next_scan_) {
            next_scan_ = now + kRescanMs;
            mesh.scan_radios(true);
        }
        // The list comes in a new order as radios come and go: the highlight
        // stays on the radio, not on the row.
        const size_t was = static_cast<size_t>(list_->selected());
        const std::string keep = was < devs_.size() ? devs_[was].address : std::string();
        std::vector<ui::ListItem> items;
        devs_.clear();
        for (const auto& d : mesh.ext_devs) {
            ui::ListItem it;
            it.text = radio_label(d.name, d.address);
            if (d.heard) {
                it.right           = std::to_string(d.rssi) + " dBm";
                it.has_right_color = true;
                it.right_color     = ui::c_accent();
            } else {
                it.right           = d.paired ? "paired" : "not in reach";
                it.has_right_color = true;
                it.right_color     = ui::c_dim();
            }
            items.push_back(std::move(it));
            devs_.push_back(d);
        }
        const bool none = items.empty();
        if (none) {
            lv_obj_add_flag(list_->obj(), LV_OBJ_FLAG_HIDDEN);
            lv_obj_remove_flag(empty_, LV_OBJ_FLAG_HIDDEN);
        } else {
            lv_obj_add_flag(empty_, LV_OBJ_FLAG_HIDDEN);
            lv_obj_remove_flag(list_->obj(), LV_OBJ_FLAG_HIDDEN);
        }
        list_->set_items(items);
        for (size_t i = 0; i < devs_.size() && !keep.empty(); ++i) {
            if (devs_[i].address == keep) {
                if (static_cast<int>(i) != list_->selected()) list_->select(static_cast<int>(i));
                break;
            }
        }
    }

    bool on_key(const Key& key) override
    {
        if (list_->handle_key(key)) return true;
        if (key.k != K::Enter) return false;
        const size_t i = static_cast<size_t>(list_->selected());
        if (i >= devs_.size()) return true;
        const Mesh::ExtRadio& d = devs_[i];
        mesh.pick_radio(d.address, d.name);
        if (!mesh.external_radio()) mesh.set_radio_source(1);
        app.toast("Connecting to " + radio_label(d.name, d.address));
        app.pop();
        return true;
    }

private:
    std::unique_ptr<ui::ListView> list_;
    lv_obj_t* empty_ = nullptr;
    std::vector<Mesh::ExtRadio> devs_;  // what each row stands for
    uint64_t next_scan_ = 0;
};

// ----------------------------------------------------------------- the radio's code

class CodeScreen : public Screen {
public:
    explicit CodeScreen(App& a) : Screen(a)
    {
        field_ = std::make_unique<ui::TextField>(root, 6, 10, kContentW - 12);
        field_->set_max_bytes(kCodeDigits);
        field_->set_accept("0123456789");
        const std::string name = mesh.ext_name.empty() ? "the radio" : ui::clean(mesh.ext_name, true);
        help_ = ui::label(root,
                          "Type the code shown on " + name +
                              " within half a minute. A radio without a screen uses 123456 unless that was changed.",
                          ui::c_dim());
        lv_obj_set_pos(help_, 8, 36);
        lv_obj_set_width(help_, kContentW - 16);
        lv_label_set_long_mode(help_, LV_LABEL_LONG_WRAP);
        why_ = ui::label(root, "", ui::c_warn());
        lv_obj_set_pos(why_, 8, 92);
        lv_obj_set_width(why_, kContentW - 16);
        lv_label_set_long_mode(why_, LV_LABEL_LONG_WRAP);
    }
    std::string title() const override { return "Radio's code"; }
    std::string hint() const override { return "Enter send   Esc cancel"; }
    bool wants_text() const override { return true; }

    void refresh() override
    {
        // The pairing ended without us: nothing left to ask for.
        if (mesh.ext_state != "code" && !leaving_) {
            leaving_ = true;
            app.pop();
        }
        ui::set_text(why_, ui::clean(mesh.ext_why, true));
    }

    bool on_key(const Key& key) override
    {
        if (key.k == K::Enter) {
            if (field_->text().size() != kCodeDigits) {
                app.toast("The code has 6 digits", true);
                return true;
            }
            mesh.give_radio_code(field_->text());
            leaving_ = true;
            app.pop();
            return true;
        }
        if (key.k == K::Esc) {
            // Calls the pairing off, so the radio stops waiting.
            mesh.give_radio_code("");
            leaving_ = true;
            app.pop();
            return true;
        }
        if (key.k == K::Tab) return false;
        field_->handle_key(key);
        return true;
    }

private:
    std::unique_ptr<ui::TextField> field_;
    lv_obj_t* help_ = nullptr;
    lv_obj_t* why_  = nullptr;
    bool leaving_   = false;
};

// ------------------------------------------------------------------ the settings page

class ExtRadioScreen : public Screen {
public:
    explicit ExtRadioScreen(App& a) : Screen(a)
    {
        list_ = std::make_unique<ui::ListView>(root, 0, 0, kContentW, kContentH);
    }
    std::string title() const override { return LV_SYMBOL_LEFT " Radio"; }
    std::string hint() const override { return "Enter change   ? explain   Esc back"; }

    void refresh() override
    {
        std::vector<ui::ListItem> items;
        const auto row = [&](const std::string& name, const std::string& value, bool setting) {
            ui::ListItem it;
            it.text  = name;
            it.right = ui::clean(value, true);
            if (!setting) {
                it.has_color = true;
                it.color     = ui::c_dim();
            }
            it.has_right_color = true;
            it.right_color     = setting ? ui::c_accent() : ui::c_text();
            items.push_back(std::move(it));
        };
        const auto action = [&](const std::string& text) {
            ui::ListItem it;
            it.text      = text;
            it.has_color = true;
            it.color     = ui::c_accent();
            items.push_back(std::move(it));
            return static_cast<int>(items.size()) - 1;
        };
        find_row_ = code_row_ = retry_row_ = forget_row_ = addr_row_ = -1;
        row("Radio", mesh.net_radio() ? "Wi-Fi radio" : mesh.external_radio() ? "Bluetooth radio" : "LoRa cap", true);
        if (mesh.net_radio()) {
            const bool up = mesh.ready();
            addr_row_     = static_cast<int>(items.size());
            row("Address", mesh.net_addr.empty() ? "none set" : mesh.net_addr, true);
            row("Status", up ? "connected" : mesh.net_addr.empty() ? "no address" : "connecting", false);
            if (!mesh.net_why.empty() && !up) {
                ui::ListItem it;
                it.text      = ui::clean(mesh.net_why, true);
                it.has_color = true;
                it.color     = ui::c_dim();
                items.push_back(std::move(it));
            }
            if (!mesh.net_addr.empty() && !up) retry_row_ = action("Try again");
        } else if (mesh.external_radio()) {
            const bool picked = !mesh.ext_addr.empty();
            row("Device", picked ? (mesh.ext_name.empty() ? mesh.ext_addr : mesh.ext_name) : "none picked", false);
            if (picked) row("Address", mesh.ext_addr, false);
            row("Status", status_text(mesh), false);
            if (!mesh.ext_why.empty() && mesh.ext_state != "ready") {
                ui::ListItem it;
                it.text      = ui::clean(mesh.ext_why, true);
                it.has_color = true;
                it.color     = ui::c_dim();
                items.push_back(std::move(it));
            }
            find_row_ = action("Find radios");
            if (mesh.ext_state == "code") code_row_ = action("Type the code");
            if (picked && mesh.ext_state != "ready") retry_row_ = action("Try again");
            if (picked) forget_row_ = action("Forget this radio");
        } else if (mesh.ext_can != 0) {
            // The other radio, kept for when it is wanted again.
            if (!mesh.ext_addr.empty()) {
                row("Bluetooth radio", radio_label(mesh.ext_name, mesh.ext_addr), false);
                row("Status", "not in use", false);
            }
            // Always in sight: picking a radio there is how one is first used.
            find_row_ = action("Find radios");
            if (!mesh.ext_addr.empty()) forget_row_ = action("Forget this radio");
        }
        list_->set_items(items);
    }

    bool on_key(const Key& key) override
    {
        if (list_->handle_key(key)) return true;
        const int i = list_->selected();
        if (key.is_char('?')) {
            app.push(make_text_view(
                app, "Radio",
                "Which radio MeshZero uses: the LoRa cap, or a Meshtastic radio with Bluetooth or Wi-Fi of its own, "
                "such as a Heltec or a T-Beam. With another radio the cap is left alone for other apps.\n\n"
                "A radio on Wi-Fi is reached at its IP address, which its screen or the phone app shows; it has to "
                "be on the same network as this device. It talks to one app at a time, so point MeshMonitor and the "
                "phone apps at this device instead (App connection: Wi-Fi in Setup), and they share it through "
                "MeshZero. On ESP32 radios such as the Heltec, Bluetooth is off while Wi-Fi is on.\n\n"
                "One is in use at a time. Change it here as often as you like: the radio on Bluetooth stays paired "
                "while the cap is in use, and each radio keeps its own settings, nodes and messages.\n\n"
                "Find radios lists the ones in reach. Pick one and it connects. If it asks for a code, the radio "
                "shows six digits to type here, or uses 123456 when it has no screen and the code was never "
                "changed. A radio set to no PIN asks for nothing.\n\n"
                "The first pairing can fail on this device, with the code page closing before the code is in: "
                "choose Try again, as often as it takes. A fixed PIN on the radio keeps the code the same between "
                "tries. Once paired, it connects without a code.\n\n"
                "When the radio is in reach again, the link comes back by itself. After three tries that fail, "
                "MeshZero stops and says why; Try again starts over. Forget this radio drops the pairing, and the "
                "radio should forget this device too. Do that when the radio was reset and no longer lets this "
                "device in.\n\n"
                "While a radio is used over Bluetooth, phones cannot connect to this device over Bluetooth. Wi-Fi "
                "still works."));
            return true;
        }
        if (key.k != K::Enter) return false;
        Mesh* m = &mesh;
        App* a  = &app;
        if (i == 0) {
            const std::string other =
                mesh.ext_addr.empty() ? "Bluetooth radio" : "Bluetooth: " + radio_label(mesh.ext_name, mesh.ext_addr);
            const std::string net = mesh.net_addr.empty() ? "Wi-Fi radio" : "Wi-Fi: " + mesh.net_addr;
            app.push(make_picker(app, "Radio", {"LoRa cap", other, net}, mesh.radio_source < 0 ? 0 : mesh.radio_source,
                                 [m, a](int choice) {
                                     if (choice == 0) {
                                         m->set_radio_source(0);
                                     } else if (choice == 1) {
                                         if (m->ext_can == 0) {
                                             a->toast("This build has no Bluetooth", true);
                                         } else if (m->ext_addr.empty()) {
                                             a->push(make_ext_radio_find(*a));
                                         } else {
                                             m->set_radio_source(1);
                                         }
                                     } else if (choice == 2) {
                                         if (m->net_addr.empty()) {
                                             a->push(make_net_radio_address(*a));
                                         } else {
                                             m->set_radio_source(2);
                                         }
                                     }
                                 }));
        } else if (i == addr_row_) {
            app.push(make_net_radio_address(app));
        } else if (i == retry_row_ && mesh.net_radio()) {
            mesh.set_net_radio(mesh.net_addr);
            app.toast("Trying again");
        } else if (i == find_row_) {
            app.push(make_ext_radio_find(app));
        } else if (i == code_row_) {
            app.push(make_radio_code(app));
        } else if (i == retry_row_) {
            mesh.pick_radio(mesh.ext_addr, mesh.ext_name);
            app.toast("Trying again");
        } else if (i == forget_row_) {
            app.push(make_confirm(app, "Forget this radio",
                                  "MeshZero will not connect to it again until it is picked and paired again. On the "
                                  "radio, forget this device too, or it may refuse to pair.",
                                  {"Cancel", "Forget"}, [m, a](int choice) {
                                      if (choice != 1) return;
                                      m->forget_radio();
                                      a->toast("Radio forgotten");
                                  }));
        }
        return true;
    }

private:
    std::unique_ptr<ui::ListView> list_;
    int find_row_   = -1;
    int code_row_   = -1;
    int retry_row_  = -1;
    int forget_row_ = -1;
    int addr_row_   = -1;
};

}  // namespace

std::unique_ptr<Screen> make_ext_radio(App& app)
{
    return std::make_unique<ExtRadioScreen>(app);
}

// Asks for the address of a radio on Wi-Fi, and uses that radio.
std::unique_ptr<Screen> make_net_radio_address(App& app)
{
    Mesh* m = &app.mesh;
    App* a  = &app;
    return make_input(app, "Wi-Fi radio", m->net_addr, 21,
                      "The radio's IP address, as its screen or the phone app shows it, such as 192.168.1.50. "
                      "Another port than 4403 goes after a colon.",
                      [m, a](const std::string& text) {
                          std::string host;
                          uint16_t port = 0;
                          if (!parse_net_radio(text, host, port)) {
                              a->toast("That is not an IP address", true);
                              return false;
                          }
                          m->set_net_radio(port == kNetRadioPort ? host : host + ":" + std::to_string(port));
                          if (!m->net_radio()) m->set_radio_source(2);
                          a->toast("Connecting to " + host);
                          return true;
                      },
                      "0123456789.:");
}

std::unique_ptr<Screen> make_ext_radio_find(App& app)
{
    return std::make_unique<FindScreen>(app);
}

std::unique_ptr<Screen> make_radio_code(App& app)
{
    return std::make_unique<CodeScreen>(app);
}

}  // namespace mz
