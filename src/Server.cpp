#include "Server.h"

#include <ws2tcpip.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <format>
#include <vector>

#include <winrt/Windows.Data.Json.h>
#include <winrt/Windows.Foundation.Collections.h>
#include <winrt/Windows.Security.Cryptography.h>
#include <winrt/Windows.Storage.Streams.h>

#include "ToolList.h"

using namespace std::chrono_literals;
using winrt::Windows::Data::Json::IJsonValue;
using winrt::Windows::Data::Json::JsonArray;
using winrt::Windows::Data::Json::JsonObject;
using winrt::Windows::Data::Json::JsonValueType;

namespace {

constexpr unsigned short kPort = 7731;
constexpr size_t kMaxBody = 1 << 20;
constexpr const wchar_t* kModernVersion = L"2026-07-28";
constexpr const wchar_t* kLegacyVersions[] = { L"2025-11-25", L"2025-06-18", L"2025-03-26" };
constexpr const wchar_t* kCaching = LR"("ttlMs":3600000,"cacheScope":"public")"; // tools change only with the plugin

Args ToArgs(const JsonObject& object) {
    Args args;
    for (const auto& pair : object) {
        const auto value = pair.Value();
        switch (value.ValueType()) {
        case JsonValueType::Boolean: args[std::wstring(pair.Key())] = value.GetBoolean(); break;
        case JsonValueType::Number: args[std::wstring(pair.Key())] = value.GetNumber(); break;
        case JsonValueType::String: args[std::wstring(pair.Key())] = std::wstring(value.GetString()); break;
        case JsonValueType::Array: {
            std::vector<std::wstring> strings;
            std::vector<double> numbers;
            for (const auto& item : value.GetArray()) {
                if (item.ValueType() == JsonValueType::String) {
                    strings.emplace_back(item.GetString());
                } else if (item.ValueType() == JsonValueType::Number) {
                    numbers.push_back(item.GetNumber());
                }
            }
            args[std::wstring(pair.Key())] = numbers.empty() ? Arg(std::move(strings)) : Arg(std::move(numbers));
            break;
        }
        default: break;
        }
    }
    return args;
}

// What is wrong with a tool's arguments according to its inputSchema, or nothing. Numbers out of range are
// clamped by the tools themselves.
std::wstring CheckArguments(const std::wstring& tool, const JsonObject& arguments) {
    for (const auto& entry : JsonArray::Parse(kTools)) {
        if (entry.GetObject().GetNamedString(L"name") != tool) {
            continue;
        }
        const JsonObject schema = entry.GetObject().GetNamedObject(L"inputSchema"), properties = schema.GetNamedObject(L"properties");
        const auto fits = [](const IJsonValue& value, const JsonObject& rule) {
            const std::wstring type(rule.GetNamedString(L"type"));
            switch (value.ValueType()) {
            case JsonValueType::Boolean: return type == L"boolean";
            case JsonValueType::Number: return type == L"number" || (type == L"integer" && value.GetNumber() == std::floor(value.GetNumber()));
            case JsonValueType::Array: return type == L"array";
            case JsonValueType::String:
                return type == L"string" && (!rule.HasKey(L"enum") || std::ranges::any_of(rule.GetNamedArray(L"enum"),
                    [&](const IJsonValue& allowed) { return allowed.GetString() == value.GetString(); }));
            default: return false;
            }
        };
        const auto expected = [](const JsonObject& rule) {
            return rule.HasKey(L"enum") ? L"one of " + std::wstring(rule.GetNamedArray(L"enum").Stringify()) : std::wstring(rule.GetNamedString(L"type"));
        };
        for (const auto& pair : arguments) {
            const std::wstring name(pair.Key());
            if (!properties.HasKey(name)) {
                std::vector<std::wstring> names;
                for (const auto& known : properties) {
                    names.emplace_back(known.Key());
                }
                std::ranges::sort(names);
                std::wstring list;
                for (const auto& known : names) {
                    list += (list.empty() ? L"" : L", ") + known;
                }
                return tool + L" has no argument \"" + name + L"\". " + (list.empty() ? L"It takes no arguments." : L"It takes: " + list + L".");
            }
            const JsonObject rule = properties.GetNamedObject(name);
            if (pair.Value().ValueType() == JsonValueType::Null) {
                continue; // the same as leaving it out
            }
            if (!fits(pair.Value(), rule)) {
                return name + L" must be " + expected(rule) + L", not " + std::wstring(pair.Value().Stringify()) + L".";
            }
            if (rule.HasKey(L"items") && !std::ranges::all_of(pair.Value().GetArray(), [&](const IJsonValue& item) { return fits(item, rule.GetNamedObject(L"items")); })) {
                return name + L" must hold only values of type " + expected(rule.GetNamedObject(L"items")) + L".";
            }
        }
        for (const auto& required : schema.GetNamedArray(L"required", JsonArray())) {
            if (arguments.GetNamedValue(required.GetString(), nullptr) == nullptr || arguments.GetNamedValue(required.GetString()).ValueType() == JsonValueType::Null) {
                return tool + L" needs " + std::wstring(required.GetString()) + L": " + expected(properties.GetNamedObject(required.GetString())) + L".";
            }
        }
    }
    return L"";
}

void Respond(SOCKET client, int status, std::string_view reason, const std::string& body, std::string_view extra = {}) {
    std::string response = std::format("HTTP/1.1 {} {}\r\nConnection: close\r\nContent-Length: {}\r\n{}", status, reason, body.size(), extra);
    if (!body.empty()) {
        response += "Content-Type: application/json\r\n";
    }
    response += "\r\n" + body;
    send(client, response.data(), static_cast<int>(response.size()), 0);
}

std::wstring Error(const std::wstring& id, int code, std::wstring_view message, std::wstring_view data = {}) {
    return std::format(LR"({{"jsonrpc":"2.0","id":{},"error":{{"code":{},"message":{}{}}}}})", id, code, Q(message),
        data.empty() ? L"" : L",\"data\":" + std::wstring(data));
}

bool Supported(std::wstring_view version) {
    return version == kModernVersion || std::ranges::find(kLegacyVersions, version) != std::end(kLegacyVersions);
}

// 2026-07-28 repeats the version, the method and the tool name in headers, and they have to agree with the body.
std::wstring HeaderMismatch(std::map<std::string, std::string>& headers, const std::wstring& version, const std::wstring& method, const std::wstring& name) {
    namespace crypto = winrt::Windows::Security::Cryptography;
    if (Wide(headers["mcp-protocol-version"]) != version) {
        return L"Header mismatch: MCP-Protocol-Version must equal _meta io.modelcontextprotocol/protocolVersion";
    }
    if (Wide(headers["mcp-method"]) != method) {
        return L"Header mismatch: Mcp-Method must equal the method, " + method;
    }
    if (method != L"tools/call" || Wide(headers["mcp-name"]) == name) {
        return L"";
    }
    const auto bytes = crypto::CryptographicBuffer::ConvertStringToBinary(name, crypto::BinaryStringEncoding::Utf8);
    return Wide(headers["mcp-name"]) == L"=?base64?" + std::wstring(crypto::CryptographicBuffer::EncodeToBase64String(bytes)) + L"?="
        ? L"" : L"Header mismatch: Mcp-Name must equal params.name, " + name;
}

} // namespace

