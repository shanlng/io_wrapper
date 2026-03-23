# xr_io

`xr_io` 是一个独立于 ROS 的通用 IO 通信库，面向 Linux 平台，使用 **thread + epoll** 模式统一管理 SocketCAN、串口等 POSIX 文件描述符设备。

它的目标很简单：把“设备打开、fd 注册、epoll 轮询、回调分发、线程安全写入、错误处理”这些每个驱动都会重复写一遍的样板逻辑，收敛成一套可复用基础设施。

## 特性

- **ROS 无关**：库本身不依赖 `rclcpp` 或任意 ROS 消息类型
- **统一抽象**：所有设备都实现 `IoDevice`
- **IO 复用**：`IoManager` 使用单后台线程 + `epoll_wait()` 统一监听所有设备
- **进程级单例**：同一进程下可注册多个不同类型 IO 设备及回调函数
- **线程安全写入**：每个设备独立写锁，避免并发写冲突
- **直接面向底层 fd**：适合驱动、bridge、工具程序、测试程序
- **易扩展**：新增设备类型只需继承 `IoDevice`

## 架构概览

```text
                    ┌─────────────────────────────┐
                    │         User Code           │
                    │ registerDevice(dev, cb)     │
                    │ write(device_id, data, len) │
                    └──────────────┬──────────────┘
                                   │
                                   ▼
                    ┌─────────────────────────────┐
                    │         IoManager           │
                    │  - singleton                │
                    │  - epoll_fd                 │
                    │  - event_fd                 │
                    │  - fd_map / id_map          │
                    └──────────────┬──────────────┘
                                   │ epoll thread
                                   ▼
                    ┌─────────────────────────────┐
                    │        epoll_wait()         │
                    │  EPOLLIN  -> readData()     │
                    │  EPOLLERR -> ErrorCallback  │
                    │  EPOLLHUP -> ErrorCallback  │
                    └──────────────┬──────────────┘
                                   │
                  ┌────────────────┴────────────────┐
                  ▼                                 ▼
        ┌───────────────────┐             ┌───────────────────┐
        │  SocketCanDevice  │             │   SerialDevice    │
        │  PF_CAN / RAW fd  │             │ termios serial fd │
        └───────────────────┘             └───────────────────┘
```

## 目录结构

```text
xr_io/
├── CMakeLists.txt
├── package.xml
├── include/xr_io/
│   ├── io_device.h
│   ├── io_manager.h
│   ├── socketcan_device.h
│   ├── serial_device.h
│   └── xr_io.h
├── src/
│   ├── io_manager.cpp
│   ├── socketcan_device.cpp
│   └── serial_device.cpp
├── test/
│   └── test_io_manager.cpp
└── example/
    └── can_loopback.cpp
```

## 编译

### 1. 作为普通 CMake 项目编译

```bash
cd xr_io
mkdir -p build && cd build
cmake .. -DCMAKE_BUILD_TYPE=Debug -DXR_IO_BUILD_EXAMPLES=ON
make -j$(nproc)
ctest --output-on-failure
```

### 2. 在 ROS2 workspace 中通过 colcon 编译

```bash
cd /home/xr/workspace
source install/setup.bash
colcon build --packages-select xr_io
```

> `xr_io` 是 ament 包，但库本身不依赖 ROS 运行时。它只是为了让其他 ROS2 包能通过 `find_package(xr_io REQUIRED)` 直接链接。

## 快速开始

### 头文件

如果你想一把梭，可以直接：

```cpp
#include "xr_io/xr_io.h"
```

也可以按需引入：

```cpp
#include "xr_io/io_device.h"
#include "xr_io/io_manager.h"
#include "xr_io/socketcan_device.h"
#include "xr_io/serial_device.h"
```

## 示例 1：SocketCAN

```cpp
#include <linux/can.h>
#include "xr_io/xr_io.h"

int main() {
    auto device = std::make_shared<xr::io::SocketCanDevice>(
        xr::io::CanDeviceConfig{"can0", false});

    auto& io = xr::io::IoManager::instance();
    bool ok = io.registerDevice(
        device,
        [](const std::string& id, const uint8_t* data, size_t len) {
            if (len < sizeof(struct can_frame)) return;
            const auto* frame = reinterpret_cast<const struct can_frame*>(data);
            (void)id;
            // handle frame
        },
        [](const std::string& id, int err, const std::string& msg) {
            (void)id; (void)err; (void)msg;
        });

    if (!ok) return 1;

    io.start();

    struct can_frame tx{};
    tx.can_id = 0x123;
    tx.can_dlc = 2;
    tx.data[0] = 0xAA;
    tx.data[1] = 0x55;
    io.write("can:can0", reinterpret_cast<const uint8_t*>(&tx), sizeof(tx));

    io.unregisterDevice("can:can0");
    io.stop();
    return 0;
}
```

## 示例 2：串口

