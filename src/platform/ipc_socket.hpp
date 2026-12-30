#pragma once

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include "windows_api.hpp"
#include <fcntl.h>
#include <io.h>
#else
#include <fcntl.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>
#endif

#include <algorithm>
#include <cerrno>
#include <charconv>
#include <chrono>
#include <climits>
#include <cstddef>
#include <cstdio>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>

namespace venn::ipc {
#ifdef _WIN32
using SocketHandle = SOCKET;
inline constexpr SocketHandle invalidSocket = INVALID_SOCKET;
inline constexpr char bootstrapArgument[] = "bootstrap";
#else
using SocketHandle = int;
inline constexpr SocketHandle invalidSocket = -1;
#endif

enum class State { Data, Eof, Interrupted, WouldBlock, Error };
struct Transfer { State state; size_t bytes = 0; };

inline int channelArgument(std::string_view text, std::string_view option) {
#ifdef _WIN32
    if (text == bootstrapArgument) return 0;
#else
    if (!text.empty()) {
        int fd = -1;
        auto [ptr, ec] = std::from_chars(text.data(), text.data() + text.size(), fd);
        if (ec == std::errc{} && ptr == text.data() + text.size() && fd >= 0) return fd;
    }
#endif
    throw std::runtime_error("Valor inválido para " + std::string(option));
}

class Socket {
public:
    explicit Socket(SocketHandle handle = invalidSocket) : handle_(handle) {}
    Socket(const Socket&) = delete;
    Socket& operator=(const Socket&) = delete;
    Socket(Socket&& other) noexcept : handle_(std::exchange(other.handle_, invalidSocket)) {}
    Socket& operator=(Socket&& other) noexcept {
        reset(std::exchange(other.handle_, invalidSocket));
        return *this;
    }
    ~Socket() { reset(); }

    explicit operator bool() const { return handle_ != invalidSocket; }
    SocketHandle get() const { return handle_; }
    void reset(SocketHandle handle = invalidSocket) noexcept {
        if (*this) {
#ifdef _WIN32
            ::closesocket(handle_);
#else
            ::close(handle_);
#endif
        }
        handle_ = handle;
    }

    static Socket fromParent([[maybe_unused]] int channel) {
#ifdef _WIN32
        struct Winsock {
            Winsock() {
                WSADATA data{};
                if (WSAStartup(MAKEWORD(2, 2), &data) != 0)
                    throw std::runtime_error("Falha ao iniciar Winsock");
            }
            ~Winsock() { WSACleanup(); }
        };
        static const Winsock winsock;
        WSAPROTOCOL_INFOW info{};
        const int input = _fileno(stdin);
        if (input < 0 || _setmode(input, _O_BINARY) < 0)
            throw std::runtime_error("Bootstrap do canal privado indisponível");
        size_t offset = 0;
        while (offset < sizeof(info)) {
            const int n = _read(input, reinterpret_cast<char*>(&info) + offset,
                                static_cast<unsigned>(sizeof(info) - offset));
            if (n < 0 && errno == EINTR) continue;
            if (n <= 0) break;
            offset += size_t(n);
        }
        std::fclose(stdin);
        if (offset != sizeof(info)) throw std::runtime_error("Bootstrap do canal privado incompleto");
        Socket socket(WSASocketW(FROM_PROTOCOL_INFO, FROM_PROTOCOL_INFO, FROM_PROTOCOL_INFO,
                                 &info, 0, WSA_FLAG_OVERLAPPED | WSA_FLAG_NO_HANDLE_INHERIT));
        if (!socket) throw std::runtime_error("Falha ao restaurar o canal privado");
        return socket;
#else
        Socket socket(channel);
        if (::fcntl(channel, F_SETFD, FD_CLOEXEC) < 0)
            throw std::runtime_error("Falha ao adotar o canal privado");
        return socket;
#endif
    }

