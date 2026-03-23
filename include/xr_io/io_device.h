#pragma once

#include <cstdint>
#include <functional>
#include <string>
#include <sys/types.h>  // ssize_t

namespace xr::io {

/// Lifecycle state of an IoDevice.
enum class DeviceStatus {
    CLOSED,   ///< Device is not open.
    OPENING,  ///< Open sequence is in progress.
    OPEN,     ///< Device is open and ready for I/O.
    ERROR,    ///< Device encountered a fatal error.
};

/// Invoked on the IoManager epoll thread when data is available.
/// @param device_id  Unique identifier of the device that produced the data.
/// @param data       Pointer to received bytes (valid only for the duration of the call).
/// @param len        Number of bytes received.
using ReadCallback =
    std::function<void(const std::string& device_id, const uint8_t* data, size_t len)>;

/// Invoked on the IoManager epoll thread when a device error is detected
/// (EPOLLERR or EPOLLHUP). The device is automatically unregistered and closed
/// before this callback fires.
/// @param device_id  Unique identifier of the faulted device.
/// @param error_code Errno-compatible error code (e.g. EIO, ENODEV).
/// @param message    Human-readable description of the error.
using ErrorCallback =
    std::function<void(const std::string& device_id, int error_code, const std::string& message)>;

/// Abstract base class for all IO devices managed by IoManager.
///
/// Each concrete implementation must expose a POSIX file descriptor via getFd()
/// so that IoManager can multiplex reads with epoll.  All I/O operations are
/// non-blocking; the implementation must configure the underlying fd with
/// O_NONBLOCK (or equivalent) during open().
///
/// Thread-safety contract:
///  - open() / close() are called exclusively from IoManager (no concurrent calls).
///  - readData() is called from the IoManager epoll thread.
///  - writeData() may be called from any thread; IoManager serialises concurrent
///    writes to the same device via a per-device mutex.
class IoDevice {
 public:
    virtual ~IoDevice() = default;

    /// Open the device.
    /// @return true on success; false on failure (device stays in ERROR state).
    virtual bool open() = 0;

    /// Close the device and release all OS resources.
    virtual void close() = 0;

    /// Return the underlying POSIX file descriptor used for epoll registration.
    /// The returned fd is valid only while status() == DeviceStatus::OPEN.
    virtual int getFd() const = 0;

    /// Non-blocking read from the device.
    /// @return Number of bytes read (> 0), 0 if no data available (EAGAIN/EWOULDBLOCK),
    ///         or -1 on error.
    virtual ssize_t readData(uint8_t* buf, size_t max_len) = 0;

    /// Write data to the device.
    /// @return Number of bytes written, or -1 on error.
    virtual ssize_t writeData(const uint8_t* data, size_t len) = 0;

    /// Return the unique string identifier for this device instance.
    /// Convention: "<type>:<path_or_name>", e.g. "can:can0", "serial:/dev/ttyACM0".
    virtual std::string deviceId() const = 0;

    /// Return the current lifecycle status of the device.
    virtual DeviceStatus status() const = 0;
};

}  // namespace xr::io
