#pragma once
#include "../platform/ipc_socket.hpp"
#include <array>
#include <cstdint>
#include <iterator>
#include <memory>
#include <vector>
#ifdef _WIN32
#include <sddl.h>
#endif

namespace venn::ipc {
inline constexpr size_t liveRequestLimit = 8192;
inline constexpr size_t liveReplyLimit = 131072;
using LiveClock = std::chrono::steady_clock;
struct LivePacket {
    enum Kind { None, Request, Invalid } kind = None;
    std::string_view text;
};

#ifdef _WIN32
inline uint32_t processId() { return GetCurrentProcessId(); }

class Handle {
public:
    explicit Handle(HANDLE value) : value_(value) {}
    Handle(const Handle&) = delete;
    Handle& operator=(const Handle&) = delete;
    ~Handle() { if (*this) CloseHandle(value_); }
    explicit operator bool() const { return value_ && value_ != INVALID_HANDLE_VALUE; }
    HANDLE get() const { return value_; }
private:
    HANDLE value_;
};

inline HANDLE openLivePipe() {
    constexpr wchar_t prefix[] = L"\\\\.\\pipe\\vigilia-live-";
    wchar_t name[128];
    const DWORD length = GetEnvironmentVariableW(L"VIGILIA_LIVE_PIPE", name, DWORD(std::size(name)));
    const std::wstring_view path(name, length < std::size(name) ? length : 0);
    if (!path.starts_with(prefix) || path.size() != std::size(prefix) - 1 + 64 ||
        path.substr(std::size(prefix) - 1).find_first_not_of(L"0123456789abcdef") != path.npos)
        throw std::runtime_error("Nome do canal de desenvolvimento inválido");

    HANDLE tokenValue{};
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &tokenValue))
        throw std::runtime_error("Falha ao consultar o usuário do canal de desenvolvimento");
    Handle token(tokenValue);
    DWORD size = 0;
    GetTokenInformation(token.get(), TokenUser, nullptr, 0, &size);
    if (!size) throw std::runtime_error("Falha ao consultar o SID do canal de desenvolvimento");
    std::vector<std::byte> user(size);
    if (!GetTokenInformation(token.get(), TokenUser, user.data(), size, &size))
        throw std::runtime_error("Falha ao ler o SID do canal de desenvolvimento");
    wchar_t* sidText = nullptr;
    if (!ConvertSidToStringSidW(reinterpret_cast<const TOKEN_USER*>(user.data())->User.Sid, &sidText))
        throw std::runtime_error("Falha ao converter o SID do canal de desenvolvimento");
    struct FreeLocal { void operator()(void* value) const { LocalFree(static_cast<HLOCAL>(value)); } };
    const std::unique_ptr<wchar_t, FreeLocal> sid(sidText);
    const auto sddl = std::wstring(L"O:") + sid.get() + L"D:P(A;;GA;;;" + sid.get() + L")";
    PSECURITY_DESCRIPTOR descriptor = nullptr;
    if (!ConvertStringSecurityDescriptorToSecurityDescriptorW(sddl.c_str(), SDDL_REVISION_1, &descriptor, nullptr))
        throw std::runtime_error("Falha ao proteger o canal de desenvolvimento");
    const std::unique_ptr<void, FreeLocal> security(descriptor);
    SECURITY_ATTRIBUTES attributes{sizeof(SECURITY_ATTRIBUTES), security.get(), FALSE};
    const HANDLE pipe = CreateNamedPipeW(name, PIPE_ACCESS_DUPLEX | FILE_FLAG_OVERLAPPED | FILE_FLAG_FIRST_PIPE_INSTANCE,
        PIPE_TYPE_MESSAGE | PIPE_READMODE_MESSAGE | PIPE_REJECT_REMOTE_CLIENTS, 1,
        DWORD(liveReplyLimit), DWORD(liveRequestLimit), 0, &attributes);
    if (pipe == INVALID_HANDLE_VALUE)
        throw std::runtime_error("Falha ao criar o canal de desenvolvimento (Windows: " + std::to_string(GetLastError()) + ")");
    return pipe;
}

