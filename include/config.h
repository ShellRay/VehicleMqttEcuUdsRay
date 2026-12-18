#ifndef CONFIG_H
#define CONFIG_H

#include <cstdint>
#include <string>

struct Config {
    // ---- MQTT ----
    std::string mqttBroker    = "tcp://localhost:1883";
    std::string mqttClientId  = "cpp_vehicle_gateway_001";
    std::string requestTopic  = "/vehicle/vin123/diagnostic/request";
    std::string responseTopic = "/vehicle/vin123/diagnostic/response";
    int         mqttQos       = 1;
    std::string statusTopic   = "/vehicle/vin123/gateway/status";

    // ---- SocketCAN / ISO-TP ----
    std::string canIface = "vcan0";   // 虚拟 CAN 接口
    uint32_t    txId     = 0x7E0;     // 请求发往 ECU 的物理地址 (tester -> ECU)
    uint32_t    rxId     = 0x7E8;     // 本端(网关)接收地址
    bool        extAddr  = false;     // 是否使用扩展(29bit)寻址
    int         udsTimeoutMs = 2000;  // 单条 UDS 请求等待响应超时(P2)

    // 说明: vcan0 是回环接口, 同一进程发出的 0x7E0 请求不会被监听 0x7E8
    // 的 ISO-TP socket 回环读回。链路演示时, 用真 ECU 模拟程序或 cansend
    // 从外部注入响应帧来驱动回环。
};

#endif
