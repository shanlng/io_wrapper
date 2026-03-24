// Self-contained unit tests for IoManager singleton lifecycle.
// These tests do NOT require real hardware; they exercise only the
// IoManager API surface without opening actual CAN or serial devices.
//
// Build & run:
//   cd /home/xr/workspace/src/xr_io
//   mkdir -p build && cd build
//   cmake .. -DCMAKE_BUILD_TYPE=Debug
//   make -j$(nproc)
//   ctest --output-on-failure   # or ./test_io_manager

#include <cassert>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <stdexcept>
#include <thread>

#include <fcntl.h>
#include <unistd.h>

#include "xr_io/io_device.h"
#include "xr_io/io_manager.h"

// ─── Helpers ──────────────────────────────────────────────────────────────────

#define ASSERT_TRUE(cond)                                                          \
    do                                                                             \
    {                                                                              \
        if (!(cond))                                                               \
        {                                                                          \
            std::fprintf(stderr, "[FAIL] %s:%d  %s\n", __FILE__, __LINE__, #cond); \
            std::abort();                                                          \
        }                                                                          \
    } while (0)

static int tests_passed = 0;

static void pass(const char* name)
{
    ++tests_passed;
    std::printf("[PASS] %s\n", name);
}

// ─── Mock device ──────────────────────────────────────────────────────────────
// Uses a pipe pair as the underlying fd so we can test data delivery through
// the IoManager without real hardware.

class PipeDevice final : public xr::io::IoDevice
{
   public:
    explicit PipeDevice(std::string id) : id_(std::move(id)) { read_fd_ = write_fd_ = -1; }
    ~PipeDevice() override { close(); }

    bool open() override
    {
        int fds[2];
        if (::pipe(fds) < 0) return false;
        // Make the read end non-blocking (epoll will watch this end).
        int flags = ::fcntl(fds[0], F_GETFL, 0);
        ::fcntl(fds[0], F_SETFL, flags | O_NONBLOCK);
        read_fd_ = fds[0];
        write_fd_ = fds[1];
        status_ = xr::io::DeviceStatus::OPEN;
        return true;
    }

    void close() override
    {
        if (read_fd_ >= 0)
        {
            ::close(read_fd_);
            read_fd_ = -1;
        }
        if (write_fd_ >= 0)
        {
            ::close(write_fd_);
            write_fd_ = -1;
        }
        status_ = xr::io::DeviceStatus::CLOSED;
    }

    int getFd() const override { return read_fd_; }

    ssize_t readData(uint8_t* buf, size_t max_len) override
    {
        if (read_fd_ < 0) return -1;
        ssize_t n = ::read(read_fd_, buf, max_len);
        if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) return 0;
        return n;
    }

    ssize_t writeData(const uint8_t* data, size_t len) override
    {
        if (write_fd_ < 0) return -1;
        return ::write(write_fd_, data, len);
    }

    std::string deviceId() const override { return id_; }

    xr::io::DeviceStatus status() const override { return status_; }

    /// Inject bytes into the read side of the pipe (simulates incoming data).
    ssize_t inject(const uint8_t* data, size_t len) { return ::write(write_fd_, data, len); }

    /// Expose write fd so the error-trigger test can close it externally.
    int writeFd() const { return write_fd_; }
    void clearWriteFd() { write_fd_ = -1; }

   private:
    std::string id_;
    int read_fd_ = -1;
    int write_fd_ = -1;
    xr::io::DeviceStatus status_ = xr::io::DeviceStatus::CLOSED;
};

// ─── Tests ────────────────────────────────────────────────────────────────────

static void test_singleton_identity()
{
    auto& a = xr::io::IoManager::instance();
    auto& b = xr::io::IoManager::instance();
    ASSERT_TRUE(&a == &b);
    pass("singleton_identity");
}

static void test_start_stop()
{
    auto& mgr = xr::io::IoManager::instance();
    mgr.start();
    ASSERT_TRUE(mgr.isRunning());

    mgr.stop();
    ASSERT_TRUE(!mgr.isRunning());

    // Calling stop() twice must be a no-op.
    mgr.stop();
    ASSERT_TRUE(!mgr.isRunning());
    pass("start_stop");
}

static void test_double_start()
{
    auto& mgr = xr::io::IoManager::instance();
    mgr.start();
    mgr.start();  // Must not launch a second thread or crash.
    ASSERT_TRUE(mgr.isRunning());
    mgr.stop();
    pass("double_start");
}

static void test_write_unregistered_device()
{
    auto& mgr = xr::io::IoManager::instance();
    mgr.start();
    const uint8_t buf[4] = {0};
    ASSERT_TRUE(mgr.write("nonexistent:dev", buf, sizeof(buf)) == -1);
    mgr.stop();
    pass("write_unregistered_device");
}

static void test_get_device_not_found()
{
    ASSERT_TRUE(xr::io::IoManager::instance().getDevice("ghost") == nullptr);
    pass("get_device_not_found");
}

static void test_unregister_nonexistent()
{
    ASSERT_TRUE(!xr::io::IoManager::instance().unregisterDevice("ghost"));
    pass("unregister_nonexistent");
}

