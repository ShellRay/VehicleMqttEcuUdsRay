//
// Created by 谢稳 on 2026/12/11.
//
// car_erect.cpp
// 小型汽车端调试工具：模拟手机App，发送UDS诊断请求并显示响应
#include <mqtt/async_client.h>
#include <iostream>
#include <string>
#include <thread>
#include <chrono>
#include <csignal>
#include <atomic>
#include <sstream>
#include <unistd.h>

// 全局停止标志
static std::atomic<bool> g_running{true};

void onSignal(int) { g_running.store(false); }

// MQTT 回调：收到响应时打印
std::string extractAscii(const std::string & hex);

struct ErectCallback : virtual mqtt::callback {


    void message_arrived(mqtt::const_message_ptr msg) override {
        std::string payload = msg->to_string();

        // 原有输出：原样打印
        std::cout << "\n[响应] " << msg->get_topic() << "\n"
                  << "       " << payload << "\n";

        // 新增：尝试解析 hex 字段并显示 ASCII
        // 找 "hex":" 的位置
        size_t pos = payload.find("\"hex\":\"");
        if (pos != std::string::npos) {
            pos += 7;  // 跳过 "hex":"
            size_t end = payload.find('"', pos);
            if (end != std::string::npos) {
                std::string hex = payload.substr(pos, end - pos);
                std::string ascii = extractAscii(hex);
                if (!ascii.empty()) {
                    std::cout << "       VIN: " << ascii << "\n";
                }
            }
        }

        std::cout << "> ";
        std::cout.flush();
    }

    void connection_lost(const std::string& cause) override {
        std::cout << "\n[连接断开] " << cause << std::endl;
        g_running.store(false);
    }
};

void printHelp() {
    std::cout << R"(
CarErect - 小型汽车端调试工具
用法: ./car_erect [选项]
选项:
  -b <broker>   MQTT broker地址 (默认: tcp://localhost:1883)
  -t <topic>    请求topic (默认: /vehicle/vin123/diagnostic/request)
  -r <topic>    响应topic (默认: /vehicle/vin123/diagnostic/response)
  -h            显示帮助

交互命令:
  read <did>    读取DID，如: read F190  (发送 22 F1 90)
  raw <hex>     发送原始UDS，如: raw 22F190
  help          显示帮助
  quit/exit     退出
)";
}

// read F190 → {"sid":"0x22","did":"0xF190"}
std::string buildReadRequest(const std::string& did) {
    // 补全 0x 前缀
    std::string didStr = did;
    if (didStr.substr(0, 2) != "0x" && didStr.substr(0, 2) != "0X") {
        didStr = "0x" + didStr;
    }
    return R"({"sid":"0x22","did":")" + didStr + R"("})";
}

// raw 22F190 → {"sid":"0x22","did":"0xF190"}
// 或者更通用的：{"sid":"0xXX","data":"..."}
std::string buildRawRequest(const std::string& hex) {
    if (hex.size() < 2) return "{}";
    std::string sidHex = "0x" + hex.substr(0, 2);
    std::string data = hex.size() > 2 ? ("0x" + hex.substr(2)) : "0x";
    return R"({"sid":")" + sidHex + R"(","did":")" + data + R"("})";
}

// 从网关响应的 hex 字段中提取可读 ASCII
// 输入: "62 F1 90 57 56 57 5A 5A 5A 31 4B 5A 41 57 31 32 33 34 35 36"
// 输出: "WVWZZZ1KZA123456"
std::string extractAscii(const std::string& hex) {
    std::string result;
    std::istringstream iss(hex);
    std::string byteStr;

    while (iss >> byteStr) {
        int val = std::stoi(byteStr, nullptr, 16);
        // 只保留可打印 ASCII (0x20~0x7E)
        if (val >= 0x20 && val <= 0x7E) {
            result += static_cast<char>(val);
        }
    }
    return result;
}

int main(int argc, char* argv[]) {
    std::string broker = "tcp://localhost:1883";
    std::string reqTopic = "/vehicle/vin123/diagnostic/request";
    std::string respTopic = "/vehicle/vin123/diagnostic/response";

    // 解析命令行参数
    int opt;
    while ((opt = getopt(argc, argv, "b:t:r:h")) != -1) {
        switch (opt) {
            case 'b': broker = optarg; break;
            case 't': reqTopic = optarg; break;
            case 'r': respTopic = optarg; break;
            case 'h': printHelp(); return 0;
            default: printHelp(); return 1;
        }
    }

    std::signal(SIGINT, onSignal);
    std::signal(SIGTERM, onSignal);

    // 创建客户端（clientId 带PID避免冲突）
    std::string clientId = "CarErect_" + std::to_string(getpid());
    mqtt::async_client client(broker, clientId);

    ErectCallback cb;
    client.set_callback(cb);

    try {
        // 连接
        std::cout << "[连接] " << broker << " ..." << std::flush;
        client.connect()->wait();
        std::cout << " OK" << std::endl;

        // 订阅响应topic
        client.subscribe(respTopic, 1)->wait();
        std::cout << "[订阅] " << respTopic << std::endl;

        printHelp();
        std::cout << "\n> ";
        std::cout.flush();

        // 交互循环
        std::string line;
        while (g_running.load() && std::getline(std::cin, line)) {
            // 去除首尾空格
            size_t start = line.find_first_not_of(" \t");
            size_t end = line.find_last_not_of(" \t");
            if (start == std::string::npos) {
                std::cout << "> ";
                std::cout.flush();
                continue;
            }
            std::string cmd = line.substr(start, end - start + 1);

            if (cmd == "quit" || cmd == "exit") {
                break;
            } else if (cmd == "help") {
                printHelp();
            } else if (cmd.substr(0, 5) == "read ") {
                std::string did = cmd.substr(5);
                // 去除空格
                did.erase(std::remove(did.begin(), did.end(), ' '), did.end());
                std::string payload = buildReadRequest(did);
                auto msg = mqtt::make_message(reqTopic, payload);
                msg->set_qos(1);
                client.publish(msg)->wait();
                std::cout << "[发送] " << payload << std::endl;
            } else if (cmd.substr(0, 4) == "raw ") {
                std::string hex = cmd.substr(4);
                hex.erase(std::remove(hex.begin(), hex.end(), ' '), hex.end());
                std::string payload = buildRawRequest(hex);
                auto msg = mqtt::make_message(reqTopic, payload);
                msg->set_qos(1);
                client.publish(msg)->wait();
                std::cout << "[发送] " << payload << std::endl;
            } else {
                std::cout << "未知命令，输入 help 查看帮助" << std::endl;
            }

            std::cout << "> ";
            std::cout.flush();
        }

        // 断开
        std::cout << "\n[断开] ..." << std::endl;
        client.disconnect()->wait();
        std::cout << "[退出]" << std::endl;

    } catch (const mqtt::exception& e) {
        std::cerr << "\n[错误] " << e.what() << std::endl;
        return 1;
    }

    return 0;
}