#define DISCORDPP_IMPLEMENTATION
#include <discordpp.h>

#include <atomic>
#include <chrono>
#include <csignal>
#include <cstdint>
#include <cstdlib>
#include <fstream>
#include <iostream>
#include <memory>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

namespace {

std::atomic<bool> g_running{true};
std::atomic<int> g_disconnectedCount{0};

void handleSignal(int) { g_running = false; }

long readVmRssKb() {
    std::ifstream status("/proc/self/status");
    std::string line;
    while (std::getline(status, line)) {
        if (line.rfind("VmRSS:", 0) == 0) {
            std::istringstream iss(line.substr(6));
            long kb = 0;
            iss >> kb;
            return kb;
        }
    }
    return -1;
}

}  // namespace

int main(int argc, char** argv) {
    if (argc < 2) {
        std::cerr << "usage: DISCORD_APPLICATION_ID=<id> harness <access_token> [access_token...]\n";
        return 1;
    }

    const char* applicationIdEnv = std::getenv("DISCORD_APPLICATION_ID");
    if (!applicationIdEnv || !*applicationIdEnv) {
        std::cerr << "DISCORD_APPLICATION_ID environment variable is required (your Discord application's ID)"
                  << std::endl;
        return 1;
    }
    uint64_t applicationId = 0;
    try {
        applicationId = std::stoull(applicationIdEnv);
    } catch (const std::exception&) {
        std::cerr << "DISCORD_APPLICATION_ID must be a numeric application ID" << std::endl;
        return 1;
    }

    std::signal(SIGINT, handleSignal);
    std::signal(SIGTERM, handleSignal);

    std::vector<std::shared_ptr<discordpp::Client>> clients;

    std::cout << "VmRSS before creating any clients: " << readVmRssKb() << " kB" << std::endl;

    for (int i = 1; i < argc; i++) {
        const std::string token = argv[i];
        auto client = std::make_shared<discordpp::Client>();
        client->SetApplicationId(applicationId);

        client->SetStatusChangedCallback(
            [client, i](discordpp::Client::Status status, discordpp::Client::Error error, int32_t errorDetail) {
                std::cout << "[client " << i << "] status=" << discordpp::Client::StatusToString(status)
                          << " error=" << discordpp::Client::ErrorToString(error)
                          << " errorDetail=" << errorDetail << std::endl;

                if (status == discordpp::Client::Status::Disconnected) {
                    g_disconnectedCount++;
                }

                if (status == discordpp::Client::Status::Ready) {
                    discordpp::Activity activity;
                    activity.SetType(discordpp::ActivityTypes::Playing);
                    activity.SetState("test session " + std::to_string(i + 1));
                    activity.SetDetails("harness smoke test");

                    client->UpdateRichPresence(activity, [i](discordpp::ClientResult result) {
                        std::cout << "[client " << i << "] UpdateRichPresence success=" << result.Successful();
                        if (!result.Successful()) std::cout << " error=" << result.Error();
                        std::cout << std::endl;
                        std::cout << "VmRSS after client " << i << " ready+presence: " << readVmRssKb() << " kB"
                                  << std::endl;
                    });
                }
            });

        client->SetTokenExpirationCallback([i]() {
            std::cout << "[client " << i << "] token expiration callback fired" << std::endl;
        });

        std::cout << "[client " << i << "] calling UpdateToken..." << std::endl;
        client->UpdateToken(discordpp::AuthorizationTokenType::Bearer, token,
                             [client, i](discordpp::ClientResult result) {
                                 std::cout << "[client " << i << "] UpdateToken success=" << result.Successful();
                                 if (!result.Successful()) std::cout << " error=" << result.Error();
                                 std::cout << std::endl;
                                 if (result.Successful()) {
                                     std::cout << "[client " << i << "] calling Connect()..." << std::endl;
                                     client->Connect();
                                 }
                             });

        clients.push_back(client);
    }

    std::cout << "entering RunCallbacks loop, Ctrl+C to exit" << std::endl;
    while (g_running) {
        discordpp::RunCallbacks();
        std::this_thread::sleep_for(std::chrono::milliseconds(16));
    }

    std::cout << "shutting down: clearing presence and disconnecting " << clients.size() << " client(s)..."
               << std::endl;
    for (auto& client : clients) {
        client->ClearRichPresence();
        client->Disconnect();
    }

    const auto shutdownDeadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
    while (g_disconnectedCount.load() < static_cast<int>(clients.size()) &&
           std::chrono::steady_clock::now() < shutdownDeadline) {
        discordpp::RunCallbacks();
        std::this_thread::sleep_for(std::chrono::milliseconds(16));
    }

    std::cout << "shutdown complete (" << g_disconnectedCount.load() << "/" << clients.size()
              << " confirmed disconnected)" << std::endl;
    return 0;
}