static void test_register_and_read_callback()
{
    auto& mgr = xr::io::IoManager::instance();
    mgr.start();

    auto dev = std::make_shared<PipeDevice>("pipe:test_read");

    std::string received_id;
    std::string received_data;
    bool callback_fired = false;

    mgr.registerDevice(dev);
    mgr.addSubscriber("pipe:test_read", [&](const std::string& id, const uint8_t* d, size_t n) {
        received_id = id;
        received_data = std::string(reinterpret_cast<const char*>(d), n);
        callback_fired = true;
    });

    // Inject data through the pipe; epoll should pick it up.
    const char msg[] = "hello";
    dev->inject(reinterpret_cast<const uint8_t*>(msg), sizeof(msg) - 1);

    // Give the epoll thread time to fire the callback (generous 200 ms).
    for (int i = 0; i < 20 && !callback_fired; ++i)
    {
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }

    ASSERT_TRUE(callback_fired);
    ASSERT_TRUE(received_id == "pipe:test_read");
    ASSERT_TRUE(received_data == "hello");

    mgr.unregisterDevice("pipe:test_read");
    mgr.stop();
    pass("register_and_read_callback");
}

static void test_write_via_manager()
{
    auto& mgr = xr::io::IoManager::instance();
    mgr.start();

    auto dev = std::make_shared<PipeDevice>("pipe:test_write");

    std::string received;
    bool done = false;
    mgr.registerDevice(dev);
    mgr.addSubscriber("pipe:test_write", [&](const std::string& /*id*/, const uint8_t* d, size_t n) {
        received = std::string(reinterpret_cast<const char*>(d), n);
        done = true;
    });

    // Write via IoManager::write() — routes through PipeDevice::writeData().
    const char msg[] = "world";
    ssize_t written = mgr.write("pipe:test_write", reinterpret_cast<const uint8_t*>(msg), sizeof(msg) - 1);
    ASSERT_TRUE(written == static_cast<ssize_t>(sizeof(msg) - 1));

    for (int i = 0; i < 20 && !done; ++i)
    {
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }

    ASSERT_TRUE(done);
    ASSERT_TRUE(received == "world");

    mgr.unregisterDevice("pipe:test_write");
    mgr.stop();
    pass("write_via_manager");
}

static void test_register_duplicate_returns_false()
{
    auto& mgr = xr::io::IoManager::instance();
    mgr.start();

    auto dev1 = std::make_shared<PipeDevice>("pipe:dup");
    auto dev2 = std::make_shared<PipeDevice>("pipe:dup");  // Same id.

    ASSERT_TRUE(mgr.registerDevice(dev1));
    mgr.addSubscriber("pipe:dup", [](const std::string&, const uint8_t*, size_t) {});
    ASSERT_TRUE(!mgr.registerDevice(dev2));

    mgr.unregisterDevice("pipe:dup");
    mgr.stop();
    pass("register_duplicate_returns_false");
}

static void test_unregister_removes_device()
{
    auto& mgr = xr::io::IoManager::instance();
    mgr.start();

    auto dev = std::make_shared<PipeDevice>("pipe:remove");
    mgr.registerDevice(dev);
    mgr.addSubscriber("pipe:remove", [](const std::string&, const uint8_t*, size_t) {});

    ASSERT_TRUE(mgr.getDevice("pipe:remove") != nullptr);
    ASSERT_TRUE(mgr.unregisterDevice("pipe:remove"));
    ASSERT_TRUE(mgr.getDevice("pipe:remove") == nullptr);

    mgr.stop();
    pass("unregister_removes_device");
}

static void test_error_callback_on_pipe_close()
{
    auto& mgr = xr::io::IoManager::instance();
    mgr.start();

    auto dev = std::make_shared<PipeDevice>("pipe:err");
    bool error_fired = false;
    std::string err_id;

    mgr.registerDevice(dev);
    mgr.addSubscriber(
        "pipe:err", [](const std::string&, const uint8_t*, size_t) {},
        [&](const std::string& id, int /*code*/, const std::string& /*msg*/) {
            err_id = id;
            error_fired = true;
        });

    // Close the write end of the pipe from outside — this causes EPOLLHUP on
    // the read end, which IoManager should turn into an error callback.
    int wfd = dev->writeFd();
    ::close(wfd);
    dev->clearWriteFd();  // Prevent double-close in destructor.

    for (int i = 0; i < 30 && !error_fired; ++i)
    {
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }

    ASSERT_TRUE(error_fired);
    ASSERT_TRUE(err_id == "pipe:err");
    // Device should have been auto-unregistered.
    ASSERT_TRUE(mgr.getDevice("pipe:err") == nullptr);

    mgr.stop();
    pass("error_callback_on_pipe_close");
}

// ─── main ─────────────────────────────────────────────────────────────────────

int main()
{
    test_singleton_identity();
    test_start_stop();
    test_double_start();
    test_write_unregistered_device();
    test_get_device_not_found();
    test_unregister_nonexistent();
    test_register_and_read_callback();
    test_write_via_manager();
    test_register_duplicate_returns_false();
    test_unregister_removes_device();
    test_error_callback_on_pipe_close();

    std::printf("\n%d tests passed.\n", tests_passed);
    return 0;
}
