//
// car_erect.cpp (增强版 v5 / 修复版)
// 小型汽车端调试工具：模拟手机App，发送UDS诊断请求并显示响应
//
// 本版在 v2 基础上修复三处并发/格式缺陷：
//   1) hex 规范化：所有用户输入的十六进制自动过滤非法字符、大写化、奇数位前补 0
//      —— 根治 "session 3" 发成 10 3 导致 ECU 回 7F 10 13 的问题
//   2) 响应按请求 SID 匹配 + 发送串行化：
//      —— 根治 "keepalive on 后手动请求被心跳 7E 80 误唤醒/串台" 的问题
//   3) 对 NRC 0x7F (serviceNotSupportedInActiveSession) 给出友好提示
//      —— 配合 ECU 新增的 "默认会话禁止 0x27 / 受保护 DID" 门禁
//
// ⚠ 协议衔接：payload 采用 {"sid","data"}，网关需把 sid+data 透传拼成 CAN 报文。
#include <mqtt/async_client.h>
#include <iostream>
#include <string>
#include <thread>
#include <chrono>
#include <csignal>
#include <atomic>
#include <sstream>
#include <vector>
#include <cstdint>
#include <cctype>
#include <cstdio>
#include <mutex>
#include <condition_variable>
#include <unistd.h>
#include <algorithm>

// 0=unknown, 1=online, 2=offline
static std::atomic<int> g_gatewayState{0};
static std::string g_statusTopic = "/vehicle/vin123/gateway/status";

static std::atomic<bool> g_running{true};
void onSignal(int) { g_running.store(false); }

// ===== 与 ECU 端一致的种子-密钥算法（示例：key = seed ^ 0x12345678）=====
static uint32_t computeKey(uint32_t seed) { return seed ^ 0x12345678u; }

// ===== 请求-响应同步原语 =====
static std::mutex              g_mtx;       // 保护响应槽
static std::mutex              g_sendMtx;   // 串行化“清标志 + publish”，防止心跳与手动发送交错
static std::condition_variable g_cv;
static bool                    g_respArrived = false;
static std::vector<uint8_t>    g_respBytes;   // 最近一次响应的原始字节
static std::string             g_respRaw;     // 最近一次响应的原始 payload

// ===== hex 规范化：过滤非hex字符、大写、去 0x 前缀、奇数位前补 0 =====
static std::string normalizeHex(std::string in) {
    for (size_t p; (p = in.find("0x")) != std::string::npos; ) in.erase(p, 2);
    for (size_t p; (p = in.find("0X")) != std::string::npos; ) in.erase(p, 2);
    std::string out;
    for (char c : in) if (std::isxdigit(static_cast<unsigned char>(c)))
        out += static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
    if (out.size() % 2 != 0) out = "0" + out;   // 关键：奇数位补零
    return out;
}

// 从网关响应 payload 的 "hex" 字段解析成字节数组
static std::vector<uint8_t> parseHexFromPayload(const std::string& payload) {
    std::vector<uint8_t> bytes;
    size_t pos = payload.find("\"hex\":\"");
    if (pos == std::string::npos) return bytes;
    pos += 7;
    size_t end = payload.find('"', pos);
    if (end == std::string::npos) return bytes;
    std::string hex = payload.substr(pos, end - pos);

    std::istringstream iss(hex);
    std::string tok;
    while (iss >> tok) {
        if (tok.size() >= 2) {
            bytes.push_back(static_cast<uint8_t>(std::stoi(tok.substr(0, 2), nullptr, 16)));
        }
    }
    return bytes;
}

// 提取 ASCII（仅可打印），用于打印 VIN/HW 等
static std::string extractAscii(const std::vector<uint8_t>& b) {
    std::string s;
    for (uint8_t v : b) if (v >= 0x20 && v <= 0x7E) s += static_cast<char>(v);
    return s;
}

struct ErectCallback : virtual mqtt::callback {
    std::string statusTopic;

