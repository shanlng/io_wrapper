#pragma once

#include <linux/can.h>
#include <linux/can/raw.h>

#include <atomic>
#include <string>

#include "xr_io/io_device.h"

namespace xr::io {

/// Configuration for a SocketCAN network interface.
struct CanDeviceConfig {
    /// CAN interface name as it appears in 'ip link', e.g. "can0", "vcan0".
    std::string interface_name;

    /// When true, enables CAN FD frame support via CAN_RAW_FD_FRAMES socket option.
    /// Falls back to classic CAN frames if the kernel / hardware does not support FD.
    bool enable_canfd = false;
};

/// IoDevice implementation for SocketCAN (CAN / CAN FD).
///
/// ## Raw frame layout
/// The bytes delivered to ReadCallback and consumed by write() are raw kernel
/// frame structures:
///   - Classic CAN: `struct can_frame`   (sizeof == 16 bytes)
///   - CAN FD:      `struct canfd_frame` (sizeof == 72 bytes)
///
/// Callers are responsible for interpreting / constructing these structs.
/// Use the `flags` field of `canfd_frame` to distinguish FD from classic:
/// @code
///   const auto* frame = reinterpret_cast<const struct canfd_frame*>(data);
///   bool is_fd = (frame->flags & CANFD_FDF) != 0;
/// @endcode
///
/// ## Example
/// @code
///   auto dev = std::make_shared<xr::io::SocketCanDevice>(
///       xr::io::CanDeviceConfig{"can0", /*enable_canfd=*/true});
///
///   xr::io::IoManager::instance().registerDevice(dev,
///       [](const std::string& id, const uint8_t* d, size_t n) {
///           if (n == sizeof(struct can_frame)) {
///               auto* f = reinterpret_cast<const struct can_frame*>(d);
///               // handle classic CAN frame ...
///           }
///       });
/// @endcode
class SocketCanDevice final : public IoDevice {
 public:
    explicit SocketCanDevice(const CanDeviceConfig& config);
    ~SocketCanDevice() override;

    bool       open()    override;
    void       close()   override;
    int        getFd()   const override { return socket_fd_; }
    ssize_t    readData (uint8_t* buf, size_t max_len)       override;
    ssize_t    writeData(const uint8_t* data, size_t len)    override;
    std::string deviceId() const override;
    DeviceStatus status() const override {
        return status_.load(std::memory_order_acquire);
    }

 private:
    CanDeviceConfig config_;
    int socket_fd_ = -1;
    std::atomic<DeviceStatus> status_{DeviceStatus::CLOSED};
};

}  // namespace xr::io
