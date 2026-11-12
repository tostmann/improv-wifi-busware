// Host-side unit test for Get Network State (Improv-Serial RPC 0x07).
//
// Build + run:
//   g++ -std=c++17 -Wall -Wextra -O2
//       -I components/improv_wifi_busware/include
//       components/improv_wifi_busware/src/improv_wifi.cpp
//       tests/test_network_state.cpp
//       -o /tmp/test_network_state && /tmp/test_network_state
//
// Spec (improv-wifi.com/serial/): one RPC result, the network flags as a
// decimal string (0x01 online, 0x02 Wi-Fi, 0x04 Ethernet, 0x08 Thread,
// 0x10 modem), then the device URL(s) while the device is online.

#include "improv_wifi/improv_wifi.h"

#include <cstdio>
#include <cstdint>
#include <string>
#include <vector>

namespace ipw = improv_wifi_busware;

namespace {

struct FakeBackend : ipw::WiFiBackend {
    std::string ip;          // currentIp(): the Wi-Fi address, "" = not connected
    bool        wired = false;
    std::string wiredAddr;   // wiredIp()
    bool        isConnected() override       { return !ip.empty(); }
    std::string currentIp() override         { return ip; }
    bool        tryConnect(const char*, const char*) override { return false; }
    void        startScan() override         {}
    int         scanResult() override        { return 0; }
    ipw::ApRecord apRecord(int) override     { return {}; }
    void        clearScan() override         {}
    bool        hasWiredInterface() override { return wired; }
    std::string wiredIp() override           { return wiredAddr; }
};

struct Frame { uint8_t type; std::vector<uint8_t> payload; };

void sink(const uint8_t* d, size_t n, void* user) {
    auto* out = static_cast<std::vector<uint8_t>*>(user);
    out->insert(out->end(), d, d + n);
}

std::vector<uint8_t> rpc(uint8_t cmd) {
    std::vector<uint8_t> f = {'I','M','P','R','O','V', 0x01, 0x03, 0x02, cmd, 0x00};
    uint16_t sum = 0;
    for (uint8_t b : f) sum += b;
    f.push_back(static_cast<uint8_t>(sum));
    return f;
}

std::vector<Frame> frames(const std::vector<uint8_t>& raw) {
    std::vector<Frame> out;
    for (size_t i = 0; i + 10 <= raw.size(); ++i) {
        if (std::string(raw.begin() + i, raw.begin() + i + 6) != "IMPROV") continue;
        const uint8_t len = raw[i + 8];
        if (i + 9 + len + 1 > raw.size()) break;
        uint16_t sum = 0;
        for (size_t k = i; k < i + 9 + len; ++k) sum += raw[k];
        if (static_cast<uint8_t>(sum) != raw[i + 9 + len]) continue;
        out.push_back({raw[i + 7], std::vector<uint8_t>(raw.begin() + i + 9, raw.begin() + i + 9 + len)});
        i += 9 + len;
    }
    return out;
}

// Strings of an RPC result payload [cmd][total][len][bytes]...
std::vector<std::string> strings(const Frame& f) {
    std::vector<std::string> out;
    size_t pos = 2;
    while (pos < f.payload.size()) {
        const uint8_t n = f.payload[pos++];
        out.emplace_back(f.payload.begin() + pos, f.payload.begin() + pos + n);
        pos += n;
    }
    return out;
}

int failures = 0;

void check(bool ok, const char* what) {
    std::printf("%s  %s\n", ok ? "PASS" : "FAIL", what);
    if (!ok) ++failures;
}

struct Rig {
    FakeBackend          be;
    std::vector<uint8_t> out;
    ipw::ImprovWiFi      core;
    explicit Rig(bool withBackend = true, const char* url = nullptr)
        : core(cfg(withBackend, url)) { core.tick(0); }
    ipw::Config cfg(bool withBackend, const char* url) {
        ipw::Config c;
        c.backend = withBackend ? &be : nullptr;
        c.write   = sink;
        c.userCtx = &out;
        c.device.deviceUrl = url;
        return c;
    }
    std::vector<Frame> ask(uint8_t cmd) {
        out.clear();
        const auto f = rpc(cmd);
        core.feedBytes(f.data(), f.size());
        return frames(out);
    }
};

// An RPC result whose total-length byte matches its fields: the SDK parses up to
// 2 + total_len, so a wrong byte would cut fields off in the browser.
bool wellFormed(const Frame& f) {
    return f.type == 0x04 && f.payload.size() >= 2 && f.payload[1] == f.payload.size() - 2;
}

// Exactly one frame, an RPC result for 0x07, carrying `want`.
void expectState(Rig& r, const std::vector<std::string>& want, const char* what) {
    const auto fs = r.ask(0x07);
    const bool ok = fs.size() == 1 && wellFormed(fs[0]) &&
                    fs[0].payload[0] == 0x07 && strings(fs[0]) == want;
    if (!ok) {
        std::printf("      got %zu frame(s):", fs.size());
        for (const auto& f : fs) {
            std::printf(" type %u [", f.type);
            if (f.type == 0x04) for (const auto& s : strings(f)) std::printf("\"%s\" ", s.c_str());
            std::printf("]");
        }
        std::printf("\n");
    }
    check(ok, what);
}

}  // namespace