void Server::Start(CallTool callTool) {
    callTool_ = std::move(callTool);
    WSADATA wsa{};
    WSAStartup(MAKEWORD(2, 2), &wsa);
    listener_ = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    sockaddr_in address{ .sin_family = AF_INET, .sin_port = htons(kPort) };
    address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    if (listener_ == INVALID_SOCKET || bind(listener_, reinterpret_cast<sockaddr*>(&address), sizeof address) != 0 ||
        listen(listener_, SOMAXCONN) != 0) {
        // ponytail: port busy -> no server, nothing shown; add a setting and a message once there is an options page
        OutputDebugStringW(L"AIMP MCP: cannot listen on 127.0.0.1:7731\n");
        return;
    }
    for (auto& server : servers_) {
        server = std::thread([this, listener = listener_] { Serve(listener); });
    }
}

void Server::Stop() {
    stopping_ = true;
    if (listener_ != INVALID_SOCKET) {
        closesocket(listener_);
        listener_ = INVALID_SOCKET;
    }
    {
        std::lock_guard lock(clientsMutex_);
        for (const SOCKET client : clients_) {
            shutdown(client, SD_BOTH); // no new reads
            CancelIoEx(reinterpret_cast<HANDLE>(client), nullptr); // and the one that waits returns
        }
    }
    for (auto& server : servers_) {
        if (server.joinable()) {
            CancelSynchronousIo(server.native_handle()); // e.g. looking for a file on a drive that does not answer
            server.join();
        }
    }
    WSACleanup();
}

