#include "mqtt_client.h"

#include <iostream>

class MqttClient::Callback : public virtual mqtt::callback {
public:
    MsgHandler handler;

    void connection_lost(const std::string& cause) override {
        std::cout << "[mqtt] connection lost: " << cause << std::endl;
    }
    void message_arrived(mqtt::const_message_ptr msg) override {
        if (handler) handler(msg->get_topic(), msg->to_string());
    }
    void delivery_complete(mqtt::delivery_token_ptr) override {}
};

MqttClient::MqttClient(): callback_(std::make_unique<Callback>()) {}

MqttClient::~MqttClient() {  }

void MqttClient::setMessageHandler(MqttClient::MsgHandler h) {
    callback_->handler = std::move(h);
}

bool MqttClient::connect(const std::string& server, const std::string& clientId) {
    client_.reset(new mqtt::async_client(server, clientId)); // 用最新配置重建
    client_->set_callback(*callback_);//获取对象引用
    try {
        mqtt::connect_options opts;
        opts.set_keep_alive_interval(20);
        opts.set_clean_session(true);
        client_->connect(opts)->wait();
        return true;
    } catch (const mqtt::exception& e) {
        std::cerr << "[mqtt] connect failed: " << e.what() << std::endl;
        return false;
    }
}

bool MqttClient::subscribe(const std::string& topic, int qos) {
    try {
        client_->subscribe(topic, qos)->wait();
        return true;
    } catch (const mqtt::exception& e) {
        std::cerr << "[mqtt] subscribe failed: " << e.what() << std::endl;
        return false;
    }
}

bool MqttClient::publish(const std::string& topic, const std::string& payload,
                         int qos, bool retained) {
    try {
        client_->publish(topic, payload.data(), payload.size(), qos, retained);
        return true;
    } catch (const mqtt::exception& e) {
        std::cerr << "[mqtt] publish failed: " << e.what() << std::endl;
        return false;
    }
}

void MqttClient::disconnect() {
    try {
        if (client_->is_connected())
            client_->disconnect()->wait();
    } catch (const mqtt::exception&) {}
}