    void nonblocking() const {
#ifdef _WIN32
        u_long yes = 1;
        const bool ok = ::ioctlsocket(handle_, FIONBIO, &yes) == 0;
#else
        const int flags = ::fcntl(handle_, F_GETFL);
        const bool ok = flags >= 0 && ::fcntl(handle_, F_SETFL, flags | O_NONBLOCK) == 0;
#endif
        if (!ok) throw std::runtime_error("Falha ao configurar o canal não bloqueante");
    }

    Transfer receive(void* data, size_t size, int flags = 0) const {
#ifdef _WIN32
        return transfer(::recv(handle_, static_cast<char*>(data), int(std::min(size, size_t(INT_MAX))), flags));
#else
        return transfer(::recv(handle_, data, size, flags));
#endif
    }
    Transfer send(const void* data, size_t size, int flags = 0) const {
#ifdef _WIN32
        return transfer(::send(handle_, static_cast<const char*>(data), int(std::min(size, size_t(INT_MAX))), flags));
#else
        return transfer(::send(handle_, data, size, flags | MSG_NOSIGNAL));
#endif
    }

    // Retorna 1 se o canal está pronto (inclusive para ler EOF), 0 no prazo e -1 em falha.
    int wait(bool reading, bool writing, int timeout, bool& readable, bool& writable) const {
        using Clock = std::chrono::steady_clock;
        const auto end = Clock::now() + std::chrono::milliseconds(timeout);
        const short events = short((reading ? POLLIN : 0) | (writing ? POLLOUT : 0));
        for (;;) {
#ifdef _WIN32
            WSAPOLLFD fd{handle_, events, 0};
            const int n = WSAPoll(&fd, 1, timeout);
#else
            pollfd fd{handle_, events, 0};
            const int n = ::poll(&fd, 1, timeout);
#endif
            if (n < 0 && error() == State::Interrupted) {
                if (timeout < 0) continue;
                const auto now = Clock::now();
                if (now >= end) return 0;
                timeout = int(std::chrono::ceil<std::chrono::milliseconds>(end - now).count());
                continue;
            }
            if (n <= 0) return n;
            if (fd.revents & POLLNVAL) return -1;
            readable = (fd.revents & (POLLIN | POLLHUP | POLLERR)) != 0;
            writable = (fd.revents & POLLOUT) != 0;
            return n;
        }
    }

    size_t readSome(void* data, size_t size) const { return blocking(data, nullptr, size); }
    void readExact(void* data, size_t size) const {
        auto* bytes = static_cast<char*>(data);
        while (size) {
            const size_t n = readSome(bytes, size);
            bytes += n;
            size -= n;
        }
    }
    void writeAll(std::string_view data) const {
        while (!data.empty()) data.remove_prefix(blocking(nullptr, data.data(), data.size()));
    }

private:
    SocketHandle handle_;
    static State error() {
#ifdef _WIN32
        const int code = WSAGetLastError();
        if (code == WSAEINTR) return State::Interrupted;
        if (code == WSAEWOULDBLOCK) return State::WouldBlock;
#else
        if (errno == EINTR) return State::Interrupted;
        if (errno == EAGAIN || errno == EWOULDBLOCK) return State::WouldBlock;
#endif
        return State::Error;
    }
    static Transfer transfer(auto n) {
        if (n > 0) return {State::Data, size_t(n)};
        return {n == 0 ? State::Eof : error()};
    }
    size_t blocking(void* input, const void* output, size_t size) const {
        for (;;) {
            const auto got = input ? receive(input, size) : send(output, size);
            if (got.state == State::Data) return got.bytes;
            if (got.state == State::Interrupted) continue;
            if (got.state == State::WouldBlock) {
                bool readable{}, writable{};
                if (wait(input != nullptr, output != nullptr, -1, readable, writable) > 0) continue;
            }
            throw std::runtime_error("Conexão de autoria interrompida");
        }
    }
};
} // namespace venn::ipc
