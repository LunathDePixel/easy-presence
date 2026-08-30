#define DISCORDPP_IMPLEMENTATION
#include <discordpp.h>

#include <nlohmann/json.hpp>

#include <arpa/inet.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>
#include <poll.h>
#include <fcntl.h>

#include <atomic>
#include <chrono>
#include <csignal>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <iostream>
#include <memory>
#include <optional>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>

using json = nlohmann::json;

namespace {

uint64_t g_applicationId = 0;
std::string g_joinUrlBase;

std::atomic<bool> g_running{true};

void handleSignal(int) { g_running = false; }

struct UserSession {
    std::shared_ptr<discordpp::Client> client;
    std::optional<json> pendingPresence;
    bool disconnecting = false;
    uint64_t startedAtMs = 0;
};

uint64_t nowMs() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(
               std::chrono::system_clock::now().time_since_epoch())
        .count();
}

std::unordered_map<std::string, UserSession> g_sessions;

struct IpcConnection {
    int fd = -1;
    std::string readBuffer;
};

std::vector<IpcConnection> g_connections;

void logLine(const std::string& line) {
    std::cout << line << std::endl;
}

void broadcast(const json& message) {
    const std::string payload = message.dump() + "\n";
    for (auto it = g_connections.begin(); it != g_connections.end();) {
        ssize_t written = ::write(it->fd, payload.data(), payload.size());
        if (written < 0) {
            ::close(it->fd);
            it = g_connections.erase(it);
        } else {
            ++it;
        }
    }
}

void applyPresence(const std::string& userId, const json& presence) {
    auto sessionIt = g_sessions.find(userId);
    if (sessionIt == g_sessions.end()) return;

    discordpp::Activity activity;
    activity.SetType(discordpp::ActivityTypes::Playing);
    activity.SetState(presence.value("state", ""));
    activity.SetDetails(presence.value("details", ""));

    discordpp::ActivityTimestamps timestamps;
    timestamps.SetStart(sessionIt->second.startedAtMs);
    activity.SetTimestamps(std::move(timestamps));

    const std::string targetId = presence.value("targetId", "");
    if (!targetId.empty() && !g_joinUrlBase.empty()) {
        discordpp::ActivityButton joinButton;
        joinButton.SetLabel(presence.value("buttonLabel", "Join"));
        joinButton.SetUrl(g_joinUrlBase + targetId);
        activity.AddButton(std::move(joinButton));
    }

    sessionIt->second.client->UpdateRichPresence(activity, [userId](discordpp::ClientResult result) {
        json event = {{"type", "presenceResult"}, {"userId", userId}, {"success", result.Successful()}};
        if (!result.Successful()) event["error"] = result.Error();
        broadcast(event);
    });
}

