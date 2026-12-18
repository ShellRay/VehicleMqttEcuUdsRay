#include "gateway.h"

#include <atomic>
#include <cerrno>
#include <csignal>
#include <iostream>

#include <unistd.h>
#include <sys/epoll.h>
#include <sys/eventfd.h>
#include <sys/timerfd.h>

static std::atomic<bool> g_stop{false};
static void onSignal(int) { g_stop.store(true); }

Gateway::Gateway()
    : mqtt_() {}

Gateway::~Gateway() { stop(); }

void Gateway::stop() {
    running_ = false;
    if (mqtt_.isConnected()) {
        // 正常退出必须主动发 offline（LWT 只在异常断开时触发）；
        // waitMs=500 让 offline 落袋再 disconnect，避免发不出去
        mqtt_.publish(cfg_.statusTopic, R"({"status":"offline"})", 1, true, /*waitMs=*/500);
    }
    if (eventFd_ >= 0) { ::close(eventFd_); eventFd_ = -1; }
    if (timerFd_ >= 0) { ::close(timerFd_); timerFd_ = -1; }
    if (epollFd_ >= 0) { ::close(epollFd_); epollFd_ = -1; }
    can_.close();
    mqtt_.disconnect();
}

bool Gateway::start(const Config& config) {
    cfg_ = config;
    std::signal(SIGINT, onSignal);
    std::signal(SIGTERM, onSignal);

    // 1. 先打开本地 CAN（本地实时链路优先）
    if (!can_.open(cfg_.canIface, cfg_.txId, cfg_.rxId, cfg_.extAddr)) {
        std::cerr << "[gateway] CAN open failed on " << cfg_.canIface << std::endl;
        return false;
    }
    std::cout << "[gateway] ISO-TP ready on " << cfg_.canIface
              << " tx=0x" << std::hex << cfg_.txId
              << " rx=0x" << cfg_.rxId << std::dec << std::endl;

    // 2. 再连接 MQTT，失败时指数退避重试，Ctrl+C 可中断
    mqtt_.setMessageHandler([this](const std::string& t, const std::string& p) {
        onMqttMessage(t, p);
    });
    mqtt_.setStateHandler([](bool up, const std::string& cause) {
        std::cout << "[gateway] MQTT " << (up ? "UP" : "DOWN")
                  << " (" << cause << ")" << std::endl;
    });
    if (!mqtt_.connect(cfg_.mqttBroker, cfg_.mqttClientId, cfg_.statusTopic,
                       [] { return g_stop.load(); })) {
        can_.close();
        return false;
    }
    if (!mqtt_.subscribe(cfg_.requestTopic, cfg_.mqttQos)) {
        can_.close();
        mqtt_.disconnect();
        return false;
    }
    std::cout << "[gateway] subscribed to " << cfg_.requestTopic << std::endl;

    // 3. 建 epoll / eventfd / timerfd ...（后面保持不变）
    epollFd_ = epoll_create1(0);
    eventFd_ = eventfd(0, EFD_NONBLOCK | EFD_CLOEXEC);
    timerFd_ = timerfd_create(CLOCK_MONOTONIC, TFD_NONBLOCK | TFD_CLOEXEC);

    struct epoll_event ev{};
    ev.events  = EPOLLIN;
    ev.data.fd = can_.fd();
    epoll_ctl(epollFd_, EPOLL_CTL_ADD, can_.fd(), &ev);

    ev.events  = EPOLLIN;
    ev.data.fd = eventFd_;
    epoll_ctl(epollFd_, EPOLL_CTL_ADD, eventFd_, &ev);

    struct itimerspec ts{};
    ts.it_interval.tv_sec  = 0;
    ts.it_interval.tv_nsec = 100 * 1000 * 1000;
    ts.it_value            = ts.it_interval;
    timerfd_settime(timerFd_, 0, &ts, nullptr);
    ev.events  = EPOLLIN;
    ev.data.fd = timerFd_;
    epoll_ctl(epollFd_, EPOLL_CTL_ADD, timerFd_, &ev);

    running_ = true;
    std::cout << "[gateway] entering event loop (Ctrl+C to stop)" << std::endl;

    // ... 后面事件循环不变

    struct epoll_event events[8];
    while (running_ && !g_stop.load()) {
        int n = epoll_wait(epollFd_, events, 8, 200);
        if (n < 0) {
            if (errno == EINTR) continue;
            break;
        }
        for (int i = 0; i < n; ++i) {
            int fd = events[i].data.fd;
            if (fd == can_.fd()) {
                readCan();
            } else if (fd == eventFd_) {
                drainEventFd();
                pump();
            } else if (fd == timerFd_) {
                drainTimerFd();
                checkTimeout();
            }
        }
    }

    stop();
    return true;
}

