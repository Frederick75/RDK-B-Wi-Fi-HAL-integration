#pragma once
#include <string>
#include <stdexcept>
#include <cstring>

#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>
#include <fcntl.h>

/*
 * Minimal hostapd control interface (UNIX datagram) used in many RDK-B builds.
 * You may need to adjust ctrl_path conventions (e.g., /var/run/hostapd/<ifname>).
 */
class HostapdCtrl {
public:
    HostapdCtrl(std::string ctrl_path, std::string local_path)
        : ctrl_path_(std::move(ctrl_path)), local_path_(std::move(local_path)) {}

    void open() {
        fd_ = ::socket(AF_UNIX, SOCK_DGRAM | SOCK_CLOEXEC, 0);
        if (fd_ < 0) throw std::runtime_error("hostapd ctrl socket() failed");

        sockaddr_un local{};
        local.sun_family = AF_UNIX;
        std::snprintf(local.sun_path, sizeof(local.sun_path), "%s", local_path_.c_str());
        ::unlink(local.sun_path);
        if (::bind(fd_, (sockaddr*)&local, sizeof(local)) != 0) {
            ::close(fd_); fd_ = -1;
            throw std::runtime_error("hostapd ctrl bind() failed");
        }

        sockaddr_un remote{};
        remote.sun_family = AF_UNIX;
        std::snprintf(remote.sun_path, sizeof(remote.sun_path), "%s", ctrl_path_.c_str());
        if (::connect(fd_, (sockaddr*)&remote, sizeof(remote)) != 0) {
            ::close(fd_); fd_ = -1;
            throw std::runtime_error("hostapd ctrl connect() failed");
        }

        int flags = fcntl(fd_, F_GETFL, 0);
        (void)fcntl(fd_, F_SETFL, flags | O_NONBLOCK);
    }

    ~HostapdCtrl() {
        if (fd_ >= 0) ::close(fd_);
        if (!local_path_.empty()) ::unlink(local_path_.c_str());
    }

    int fd() const { return fd_; }

    std::string request(const std::string& cmd) {
        if (fd_ < 0) throw std::runtime_error("hostapd ctrl not open");
        if (::send(fd_, cmd.data(), cmd.size(), 0) < 0)
            throw std::runtime_error("hostapd ctrl send failed");

        char buf[4096];
        ssize_t n = ::recv(fd_, buf, sizeof(buf)-1, 0);
        if (n < 0) throw std::runtime_error("hostapd ctrl recv failed");
        buf[n] = '\0';
        return std::string(buf);
    }

    void attach() {
        auto r = request("ATTACH");
        if (r.find("OK") == std::string::npos)
            throw std::runtime_error("hostapd ATTACH failed: " + r);
    }

    bool try_read_event(std::string& out) {
        char buf[4096];
        ssize_t n = ::recv(fd_, buf, sizeof(buf)-1, 0);
        if (n <= 0) return false;
        buf[n] = '\0';
        out.assign(buf);
        return true;
    }

private:
    std::string ctrl_path_;
    std::string local_path_;
    int fd_{-1};
};