class LiveTransport {
public:
    explicit LiveTransport(int) : event_(CreateEventW(nullptr, TRUE, FALSE, nullptr)), pipe_(openLivePipe()) {
        if (!event_) throw std::runtime_error("Falha ao criar o evento do canal de desenvolvimento");
    }
    ~LiveTransport() {
        // A memória da operação deve continuar válida até o cancelamento completar.
        if (inFlight_) {
            CancelIoEx(pipe_.get(), &operation_);
            DWORD ignored{};
            GetOverlappedResult(pipe_.get(), &operation_, &ignored, TRUE);
        }
    }
    bool busy() const { return phase_ != Phase::Idle; }

    LivePacket poll(bool commandPending, bool stopping) {
        for (int operations = 0; operations < 4; ++operations) {
            if (phase_ == Phase::Command) {
                if (!PeekNamedPipe(pipe_.get(), nullptr, 0, nullptr, nullptr, nullptr)) disconnect();
                return {};
            }
            if (phase_ == Phase::Idle) {
                if (commandPending || stopping) return {};
                phase_ = Phase::Connect;
            }
            if (phase_ != Phase::Connect && phase_ != Phase::Cancel && LiveClock::now() >= deadline_) {
                if (inFlight_) {
                    CancelIoEx(pipe_.get(), &operation_);
                    phase_ = Phase::Cancel;
                } else disconnect();
                return {};
            }
            DWORD bytes = 0;
            const DWORD error = advance(bytes);
            if (error == ERROR_IO_PENDING) return {};
            switch (phase_) {
            case Phase::Connect:
                if (error == ERROR_SUCCESS || error == ERROR_PIPE_CONNECTED) {
                    phase_ = Phase::Read;
                    deadline_ = LiveClock::now() + std::chrono::seconds(5);
                    continue;
                }
                break;
            case Phase::Read:
                if (error == ERROR_SUCCESS) {
                    phase_ = Phase::Command;
                    return {bytes ? LivePacket::Request : LivePacket::Invalid, {input_.data(), bytes}};
                }
                if (error == ERROR_MORE_DATA) { phase_ = Phase::Drain; continue; }
                break;
            case Phase::Drain:
                // Libera a escrita do cliente antes de responder a uma mensagem grande demais.
                if (error == ERROR_MORE_DATA) continue;
                if (error == ERROR_SUCCESS) { phase_ = Phase::Command; return {LivePacket::Invalid, {}}; }
                break;
            case Phase::Write:
                if (error == ERROR_SUCCESS && bytes == reply_.size()) { phase_ = Phase::Ack; continue; }
                break;
            case Phase::Ack:
                // Uma única mensagem de confirmação; desconectar só após ela ou em falha/prazo.
                if (error == ERROR_SUCCESS && bytes == 1 && ack_ == '\x06') { disconnect(); return {}; }
                break;
            default: break;
            }
            disconnect();
            return {};
        }
        return {};
    }

    void respond(std::string packet) {
        if (phase_ != Phase::Command) return;
        reply_ = std::move(packet);
        phase_ = Phase::Write;
        deadline_ = LiveClock::now() + std::chrono::seconds(5);
        poll(false, true);
    }

private:
    enum class Phase { Idle, Connect, Read, Drain, Command, Write, Ack, Cancel };
    Handle event_, pipe_;
    OVERLAPPED operation_{};
    Phase phase_ = Phase::Idle;
    bool inFlight_ = false;
    LiveClock::time_point deadline_;
    std::array<char, liveRequestLimit> input_;
    char ack_{};
    std::string reply_;