```cpp
#include "xr_io/xr_io.h"

int main() {
    xr::io::SerialDeviceConfig cfg;
    cfg.port = "/dev/ttyACM0";
    cfg.baud_rate = 115200;
    cfg.data_bits = 8;
    cfg.parity = 'N';
    cfg.stop_bits = 1;

    auto device = std::make_shared<xr::io::SerialDevice>(cfg);
    auto& io = xr::io::IoManager::instance();

    io.registerDevice(device,
        [](const std::string& id, const uint8_t* data, size_t len) {
            (void)id; (void)data; (void)len;
            // parse raw bytes
        });

    io.start();

    const uint8_t payload[] = {0xAA, 0x01, 0x02, 0x03};
    io.write("serial:/dev/ttyACM0", payload, sizeof(payload));

    io.unregisterDevice("serial:/dev/ttyACM0");
    io.stop();
    return 0;
}
```

## API 说明

### `xr::io::IoDevice`

所有设备实现的抽象基类：

| 接口 | 作用 |
| ---- | ---- |
| `open()` | 打开设备 |
| `close()` | 关闭设备 |
| `getFd()` | 返回底层 fd，供 epoll 注册 |
| `readData()` | 非阻塞读取原始字节 |
| `writeData()` | 写原始字节 |
| `deviceId()` | 返回唯一设备标识，如 `can:can0` |
| `status()` | 返回当前状态 |

### `xr::io::IoManager`

进程级单例，负责：

- 注册 / 注销设备
- epoll 线程生命周期
- `EPOLLIN` 事件读取与回调分发
- `EPOLLERR` / `EPOLLHUP` 错误处理
- 线程安全写入

常用接口：

```cpp
auto& mgr = xr::io::IoManager::instance();
mgr.registerDevice(device, read_cb, err_cb);
mgr.start();
mgr.write(device_id, data, len);
mgr.unregisterDevice(device_id);
mgr.stop();
```

### 回调说明

```cpp
using ReadCallback =
    std::function<void(const std::string& device_id, const uint8_t* data, size_t len)>;

using ErrorCallback =
    std::function<void(const std::string& device_id, int error_code, const std::string& message)>;
```

注意：

- 回调在 epoll 线程中执行
- 不要在回调里做长时间阻塞操作
- 不要在回调里直接调用 `registerDevice()` / `unregisterDevice()`

## SocketCAN 说明

`SocketCanDevice` 使用 Linux SocketCAN 原生接口：

- `socket(PF_CAN, SOCK_RAW, CAN_RAW)`
- 可选 `CAN_RAW_FD_FRAMES`
- `ioctl(SIOCGIFINDEX)` 获取接口索引
- `bind()` 绑定到 `can0` / `vcan0`
- `fcntl(..., O_NONBLOCK)` 非阻塞读写

收到的数据是原始：

- `struct can_frame`
- 或 `struct canfd_frame`

也就是说，`xr_io` 不做协议转换，完全把解释权留给上层。

## Serial 说明

`SerialDevice` 使用 POSIX `termios`：

- 支持常见波特率
- 支持 5/6/7/8 data bits
- 支持 `N/E/O` parity
- 支持 1/2 stop bits
- 可选 RTS/CTS 硬件流控

同样，返回的是原始字节流，协议解析交给调用方。

## 如何扩展新的 IO 类型

比如你后续要加：

- UDP socket
- TCP client
- SPI character device
- I2C user-space fd
- eventfd / timerfd

只需要实现一个新的 `IoDevice`：

```cpp
class MyDevice : public xr::io::IoDevice {
public:
    bool open() override;
    void close() override;
    int getFd() const override;
    ssize_t readData(uint8_t* buf, size_t max_len) override;
    ssize_t writeData(const uint8_t* data, size_t len) override;
    std::string deviceId() const override;
    xr::io::DeviceStatus status() const override;
};
```

然后注册给 `IoManager` 即可。

## 在 ROS2 包中使用

典型模式：

1. 节点初始化时创建 `SocketCanDevice` / `SerialDevice`
2. `registerDevice()` 注册回调
3. 在回调中把原始字节解析成业务数据
4. 用 ROS publisher/subscriber 暴露业务接口

`fill_light_driver` 就是一个完整例子：

- ROS topic 只暴露亮度控制和状态发布
- 底层 CAN IO 完全由 `xr_io` 接管
- 不再依赖 CAN bridge topic 转发

## 示例程序

仓库包含一个独立示例：

- `example/can_loopback.cpp`

它会：

1. 打开 `vcan0`
2. 注册读回调
3. 发送测试帧 `0x123#DEADBEEF`
4. 等待回环
5. 输出 `Loopback test PASSED`

### 运行示例

```bash
sudo modprobe vcan
sudo ip link add dev vcan0 type vcan
sudo ip link set up vcan0

cd xr_io/build
cmake .. -DXR_IO_BUILD_EXAMPLES=ON
make -j$(nproc)
./can_loopback
```

## 测试

已有单元测试覆盖：

