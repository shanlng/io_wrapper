#include "xr_io/serial_device.h"
#include <cerrno>
#include <cstring>

#include <fcntl.h>
#include <unistd.h>

#include "xr_io/io_manager.h"

namespace xr::io {

namespace {

/// Map an integer baud rate to the corresponding B* speed constant.
speed_t baudToSpeed(uint32_t baud)
{
    switch (baud)
    {
        case 1200:
            return B1200;
        case 2400:
            return B2400;
        case 4800:
            return B4800;
        case 9600:
            return B9600;
        case 19200:
            return B19200;
        case 38400:
            return B38400;
        case 57600:
            return B57600;
        case 115200:
            return B115200;
        case 230400:
            return B230400;
        case 460800:
            return B460800;
        case 921600:
            return B921600;
        default:
            return B115200;
    }
}

}  // namespace

// ─── Construction / Destruction ───────────────────────────────────────────────

SerialDevice::SerialDevice(const SerialDeviceConfig& config) : config_(config)
{
}

SerialDevice::~SerialDevice()
{
    close();
}

// ─── IoDevice interface ───────────────────────────────────────────────────────

bool SerialDevice::open()
{
    if (status() == DeviceStatus::OPEN) return true;

    status_.store(DeviceStatus::OPENING, std::memory_order_release);

    int fd = ::open(config_.port.c_str(), O_RDWR | O_NOCTTY | O_NONBLOCK);
    if (fd < 0)
    {
        XR_IO_LOG_ERROR(IoManager::instance(), "SerialDevice::open: '%s' open(%s) failed: %s", deviceId().c_str(),
                        config_.port.c_str(), ::strerror(errno));
        status_.store(DeviceStatus::ERROR, std::memory_order_release);
        return false;
    }

    // Save original termios so we can restore them on close().
    if (::tcgetattr(fd, &saved_tio_) < 0)
    {
        XR_IO_LOG_ERROR(IoManager::instance(), "SerialDevice::open: '%s' tcgetattr failed: %s", deviceId().c_str(),
                        ::strerror(errno));
        ::close(fd);
        status_.store(DeviceStatus::ERROR, std::memory_order_release);
        return false;
    }

    fd_ = fd;
    if (!configureTermios())
    {
        XR_IO_LOG_ERROR(IoManager::instance(), "SerialDevice::open: '%s' configureTermios failed", deviceId().c_str());
        ::tcsetattr(fd_, TCSANOW, &saved_tio_);
        ::close(fd_);
        fd_ = -1;
        status_.store(DeviceStatus::ERROR, std::memory_order_release);
        return false;
    }

    status_.store(DeviceStatus::OPEN, std::memory_order_release);

    XR_IO_LOG_INFO(IoManager::instance(), "SerialDevice::open: '%s' opened (fd=%d, %u %u%c%u)", deviceId().c_str(), fd_,
                   config_.baud_rate, config_.data_bits, config_.parity, config_.stop_bits);
    return true;
}

bool SerialDevice::configureTermios()
{
    struct termios tio
    {
    };
    if (::tcgetattr(fd_, &tio) < 0) return false;

    // Start from a clean raw-mode baseline (disables canonical mode, echo, signals,
    // special character processing, software flow control, etc.).
    ::cfmakeraw(&tio);

    // Baud rate.
    speed_t speed = baudToSpeed(config_.baud_rate);
    ::cfsetispeed(&tio, speed);
    ::cfsetospeed(&tio, speed);

    // Data bits.
    tio.c_cflag &= ~static_cast<tcflag_t>(CSIZE);
    switch (config_.data_bits)
    {
        case 5:
            tio.c_cflag |= CS5;
            break;
        case 6:
            tio.c_cflag |= CS6;
            break;
        case 7:
            tio.c_cflag |= CS7;
            break;
        default:
            tio.c_cflag |= CS8;
            break;
    }

    // Parity.
    tio.c_cflag &= ~static_cast<tcflag_t>(PARENB | PARODD);
    if (config_.parity == 'E' || config_.parity == 'e')
    {
        tio.c_cflag |= PARENB;
    }
    else if (config_.parity == 'O' || config_.parity == 'o')
    {
        tio.c_cflag |= (PARENB | PARODD);
    }
    // 'N' / anything else → parity disabled (already cleared above).

    // Stop bits.
    if (config_.stop_bits == 2)
    {
        tio.c_cflag |= CSTOPB;
    }
    else
    {
        tio.c_cflag &= ~static_cast<tcflag_t>(CSTOPB);
    }

    // Hardware (RTS/CTS) flow control.
    if (config_.hardware_flow_control)
    {
        tio.c_cflag |= CRTSCTS;
    }
    else
    {
        tio.c_cflag &= ~static_cast<tcflag_t>(CRTSCTS);
    }

    // Enable receiver; ignore modem status lines (local connection).
    tio.c_cflag |= (CREAD | CLOCAL);

    // Non-blocking read: return immediately with whatever is available.
    tio.c_cc[VMIN] = 0;
    tio.c_cc[VTIME] = 0;

    if (::tcsetattr(fd_, TCSANOW, &tio) < 0)
    {
        XR_IO_LOG_ERROR(IoManager::instance(), "SerialDevice::configureTermios: '%s' tcsetattr failed: %s",
                        deviceId().c_str(), ::strerror(errno));
        return false;
    }

    // Flush any stale data in the kernel UART buffers.
    ::tcflush(fd_, TCIOFLUSH);

    XR_IO_LOG_DEBUG(IoManager::instance(), "SerialDevice::configureTermios: '%s' configured", deviceId().c_str());
    return true;
}

void SerialDevice::close()
{
    if (fd_ >= 0)
    {
        XR_IO_LOG_DEBUG(IoManager::instance(), "SerialDevice::close: '%s' closing fd=%d", deviceId().c_str(), fd_);
        ::tcsetattr(fd_, TCSANOW, &saved_tio_);  // Restore original settings.
        ::close(fd_);
        fd_ = -1;
    }
    status_.store(DeviceStatus::CLOSED, std::memory_order_release);
}

ssize_t SerialDevice::readData(uint8_t* buf, size_t max_len)
{
    if (fd_ < 0) return -1;
    ssize_t n = ::read(fd_, buf, max_len);
    if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) return 0;
    if (n < 0)
    {
        XR_IO_LOG_ERROR(IoManager::instance(), "SerialDevice::readData: '%s' failed: %s", deviceId().c_str(),
                        ::strerror(errno));
    }
    return n;
}

ssize_t SerialDevice::writeData(const uint8_t* data, size_t len)
{
    if (fd_ < 0) return -1;
    ssize_t n = ::write(fd_, data, len);
    if (n < 0)
    {
        XR_IO_LOG_ERROR(IoManager::instance(), "SerialDevice::writeData: '%s' failed: %s", deviceId().c_str(),
                        ::strerror(errno));
    }
    return n;
}

std::string SerialDevice::deviceId() const
{
    return "serial:" + config_.port;
}

}  // namespace xr::io