void handleLink(const json& msg) {
    const std::string userId = msg.at("userId").get<std::string>();
    const std::string accessToken = msg.at("accessToken").get<std::string>();

    auto sessionIt = g_sessions.find(userId);
    if (sessionIt != g_sessions.end()) {
        // Existing session: just refresh the token (e.g. after a token-refresh cycle).
        auto client = sessionIt->second.client;
        client->UpdateToken(discordpp::AuthorizationTokenType::Bearer, accessToken,
                             [userId, client](discordpp::ClientResult result) {
                                 logLine("[" + userId + "] UpdateToken (refresh) success=" +
                                         std::to_string(result.Successful()));
                                 if (result.Successful() && client->GetStatus() != discordpp::Client::Status::Ready &&
                                     client->GetStatus() != discordpp::Client::Status::Connecting &&
                                     client->GetStatus() != discordpp::Client::Status::Connected) {
                                     client->Connect();
                                 }
                             });
        return;
    }

    auto client = std::make_shared<discordpp::Client>();
    client->SetApplicationId(g_applicationId);

    client->SetStatusChangedCallback(
        [userId](discordpp::Client::Status status, discordpp::Client::Error error, int32_t errorDetail) {
            logLine("[" + userId + "] status=" + discordpp::Client::StatusToString(status) +
                    " error=" + discordpp::Client::ErrorToString(error) +
                    " errorDetail=" + std::to_string(errorDetail));

            const bool hasError = error != discordpp::Client::Error::None;
            json statusEvent = {{"type", "status"},
                                 {"userId", userId},
                                 {"status", discordpp::Client::StatusToString(status)},
                                 {"error", discordpp::Client::ErrorToString(error)},
                                 {"errorDetail", errorDetail}};
            broadcast(statusEvent);

            auto sessionIt = g_sessions.find(userId);
            if (sessionIt == g_sessions.end()) return;

            if (status == discordpp::Client::Status::Ready && sessionIt->second.pendingPresence) {
                applyPresence(userId, *sessionIt->second.pendingPresence);
                sessionIt->second.pendingPresence.reset();
            }

            if (status == discordpp::Client::Status::Disconnected) {
                if (!sessionIt->second.disconnecting) {
                    // Unexpected: the client dropped without us calling Disconnect() --
                    // e.g. a revoked/expired token or a network failure the SDK gave up
                    // retrying. Surface it explicitly so Node treats the user as
                    // unlinked instead of silently sending presence updates into a
                    // dead session.
                    broadcast({{"type", "invalidSession"},
                               {"userId", userId},
                               {"error", discordpp::Client::ErrorToString(error)},
                               {"errorDetail", errorDetail}});
                }
                g_sessions.erase(sessionIt);
            } else if (hasError) {
                broadcast({{"type", "error"}, {"userId", userId}, {"message", discordpp::Client::ErrorToString(error)}});
            }
        });

    client->SetTokenExpirationCallback([userId]() {
        logLine("[" + userId + "] token expiration callback fired");
        broadcast({{"type", "tokenExpiring"}, {"userId", userId}});
    });

    UserSession session;
    session.client = client;
    session.startedAtMs = nowMs();
    g_sessions[userId] = session;

    client->UpdateToken(discordpp::AuthorizationTokenType::Bearer, accessToken,
                         [userId, client](discordpp::ClientResult result) {
                             logLine("[" + userId + "] UpdateToken success=" + std::to_string(result.Successful()));
                             if (result.Successful()) {
                                 client->Connect();
                             } else {
                                 broadcast({{"type", "error"}, {"userId", userId}, {"message", result.Error()}});
                             }
                         });
}

void handlePresence(const json& msg) {
    const std::string userId = msg.at("userId").get<std::string>();
    auto sessionIt = g_sessions.find(userId);
    if (sessionIt == g_sessions.end()) {
        broadcast({{"type", "error"}, {"userId", userId}, {"message", "no active session for presence update"}});
        return;
    }

    if (sessionIt->second.client->GetStatus() == discordpp::Client::Status::Ready) {
        applyPresence(userId, msg);
    } else {
        sessionIt->second.pendingPresence = msg;
    }
}

void handleUnlink(const json& msg) {
    const std::string userId = msg.at("userId").get<std::string>();
    auto sessionIt = g_sessions.find(userId);
    if (sessionIt == g_sessions.end()) return;

    sessionIt->second.disconnecting = true;
    sessionIt->second.client->ClearRichPresence();
    sessionIt->second.client->Disconnect();
}

void handleMessage(const std::string& line) {
    json msg;
    try {
        msg = json::parse(line);
    } catch (const std::exception& e) {
        logLine(std::string("failed to parse message: ") + e.what());
        return;
    }

    const std::string type = msg.value("type", "");
    try {
        if (type == "link") {
            handleLink(msg);
        } else if (type == "presence") {
            handlePresence(msg);
        } else if (type == "unlink") {
            handleUnlink(msg);
        } else {
            logLine("unknown message type: " + type);
        }
    } catch (const std::exception& e) {
        logLine(std::string("error handling message: ") + e.what());
    }
}

