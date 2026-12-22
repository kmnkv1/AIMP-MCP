// The MCP server: HTTP on 127.0.0.1 and JSON-RPC. It knows nothing about AIMP; tool calls go to a function.
#pragma once

#include <winsock2.h>

#include <array>
#include <atomic>
#include <functional>
#include <map>
#include <mutex>
#include <set>
#include <string>
#include <thread>
#include <utility>

#include "Tools.h"

#define AIMP_MCP_VERSION L"1.1.0"

using Outcome = std::pair<std::wstring, bool>; // a tool's answer, and whether it failed

class Server {
public:
    using CallTool = std::function<Outcome(const std::wstring& name, const Args& args)>;

    void Start(CallTool callTool);
    // Waits for the server threads: callTool has to return soon once stopping is set.
    void Stop();
    bool Stopping() const { return stopping_; }

private:
    void Serve(SOCKET listener);
    void HandleConnection(SOCKET client);
    std::pair<int, std::wstring> HandleMessage(const std::wstring& body, std::map<std::string, std::string>& headers);

    CallTool callTool_;
    std::atomic<bool> stopping_{ false };
    SOCKET listener_ = INVALID_SOCKET;
    std::mutex clientsMutex_;
    std::set<SOCKET> clients_;
    std::array<std::thread, 8> servers_;
};
