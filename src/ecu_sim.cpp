//
// Created by 谢稳 on 2026/12/9.
//
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>
#include <unistd.h>
#include <vector>
#include <sys/socket.h>
#include <sys/ioctl.h>
#include <net/if.h>
#include <linux/can.h>
#include <linux/can/raw.h>
#include <linux/can/isotp.h>

int main() {
    // 创建 ISO-TP socket
    int sock = ::socket(PF_CAN, SOCK_DGRAM, CAN_ISOTP);
    if (sock < 0) {
        perror("socket");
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

    printf("[ECU] listening on vcan0 rx=0x7E0 tx=0x7E8\n");

    while (true) {
        unsigned char buf[4096];
        ssize_t n = ::read(sock, buf, sizeof(buf));
        if (n < 0) {
            perror("read");
            continue;
        }

        printf("[ECU] received %zd bytes:", n);
        for (ssize_t i = 0; i < n; i++)
            printf(" %02X", buf[i]);
        printf("\n");

        // 检查是否是 ReadDataByIdentifier (0x22)
        // if (n >= 3 && buf[0] == 0x22) {
        //     // 构造 VIN 响应: 62 F1 90 + 17字节VIN + 填充
        //     // 总共 20 字节，会触发多帧传输
        //     unsigned char resp[20];
        //     resp[0] = 0x62;  // 正响应 SID = 0x22 + 0x40
        //     resp[1] = 0xF1;
        //     resp[2] = 0x90;
        //     // VIN: WVWZZZ1KZAW123456 (17字符)
        //     const char* vin = "WVWZZZ1KZAW123456";
        //     memcpy(&resp[3], vin, 17);
        //
        //     printf("[ECU] sending VIN response (%zu bytes)\n", sizeof(resp));
        //     ssize_t sent = ::write(sock, resp, sizeof(resp));
        //     if (sent < 0) {
        //         perror("write");
        //     } else {
        //         printf("[ECU] response sent\n");
        //     }
        // }

        //使用数组 减少手动计算
        // if (n >= 3 && buf[0] == 0x22) {
        //     // 构造 VIN 响应: 62 F1 90 + 17字节VIN + 填充
        //     const char vin[] = "WVWZZZ1KZAW123456";   // 17 字符 + '\0' = 18 字节
        //     std::vector<uint8_t> resp;
        //     resp.push_back(0x62);
        //     resp.push_back(0xF1);
        //     resp.push_back(0x90);
        //     resp.insert(resp.end(), vin, vin + 17);
        //
        //     printf("[ECU] sending VIN response (%zu bytes)\n", sizeof(resp));
        //     ssize_t sent = ::write(sock, resp.data(), resp.size());;
        //     if (sent < 0) {
        //         perror("write");
        //     } else {
        //         printf("[ECU] response sent\n");
        //     }
        // }

        //采用双层 switch 架构，外层按 SID 分发，内层按 DID/子功能分发，支持正响应和负响应（NRC）。
        if (n >= 1) {
            uint8_t sid = buf[0];   // 第一字节永远是 SID
            printf("[ECU] received SID = 0x%02X\n", sid);

            std::vector<uint8_t> resp;
            std::string resStr = "";
            switch (sid) {
                case 0x22: {
                    if (n < 3) {  // 至少需要 SID + DID(2字节)
                        resp = {0x7F, 0x22, 0x13};  // 长度错误
                        break;
                    }
                    // 从请求里取出 DID（2 字节，大端序）
                    uint16_t did = (buf[1] << 8) | buf[2];//buf1 左移8位 变成高8位数据 +8位补位0 与buf2 低八位合并
                    printf("[ECU] ReadDataByIdentifier request, DID = 0x%04X\n", did);

                    switch (did) {
                        case 0xF190:{//vin
                            resStr = "VIN";
                            // 构造 VIN 响应: 62 F1 90 + 17字节VIN + 填充
                            const char vin[] = "WVWZZZ1KZAW123456";   // 17 字符 + '\0' = 18 字节
                            static_assert(sizeof(vin) - 1 == 17, "VIN 必须是 17 位");
                            resp.push_back(0x62);
                            resp.push_back(0xF1);
                            resp.push_back(0x90);
                            resp.insert(resp.end(), vin, vin + 17);
                            break;
                        }
                        case 0xF191: {  // 硬件版本号（HWID）
                            resStr = "HWID";
                            const char hwid[] = "HW-1.2.3";   // 示例硬件版本
                            resp.push_back(0x62);
                            resp.push_back(0xF1);
                            resp.push_back(0x91);
                            resp.insert(resp.end(), hwid, hwid + sizeof(hwid) - 1);
                            break;
                        }

                        case 0xF193: {  // 软件版本号（SWID）
                            resStr = "SWID";
                            const char swid[] = "SW-2.0.1";   // 示例软件版本
                            resp.push_back(0x62);
                            resp.push_back(0xF1);
                            resp.push_back(0x93);
                            resp.insert(resp.end(), swid, swid + sizeof(swid) - 1);
                            break;
                        }

                        default: {  // 不支持的 DID，回负响应
                            resStr = "unsupported DID";
                            printf("[ECU] unsupported DID 0x%04X, sending negative response\n", did);
                            resp.push_back(0x7F);   // 负响应标识
                            resp.push_back(0x22);   // 原请求 SID
                            resp.push_back(0x31);   // NRC: requestOutOfRange（请求超出范围）
                            break;
                        }
                    }

                    break;
                }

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

            // ---------- 0x3E: TesterPresent ----------
            case 0x3E: {
                resStr = "TesterPresent";
                printf("[ECU] TesterPresent (keep-alive)\n");
                // 通常不需要响应，或者回 7E
                resp.push_back(0x7E);  // 正响应 SID = 0x3E + 0x40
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
                        resp.push_back(0x59);  // 正响应
                        resp.push_back(0x02);
                        // 这里可以填充实际的 DTC 数据，示例返回空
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
                printf("[ECU] sending %s response (%zu bytes)\n",resStr.c_str(), resp.size());
                ssize_t sent = ::write(sock, resp.data(), resp.size());;
                if (sent < 0) {
                    perror("write");
                } else {
                    printf("[ECU] response sent\n");
                }
            }else {
                printf("[ECU] %s sending error :resp is empty\n",resStr.c_str());
            }

        }
    }

    ::close(sock);
    return 0;
}