    void message_arrived(mqtt::const_message_ptr msg) override {
        std::string topic = msg->get_topic();
        std::string payload = msg->to_string();

        // 状态主题：只更新在线状态，不进响应槽
        if (topic == statusTopic) {
            bool online = payload.find("\"online\"") != std::string::npos;
            bool offline = payload.find("\"offline\"") != std::string::npos;
            {
                std::lock_guard<std::mutex> lk(g_mtx);
                if (online)  g_gatewayState.store(1);
                if (offline) g_gatewayState.store(2);
            }
            g_cv.notify_all();   // 网关离线时唤醒可能正在等响应的主线程
            std::cout << "\n[网关状态] "
                      << (online ? "online" : offline ? "offline" : "unknown")
                      << "  " << payload << std::endl;
            return;
        }

        // 其余按原来的响应处理
        std::cout << "\n[响应] " << topic << "\n       " << payload << "\n";
        auto bytes = parseHexFromPayload(payload);
        std::lock_guard<std::mutex> lk(g_mtx);
        g_respBytes = bytes;
        g_respRaw   = payload;
        g_respArrived = true;
        g_cv.notify_all();
    }

    void connection_lost(const std::string& cause) override {
        std::cout << "\n[连接断开] " << cause << std::endl;
        g_running.store(false);
        g_cv.notify_all();
    }
};

static std::string toHex2(uint8_t v) {
    char buf[8]; snprintf(buf, sizeof(buf), "%02X", v); return std::string(buf);
}

// 把字节数组拼成可读 hex（带空格）
static std::string bytesToHexStr(const std::vector<uint8_t>& b) {
    std::string s;
    for (size_t i = 0; i < b.size(); ++i) {
        s += toHex2(b[i]);
        if (i + 1 < b.size()) s += " ";
    }
    return s;
}

void printHelp() {
    std::cout << R"(
CarErect v5 - 小型汽车端调试工具
交互命令:
  read <did>      读取DID，受保护DID会自动解锁，如: read F191
  session <sub>   切换会话: 1默认/2编程/3扩展，如: session 03   (单字符会自动补零)
  unlock          手动执行 0x27 安全访问(种子-密钥)解锁
  raw <hex>       发送原始UDS(SID+数据)，如: raw 2701
  keepalive on/off  开启/关闭 0x3E TesterPresent 心跳(防S3超时)
  help            帮助
  quit/exit       退出
提示: 所有 hex 输入会自动大写并补成偶数位，"3" 等价 "03"、"191" 等价 "0191"。
      开启 keepalive 后仍可正常手动收发（响应按 SID 匹配，不会被心跳串台）。
)" << std::endl;
}

