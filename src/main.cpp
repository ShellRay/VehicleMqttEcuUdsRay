#include <iostream>
#include <string>

#include "gateway.h"
#include "config.h"

int main(int argc, char** argv) {
    Config cfg;

    auto nextVal = [&](int& i) -> std::string {
        return (i + 1 < argc) ? std::string(argv[++i]) : std::string();
    };

    for (int i = 1; i < argc; ++i) {
        std::string a = argv[i];
        if      (a == "-b" || a == "--broker")  cfg.mqttBroker   = nextVal(i);
        else if (a == "-c" || a == "--client")  cfg.mqttClientId = nextVal(i);
        else if (a == "--iface")                cfg.canIface     = nextVal(i);
        else if (a == "--tx")                   cfg.txId  = static_cast<uint32_t>(std::stoul(nextVal(i), nullptr, 0));
        else if (a == "--rx")                   cfg.rxId  = static_cast<uint32_t>(std::stoul(nextVal(i), nullptr, 0));
        else if (a == "--ext")                  cfg.extAddr = true;
        else if (a == "-h" || a == "--help") {
            std::cout << "usage: vehicle-gateway [-b broker] [-c client] "
                         "[--iface vcan0] [--tx 0x7E0] [--rx 0x7E8] [--ext]" << std::endl;
            return 0;
        }
    }

    Gateway gw;
    std::cout << "[main] broker=" << cfg.mqttBroker
              << " iface=" << cfg.canIface << std::endl;
    if (!gw.start(cfg)) {
        std::cerr << "[main] gateway start failed" << std::endl;
        return 1;
    }
    return 0;
}

// 1. Config cfg;                          ← 用默认值初始化
// 2. for 循环解析参数                      ← 你这次没传参，跳过
// 3. Gateway gw;                          ← 构造对象（还没干活）
// 4. 打印 broker 和 iface                  ← 你看到的第一行日志
// 5. gw.start(cfg)                        ← 真正干活，且阻塞在这里
//    ├─ 连 MQTT Broker
//    ├─ 订阅 /vehicle/vin123/diagnostic/request
//    ├─ 打开 ISO-TP socket，绑定 0x7E0/0x7E8
//    └─ while(true) 事件循环 ← 卡在这里等消息
// 6. return 0;                            ← 只有 Ctrl+C 后才会走到（或者 start 返回 false 走 return 1）



// auto nextVal = [&]() -> std::string {
//     return (i + 1 < argc) ? std::string(argv[++i]) : std::string();
// };
// ++i 是前置自增，它会修改外层的 i（因为 [&] 按引用捕获）。这样 for 循环的 ++i 再执行时，就自动跳过了参数值，直接指向下一个选项名。
// 如果没有这个技巧，你得写：
// if (a == "-b") { cfg.mqttBroker = argv[i+1]; i++; }
// 每处都要手动 i++，容易漏。用 lambda 统一处理更干净。