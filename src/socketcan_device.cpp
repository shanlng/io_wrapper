#include "xr_io/socketcan_device.h"
#include <cerrno>
#include <cstring>

#include <fcntl.h>
#include <net/if.h>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <unistd.h>

#include "xr_io/io_manager.h"

namespace xr::io {

SocketCanDevice::SocketCanDevice(const CanDeviceConfig& config) : config_(config)
{
}

SocketCanDevice::~SocketCanDevice()
{
    close();
}

bool SocketCanDevice::open()
{
    if (status() == DeviceStatus::OPEN) return true;

    status_.store(DeviceStatus::OPENING, std::memory_order_release);

    // Create raw CAN socket.
    int sock = ::socket(PF_CAN, SOCK_RAW, CAN_RAW);
    if (sock < 0)
    {
        XR_IO_LOG_ERROR(IoManager::instance(), "SocketCanDevice::open: '%s' socket() failed: %s", deviceId().c_str(),
                        ::strerror(errno));
        status_.store(DeviceStatus::ERROR, std::memory_order_release);
        return false;
    }

    // Optionally enable CAN FD frames.
    if (config_.enable_canfd)
    {
        int enable = 1;
        // Non-fatal if the kernel/hardware doesn't support CAN FD; falls back
        // to classic CAN frames automatically.
        ::setsockopt(sock, SOL_CAN_RAW, CAN_RAW_FD_FRAMES, &enable, sizeof(enable));
        XR_IO_LOG_DEBUG(IoManager::instance(), "SocketCanDevice::open: '%s' CAN FD enabled", deviceId().c_str());
    }

    // Resolve the interface index from its name (e.g. "can0" → ifindex).
    struct ifreq ifr
    {
    };
    std::strncpy(ifr.ifr_name, config_.interface_name.c_str(), IFNAMSIZ - 1);
    if (::ioctl(sock, SIOCGIFINDEX, &ifr) < 0)
    {
        XR_IO_LOG_ERROR(IoManager::instance(), "SocketCanDevice::open: '%s' ioctl(SIOCGIFINDEX) failed: %s",
                        deviceId().c_str(), ::strerror(errno));
        ::close(sock);
        status_.store(DeviceStatus::ERROR, std::memory_order_release);
        return false;
    }

    // Bind to the CAN interface.
    struct sockaddr_can addr
    {
    };
    addr.can_family = AF_CAN;
    addr.can_ifindex = ifr.ifr_ifindex;
    if (::bind(sock, reinterpret_cast<struct sockaddr*>(&addr), sizeof(addr)) < 0)
    {
        XR_IO_LOG_ERROR(IoManager::instance(), "SocketCanDevice::open: '%s' bind() failed: %s", deviceId().c_str(),
                        ::strerror(errno));
        ::close(sock);
        status_.store(DeviceStatus::ERROR, std::memory_order_release);
        return false;
    }

    // Make the socket non-blocking so readData() can safely return 0 on EAGAIN.
    int flags = ::fcntl(sock, F_GETFL, 0);
    if (flags < 0 || ::fcntl(sock, F_SETFL, flags | O_NONBLOCK) < 0)
    {
        XR_IO_LOG_ERROR(IoManager::instance(), "SocketCanDevice::open: '%s' fcntl(O_NONBLOCK) failed: %s",
                        deviceId().c_str(), ::strerror(errno));
        ::close(sock);
        status_.store(DeviceStatus::ERROR, std::memory_order_release);
        return false;
    }

    socket_fd_ = sock;
    status_.store(DeviceStatus::OPEN, std::memory_order_release);

    XR_IO_LOG_INFO(IoManager::instance(), "SocketCanDevice::open: '%s' opened (fd=%d)", deviceId().c_str(), socket_fd_);
    return true;
}

void SocketCanDevice::close()
{
    if (socket_fd_ >= 0)
    {
        XR_IO_LOG_DEBUG(IoManager::instance(), "SocketCanDevice::close: '%s' closing fd=%d", deviceId().c_str(),
                        socket_fd_);
        ::close(socket_fd_);
        socket_fd_ = -1;
    }
    status_.store(DeviceStatus::CLOSED, std::memory_order_release);
}

ssize_t SocketCanDevice::readData(uint8_t* buf, size_t max_len)
{
    if (socket_fd_ < 0) return -1;
    ssize_t n = ::read(socket_fd_, buf, max_len);
    if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) return 0;
    if (n < 0)
    {
        XR_IO_LOG_ERROR(IoManager::instance(), "SocketCanDevice::readData: '%s' failed: %s", deviceId().c_str(),
                        ::strerror(errno));
    }
    return n;
}

ssize_t SocketCanDevice::writeData(const uint8_t* data, size_t len)
{
    if (socket_fd_ < 0) return -1;
    ssize_t n = ::write(socket_fd_, data, len);
    if (n < 0)
    {
        XR_IO_LOG_ERROR(IoManager::instance(), "SocketCanDevice::writeData: '%s' failed: %s", deviceId().c_str(),
                        ::strerror(errno));
    }
    return n;
}

std::string SocketCanDevice::deviceId() const
{
    return "can:" + config_.interface_name;
}

}  // namespace xr::io