int main(int argc, char* argv[]) {
    std::string broker = "tcp://localhost:1883";
    std::string reqTopic  = "/vehicle/vin123/diagnostic/request";
    std::string respTopic = "/vehicle/vin123/diagnostic/response";

    int opt;
    while ((opt = getopt(argc, argv, "b:t:r:s:h")) != -1) {
        switch (opt) {
            case 'b': broker = optarg; break;
            case 't': reqTopic = optarg; break;
            case 'r': respTopic = optarg; break;
            case 's': g_statusTopic = optarg; break;
            case 'h': printHelp(); return 0;
            default: printHelp(); return 1;
        }
    }
    std::signal(SIGINT, onSignal);
    std::signal(SIGTERM, onSignal);

    std::string clientId = "CarErect_" + std::to_string(getpid());
    mqtt::async_client client(broker, clientId);
    ErectCallback cb;
    cb.statusTopic = g_statusTopic;   // 必须在 set_callback 前配置好，避免回调线程竞争
    client.set_callback(cb);

    // "0x27"/"27" -> 0x27
    auto sidToInt = [](const std::string& sidHex) -> uint8_t {
        std::string s = normalizeHex(sidHex);
        if (s.size() == 1) s = "0" + s;
        if (s.empty()) return 0;
        return static_cast<uint8_t>(std::stoi(s, nullptr, 16));
    };

    // 响应归属判定：正响应首字节 = SID+0x40；负响应 = 7F <SID>
    auto respMatches = [](const std::vector<uint8_t>& resp, uint8_t reqSid) -> bool {
        if (resp.empty()) return false;
        if (resp[0] == static_cast<uint8_t>(reqSid + 0x40)) return true;
        if (resp.size() >= 2 && resp[0] == 0x7F && resp[1] == reqSid) return true;
        return false;
    };

    auto gatewayOffline = []() {
        return g_gatewayState.load() == 2;
    };

    // ===== 核心：发一条请求，阻塞等待“属于本请求”的一条响应（带超时）=====
    auto sendUds = [&](const std::string& sidHex, const std::string& dataHex,
                       std::vector<uint8_t>& respOut, int timeoutMs = 2000) -> bool {
        if (gatewayOffline()) {
            std::cout << "[发送] 网关离线，请求未发送" << std::endl;
            return false;
        }

        uint8_t reqSid = sidToInt(sidHex);
        std::string payload = R"({"sid":")" + sidHex + R"(","data":")" + normalizeHex(dataHex) + R"("})";

        // 发送串行化：清标志 + publish 原子完成，避免心跳 publish 插队清掉本次标志
        {
            std::lock_guard<std::mutex> slk(g_sendMtx);
            { std::lock_guard<std::mutex> lk(g_mtx); g_respArrived = false; g_respBytes.clear(); }
            auto msg = mqtt::make_message(reqTopic, payload);
            msg->set_qos(1);
            client.publish(msg)->wait();
        }
        std::cout << "[发送] " << payload << std::endl;

        std::unique_lock<std::mutex> lk(g_mtx);
        bool got = g_cv.wait_for(lk, std::chrono::milliseconds(timeoutMs), [&]{
            // 只有“到达且属于本请求”才返回；网关离线或退出时提前唤醒
            return (g_respArrived && respMatches(g_respBytes, reqSid))
                   || !g_running.load()
                   || g_gatewayState.load() == 2;
        });
        if (got && g_respArrived && respMatches(g_respBytes, reqSid)) {
            respOut = g_respBytes;
            return true;
        }
        return false;   // 超时 / 网关离线 / 运行中断
    };

    auto isNegative = [](const std::vector<uint8_t>& b){ return b.size() >= 3 && b[0] == 0x7F; };
    auto nrc = [](const std::vector<uint8_t>& b){ return b.size() >= 3 ? b[2] : 0; };

    // ===== 0x27 安全访问解锁 =====
    auto doUnlock = [&]() -> bool {
        std::vector<uint8_t> r;
        if (!sendUds("0x27", "01", r)) {
            std::cout << (gatewayOffline() ? "[解锁] 网关离线，取消"
                                           : "[解锁] 请求种子超时（未收到匹配响应）") << std::endl;
            return false;
        }
        if (isNegative(r)) {
            uint8_t c = nrc(r);
            std::cout << "[解锁] 请求种子被拒 NRC=0x" << std::hex << (int)c << std::dec;
            if (c == 0x7F) std::cout << " (serviceNotSupportedInActiveSession，请先执行: session 03)";
            else if (c == 0x24) std::cout << " (requestSequenceError)";
            std::cout << std::endl;
            return false;
        }
        if (r.size() < 6 || r[0] != 0x67) {
            std::cout << "[解锁] 种子响应格式异常: " << bytesToHexStr(r) << std::endl;
            return false;
        }
        uint32_t seed = (uint32_t(r[2]) << 24) | (uint32_t(r[3]) << 16)
                      | (uint32_t(r[4]) << 8)  | uint32_t(r[5]);
        std::cout << "[解锁] 收到种子 seed = 0x" << std::hex << seed << std::dec << std::endl;
        if (seed == 0) {
            std::cout << "[解锁] seed=0，ECU认为已解锁" << std::endl;
            return true;
        }

        uint32_t key = computeKey(seed);
        char kbuf[16]; snprintf(kbuf, sizeof(kbuf), "%08X", key);
        std::string data = std::string("02 ") + kbuf;   // subfunction 02 + 4字节key
        std::cout << "[解锁] 计算密钥 key = 0x" << kbuf << std::endl;

        std::vector<uint8_t> r2;
        if (!sendUds("0x27", data, r2)) {
            std::cout << (gatewayOffline() ? "[解锁] 网关离线，取消"
                                           : "[解锁] 发送密钥超时") << std::endl;
            return false;
        }
        if (r2[0] == 0x67 && r2.size() >= 2 && r2[1] == 0x02) {
            std::cout << "[解锁] 成功 ✔ (67 02)" << std::endl;
            return true;
        }
        if (isNegative(r2)) {
            uint8_t c = nrc(r2);
            std::cout << "[解锁] 失败，NRC = 0x" << std::hex << (int)c << std::dec
                      << (c==0x35 ? " (invalidKey)"
                          : c==0x36 ? " (exceededNumberOfAttempts/已锁定)"
                          : c==0x24 ? " (requestSequenceError)"
                          : c==0x7F ? " (请先 session 03)" : "")
                      << std::endl;
        }
        return false;
    };

    // ===== 读取 DID，遇到 0x33 自动解锁重试 =====
    auto doRead = [&](const std::string& didArg) {
        std::string d = normalizeHex(didArg);          // "191" -> "0191"
        if (d.size() == 4) d = d.substr(0, 2) + " " + d.substr(2);   // "F1 91"
        std::vector<uint8_t> r;
        if (!sendUds("0x22", d, r)) {
            std::cout << (gatewayOffline() ? "[读DID] 网关离线，取消"
                                           : "[读DID] 超时未收到响应") << std::endl;
            return;
        }
        if (isNegative(r) && nrc(r) == 0x33) {
            std::cout << "[读DID] 被拒绝(0x33 securityAccessDenied)，自动触发解锁..." << std::endl;
            if (doUnlock()) {
                if (!sendUds("0x22", d, r)) {
                    std::cout << (gatewayOffline() ? "[读DID] 网关离线，取消"
                                                   : "[读DID] 重试超时") << std::endl;
                    return;
                }
            } else {
                std::cout << "[读DID] 解锁失败，请确认已进入非默认会话 (session 03)" << std::endl;
                return;
            }
        }
        if (!isNegative(r) && r.size() >= 3 && r[0] == 0x62) {
            std::vector<uint8_t> data(r.begin() + 3, r.end());
            std::cout << "[读DID] OK，数据: " << bytesToHexStr(data)
                      << "  ASCII: \"" << extractAscii(data) << "\"" << std::endl;
        } else if (isNegative(r)) {
            uint8_t c = nrc(r);
            std::cout << "[读DID] 负响应 NRC=0x" << std::hex << (int)c << std::dec;
            if (c == 0x7F) std::cout << " (当前会话不支持该服务，请先执行: session 03)";
            std::cout << std::endl;
        }
    };

    // ===== 保活心跳（0x3E TesterPresent，防 S3 超时回落）=====
    std::atomic<bool> keepaliveOn{false};
    std::thread kaThread;

    try {
        std::cout << "[连接] " << broker << " ..." << std::flush;
        client.connect()->wait();
        std::cout << " OK" << std::endl;
        client.subscribe(respTopic, 1)->wait();
        client.subscribe(g_statusTopic, 1)->wait();
        std::cout << "[订阅] " << g_statusTopic << std::endl;
        std::cout << "[订阅] " << respTopic << std::endl;
        printHelp();

        kaThread = std::thread([&](mqtt::async_client& c, const std::string& topic) {
            while (g_running.load()) {
                // 只有网关在线时才发心跳，避免离线时堆积无效请求
                if (keepaliveOn.load() && g_gatewayState.load() == 1) {
                    std::string p = R"({"sid":"0x3E","data":"80"})";
                    auto m = mqtt::make_message(topic, p);
                    m->set_qos(1);
                    // 与手动发送共用 g_sendMtx，避免 publish 交错
                    std::lock_guard<std::mutex> slk(g_sendMtx);
                    try { c.publish(m); } catch (...) {}
                }
                // 100ms 分段 sleep，退出时不用等满 3 秒
                for (int i = 0; i < 30 && g_running.load(); ++i)
                    std::this_thread::sleep_for(std::chrono::milliseconds(100));
            }
        }, std::ref(client), reqTopic);

        std::string line;
        std::cout << "\n> " << std::flush;
        while (g_running.load() && std::getline(std::cin, line)) {
            size_t s = line.find_first_not_of(" \t");
            size_t e = line.find_last_not_of(" \t");
            if (s == std::string::npos) { std::cout << "> " << std::flush; continue; }
            std::string cmd = line.substr(s, e - s + 1);

            if (cmd == "quit" || cmd == "exit") {
                g_running.store(false);
                break;
            }
            if (cmd == "help") printHelp();
            else if (cmd.rfind("read ", 0) == 0)      doRead(cmd.substr(5));
            else if (cmd == "unlock")                 doUnlock();
            else if (cmd.rfind("session ", 0) == 0) {
                std::string sub = normalizeHex(cmd.substr(8));   // "3" -> "03"
                std::vector<uint8_t> r;
                if (!sendUds("0x10", sub, r)) {
                    std::cout << (gatewayOffline() ? "[会话] 网关离线，取消"
                                                   : "[会话] 切换超时") << std::endl;
                } else if (isNegative(r)) {
                    std::cout << "[会话] 切换失败 NRC=0x" << std::hex << (int)nrc(r) << std::dec << std::endl;
                } else {
                    std::cout << "[会话] 已切换至 0x" << sub
                              << (r.size() && r[0] == 0x50 ? " ✔" : " (异常响应)") << std::endl;
                }
            }
            else if (cmd == "keepalive on")  {
                keepaliveOn = true;
                std::cout << "[保活] 0x3E 心跳已开启（不影响手动请求）" << std::endl;
            }
            else if (cmd == "keepalive off") {
                keepaliveOn = false;
                std::cout << "[保活] 0x3E 心跳已关闭" << std::endl;
            }
            else if (cmd.rfind("raw ", 0) == 0) {
                std::string hex = normalizeHex(cmd.substr(4));   // 过滤空格、补偶数位
                if (hex.size() < 2) {
                    std::cout << "参数太短" << std::endl;
                } else {
                    std::string sid  = "0x" + hex.substr(0, 2);
                    std::string data = hex.size() > 2 ? hex.substr(2) : "";
                    std::string spaced;
                    for (size_t i = 0; i < data.size(); i += 2) {
                        spaced += data.substr(i, 2);
                        if (i + 2 < data.size()) spaced += " ";
                    }
                    std::vector<uint8_t> r;
                    if (!sendUds(sid, spaced, r)) {
                        std::cout << (gatewayOffline() ? "[原始] 网关离线，取消"
                                                       : "[原始] 超时未收到匹配响应") << std::endl;
                    } else {
                        std::cout << "[原始] 响应: " << bytesToHexStr(r) << std::endl;
                    }
                }
            }
            else {
                std::cout << "未知命令，输入 help 查看帮助" << std::endl;
            }
            std::cout << "> " << std::flush;
        }

        g_running.store(false);
        keepaliveOn = false;
        if (kaThread.joinable()) kaThread.join();
        std::cout << "\n[断开] ..." << std::endl;
        client.disconnect()->wait();
        std::cout << "[退出]" << std::endl;
    } catch (const mqtt::exception& ex) {
        std::cerr << "\n[错误] " << ex.what() << std::endl;
        keepaliveOn = false;
        if (kaThread.joinable()) kaThread.join();
        return 1;
    }
    return 0;
}