int createListenSocket(const std::string& socketPath) {
    ::unlink(socketPath.c_str());

    int listenFd = ::socket(AF_UNIX, SOCK_STREAM, 0);
    if (listenFd < 0) {
        std::cerr << "socket() failed: " << std::strerror(errno) << std::endl;
        return -1;
    }

    sockaddr_un addr{};
    addr.sun_family = AF_UNIX;
    std::strncpy(addr.sun_path, socketPath.c_str(), sizeof(addr.sun_path) - 1);

    if (::bind(listenFd, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) < 0) {
        std::cerr << "bind() failed: " << std::strerror(errno) << std::endl;
        ::close(listenFd);
        return -1;
    }

    if (::listen(listenFd, 16) < 0) {
        std::cerr << "listen() failed: " << std::strerror(errno) << std::endl;
        ::close(listenFd);
        return -1;
    }

    int flags = fcntl(listenFd, F_GETFL, 0);
    fcntl(listenFd, F_SETFL, flags | O_NONBLOCK);

    return listenFd;
}

}  // namespace

int main(int argc, char** argv) {
    const std::string socketPath = argc > 1 ? argv[1] : "./daemon.sock";

    const char* applicationIdEnv = std::getenv("DISCORD_APPLICATION_ID");
    if (!applicationIdEnv || !*applicationIdEnv) {
        std::cerr << "DISCORD_APPLICATION_ID environment variable is required (your Discord application's ID)"
                  << std::endl;
        return 1;
    }
    try {
        g_applicationId = std::stoull(applicationIdEnv);
    } catch (const std::exception&) {
        std::cerr << "DISCORD_APPLICATION_ID must be a numeric application ID" << std::endl;
        return 1;
    }

    if (const char* joinUrlBaseEnv = std::getenv("JOIN_URL_BASE")) {
        g_joinUrlBase = joinUrlBaseEnv;
    }

    std::signal(SIGINT, handleSignal);
    std::signal(SIGTERM, handleSignal);

    int listenFd = createListenSocket(socketPath);
    if (listenFd < 0) return 1;

    logLine("presence daemon listening on " + socketPath);

    while (g_running) {
        discordpp::RunCallbacks();

        std::vector<pollfd> pollFds;
        pollFds.push_back({listenFd, POLLIN, 0});
        for (auto& conn : g_connections) {
            pollFds.push_back({conn.fd, POLLIN, 0});
        }

        int pollResult = ::poll(pollFds.data(), pollFds.size(), 16);
        if (pollResult > 0) {
            if (pollFds[0].revents & POLLIN) {
                int clientFd = ::accept(listenFd, nullptr, nullptr);
                if (clientFd >= 0) {
                    g_connections.push_back({clientFd, ""});
                    logLine("IPC client connected (fd=" + std::to_string(clientFd) + ")");
                }
            }

            for (size_t i = 0; i < g_connections.size(); i++) {
                if (!(pollFds[i + 1].revents & POLLIN)) continue;

                char buf[4096];
                ssize_t n = ::read(g_connections[i].fd, buf, sizeof(buf));
                if (n <= 0) {
                    logLine("IPC client disconnected (fd=" + std::to_string(g_connections[i].fd) + ")");
                    ::close(g_connections[i].fd);
                    g_connections.erase(g_connections.begin() + i);
                    i--;
                    continue;
                }

                g_connections[i].readBuffer.append(buf, n);
                size_t newlinePos;
                while ((newlinePos = g_connections[i].readBuffer.find('\n')) != std::string::npos) {
                    const std::string line = g_connections[i].readBuffer.substr(0, newlinePos);
                    g_connections[i].readBuffer.erase(0, newlinePos + 1);
                    if (!line.empty()) handleMessage(line);
                }
            }
        }
    }

    logLine("shutting down: clearing presence and disconnecting " + std::to_string(g_sessions.size()) +
            " session(s)...");
    for (auto& [userId, session] : g_sessions) {
        session.disconnecting = true;
        session.client->ClearRichPresence();
        session.client->Disconnect();
    }

    const auto shutdownDeadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
    while (!g_sessions.empty() && std::chrono::steady_clock::now() < shutdownDeadline) {
        discordpp::RunCallbacks();
        std::this_thread::sleep_for(std::chrono::milliseconds(16));
    }

    logLine("shutdown complete");
    ::close(listenFd);
    ::unlink(socketPath.c_str());
    return 0;
}
