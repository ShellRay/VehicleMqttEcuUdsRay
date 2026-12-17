
//
// Created by 谢稳 on 2026/12/9.
// 增加了 S3 会话保活超时机制（5s 无诊断请求自动回落默认会话并清除安全解锁状态）
//
#include <cerrno>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <string>
#include <unistd.h>
#include <vector>
#include <sys/socket.h>
#include <sys/ioctl.h>
#include <sys/time.h>
#include <net/if.h>
#include <linux/can.h>
#include <linux/can/raw.h>
#include <linux/can/isotp.h>

using clock_ = std::chrono::steady_clock;
using ms_    = std::chrono::milliseconds;

// ===== 全局状态 =====
static bool     securityUnlocked = false;
static uint32_t lastSeed = 0;            // 上次发送的种子，用于校验密钥
static uint8_t  currentSession = 0x01;   // 当前会话：0x01默认 / 0x02编程 / 0x03扩展

// ===== S3 会话保活定时器（ISO 14229 S3_server）=====
static const long S3_SERVER_MS = 5000;   // 非默认会话下 5 秒内无请求则回落默认会话
static auto lastRequestTime = clock_::now();  // 上一次收到诊断请求的时刻

// 生成随机种子（示例用时间，真实场景用真随机数）
static uint32_t generateSeed() {
    uint32_t s = (uint32_t)(time(nullptr) & 0xFFFFFFFF);
    if (s == 0) s = 0x12345678;
    return s;
}

// ===== 简单的种子-密钥算法（示例用，真实车厂用 AES/自定义算法）=====
// 规则：key = seed XOR 0x12345678
static uint32_t computeKey(uint32_t seed) {
    return seed ^ 0x12345678;
}

// S3 超时检查：非默认会话且空闲超过 S3_SERVER_MS，则回落默认会话 + 清除安全状态
static void checkS3Timeout() {
    if (currentSession == 0x01) return;   // 默认会话本就不需要保活
    long idle = std::chrono::duration_cast<ms_>(clock_::now() - lastRequestTime).count();
    if (idle >= S3_SERVER_MS) {
        printf("[ECU] S3 timeout (%ldms idle) -> fallback to DEFAULT session, security LOCKED\n", idle);
        currentSession   = 0x01;
        securityUnlocked = false;
        lastSeed         = 0;
    }
}