// Several threads accept on one socket, so a client that keeps a connection open does not hold up the others.
void Server::Serve(SOCKET listener) {
    winrt::init_apartment(winrt::apartment_type::multi_threaded);
    while (!stopping_) {
        const SOCKET client = accept(listener, nullptr, nullptr);
        if (client == INVALID_SOCKET) {
            std::this_thread::sleep_for(50ms);
            continue;
        }
        {
            std::lock_guard lock(clientsMutex_);
            clients_.insert(client);
        }
        if (!stopping_) { // Stop sets it before it shuts the clients down
            try {
                HandleConnection(client);
            } catch (...) {
            }
        }
        std::lock_guard lock(clientsMutex_);
        clients_.erase(client);
        closesocket(client);
    }
    winrt::uninit_apartment();
}

void Server::HandleConnection(SOCKET client) {
    const DWORD timeoutMs = 10000;
    setsockopt(client, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char*>(&timeoutMs), sizeof timeoutMs);
    setsockopt(client, SOL_SOCKET, SO_SNDTIMEO, reinterpret_cast<const char*>(&timeoutMs), sizeof timeoutMs);
    std::string data;
    char buffer[8192];
    size_t headerEnd;
    while ((headerEnd = data.find("\r\n\r\n")) == std::string::npos) {
        const int read = recv(client, buffer, sizeof buffer, 0);
        if (read <= 0 || data.size() > 64 * 1024) {
            return;
        }
        data.append(buffer, read);
    }
    // Request line and the few headers that matter, names lower-cased.
    std::string requestLine = data.substr(0, data.find("\r\n"));
    std::map<std::string, std::string> headers;
    for (size_t at = requestLine.size() + 2; at < headerEnd;) {
        const size_t end = data.find("\r\n", at);
        const std::string line = data.substr(at, end - at);
        at = end + 2;
        const size_t colon = line.find(':');
        if (colon == std::string::npos) {
            continue;
        }
        std::string name = line.substr(0, colon);
        for (auto& c : name) {
            c = static_cast<char>(tolower(static_cast<unsigned char>(c)));
        }
        const size_t valueStart = line.find_first_not_of(' ', colon + 1);
        headers[name] = valueStart == std::string::npos ? "" : line.substr(valueStart, line.find_last_not_of(" \t") + 1 - valueStart);
    }
    const std::string method = requestLine.substr(0, requestLine.find(' '));
    std::string path = requestLine.substr(method.size() + 1);
    path = path.substr(0, path.find_first_of(" ?"));
    if (path != "/mcp") {
        return Respond(client, 404, "Not Found", "");
    }
    // DNS rebinding: a web page may reach 127.0.0.1 only under a foreign host name or origin.
    const std::string self[] = { std::format("127.0.0.1:{}", kPort), std::format("localhost:{}", kPort) };
    const auto isSelf = [&](const std::string& value, std::string_view prefix) {
        return std::ranges::any_of(self, [&](const std::string& host) { return value == std::string(prefix) + host; });
    };
    if (!isSelf(headers["host"], "") || (headers.contains("origin") && !isSelf(headers["origin"], "http://"))) {
        return Respond(client, 403, "Forbidden", "");
    }
    if (method != "POST") {
        return Respond(client, 405, "Method Not Allowed", "", "Allow: POST\r\n");
    }
    std::string body = data.substr(headerEnd + 4);
    const unsigned long long length = std::strtoull(headers["content-length"].c_str(), nullptr, 10); // 64-bit on x86 too
    if (length > kMaxBody) {
        return Respond(client, 413, "Payload Too Large", "");
    }
    while (body.size() < length) {
        const int read = recv(client, buffer, sizeof buffer, 0);
        if (read <= 0) {
            return;
        }
        body.append(buffer, read);
    }
    body.resize(static_cast<size_t>(length));
    std::pair<int, std::wstring> answer;
    try {
        answer = HandleMessage(Wide(body), headers);
    } catch (...) { // a member of the wrong JSON type
        answer = { 400, Error(L"null", -32602, L"Invalid params: check the types of method, params and arguments") };
    }
    const auto& [status, json] = answer;
    Respond(client, status, status == 200 ? "OK" : status == 202 ? "Accepted" : status == 404 ? "Not Found" : "Bad Request", Utf8(json));
}

