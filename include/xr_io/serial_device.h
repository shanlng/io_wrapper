#pragma once

#include <termios.h>

#include <atomic>
#include <string>

#include "xr_io/io_device.h"

namespace xr::io {

/// Configuration for a POSIX serial (UART / USB-CDC / RS-232) device.
struct SerialDeviceConfig {
    /// Device path, e.g. "/dev/ttyACM0", "/dev/ttyUSB0", "/dev/ttyS0".
    std::string port;

    /// Baud rate.  Supported values: 1200, 2400, 4800, 9600, 19200, 38400,
    /// 57600, 115200, 230400, 460800, 921600.  Defaults to 115200.
    uint32_t baud_rate = 115200;

    /// Data bits per frame: 5, 6, 7, or 8.  Defaults to 8.
    uint8_t data_bits = 8;

    /// Parity: 'N' = none, 'E' = even, 'O' = odd.  Defaults to 'N'.
    char parity = 'N';

    /// Stop bits: 1 or 2.  Defaults to 1.
    uint8_t stop_bits = 1;

    /// Enable RTS/CTS hardware flow control.  Defaults to false.
    bool hardware_flow_control = false;
};

/// IoDevice implementation for POSIX serial ports using the termios API.
///
/// Opens the port with O_RDWR | O_NOCTTY | O_NONBLOCK.  All serial parameters
/// are configured via configureTermios() using cfmakeraw() as the base, then
/// overriding baud rate, data bits, parity and stop bits as requested.  The
/// original termios settings are saved and restored on close().
///
/// Bytes received from the port are delivered raw (no protocol framing).
/// Use a separate protocol parser (e.g. the existing x2robot ProtocolParser)
/// on top of the raw bytes returned by the ReadCallback.
///
/// ## Example
/// @code
///   xr::io::SerialDeviceConfig cfg;
///   cfg.port      = "/dev/ttyACM0";
///   cfg.baud_rate = 115200;
///   cfg.data_bits = 8;
///   cfg.parity    = 'N';
///   cfg.stop_bits = 1;
///
///   auto dev = std::make_shared<xr::io::SerialDevice>(cfg);
///   xr::io::IoManager::instance().registerDevice(dev,
///       [](const std::string& id, const uint8_t* d, size_t n) {
///           // parse raw bytes ...
///       });
/// @endcode
class SerialDevice final : public IoDevice {
 public:
    explicit SerialDevice(const SerialDeviceConfig& config);
    ~SerialDevice() override;

    bool       open()    override;
    void       close()   override;
    int        getFd()   const override { return fd_; }
    ssize_t    readData (uint8_t* buf, size_t max_len)       override;
    ssize_t    writeData(const uint8_t* data, size_t len)    override;
    std::string deviceId() const override;
    DeviceStatus status() const override {
        return status_.load(std::memory_order_acquire);
    }

 private:
    /// Configure the serial port via termios.  Called once inside open() after
    /// the fd has been obtained.
    bool configureTermios();

    SerialDeviceConfig config_;
    int fd_ = -1;
    struct termios saved_tio_{};  ///< Original termios settings, restored on close().
    std::atomic<DeviceStatus> status_{DeviceStatus::CLOSED};
};

}  // namespace xr::io