    DWORD advance(DWORD& bytes) {
        if (inFlight_) {
            const BOOL done = GetOverlappedResult(pipe_.get(), &operation_, &bytes, FALSE);
            const DWORD error = done ? ERROR_SUCCESS : GetLastError();
            if (error == ERROR_IO_INCOMPLETE) return ERROR_IO_PENDING;
            inFlight_ = false;
            return error;
        }
        ResetEvent(event_.get());
        operation_ = {};
        operation_.hEvent = event_.get();
        BOOL done = FALSE;
        switch (phase_) {
        case Phase::Connect: done = ConnectNamedPipe(pipe_.get(), &operation_); break;
        case Phase::Read: case Phase::Drain:
            done = ReadFile(pipe_.get(), input_.data(), DWORD(input_.size()), nullptr, &operation_); break;
        case Phase::Write:
            done = WriteFile(pipe_.get(), reply_.data(), DWORD(reply_.size()), nullptr, &operation_); break;
        case Phase::Ack: done = ReadFile(pipe_.get(), &ack_, 1, nullptr, &operation_); break;
        default: return ERROR_INVALID_FUNCTION;
        }
        if (done && phase_ != Phase::Connect)
            done = GetOverlappedResult(pipe_.get(), &operation_, &bytes, FALSE);
        const DWORD error = done ? ERROR_SUCCESS : GetLastError();
        inFlight_ = error == ERROR_IO_PENDING || error == ERROR_IO_INCOMPLETE;
        return inFlight_ ? ERROR_IO_PENDING : error;
    }

    void disconnect() {
        DisconnectNamedPipe(pipe_.get());
        phase_ = Phase::Idle;
        reply_.clear();
    }
};
#else
inline uint32_t processId() { return uint32_t(getpid()); }

class LiveTransport {
public:
    explicit LiveTransport(int fd) : listener_(Socket::fromParent(fd)) { listener_.nonblocking(); }
    bool busy() const { return bool(client_); }

    LivePacket poll(bool commandPending, bool stopping) {
        if (!reply_.empty()) { flush(); return {}; }
        if (commandPending) {
            if (client_) {
                char peek;
                const auto got = client_.receive(&peek, 1, MSG_PEEK | MSG_DONTWAIT);
                if (got.state == State::Eof || got.state == State::Error) client_.reset();
            }
            return {};
        }
        if (!client_) {
            if (stopping) return {};
            client_.reset(accept4(listener_.get(), nullptr, nullptr, SOCK_NONBLOCK | SOCK_CLOEXEC));
            if (!client_) return {};
            ucred peer{};
            socklen_t size = sizeof(peer);
            if (getsockopt(client_.get(), SOL_SOCKET, SO_PEERCRED, &peer, &size) != 0 || peer.uid != getuid()) {
                client_.reset();
                return {};
            }
            deadline_ = LiveClock::now() + std::chrono::seconds(5);
        }
        if (LiveClock::now() >= deadline_) { client_.reset(); return {}; }
        const auto got = client_.receive(input_.data(), input_.size(), MSG_DONTWAIT | MSG_TRUNC);
        switch (got.state) {
        case State::Data:
            if (got.bytes > input_.size()) return {LivePacket::Invalid, {}};
            return {LivePacket::Request, {input_.data(), got.bytes}};
        case State::Eof: {
            // Um pacote vazio também rende zero; se a conexão ainda está aberta, ele é inválido.
            pollfd fd{client_.get(), POLLRDHUP, 0};
            if (::poll(&fd, 1, 0) == 0) return {LivePacket::Invalid, {}};
            client_.reset();
            break;
        }
        case State::Error: client_.reset(); break;
        default: break;
        }
        return {};
    }

    void respond(std::string packet) {
        if (!client_) return;
        reply_ = std::move(packet);
        deadline_ = LiveClock::now() + std::chrono::seconds(5);
        flush();
    }

private:
    Socket listener_, client_;
    LiveClock::time_point deadline_;
    std::array<char, liveRequestLimit> input_;
    std::string reply_;

    void flush() {
        if (LiveClock::now() < deadline_) {
            const auto sent = client_.send(reply_.data(), reply_.size(), MSG_DONTWAIT);
            if (sent.state == State::WouldBlock || sent.state == State::Interrupted) return;
        }
        client_.reset();
        reply_.clear();
    }
};
#endif
} // namespace venn::ipc