int main() {
    // 创建 ISO-TP socket
    int sock = ::socket(PF_CAN, SOCK_DGRAM, CAN_ISOTP);
    if (sock < 0) {
        perror("socket");
        return 1;
    }

    // 关键：给 socket 设置接收超时（500ms），否则 read 会一直阻塞，无法巡检 S3
    struct timeval tv;
    tv.tv_sec  = 0;
    tv.tv_usec = 500000;  // 500ms
    if (::setsockopt(sock, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv)) < 0) {
        perror("setsockopt SO_RCVTIMEO");
        return 1;
    }

    // 获取 vcan0 索引
    struct ifreq ifr;
    memset(&ifr, 0, sizeof(ifr));
    strncpy(ifr.ifr_name, "vcan0", IFNAMSIZ - 1);
    if (::ioctl(sock, SIOCGIFINDEX, &ifr) < 0) {
        perror("ioctl");
        return 1;
    }

    // 绑定地址（和网关相反）
    struct sockaddr_can addr;
    memset(&addr, 0, sizeof(addr));
    addr.can_family = AF_CAN;
    addr.can_ifindex = ifr.ifr_ifindex;
    addr.can_addr.tp.tx_id = 0x7E8;   // ECU 发送地址
    addr.can_addr.tp.rx_id = 0x7E0;   // ECU 接收地址

    if (::bind(sock, (struct sockaddr*)&addr, sizeof(addr)) < 0) {
        perror("bind");
        return 1;
    }

    printf("[ECU] listening on vcan0 rx=0x7E0 tx=0x7E8 (S3 timeout = %ldms)\n", S3_SERVER_MS);
    lastRequestTime = clock_::now();  // 启动基准时刻

    while (true) {
        // 每轮先巡检 S3 是否超时（read 最多阻塞 500ms，所以这里约 500ms 检查一次）
        checkS3Timeout();

        unsigned char buf[4096];
        ssize_t n = ::read(sock, buf, sizeof(buf));
        if (n < 0) {
            // EAGAIN/EWOULDBLOCK 表示接收超时，不是错误，回到循环顶部继续巡检 S3
            if (errno == EAGAIN || errno == EWOULDBLOCK || errno == ETIMEDOUT)
                continue;
            perror("read");
            continue;
        }

        // 收到任何诊断请求，都重置 S3 定时器
        lastRequestTime = clock_::now();

        printf("[ECU] received %zd bytes:", n);
        for (ssize_t i = 0; i < n; i++)
            printf(" %02X", buf[i]);
        printf("\n");

        if (n >= 1) {
            uint8_t sid = buf[0];   // 第一字节永远是 SID
            printf("[ECU] received SID = 0x%02X (current session 0x%02X)\n", sid, currentSession);

            std::vector<uint8_t> resp;
            std::string resStr = "";
            switch (sid) {
                // ---------- 0x10: DiagnosticSessionControl ----------
                case 0x10: {
                    if (n < 2) {
                        resStr = "error length";
                        resp = {0x7F, 0x10, 0x13};  // 长度错误
                        break;
                    }
                    uint8_t subfunc = buf[1];  // 子功能：0x01默认/0x02编程/0x03扩展
                    printf("[ECU] DiagnosticSessionControl, subfunction = 0x%02X\n", subfunc);

                    switch (subfunc) {
                        case 0x01:  // 默认会话
                        case 0x02:  // 编程会话
                        case 0x03:  // 扩展会话
                            // 切换会话时重置安全状态
                            securityUnlocked = false;
                            lastSeed = 0;
                            currentSession = subfunc;          // 记录当前会话
                            lastRequestTime = clock_::now();   // 进入非默认会话，启动 S3
                            printf("[ECU] session changed to 0x%02X, security reset, S3 timer started\n", subfunc);

                            resStr = "DiagnosticSessionControl";
                            resp.push_back(0x50);  // 正响应 SID = 0x10 + 0x40
                            resp.push_back(subfunc);
                            // 可以追加 P2/P2* 时间参数（4字节），这里简化
                            break;
                        default:
                            resStr = "DiagnosticSessionControl";
                            printf("[ECU] unsupported subfunction 0x%02X\n", subfunc);
                            resp = {0x7F, 0x10, 0x12};  // subFunctionNotSupported
                            break;
                    }
                    break;
                }

                // ---------- 0x3E: TesterPresent（保活心跳）----------
                case 0x3E: {
                    resStr = "TesterPresent";
                    printf("[ECU] TesterPresent (keep-alive), S3 timer reset\n");
                    resp.push_back(0x7E);  // 正响应 SID = 0x3E + 0x40
                    break;
                }

                // ---------- 0x27: SecurityAccess ----------
                case 0x27: {
                    if (n < 2) {
                        resp = {0x7F, 0x27, 0x13};  // incorrectMessageLength
                        break;
                    }
                    uint8_t subfunc = buf[1];
                    printf("[ECU] SecurityAccess, subfunction = 0x%02X\n", subfunc);

                    switch (subfunc) {
                        // ----- 0x01: 请求种子 (requestSeed) -----
                        case 0x01: {

                            if (currentSession == 0x01) {
                                resp = {0x7F, 0x27, 0x7F};   // serviceNotSupportedInActiveSession
                                break;
                            }

                            if (securityUnlocked) {
                                // 已解锁，返回种子为 0 表示"无需解锁"
                                printf("[ECU] already unlocked, seed = 0\n");
                                resp = {0x67, 0x01, 0x00, 0x00, 0x00, 0x00};
                            } else {
                                lastSeed = generateSeed();
                                printf("[ECU] sending seed = 0x%08X\n", lastSeed);
                                resp.push_back(0x67);
                                resp.push_back(0x01);
                                // 种子 4 字节，大端序
                                resp.push_back((lastSeed >> 24) & 0xFF);
                                resp.push_back((lastSeed >> 16) & 0xFF);
                                resp.push_back((lastSeed >> 8) & 0xFF);
                                resp.push_back(lastSeed & 0xFF);
                            }
                            break;
                        }

                        // ----- 0x02: 发送密钥 (sendKey) -----
                        case 0x02: {
                            if (n < 6) {  // SID + subfunc + key(4字节) = 6
                                resp = {0x7F, 0x27, 0x13};
                                break;
                            }
                            if (securityUnlocked) {
                                printf("[ECU] already unlocked\n");
                                resp = {0x67, 0x02};  // 正响应，无需再验证
                                break;
                            }
                            if (lastSeed == 0) {
                                // 没请求过种子就直接发密钥
                                printf("[ECU] no seed requested yet\n");
                                resp = {0x7F, 0x27, 0x24};  // requestSequenceError
                                break;
                            }

                            uint32_t key = ((uint32_t)buf[2] << 24) |
                                           ((uint32_t)buf[3] << 16) |
                                           ((uint32_t)buf[4] << 8)  |
                                           (uint32_t)buf[5];
                            printf("[ECU] received key = 0x%08X\n", key);

                            uint32_t expectedKey = computeKey(lastSeed);
                            if (key == expectedKey) {
                                printf("[ECU] key correct, UNLOCKED!\n");
                                securityUnlocked = true;
                                lastSeed = 0;  // 清除种子，防止重放
                                resp = {0x67, 0x02};
                            } else {
                                printf("[ECU] key WRONG! expected 0x%08X\n", expectedKey);
                                lastSeed = 0;  // 密钥错误，清除种子，必须重新请求
                                resp = {0x7F, 0x27, 0x35};  // invalidKey
                            }
                            break;
                        }

                        default:
                            printf("[ECU] unsupported SecurityAccess subfunction 0x%02X\n", subfunc);
                            resp = {0x7F, 0x27, 0x12};  // subFunctionNotSupported
                            break;
                    }
                    break;
                }

                // ---------- 0x22: ReadDataByIdentifier ----------
                case 0x22: {
                    if (n < 3) {  // 至少需要 SID + DID(2字节)
                        resp = {0x7F, 0x22, 0x13};  // 长度错误
                        break;
                    }
                    uint16_t did = (buf[1] << 8) | buf[2];
                    printf("[ECU] ReadDataByIdentifier request, DID = 0x%04X\n", did);

                    switch (did) {
                        case 0xF190: {  // VIN（公开，不需要解锁）
                            resStr = "VIN";
                            const char vin[] = "WVWZZZ1KZAW123456";
                            static_assert(sizeof(vin) - 1 == 17, "VIN 必须是 17 位");
                            resp.push_back(0x62);
                            resp.push_back(0xF1);
                            resp.push_back(0x90);
                            resp.insert(resp.end(), vin, vin + 17);
                            break;
                        }
                        case 0xF191: {  // 硬件版本号（受保护，需要解锁）

                            if (currentSession == 0x01 || !securityUnlocked) {
                                printf("[ECU] access denied: session=0x%02X unlocked=%d\n",
                                       currentSession, securityUnlocked);
                                resp = {0x7F, 0x22, 0x33};
                            } else {
                                resStr = "HWID";
                                const char hwid[] = "HW-1.2.3";
                                resp.push_back(0x62);
                                resp.push_back(0xF1);
                                resp.push_back(0x91);
                                resp.insert(resp.end(), hwid, hwid + sizeof(hwid) - 1);
                            }

                            break;
                        }
                        case 0xF193: {  // 软件版本号
                            resStr = "SWID";
                            const char swid[] = "SW-2.0.1";
                            resp.push_back(0x62);
                            resp.push_back(0xF1);
                            resp.push_back(0x93);
                            resp.insert(resp.end(), swid, swid + sizeof(swid) - 1);
                            break;
                        }
                        default: {
                            resStr = "unsupported DID";
                            printf("[ECU] unsupported DID 0x%04X, sending negative response\n", did);
                            resp = {0x7F, 0x22, 0x31};  // requestOutOfRange
                            break;
                        }
                    }
                    break;
                }

                // ---------- 0x19: ReadDTCInformation ----------
                case 0x19: {
                    if (n < 2) {
                        resStr = "ReadDTCInformation length error";
                        resp = {0x7F, 0x19, 0x13};
                        break;
                    }
                    uint8_t subfunc = buf[1];
                    printf("[ECU] ReadDTCInformation, subfunction = 0x%02X\n", subfunc);
                    resStr = "ReadDTCInformation";
                    switch (subfunc) {
                        case 0x02:  // 报告已存储的 DTC
                            resp = {0x59, 0x02};
                            break;
                        default:
                            resp = {0x7F, 0x19, 0x12};
                            break;
                    }
                    break;
                }

                // ---------- 其他未实现的 SID ----------
                default: {
                    resStr = "unsupported SID";
                    printf("[ECU] unsupported SID 0x%02X\n", sid);
                    resp = {0x7F, sid, 0x11};  // serviceNotSupported
                    break;
                }
            }

            if (!resp.empty()) {
                printf("[ECU] sending %s response (%zu bytes)\n", resStr.c_str(), resp.size());
                ssize_t sent = ::write(sock, resp.data(), resp.size());
                if (sent < 0) {
                    perror("write");
                } else {
                    printf("[ECU] response sent\n");
                }
            } else {
                printf("[ECU] %s sending error :resp is empty\n", resStr.c_str());
            }
        }
    }

    ::close(sock);
    return 0;
}