void Gateway::onMqttMessage(const std::string& topic, const std::string& payload) {
    (void)topic;
    {
        std::lock_guard<std::mutex> lk(mtx_);
        mqttQueue_.emplace_back(topic, payload);
    }
    uint64_t one = 1;
    if (::write(eventFd_, &one, sizeof(one)) < 0) {
        // 忽略，eventfd 写失败几乎不可能
    }
}

// eventfd/timerfd 被触发后，必须读一下才能让 epoll 知道"处理完了、可以再次触发"。while(read>0) 是把累计值一次性读干（比如 Paho 连续写了好几次，计数累加成几，这里全读掉）。drain 就是"排空"的意思
void Gateway::drainEventFd() {
    uint64_t v;
    while (::read(eventFd_, &v, sizeof(v)) > 0) {}
}

void Gateway::drainTimerFd() {
    uint64_t v;
    while (::read(timerFd_, &v, sizeof(v)) > 0) {}
}

void Gateway::pump() {
    // 第一段：把 MQTT 队列里所有消息解析成 Pending，塞进 pending_
    while (true) {
        std::pair<std::string, std::string> msg;
        {
            std::lock_guard<std::mutex> lk(mtx_);
            if (mqttQueue_.empty()) break;
            msg = std::move(mqttQueue_.front());
            mqttQueue_.pop_front();
        }
        UdsCommand cmd = UdsClient::parseCommand(msg.second);// JSON → 命令
        if (cmd.sid == 0) {
            std::cerr << "[gateway] bad JSON: " << msg.second << std::endl;
            continue;
        }
        Pending p;
        p.bytes         = UdsClient::buildRequest(cmd);// 命令 → 22 F1 90
        p.responseTopic = cmd.responseTopic.empty() ? cfg_.responseTopic : cmd.responseTopic;
        pending_.push_back(std::move(p));
    }
    // 第二段：柜台空着 且 排队区有人 → 取队头 发上 CAN
    if (inFlightIdle() && !pending_.empty()) {
        inflight_ = std::move(pending_.front());
        pending_.pop_front();
        int sent = can_.send(inflight_.bytes.data(), inflight_.bytes.size());
        if (sent > 0) {
            std::cout << "[gateway] ->CAN req: " << UdsClient::hexDump(inflight_.bytes) << std::endl;
            inflight_.sendTime = std::chrono::steady_clock::now();
        } else {
            std::cerr << "[gateway] CAN send failed" << std::endl;
            std::string err = "{\"ok\":false,\"error\":\"can send failed\"}";
            mqtt_.publish(inflight_.responseTopic, err, cfg_.mqttQos);
            inflight_ = Pending{};
        }
    }
}

void Gateway::readCan() {
    std::vector<uint8_t> resp;
    int n = can_.recv(resp);
    if (n < 0) return;   // EAGAIN, 暂无完整报文 // EAGAIN，半路帧/没读完，下次再来

    UdsResponse ur;
    ur.valid = (n > 0);
    ur.raw   = std::move(resp);

    if (UdsClient::isResponsePending(ur)) {
        std::cout << "[gateway] <-CAN 0x78 pending, keep waiting" << std::endl;
        inflight_.sendTime = std::chrono::steady_clock::now();
        return;
    }

    std::cout << "[gateway] <-CAN rsp: " << UdsClient::hexDump(ur.raw) << std::endl;
    std::string outJson = UdsClient::toJson(ur);
    mqtt_.publish(inflight_.responseTopic, outJson, cfg_.mqttQos);
    std::cout << "[gateway] ->MQTT " << outJson << std::endl;

    inflight_ = Pending{};   // 释放 CAN
    pump();                  // 继续发下一条
}

void Gateway::checkTimeout() {
    if (inFlightIdle()) return;
    auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::steady_clock::now() - inflight_.sendTime).count();
    if (ms > cfg_.udsTimeoutMs) {
        std::cout << "[gateway] UDS timeout after " << ms << "ms" << std::endl;
        std::string err = "{\"ok\":false,\"error\":\"uds timeout\"}";
        mqtt_.publish(inflight_.responseTopic, err, cfg_.mqttQos);
        inflight_ = Pending{};
        pump();
    }
}