std::pair<int, std::wstring> Server::HandleMessage(const std::wstring& body, std::map<std::string, std::string>& headers) {
    JsonObject message{ nullptr };
    if (!JsonObject::TryParse(body, message)) {
        return { 400, Error(L"null", -32700, L"Parse error") };
    }
    if (!message.HasKey(L"id")) {
        return { 202, L"" }; // notifications/initialized and friends: nothing to do
    }
    const std::wstring id(message.GetNamedValue(L"id").Stringify());
    const std::wstring method(message.GetNamedString(L"method", L""));
    const auto member = [](const JsonObject& object, const wchar_t* name) { // null counts as left out
        const auto value = object.GetNamedValue(name, nullptr);
        return value && value.ValueType() == JsonValueType::Object ? value.GetObject() : JsonObject();
    };
    const JsonObject params = member(message, L"params");
    const std::wstring bodyVersion(member(params, L"_meta").GetNamedString(L"io.modelcontextprotocol/protocolVersion", L""));
    const std::wstring version = bodyVersion.empty() ? Wide(headers["mcp-protocol-version"]) : bodyVersion;
    const std::wstring supported = std::format(LR"(["{}","{}","{}","{}"])", kModernVersion, kLegacyVersions[0], kLegacyVersions[1], kLegacyVersions[2]);
    if (!version.empty() && !Supported(version)) {
        return { 400, Error(id, -32022, L"Unsupported protocol version", std::format(LR"({{"supported":{},"requested":{}}})", supported, Q(version))) };
    }
    const bool modern = version == kModernVersion;
    const std::wstring name(method == L"tools/call" ? params.GetNamedString(L"name", L"") : L"");
    if (const std::wstring mismatch = modern ? HeaderMismatch(headers, bodyVersion, method, name) : L""; !mismatch.empty()) {
        return { 400, Error(id, -32020, mismatch) };
    }
    const std::wstring serverInfo = LR"({"name":"aimp","title":"AIMP","version":")" AIMP_MCP_VERSION LR"("})";

    std::wstring result;
    if (method == L"initialize") {
        const std::wstring requested(params.GetNamedString(L"protocolVersion", L""));
        const bool legacy = std::ranges::find(kLegacyVersions, requested) != std::end(kLegacyVersions);
        result = std::format(LR"("protocolVersion":{},"capabilities":{{"tools":{{}}}},"serverInfo":{},"instructions":{})",
            Q(legacy ? requested : kLegacyVersions[0]), serverInfo, Q(kInstructions));
    } else if (method == L"server/discover") {
        result = std::format(LR"("supportedVersions":{},"capabilities":{{"tools":{{}}}},"instructions":{},{})", supported, Q(kInstructions), kCaching);
    } else if (method == L"ping" && !modern) {
    } else if (method == L"tools/list") {
        result = std::wstring(L"\"tools\":") + kTools + L"," + kCaching;
    } else if (method == L"tools/call") {
        const JsonObject arguments = member(params, L"arguments");
        const std::wstring problem = CheckArguments(name, arguments);
        const auto [text, failed] = problem.empty() ? callTool_(name, ToArgs(arguments)) : Outcome{ problem, true };
        // A tool's JSON goes both as text (for every client) and as structuredContent.
        result = std::format(LR"("content":[{{"type":"text","text":{}}}],{}"isError":{})", Q(text),
            failed ? L"" : L"\"structuredContent\":" + text + L",", B(failed));
    } else {
        return { modern ? 404 : 200, Error(id, -32601, L"Method not found") };
    }
    if (modern || method == L"server/discover") {
        result += (result.empty() ? L"" : L",") + std::format(LR"("_meta":{{"io.modelcontextprotocol/serverInfo":{}}})", serverInfo);
    }
    return { 200, std::format(LR"({{"jsonrpc":"2.0","id":{},"result":{{"resultType":"complete"{}{}}}}})", id, result.empty() ? L"" : L",", result) };
}
