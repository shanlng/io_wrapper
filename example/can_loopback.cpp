/// @file can_loopback.cpp
/// @brief xr_io SocketCanDevice loopback example — no ROS required.
///
/// This example requires a virtual CAN interface:
///
///   sudo modprobe vcan
///   sudo ip link add dev vcan0 type vcan
///   sudo ip link set up vcan0
///
/// Build (inside xr_io/build after cmake ..):
///   make can_loopback
///
/// Run:
///   ./can_loopback [interface]   # default: vcan0
///
/// Expected output on success:
///   [xr_io] Registering device can:vcan0 ...
///   [xr_io] Subscriber added.
///   [xr_io] IoManager started.
///   [xr_io] Sending CAN frame id=0x123 dlc=4 data=DE AD BE EF
///   [RX can:vcan0] id=0x123 dlc=4  DE AD BE EF
///   Loopback test PASSED
///
/// vcan reflects every transmitted frame back to all sockets on the same
/// interface, so the ReadCallback fires immediately after write().

#include <linux/can.h>
#include <linux/can/raw.h>

#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <thread>

#include "xr_io/xr_io.h"

// ─── Helper: print raw bytes ──────────────────────────────────────────────────
static void printHex(const uint8_t* d, int n) {
    for (int i = 0; i < n; ++i) std::printf("%02X ", d[i]);
}

int main(int argc, char* argv[]) {
    const std::string iface = (argc > 1) ? argv[1] : "vcan0";

    // ── 1. Create device ─────────────────────────────────────────────────────
    auto dev = std::make_shared<xr::io::SocketCanDevice>(
        xr::io::CanDeviceConfig{iface, /*enable_canfd=*/false});

    auto& mgr = xr::io::IoManager::instance();

    // ── 2. Read callback ─────────────────────────────────────────────────────
    std::atomic<bool> rx_ok{false};

    auto read_cb = [&](const std::string& id, const uint8_t* data, size_t len) {
        if (len < sizeof(struct can_frame)) return;
        const auto* f = reinterpret_cast<const struct can_frame*>(data);

        std::printf("[RX %s] id=0x%03X dlc=%d  ", id.c_str(), f->can_id & CAN_SFF_MASK, f->can_dlc);
        printHex(f->data, f->can_dlc);
        std::printf("\n");
        std::fflush(stdout);

        if ((f->can_id & CAN_SFF_MASK) == 0x123 && f->can_dlc == 4 &&
            f->data[0] == 0xDE && f->data[1] == 0xAD &&
            f->data[2] == 0xBE && f->data[3] == 0xEF) {
            rx_ok.store(true, std::memory_order_release);
        }
    };

    // ── 3. Error callback ────────────────────────────────────────────────────
    auto err_cb = [](const std::string& id, int err, const std::string& msg) {
        std::fprintf(stderr, "[ERROR %s] code=%d: %s\n", id.c_str(), err, msg.c_str());
    };

    // ── 4. Register & start ──────────────────────────────────────────────────
    std::printf("[xr_io] Registering device %s ...\n", dev->deviceId().c_str());
    if (!mgr.registerDevice(dev)) {
        std::fprintf(stderr, "[xr_io] Failed to open %s.\n"
                             "Make sure the interface is up:\n"
                             "  sudo modprobe vcan\n"
                             "  sudo ip link add dev %s type vcan\n"
                             "  sudo ip link set up %s\n",
                     iface.c_str(), iface.c_str(), iface.c_str());
        return 1;
    }

    const std::string device_id = "can:" + iface;
    if (!mgr.addSubscriber(device_id, read_cb, err_cb)) {
        std::fprintf(stderr, "[xr_io] addSubscriber failed.\n");
        mgr.unregisterDevice(device_id);
        return 1;
    }
    std::printf("[xr_io] Subscriber added.\n");

    mgr.start();
    std::printf("[xr_io] IoManager started.\n");

    // ── 5. Send a test frame ─────────────────────────────────────────────────
    struct can_frame tx{};
    tx.can_id  = 0x123;
    tx.can_dlc = 4;
    tx.data[0] = 0xDE;
    tx.data[1] = 0xAD;
    tx.data[2] = 0xBE;
    tx.data[3] = 0xEF;

    std::printf("[xr_io] Sending CAN frame id=0x%03X dlc=%d data=", tx.can_id, tx.can_dlc);
    printHex(tx.data, tx.can_dlc);
    std::printf("\n");

    ssize_t written = mgr.write(device_id,
                                reinterpret_cast<const uint8_t*>(&tx),
                                sizeof(struct can_frame));
    if (written < 0) {
        std::fprintf(stderr, "[xr_io] write() failed.\n");
        mgr.unregisterDevice(device_id);
        mgr.stop();
        return 1;
    }

    // ── 6. Wait for loopback (200 ms max) ────────────────────────────────────
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(200);
    while (!rx_ok.load(std::memory_order_acquire) &&
           std::chrono::steady_clock::now() < deadline) {
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }

    // ── 7. Cleanup ───────────────────────────────────────────────────────────
    mgr.unregisterDevice(device_id);
    mgr.stop();

    if (rx_ok.load()) {
        std::printf("Loopback test PASSED\n");
        return 0;
    } else {
        std::fprintf(stderr, "Loopback test FAILED (no frame received within 200 ms)\n");
        return 1;
    }
}