// cfg_ = config;                              // ① 覆盖配置
// std::signal(SIGINT, onSignal);              // ② 挂信号
// std::signal(SIGTERM, onSignal);
//
// mqtt_.setMessageHandler( {       // ③ 把回调绑到 onMqttMessage
//     onMqttMessage(t, p);
// });
// if (!mqtt_.connect()) return false;         // ④ 连 broker
// if (!mqtt_.subscribe(...)) return false;    // ⑤ 订阅 request topic
//
// if (!can_.open(...)) { ...; return false; } // ⑥ 打开 ISO-TP socket
//
// epollFd_  = epoll_create1(0);               // ⑦ 建三个 fd
// eventFd_  = eventfd(0, EFD_NONBLOCK | EFD_CLOEXEC);
// timerFd_  = timerfd_create(CLOCK_MONOTONIC, TFD_NONBLOCK | TFD_CLOEXEC);
//
// epoll_ctl(... can_.fd() ...);               // ⑧ 把 CAN、eventfd 注册进 epoll
//
// ts.it_interval.tv_nsec = 100*1000*1000;     // ⑨ 定时器：每 100ms 响一次
// timerfd_settime(timerFd_, 0, &ts, nullptr);
// epoll_ctl(... timerFd_ ...);                // 注册进 epoll
// ⑦ 的 EFD_NONBLOCK（非阻塞）和 EFD_CLOEXEC（exec 时自动关，防 fd 泄漏给子进程）是标配。
// ⑨ CLOCK_MONOTONIC 单调时钟，不受系统改时间影响，专用于计时

// 【云端/终端4 发请求】
//    MQTT request → Paho回调线程 onMqttMessage
//                        ├─ 加锁入队 mqttQueue_
//                        └─ write(eventfd) ──┐
//                                             ↓ 唤醒
// 【主线程 epoll_wait 醒】─ eventfd可读 → drainEventFd + pump
//                        pump: JSON→buildRequest→pending_；
//                              若inflight空 → 取队头 can_.send → ->CAN req: 22 F1 90
//                              记 sendTime，占住 inflight_
//                                             ↓（ECU 处理）
// 【主线程 epoll_wait 醒】─ CAN fd可读 → readCan
//                        ├─ 0x78 pending？→ 重置 sendTime，继续等
//                        └─ 正常 → toJson → mqtt_.publish → <-CAN rsp / ->MQTT
//                           inflight_释放 → pump() 发下一条
// 【每100ms timerfd醒】 ──→ checkTimeout：等太久 → 回 error → 释放 → pump()
//
// 【Ctrl+C】 → g_stop=true → while 退出 → stop() 关所有资源

//为何选择epoll
//可扩展性思维：真实车机网关后面可能要监听很多路 CAN（动力域、车身域、仪表域各一个 socket）、还要接多个传感器 fd。fd 从 3 涨到几十上百时，epoll 的优势才真正显现。先用 epoll 是为将来留余地。
// Linux 服务端的事实标准：写 Linux 网络/IO 程序，epoll 是肌肉记忆
// 边缘触发(ET) 潜力：本项目用的是默认的水平触发(LT)，没用上 ET，但 epoll 支持，poll 不支持。

// struct pollfd fds[3];
// fds[0] = {can_.fd(),   POLLIN, 0};
// fds[1] = {eventFd_,    POLLIN, 0};
// fds[2] = {timerFd_,    POLLIN, 0};
//
// while (running_ && !g_stop.load()) {
//     int n = poll(fds, 3, 200);              // 和 epoll_wait 几乎对称
//     if (n < 0) { if (errno == EINTR) continue; break; }
//     if (fds[0].revents & POLLIN) readCan();
//     if (fds[1].revents & POLLIN) { drainEventFd(); pump(); }
//     if (fds[2].revents & POLLIN) { drainTimerFd(); checkTimeout(); }
// }

// 如果多客户端怎么处理clientid
// A 网关要改什么
// 订阅改成通配符： +
// cpp
// mqtt_.subscribe("/vehicle/vin123/client/+/request", qos);
// onMqttMessage(topic, payload) 不能再 (void)topic，要解析 topic 里的 clientId：
//
// text
// /vehicle/vin123/client/CarErect_1234/request
//                         ^^^^^^^^^^^^^^
// 入队时把来源 responseTopic 一起带上：
//
// cpp
// /vehicle/vin123/client/CarErect_1234/response

