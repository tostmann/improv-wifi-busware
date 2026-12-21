// Host-side unit test for the frame parser behind feedByte()/feedBytes().
//
// Build + run:
//   g++ -std=c++17 -Wall -Wextra -O2
//       -I components/improv_wifi_busware/include
//       components/improv_wifi_busware/src/improv_wifi.cpp
//       tests/test_parser.cpp
//       -o /tmp/test_parser && /tmp/test_parser
//
// Every case sends GET_CURRENT_STATE (RPC 0x02) behind some prefix. With
// Wi-Fi offline the answer is exactly one CURRENT_STATE frame carrying
// AUTHORIZED (0x02). A byte that breaks a partial match must be checked as
// the start of a new frame, or a request right behind a stray "I" or a
// partial magic is lost.

#include "improv_wifi/improv_wifi.h"

#include <cstdio>
#include <cstdint>
#include <cstring>
#include <string>
#include <vector>

namespace ipw = improv_wifi_busware;

namespace {

struct FakeBackend : ipw::WiFiBackend {
    bool        isConnected() override       { return false; }
    std::string currentIp() override         { return ""; }
    bool        tryConnect(const char*, const char*) override { return false; }
    void        startScan() override         {}
    int         scanResult() override        { return 0; }
    ipw::ApRecord apRecord(int) override     { return {}; }
    void        clearScan() override         {}
    bool        hasWiredInterface() override { return false; }
    std::string wiredIp() override           { return ""; }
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

int failures = 0;

void check(bool ok, const std::string& what) {
    std::printf("%s  %s\n", ok ? "PASS" : "FAIL", what.c_str());
    if (!ok) ++failures;
}

struct Rig {
    FakeBackend          be;
    std::vector<uint8_t> out;
    ipw::ImprovWiFi      core;
    Rig() : core(cfg()) { core.tick(0); }
    ipw::Config cfg() {
        ipw::Config c;
        c.backend = &be;
        c.write   = sink;
        c.userCtx = &out;
        return c;
    }
    std::vector<Frame> feed(const std::vector<uint8_t>& in, bool byteWise) {
        out.clear();
        if (byteWise) for (uint8_t b : in) core.feedByte(b);
        else          core.feedBytes(in.data(), in.size());
        return frames(out);
    }
};

bool authorized(const Frame& f) {
    return f.type == 0x01 && f.payload == std::vector<uint8_t>{0x02};
}

}  // namespace

int main() {
    const auto req = rpc(0x02);
    struct Case { std::string label; std::vector<uint8_t> prefix; };
    std::vector<Case> cases;
    for (const char* pre : {"", "x", "Ix", "I", "IMP", "IMPRO", "IMPRI", "IMPROV"})
        cases.push_back({std::string("\"") + pre + "\"",
                         std::vector<uint8_t>(pre, pre + std::strlen(pre))});
    // A request cut off before its checksum: the 'I' of the next one breaks
    // the match at the checksum position.
    cases.push_back({"request without its checksum",
                     std::vector<uint8_t>(req.begin(), req.end() - 1)});
    for (const auto& c : cases) {
        for (bool byteWise : {false, true}) {
            Rig r;
            std::vector<uint8_t> in = c.prefix;
            in.insert(in.end(), req.begin(), req.end());
            const auto fs = r.feed(in, byteWise);
            check(fs.size() == 1 && authorized(fs[0]),
                  c.label + " + request" + (byteWise ? ", byte by byte" : "") +
                  ": one answer, AUTHORIZED");
        }
    }
    {   // a request with a bad checksum is dropped, the next one is answered
        Rig r;
        std::vector<uint8_t> in = req;
        in.back() = static_cast<uint8_t>(in.back() + 1);
        in.insert(in.end(), req.begin(), req.end());
        const auto fs = r.feed(in, false);
        check(fs.size() == 1 && authorized(fs[0]), "bad checksum, then request: one answer");
    }
    {   // two requests back to back: two answers
        Rig r;
        std::vector<uint8_t> in = req;
        in.insert(in.end(), req.begin(), req.end());
        const auto fs = r.feed(in, false);
        check(fs.size() == 2 && authorized(fs[0]) && authorized(fs[1]), "two requests back to back: two answers");
    }
    std::printf("%s (%d failure%s)\n", failures ? "FAILED" : "ALL PASS", failures, failures == 1 ? "" : "s");
    return failures ? 1 : 0;
}
