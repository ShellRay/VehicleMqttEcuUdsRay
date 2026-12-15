#include "uds_client.h"

#include <cctype>
#include <cstdio>
#include <sstream>
#include <stdexcept>

namespace {
uint8_t nibble(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    throw std::invalid_argument("invalid hex digit");
}

std::string stripHex(const std::string& in) {
    std::string s = in;
    if (s.size() >= 2 && s[0] == '0' && (s[1] == 'x' || s[1] == 'X'))
        s = s.substr(2);
    std::string out;
    for (char c : s)
        if (std::isxdigit(static_cast<unsigned char>(c))) out.push_back(c);
    return out;
}
}

std::vector<uint8_t> UdsClient::buildRequest(const UdsCommand& cmd) {
    std::vector<uint8_t> req;
    req.push_back(cmd.sid);
    for (uint8_t p : cmd.params) req.push_back(p);
    return req;
}

bool UdsClient::isNegative(const UdsResponse& r) {
    return r.valid && !r.raw.empty() && r.raw[0] == 0x7F;
}

uint8_t UdsClient::negativeResponseCode(const UdsResponse& r) {
    return r.raw.size() >= 3 ? r.raw[2] : 0x00;
}

bool UdsClient::isResponsePending(const UdsResponse& r) {
    return isNegative(r) && negativeResponseCode(r) == 0x78;
}

std::string UdsClient::toJson(const UdsResponse& resp) {
    std::ostringstream os;
    if (!resp.valid || resp.raw.empty()) {
        return "{\"ok\":false,\"error\":\"timeout or empty response\"}";
    }
    if (isNegative(resp)) {
        uint8_t reqSid = resp.raw.size() >= 2 ? resp.raw[1] : 0;
        uint8_t nrc    = negativeResponseCode(resp);
        os << "{\"ok\":false,\"type\":\"negative\""
           << ",\"requestSid\":\"0x" << std::hex << std::uppercase
           << static_cast<int>(reqSid) << "\""
           << ",\"nrc\":\"0x" << std::uppercase << static_cast<int>(nrc) << "\""
           << ",\"hex\":\"" << hexDump(resp.raw) << "\"}";
    } else {
        os << "{\"ok\":true,\"type\":\"positive\""
           << ",\"sid\":\"0x" << std::hex << std::uppercase
           << static_cast<int>(resp.raw[0]) << "\""
           << ",\"hex\":\"" << hexDump(resp.raw) << "\"}";
    }
    return os.str();
}

std::vector<uint8_t> UdsClient::readDataByIdentifier(uint16_t did) {
    return {0x22, static_cast<uint8_t>(did >> 8), static_cast<uint8_t>(did & 0xFF)};
}

std::vector<uint8_t> UdsClient::writeDataByIdentifier(
        uint16_t did, const std::vector<uint8_t>& record) {
    std::vector<uint8_t> req;
    req.push_back(0x2E);
    req.push_back(static_cast<uint8_t>(did >> 8));
    req.push_back(static_cast<uint8_t>(did & 0xFF));
    for (uint8_t b : record) req.push_back(b);
    return req;
}

std::vector<uint8_t> UdsClient::diagnosticSessionControl(uint8_t sub) {
    return {0x10, sub};
}

std::vector<uint8_t> UdsClient::testerPresent() {
    return {0x3E, 0x00};
}

std::string UdsClient::hexDump(const std::vector<uint8_t>& data, bool withSpace) {
    std::ostringstream os;
    for (size_t i = 0; i < data.size(); ++i) {
        char buf[3];
        std::snprintf(buf, sizeof(buf), "%02X", data[i]);
        os << buf;
        if (withSpace && i + 1 < data.size()) os << ' ';
    }
    return os.str();
}

std::vector<uint8_t> UdsClient::parseHex(const std::string& text) {
    std::vector<uint8_t> out;
    std::string s = stripHex(text);
    for (size_t i = 0; i + 1 < s.size(); i += 2)
        out.push_back(static_cast<uint8_t>((nibble(s[i]) << 4) | nibble(s[i + 1])));
    return out;
}

std::string UdsClient::extractJsonString(const std::string& json, const std::string& key) {
    std::string k = "\"" + key + "\"";
    size_t p = json.find(k);
    if (p == std::string::npos) return "";
    p = json.find(':', p + k.size());
    if (p == std::string::npos) return "";
    size_t q1 = json.find('"', p + 1);
    if (q1 == std::string::npos) return "";
    size_t q2 = json.find('"', q1 + 1);
    if (q2 == std::string::npos) return "";
    return json.substr(q1 + 1, q2 - q1 - 1);
}

UdsCommand UdsClient::parseCommand(const std::string& json) {
    UdsCommand cmd;
    std::string sidStr = extractJsonString(json, "sid");
    if (!sidStr.empty()) {
        auto v = parseHex(sidStr);
        if (!v.empty()) cmd.sid = v[0];
    }
    std::string didStr = extractJsonString(json, "did");
    if (!didStr.empty()) {
        auto did = parseHex(didStr);
        if (did.size() == 1) { cmd.params.push_back(0x00); cmd.params.push_back(did[0]); }
        else if (did.size() >= 2) { cmd.params.push_back(did[0]); cmd.params.push_back(did[1]); }
    }
    std::string dataStr = extractJsonString(json, "data");
    if (!dataStr.empty()) {
        for (uint8_t b : parseHex(dataStr)) cmd.params.push_back(b);
    }
    std::string subStr = extractJsonString(json, "subfunction");
    if (!subStr.empty()) {
        auto s = parseHex(subStr);
        if (!s.empty()) cmd.params.insert(cmd.params.begin(), s[0]);
    }
    return cmd;
}