int main() {
    { Rig r(false);                                   expectState(r, {"0"}, "no backend: flags 0, no URL"); }
    { Rig r;                                          expectState(r, {"2"}, "Wi-Fi only, offline: flags 2"); }
    { Rig r; r.be.ip = "192.0.2.5";                    expectState(r, {"3", "http://192.0.2.5"}, "Wi-Fi only, online: flags 3 + URL"); }
    { Rig r; r.be.ip = "0.0.0.0";                     expectState(r, {"2"}, "0.0.0.0 counts as offline"); }
    { Rig r; r.be.wired = true;                       expectState(r, {"6"}, "wired present without address: flags 6"); }
    { Rig r; r.be.wired = true; r.be.wiredAddr = "192.0.2.9";
                                                      expectState(r, {"7", "http://192.0.2.9"}, "wired online, Wi-Fi offline: flags 7 + wired URL"); }
    { Rig r; r.be.ip = "192.0.2.5"; r.be.wired = true; r.be.wiredAddr = "192.0.2.9";
                                                      expectState(r, {"7", "http://192.0.2.5"}, "both online: flags 7 + Wi-Fi URL"); }
    { Rig r; r.be.wiredAddr = "192.0.2.9";             expectState(r, {"2"}, "wiredIp ignored while no wired interface"); }
    { Rig r; r.be.wired = true; r.be.wiredAddr = "0.0.0.0";
                                                      expectState(r, {"6"}, "wired 0.0.0.0 counts as offline"); }
    {   // URL size limit: flags (1+1) + URL (1+n) fit up to n = 250; beyond that the
        // URL is left out instead of the whole answer becoming an error
        static const std::string fit  = "http://{LOCAL_IPV4}/" + std::string(233, 'x');  // 250 with 192.0.2.5
        static const std::string over = "http://{LOCAL_IPV4}/" + std::string(234, 'x');  // 251
        Rig a(true, fit.c_str());  a.be.ip = "192.0.2.5";
        expectState(a, {"3", "http://192.0.2.5/" + std::string(233, 'x')}, "URL of 250 bytes still sent");
        Rig b(true, over.c_str()); b.be.ip = "192.0.2.5";
        expectState(b, {"3"}, "URL of 251 bytes left out, flags still sent");
    }
    { Rig r(true, "http://{LOCAL_IPV4}/#setup=x"); r.be.ip = "192.0.2.5";
                                                      expectState(r, {"3", "http://192.0.2.5/#setup=x"}, "device URL template applied"); }
    {   // 0x02 unchanged: online -> PROVISIONED + URL, offline -> AUTHORIZED
        Rig r; r.be.ip = "192.0.2.5";
        auto fs = r.ask(0x02);
        check(fs.size() == 2 && fs[0].type == 0x01 && fs[0].payload == std::vector<uint8_t>{0x04} &&
              wellFormed(fs[1]) && strings(fs[1]) == std::vector<std::string>{"http://192.0.2.5"},
              "0x02 online: PROVISIONED + URL (unchanged)");
        r.be.ip.clear();
        fs = r.ask(0x02);
        check(fs.size() == 1 && fs[0].type == 0x01 && fs[0].payload == std::vector<uint8_t>{0x02},
              "0x02 offline: AUTHORIZED (unchanged)");
    }
    {   // a command this lib does not know still gets ERROR_UNKNOWN_RPC
        Rig r;
        const auto fs = r.ask(0x08);
        check(fs.size() == 1 && fs[0].type == 0x02 && fs[0].payload == std::vector<uint8_t>{0x02},
              "0x08: ERROR_UNKNOWN_RPC");
    }
    {   // after the window the lib stays silent, 0x07 included
        Rig r; r.be.ip = "192.0.2.5";
        r.core.tick(120'000);
        check(r.ask(0x07).empty(), "window closed: no answer to 0x07");
    }
    std::printf("%s (%d failure%s)\n", failures ? "FAILED" : "ALL PASS", failures, failures == 1 ? "" : "s");
    return failures ? 1 : 0;
}
