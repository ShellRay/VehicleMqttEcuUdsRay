//
// Created by 谢稳 on 2026/12/9.
//
#include <cstdint>
#include <cstdio>
#include <cstring>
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
        if (n >= 3 && buf[0] == 0x22) {
            // 构造 VIN 响应: 62 F1 90 + 17字节VIN + 填充
            const char vin[] = "WVWZZZ1KZAW123456";   // 17 字符 + '\0' = 18 字节
            std::vector<uint8_t> resp;
            resp.push_back(0x62);
            resp.push_back(0xF1);
            resp.push_back(0x90);
            resp.insert(resp.end(), vin, vin + 17);

            printf("[ECU] sending VIN response (%zu bytes)\n", sizeof(resp));
            ssize_t sent = ::write(sock, resp.data(), resp.size());;
            if (sent < 0) {
                perror("write");
            } else {
                printf("[ECU] response sent\n");
            }
        }

    }

    ::close(sock);
    return 0;
}