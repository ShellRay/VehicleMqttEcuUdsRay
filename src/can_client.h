#ifndef CAN_CLIENT_H
#define CAN_CLIENT_H

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

class CanClient {
public:
    CanClient() = default;
    ~CanClient();

    bool open(const std::string& iface, uint32_t txId, uint32_t rxId, bool extAddr);
    void close();

    int  send(const uint8_t* data, size_t len);   // 发送一整条 UDS 请求(内核自动分包)
    int  recv(std::vector<uint8_t>& out);         // 非阻塞收完整 UDS 响应
    int  fd() const { return fd_; }
    bool isOpen() const { return fd_ >= 0; }

private:
    int      fd_    = -1;
    uint32_t txId_  = 0;
    uint32_t rxId_  = 0;
};

#endif
