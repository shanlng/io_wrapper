#include "xr_io/io_manager.h"
#include <cerrno>
#include <cstring>
#include <stdexcept>
#include <system_error>

#include <sys/epoll.h>
#include <sys/eventfd.h>
#include <unistd.h>

namespace xr::io {

// ─── Singleton ────────────────────────────────────────────────────────────────

IoManager& IoManager::instance()
{
    static IoManager inst;
    return inst;
}

// ─── Construction / Destruction ───────────────────────────────────────────────

IoManager::IoManager()
{
    epoll_fd_ = ::epoll_create1(EPOLL_CLOEXEC);
    if (epoll_fd_ < 0)
    {
        throw std::system_error(errno, std::system_category(), "epoll_create1 failed");
    }

    event_fd_ = ::eventfd(0, EFD_NONBLOCK | EFD_CLOEXEC);
    if (event_fd_ < 0)
    {
        ::close(epoll_fd_);
        throw std::system_error(errno, std::system_category(), "eventfd failed");
    }

    // Register event_fd_ so stop() can wake epoll_wait.
    struct epoll_event ev
    {
    };
    ev.events = EPOLLIN;
    ev.data.fd = event_fd_;
    if (::epoll_ctl(epoll_fd_, EPOLL_CTL_ADD, event_fd_, &ev) < 0)
    {
        ::close(event_fd_);
        ::close(epoll_fd_);
        throw std::system_error(errno, std::system_category(), "epoll_ctl ADD eventfd failed");
    }

    XR_IO_LOG_DEBUG(*this, "IoManager created, epoll_fd=%d event_fd=%d", epoll_fd_, event_fd_);
}

IoManager::~IoManager()
{
    stop();

    // Close all remaining devices.
    {
        std::lock_guard<std::mutex> lock(registry_mutex_);
        if (!id_map_.empty())
        {
            XR_IO_LOG_WARN(*this, "IoManager destroying with %zu device(s) still registered", id_map_.size());
        }
        for (auto& [id, entry] : id_map_)
        {
            entry->device->close();
        }
        fd_map_.clear();
        id_map_.clear();
    }

    if (event_fd_ >= 0)
    {
        ::close(event_fd_);
        event_fd_ = -1;
    }
    if (epoll_fd_ >= 0)
    {
        ::close(epoll_fd_);
        epoll_fd_ = -1;
    }

    XR_IO_LOG_DEBUG(*this, "IoManager destroyed");
}

// ─── Public API ───────────────────────────────────────────────────────────────

bool IoManager::registerDevice(std::shared_ptr<IoDevice> device)
{
    if (!device) return false;

    const std::string id = device->deviceId();

    std::lock_guard<std::mutex> lock(registry_mutex_);

    if (id_map_.count(id))
    {
        XR_IO_LOG_WARN(*this, "registerDevice: '%s' already registered, ignoring", id.c_str());
        return false;  // Already registered.
    }

    if (!device->open())
    {
        XR_IO_LOG_ERROR(*this, "registerDevice: '%s' open() failed", id.c_str());
        return false;
    }

    int fd = device->getFd();
    if (fd < 0)
    {
        XR_IO_LOG_ERROR(*this, "registerDevice: '%s' getFd() returned invalid fd", id.c_str());
        device->close();
        return false;
    }

    auto entry = std::make_shared<DeviceEntry>();
    entry->device = std::move(device);

    struct epoll_event ev
    {
    };
    ev.events = EPOLLIN | EPOLLERR | EPOLLHUP;
    ev.data.fd = fd;
    if (::epoll_ctl(epoll_fd_, EPOLL_CTL_ADD, fd, &ev) < 0)
    {
        XR_IO_LOG_ERROR(*this, "registerDevice: epoll_ctl ADD failed for '%s' fd=%d: %s", id.c_str(), fd,
                        ::strerror(errno));
        entry->device->close();
        return false;
    }

    // Store the same shared_ptr in both maps (do not move).
    fd_map_[fd] = entry;
    id_map_[id] = entry;

    XR_IO_LOG_INFO(*this, "registerDevice: '%s' registered (fd=%d)", id.c_str(), fd);
    return true;
}

bool IoManager::addSubscriber(const std::string& device_id, ReadCallback read_cb, ErrorCallback error_cb)
{
    if (!read_cb)
    {
        XR_IO_LOG_WARN(*this, "addSubscriber: '%s' null read callback", device_id.c_str());
        return false;
    }

    std::lock_guard<std::mutex> lock(registry_mutex_);
    auto it = id_map_.find(device_id);
    if (it == id_map_.end())
    {
        XR_IO_LOG_WARN(*this, "addSubscriber: '%s' not found", device_id.c_str());
        return false;
    }

    auto& entry = it->second;
    entry->read_cbs.push_back(std::move(read_cb));
    if (error_cb)
    {
        entry->error_cbs.push_back(std::move(error_cb));
    }

    XR_IO_LOG_DEBUG(*this, "addSubscriber: '%s' (read_cbs=%zu, error_cbs=%zu)", device_id.c_str(),
                    entry->read_cbs.size(), entry->error_cbs.size());
    return true;
}

bool IoManager::unregisterDevice(const std::string& device_id)
{
    std::shared_ptr<DeviceEntry> entry;
    int fd = -1;

    {
        std::lock_guard<std::mutex> lock(registry_mutex_);
        auto it = id_map_.find(device_id);
        if (it == id_map_.end())
        {
            XR_IO_LOG_WARN(*this, "unregisterDevice: '%s' not found", device_id.c_str());
            return false;
        }

        entry = it->second;
        fd = entry->device->getFd();

        // Remove from epoll and maps before releasing registry lock.
        ::epoll_ctl(epoll_fd_, EPOLL_CTL_DEL, fd, nullptr);
        fd_map_.erase(fd);
        id_map_.erase(it);
    }

    // Close device under per-device write_mutex to serialise against a
    // concurrent write() that may have already acquired the write_mutex.
    {
        std::lock_guard<std::mutex> wlock(entry->write_mutex);
        entry->device->close();
    }

    XR_IO_LOG_INFO(*this, "unregisterDevice: '%s' removed (fd=%d)", device_id.c_str(), fd);
    return true;
}

ssize_t IoManager::write(const std::string& device_id, const uint8_t* data, size_t len)
{
    std::shared_ptr<DeviceEntry> entry;
    {
        std::lock_guard<std::mutex> lock(registry_mutex_);
        auto it = id_map_.find(device_id);
        if (it == id_map_.end())
        {
            XR_IO_LOG_WARN(*this, "write: '%s' not found", device_id.c_str());
            return -1;
        }
        entry = it->second;
    }
    // Serialise concurrent writes to the same device.
    std::lock_guard<std::mutex> wlock(entry->write_mutex);
    ssize_t n = entry->device->writeData(data, len);
    if (n < 0)
    {
        XR_IO_LOG_ERROR(*this, "write: '%s' failed: %s", device_id.c_str(), ::strerror(errno));
    }
    return n;
}

std::shared_ptr<IoDevice> IoManager::getDevice(const std::string& device_id) const
{
    std::lock_guard<std::mutex> lock(registry_mutex_);
    auto it = id_map_.find(device_id);
    if (it == id_map_.end()) return nullptr;
    return it->second->device;
}

void IoManager::start()
{
    bool expected = false;
    if (!running_.compare_exchange_strong(expected, true, std::memory_order_acq_rel))
    {
        XR_IO_LOG_DEBUG(*this, "start: already running, no-op");
        return;  // Already running — no-op.
    }
    epoll_thread_ = std::thread(&IoManager::epollLoop, this);
    XR_IO_LOG_INFO(*this, "start: epoll thread launched");
}

void IoManager::stop()
{
    bool expected = true;
    if (!running_.compare_exchange_strong(expected, false, std::memory_order_acq_rel))
    {
        return;  // Not running — no-op.
    }
    XR_IO_LOG_INFO(*this, "stop: stopping epoll thread");
    // Wake the blocked epoll_wait.
    const uint64_t wake_val = 1;
    if (event_fd_ >= 0)
    {
        ::write(event_fd_, &wake_val, sizeof(wake_val));  // NOLINT: return value intentionally ignored
    }
    if (epoll_thread_.joinable())
    {
        epoll_thread_.join();
    }
    XR_IO_LOG_DEBUG(*this, "stop: epoll thread joined");
}

// ─── epoll event loop ─────────────────────────────────────────────────────────

void IoManager::epollLoop()
{
    struct epoll_event events[kMaxEpollEvents];

    XR_IO_LOG_DEBUG(*this, "epollLoop: entered");
    while (running_.load(std::memory_order_acquire))
    {
        int n = ::epoll_wait(epoll_fd_, events, kMaxEpollEvents, /*timeout_ms=*/-1);
        if (n < 0)
        {
            if (errno == EINTR) continue;
            XR_IO_LOG_ERROR(*this, "epollLoop: epoll_wait failed: %s", ::strerror(errno));
            break;  // Fatal error; avoid busy-looping.
        }

        for (int i = 0; i < n; ++i)
        {
            const int fd = events[i].data.fd;
            const uint32_t ev_flags = events[i].events;

            // Wake-up event written by stop().
            if (fd == event_fd_)
            {
                uint64_t val;
                ::read(event_fd_, &val, sizeof(val));  // Drain the eventfd counter.
                continue;
            }

            if (ev_flags & (EPOLLERR | EPOLLHUP))
            {
                handleError(fd, ev_flags);
            }
            else if (ev_flags & EPOLLIN)
            {
                handleRead(fd);
            }
        }
    }
    XR_IO_LOG_DEBUG(*this, "epollLoop: exited");
}

void IoManager::handleRead(int fd)
{
    std::shared_ptr<DeviceEntry> entry;
    {
        std::lock_guard<std::mutex> lock(registry_mutex_);
        auto it = fd_map_.find(fd);
        if (it == fd_map_.end()) return;
        entry = it->second;
    }
    XR_IO_LOG_DEBUG(*this, "handleRead: '%s' fd=%d", entry->device->deviceId().c_str(), fd);
    // Read outside the registry lock to avoid blocking register/unregister.
    // readData() returns 0 on EAGAIN and -1 on hard errors.
    uint8_t buf[kReadBufSize];
    ssize_t n = entry->device->readData(buf, sizeof(buf));
    if (n > 0)
    {
        XR_IO_LOG_DEBUG(*this, "handleRead: '%s' read %zd bytes", entry->device->deviceId().c_str(), n);
        for (auto& cb : entry->read_cbs)
        {
            cb(entry->device->deviceId(), buf, static_cast<size_t>(n));
        }
    }
    else if (n < 0)
    {
        // Hard read error — unregister device and fire error callbacks.
        std::string device_id = entry->device->deviceId();
        XR_IO_LOG_ERROR(*this, "handleRead: '%s' read failed: %s", device_id.c_str(), ::strerror(errno));
        {
            std::lock_guard<std::mutex> lock(registry_mutex_);
            ::epoll_ctl(epoll_fd_, EPOLL_CTL_DEL, fd, nullptr);
            fd_map_.erase(fd);
            id_map_.erase(device_id);
        }
        {
            std::lock_guard<std::mutex> wlock(entry->write_mutex);
            entry->device->close();
        }
        for (auto& cb : entry->error_cbs)
        {
            cb(device_id, errno, "read failed");
        }
    }
}

void IoManager::handleError(int fd, uint32_t epoll_events)
{
    std::shared_ptr<DeviceEntry> entry;
    std::string device_id;

    {
        std::lock_guard<std::mutex> lock(registry_mutex_);
        auto it = fd_map_.find(fd);
        if (it == fd_map_.end()) return;

        entry = it->second;
        device_id = entry->device->deviceId();

        // Remove from maps and epoll immediately, under the registry lock,
        // so that no further read/error events will be dispatched.
        ::epoll_ctl(epoll_fd_, EPOLL_CTL_DEL, fd, nullptr);
        fd_map_.erase(fd);
        id_map_.erase(device_id);
    }

    // Capture errno before any further syscall may overwrite it.
    int sock_err = (errno != 0) ? errno : EIO;

    XR_IO_LOG_WARN(*this, "handleError: '%s' fd=%d events=0x%x errno=%d (%s)", device_id.c_str(), fd, epoll_events,
                   sock_err, ::strerror(sock_err));

    // Close the device while holding its write_mutex to prevent a concurrent
    // write() from using a fd that is about to be closed.
    {
        std::lock_guard<std::mutex> wlock(entry->write_mutex);
        entry->device->close();
    }

    // Fire error callbacks outside of all locks to avoid potential deadlocks.
    {
        const char* err_str = ::strerror(sock_err);
        std::string msg = (epoll_events & EPOLLHUP) ? "device hangup" : err_str;
        for (auto& cb : entry->error_cbs)
        {
            cb(device_id, sock_err, msg);
        }
    }
}

}  // namespace xr::io
