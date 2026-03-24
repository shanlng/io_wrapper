#pragma once

#include <atomic>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>

#include "xr_io/io_device.h"
#include "xr_io/logger.h"

namespace xr::io {

/// IoManager multiplexes I/O across multiple heterogeneous IoDevice instances
/// using a single epoll-based background thread.  It is a Meyer's singleton —
/// one instance per process, created on first access to instance().
///
/// ## Typical usage
/// @code
///   auto& mgr = xr::io::IoManager::instance();
///
///   auto can = std::make_shared<xr::io::SocketCanDevice>(
///       xr::io::CanDeviceConfig{"can0", /*enable_canfd=*/true});
///
///   // 1. Open device and register with epoll (no callbacks yet).
///   mgr.registerDevice(can);
///
///   // 2. Attach one or more subscribers (first or additional, same API).
///   mgr.addSubscriber("can:can0",
///       [](const std::string& id, const uint8_t* d, size_t n) {
///           // motor driver handler
///       },
///       [](const std::string& id, int err, const std::string& msg) {
///           // error handler
///       });
///   mgr.addSubscriber("can:can0",
///       [](const std::string& id, const uint8_t* d, size_t n) {
///           // torque sensor handler on the same bus
///       });
///
///   mgr.start();          // launches epoll background thread
///
///   // ... send a frame:
///   struct can_frame f = { .can_id = 0x123, .can_dlc = 2, .data = {0xDE, 0xAD} };
///   mgr.write("can:can0", reinterpret_cast<const uint8_t*>(&f), sizeof(can_frame));
///
///   // ... on shutdown:
///   mgr.stop();
/// @endcode
///
/// ## Thread-safety
/// - registerDevice() / unregisterDevice() are thread-safe and can be called at
///   any time, including while the epoll thread is running.
/// - write() is thread-safe; concurrent writes to the same device are serialised
///   by a per-device mutex without blocking other devices.
/// - ReadCallback and ErrorCallback are invoked on the epoll thread; do not
///   call registerDevice() or unregisterDevice() from within them (deadlock).
class IoManager
{
   public:
    /// Return the process-wide singleton instance.
    static IoManager& instance();

    // Non-copyable, non-movable.
    IoManager(const IoManager&) = delete;
    IoManager& operator=(const IoManager&) = delete;
    IoManager(IoManager&&) = delete;
    IoManager& operator=(IoManager&&) = delete;

    /// Register an IoDevice and open it.
    ///
    /// Calls device->open(), adds the fd to epoll, and stores the device.
    /// No callbacks are attached here — use addSubscriber() for that.
    /// The device is identified by device->deviceId(); registering the same
    /// id twice returns false without re-opening the device.
    ///
    /// @param device  Shared ownership; IoManager holds a reference until
    ///                unregisterDevice() / stop().
    /// @return true on success.
    bool registerDevice(std::shared_ptr<IoDevice> device);

    /// Subscribe to data and error events from a registered device.
    ///
    /// Can be called any number of times on the same device_id to attach
    /// multiple consumers (e.g. different logical devices sharing one CAN bus).
    /// Works identically for the first and all subsequent subscribers.
    ///
    /// @param device_id  The deviceId() of an already-registered IoDevice.
    /// @param read_cb    Called on the epoll thread when data arrives.  Must not
    ///                   be null.
    /// @param error_cb   Optional.  Called on the epoll thread on EPOLLERR /
    ///                   EPOLLHUP.  The device is automatically unregistered and
    ///                   closed before this callback fires.
    /// @return true if the device was found and the callbacks were appended.
    bool addSubscriber(const std::string& device_id, ReadCallback read_cb, ErrorCallback error_cb = nullptr);

    /// Unregister a device by its deviceId().
    ///
    /// Removes the fd from epoll, closes the device, and releases the shared_ptr.
    /// @return true if the device was found and removed; false if not registered.
    bool unregisterDevice(const std::string& device_id);

    /// Write data to a registered device.  Thread-safe.
    ///
    /// @return Number of bytes written, or -1 if the device is not registered
    ///         or the underlying write fails.
    ssize_t write(const std::string& device_id, const uint8_t* data, size_t len);

    /// Return the registered IoDevice for inspection (e.g. to query status()),
    /// or nullptr if the device_id is not registered.
    std::shared_ptr<IoDevice> getDevice(const std::string& device_id) const;

    /// Start the epoll background thread.  No-op if already running.
    void start();

    /// Stop the epoll background thread and join it.  No-op if not running.
    /// All registered devices remain registered; only the event loop stops.
    void stop();

    bool isRunning() const noexcept { return running_.load(std::memory_order_acquire); }

    /// Set a custom log callback.  Pass nullptr to restore the default stderr logger.
    void setLogger(LogCallback cb)
    {
        std::lock_guard<std::mutex> lock(log_mutex_);
        log_cb_ = std::move(cb);
    }

    /// Internal: dispatch a log message through the registered callback.
    void log(LogLevel level, const char* file, int line, const char* func, const char* msg) const
    {
        LogCallback cb;
        {
            std::lock_guard<std::mutex> lock(log_mutex_);
            cb = log_cb_;
        }
        if (cb)
        {
            cb(level, file, line, func, msg);
        }
        else
        {
            detail::defaultLogSink(level, file, line, func, msg);
        }
    }

   private:
    IoManager();
    ~IoManager();

    void epollLoop();
    void handleRead(int fd);
    void handleError(int fd, uint32_t epoll_events);

    // Per-device registration record held as a shared_ptr so that the epoll
    // thread and the API threads can share ownership safely.
    struct DeviceEntry
    {
        std::shared_ptr<IoDevice> device;
        std::vector<ReadCallback> read_cbs;    ///< All subscribers' read callbacks.
        std::vector<ErrorCallback> error_cbs;  ///< All subscribers' error callbacks (may be empty).
        std::mutex write_mutex;                ///< Serialises concurrent writeData() calls.
    };

    int epoll_fd_ = -1;
    int event_fd_ = -1;  ///< eventfd used to wake epoll_wait during stop().

    std::atomic<bool> running_{false};
    std::thread epoll_thread_;

    /// Protects fd_map_ and id_map_ against concurrent register / unregister.
    mutable std::mutex registry_mutex_;

    /// Logger state.
    mutable std::mutex log_mutex_;
    LogCallback log_cb_;  ///< Custom logger; null = use default stderr sink.

    /// Hot-path lookup inside the epoll handler: fd → DeviceEntry.
    std::unordered_map<int, std::shared_ptr<DeviceEntry>> fd_map_;

    /// Lookup by name for write() / unregisterDevice(): device_id → DeviceEntry.
    std::unordered_map<std::string, std::shared_ptr<DeviceEntry>> id_map_;

    static constexpr std::size_t kReadBufSize = 4096;
    static constexpr int kMaxEpollEvents = 64;
};

}  // namespace xr::io
