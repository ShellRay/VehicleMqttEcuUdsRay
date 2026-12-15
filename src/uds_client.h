#ifndef UDS_CLIENT_H
#define UDS_CLIENT_H

#include <cstdint>
#include <string>
#include <vector>

// 从 MQTT 下发 JSON 解析出的诊断指令
struct UdsCommand {
    uint8_t              sid = 0;        // 服务标识符
    std::vector<uint8_t> params;         // SID 之后的参数字节
    std::string          responseTopic;  // 回传响应使用的 MQTT 主题(空则用默认)
};

// 从 CAN 收到的完整 UDS 响应(内核 ISO-TP 已重组多帧, 首字节即 SID)
struct UdsResponse {
    std::vector<uint8_t> raw;
    bool                 valid = false;
};

class UdsClient {
public:
    static std::vector<uint8_t> buildRequest(const UdsCommand& cmd);

    static bool     isNegative(const UdsResponse& resp);
    static uint8_t  negativeResponseCode(const UdsResponse& resp);
    static bool     isResponsePending(const UdsResponse& resp);  // NRC 0x78

    static std::string toJson(const UdsResponse& resp);

    // 常用服务便捷构造
    static std::vector<uint8_t> readDataByIdentifier(uint16_t did);            // 0x22
    static std::vector<uint8_t> writeDataByIdentifier(uint16_t did,
        const std::vector<uint8_t>& record);                                   // 0x2E
    static std::vector<uint8_t> diagnosticSessionControl(uint8_t sub);         // 0x10
    static std::vector<uint8_t> testerPresent();                               // 0x3E 00

    // 工具
    static std::string        hexDump(const std::vector<uint8_t>& data, bool withSpace = true);
    static std::vector<uint8_t> parseHex(const std::string& text);
    static std::string        extractJsonString(const std::string& json, const std::string& key);
    static UdsCommand         parseCommand(const std::string& json);
};

#endif
