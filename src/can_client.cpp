#include "can_client.h"

#include <cstring>
#include <cerrno>

#include <sys/ioctl.h>
#include <sys/socket.h>
#include <net/if.h>
#include <unistd.h>
#include <fcntl.h>

#include <linux/can.h>
#include <linux/can/raw.h>
#include <linux/can/isotp.h>

CanClient::~CanClient() { close(); }

void CanClient::close() {
    if (fd_ >= 0) { ::close(fd_); fd_ = -1; }
}

bool CanClient::open(const std::string& iface, uint32_t txId, uint32_t rxId, bool extAddr) {
    txId_ = txId; rxId_ = rxId;

    fd_ = ::socket(PF_CAN, SOCK_DGRAM, CAN_ISOTP);
    if (fd_ < 0) {
        perror("socket(PF_CAN, SOCK_RAW, CAN_ISOTP)");  // 加这行
        return false;
    }


    struct ifreq ifr{};
    std::strncpy(ifr.ifr_name, iface.c_str(), IFNAMSIZ - 1);
    if (ioctl(fd_, SIOCGIFINDEX, &ifr) < 0) {
        perror("ioctl(SIOCGIFINDEX)");  // 加这行
        close();
        return false;
    }

    struct sockaddr_can addr{};
    addr.can_family  = AF_CAN;
    addr.can_ifindex = ifr.ifr_ifindex;
    // ISO-TP 复用 sockaddr_can 的 tp 结构作为收/发地址
    addr.can_addr.tp.tx_id = txId;   // 我们发出的请求地址
    addr.can_addr.tp.rx_id = rxId;   // 我们监听接收的响应地址

    if (extAddr) {
        struct can_isotp_options opts{};
        opts.flags = CAN_ISOTP_EXTEND_ADDR;
        setsockopt(fd_, SOL_CAN_ISOTP, CAN_ISOTP_OPTS, &opts, sizeof(opts));
    }

    if (bind(fd_, reinterpret_cast<struct sockaddr*>(&addr), sizeof(addr)) < 0) {
        close();
        perror("bind(sockaddr_can)");  // 加这行
        return false;
    }

    int fl = fcntl(fd_, F_GETFL, 0);
    if (fl < 0) fl = 0;
    fcntl(fd_, F_SETFL, fl | O_NONBLOCK);   // 交给 epoll 事件循环
    return true;
}

int CanClient::send(const uint8_t* data, size_t len) {
    return static_cast<int>(::send(fd_, data, len, 0));
}

int CanClient::recv(std::vector<uint8_t>& out) {
    uint8_t buf[4096];
    int n = static_cast<int>(::recv(fd_, buf, sizeof(buf), 0));
    if (n > 0) {
        out.assign(buf, buf + n);
        return n;
    } else if (n == 0) {
        return 0;
    } else {
        return -1;   // EAGAIN / EWOULDBLOCK: 暂时无数据
    }
}
