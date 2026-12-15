cmake_minimum_required(VERSION 3.22.1)
project(mqttisotpuds)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)# c++上面标准 不支持就报错，不降级
set(CMAKE_CXX_EXTENSIONS OFF)# 只用标准 C++，不用编译器私有扩展  GNU 扩展 增加可移植性

# 定位 Eclipse Paho MQTT。paho.mqtt.cpp 的 async_client 依赖 paho.mqtt.c 异步库。
find_library(PAHO_MQTT_CPP NAMES paho-mqttpp3 paho-mqtt3pp paho-cpp PATHS /usr/local/lib /usr/lib)
find_library(PAHO_MQTT_C NAMES paho-mqtt3a paho-mqtt3as PATHS /usr/local/lib /usr/lib)
find_path(PAHO_MQTT_INCLUDE_DIR mqtt/async_client.h PATHS /usr/local/include /usr/include)

if(NOT PAHO_MQTT_CPP OR NOT PAHO_MQTT_C OR NOT PAHO_MQTT_INCLUDE_DIR)
    message(FATAL_ERROR
            "Paho MQTT C/C++ not found. Install paho.mqtt.c and paho.mqtt.cpp first.\n"
            "  PAHO_MQTT_CPP=${PAHO_MQTT_CPP}\n"
            "  PAHO_MQTT_C=${PAHO_MQTT_C}\n"
            "  PAHO_MQTT_INCLUDE_DIR=${PAHO_MQTT_INCLUDE_DIR}")
endif()

message(STATUS "Paho C++ lib : ${PAHO_MQTT_CPP}")
message(STATUS "Paho C   lib : ${PAHO_MQTT_C}")
message(STATUS "Paho include : ${PAHO_MQTT_INCLUDE_DIR}")

find_package(Threads REQUIRED)

include_directories(${CMAKE_CURRENT_SOURCE_DIR}/include)
include_directories(${PAHO_MQTT_INCLUDE_DIR})

add_executable(mqttisotpuds
        src/main.cpp
        src/gateway.cpp
        src/mqtt_client.cpp
        src/can_client.cpp
        src/uds_client.cpp
)

target_link_libraries(mqttisotpuds
        ${PAHO_MQTT_CPP}
        ${PAHO_MQTT_C}
        Threads::Threads
)

add_executable(ecu_sim src/ecu_sim.cpp)
target_link_libraries(ecu_sim PRIVATE pthread)

add_executable(car_erect src/car_erect.cpp)
target_link_libraries(car_erect PRIVATE
        ${PAHO_MQTT_CPP}
        ${PAHO_MQTT_C}
        Threads::Threads
)

#cmake .. 时执行：
#┌─────────────────────────────────────────────┐
#│ 1. 设置 C++20 标准                           │
#│ 2. find_library 找 Paho 库文件               │
#│ 3. find_path 找 Paho 头文件                  │
#│ 4. 检查是否都找到，没找到就 FATAL_ERROR       │
#│ 5. find_package 找线程库                     │
#│ 6. 添加头文件搜索路径                        │
#│ 7. 定义两个可执行文件 target                 │
#│ 8. 给每个 target 链接依赖库                  │
#└─────────────────────────────────────────────┘
#↓
#cmake --build . 时执行：
#┌─────────────────────────────────────────────┐
#│ g++ -std=c++20 -I include -I /usr/local/include \
#│     src/*.cpp -o mqttisotpuds \
#│     -L/usr/local/lib -lpaho-mqttpp3 -lpaho-mqtt3a -pthread
#└─────────────────────────────────────────────┘
#find_library / find_path：手动定位本地安装的第三方库（因为 Paho 没提供 CMake config）
#find_package(Threads REQUIRED)：跨平台找线程库，生成 Threads::Threads 目标，比直接写 pthread 更规范
#整个 CMakeLists.txt 就是：设标准 → 找依赖 → 检查依赖 → 定义可执行文件 → 链接库