- 单例行为
- start/stop 幂等
- 注册 / 注销
- write 到未注册设备
- 读回调触发
- 错误回调触发
- 重复注册拒绝

运行：

```bash
cd xr_io/build
ctest --output-on-failure -V
```

## 设计边界

`xr_io` **只负责 IO，不负责协议**。

它不做：

- ROS 消息封装
- 串口协议解析
- CAN 协议对象建模
- 重传、状态机、业务超时策略

这些都应留给上层驱动或业务模块。

换句话说：`xr_io` 只管“管道通不通”，至于管道里跑的是咖啡还是火箭燃料，那是上层决定的。 # xr_io

面向 Linux 平台的 ROS 无关通用 IO 设备复用库。

## 概述

`xr_io` 提供了一个基于 epoll 的事件循环，可使用单一后台线程复用多个异构设备（CAN、串口等）的 IO 操作。它可用于任何 C++ 程序——ROS2 节点、独立可执行文件或测试框架。

## 特性

- **基于 epoll 的复用**：单一后台线程处理多个设备
- **抽象设备接口**：易于添加新的设备类型
- **内置实现**：
  - `SocketCanDevice` — SocketCAN（CAN / CAN FD）
  - `SerialDevice` — POSIX 串口（UART / USB-CDC / RS-232）
- **线程安全**：并发注册/注销/写入操作
- **无 ROS 依赖**：纯 POSIX/Linux API（epoll、eventfd、termios）

## 编译

### 独立编译（CMake）

```bash
cd xr_io
mkdir build && cd build
cmake .. -DCMAKE_BUILD_TYPE=Release
make -j$(nproc)
```

### ROS2 编译（colcon）

```bash
cd /home/xr/workspace
source install/setup.bash
colcon build --symlink-install --continue-on-error --packages-select xr_io
```

## 测试

```bash
# 独立模式
cd xr_io/build
make test_io_manager
./test_io_manager

# colcon
cd /home/xr/workspace
colcon test --packages-select xr_io
```

## 快速开始

```cpp
#include "xr_io/xr_io.h"

// 创建 CAN 设备
auto can = std::make_shared<xr::io::SocketCanDevice>(
    xr::io::CanDeviceConfig{"can0", /*enable_canfd=*/true});

// 注册到 IoManager
auto& mgr = xr::io::IoManager::instance();
mgr.registerDevice(can,
    [](const std::string& id, const uint8_t* data, size_t len) {
        // 处理接收到的数据
    },
    [](const std::string& id, int err, const std::string& msg) {
        // 处理设备错误
    });

mgr.start();

// 发送数据
struct can_frame f = { .can_id = 0x123, .can_dlc = 2, .data = {0xDE, 0xAD} };
mgr.write("can:can0", reinterpret_cast<const uint8_t*>(&f), sizeof(f));

// 清理
mgr.unregisterDevice("can:can0");
mgr.stop();
```

## API 参考

### IoManager（单例）

| 方法 | 描述 |
| ------ | ----------- |
| `instance()` | 获取进程级单例 |
| `registerDevice(device, read_cb, error_cb)` | 打开设备并添加到 epoll |
| `unregisterDevice(device_id)` | 移除设备并关闭 |
| `write(device_id, data, len)` | 向设备写入数据（线程安全） |
| `getDevice(device_id)` | 获取设备指针以进行检查 |
| `start()` | 启动 epoll 后台线程 |
| `stop()` | 停止 epoll 线程并等待结束 |

### 设备 ID 约定

设备 ID 格式为 `<类型>:<名称>`：

- SocketCAN：`"can:can0"`、`"can:vcan0"`
- 串口：`"serial:/dev/ttyACM0"`、`"serial:/dev/ttyUSB0"`

### SocketCanDevice

```cpp
struct CanDeviceConfig {
    std::string interface_name;  // "can0", "vcan0"
    bool enable_canfd = false;   // 启用 CAN FD 帧
};
```

### SerialDevice

```cpp
struct SerialDeviceConfig {
    std::string port;                    // "/dev/ttyACM0"
    uint32_t baud_rate = 115200;         // 1200-921600
    uint8_t data_bits = 8;               // 5-8
    char parity = 'N';                   // 'N', 'E', 'O'
    uint8_t stop_bits = 1;               // 1 或 2
    bool hardware_flow_control = false;  // RTS/CTS
};
```

## 示例：CAN 回环测试

需要虚拟 CAN 接口：

```bash
sudo modprobe vcan
sudo ip link add dev vcan0 type vcan
sudo ip link set up vcan0

cd xr_io/build
./can_loopback [interface]  # 默认：vcan0
```

## 线程安全

- `registerDevice()` / `unregisterDevice()` 是线程安全的
- `write()` 是线程安全的；对同一设备的并发写入会被串行化
- 读取/错误回调在 epoll 线程中调用——请勿在回调中调用 `registerDevice()` 或 `unregisterDevice()`（会导致死锁）
