// AIMP MCP: lets AI agents control AIMP through the Model Context Protocol.
//
// The plugin serves MCP over Streamable HTTP at http://127.0.0.1:<port>/mcp, answering every
// request with a single JSON object (no SSE, no sessions). It speaks both the stateless
// 2026-07-28 revision (server/discover, version in _meta) and the older initialize handshake.
// Works with AIMP 5.40 and AIMP 6: the few 6-only properties are used only there.
//
// Plugin.cpp  the AIMP plugin: starts the server and carries its calls to AIMP's main thread
// Server.cpp  HTTP and MCP; ToolList.h is what agents read about the tools
// Player.cpp  the tools for playback, sound and settings
// Library.cpp the tools for playlists, the queue and the music library
#include "Server.h"

#include <chrono>
#include <condition_variable>
#include <memory>

#include "Tools.h"
#include "apiThreading.h"

using namespace std::chrono_literals;

namespace {

class LambdaTask final : public ComObject<IAIMPTask> {
public:
    explicit LambdaTask(std::function<void()> action) : ComObject(IID_IAIMPTask), action_(std::move(action)) {}
    void WINAPI Execute(IAIMPTaskOwner*) override { action_(); }

private:
    std::function<void()> action_;
};

class AimpMcpPlugin final : public ComObject<IAIMPPlugin> {
public:
    AimpMcpPlugin() : ComObject(IID_IUnknown) {}

    PChar WINAPI InfoGet(int index) override {
        switch (index) {
        case AIMP_PLUGIN_INFO_NAME: return const_cast<PChar>(L"AIMP MCP " AIMP_MCP_VERSION);
        case AIMP_PLUGIN_INFO_AUTHOR: return const_cast<PChar>(L"kmnkv1");
        case AIMP_PLUGIN_INFO_SHORT_DESCRIPTION: return const_cast<PChar>(L"Lets AI agents control AIMP over MCP.");
        case AIMP_PLUGIN_INFO_FULL_DESCRIPTION:
            return const_cast<PChar>(L"MCP server for AI agents at http://127.0.0.1:7731/mcp (this computer only). "
                                     L"Claude Code: claude mcp add --scope user --transport http aimp http://127.0.0.1:7731/mcp");
        default: return const_cast<PChar>(L"");
        }
    }
    DWORD WINAPI InfoGetCategories() override { return AIMP_PLUGIN_CATEGORY_ADDONS; }

    HRESULT WINAPI Initialize(IAIMPCore* core) override try {
        threads_ = As<IAIMPServiceThreads>(core, IID_IAIMPServiceThreads);
        if (!tools_.Connect(core) || !threads_) {
            return E_FAIL;
        }
        // A task still in AIMP's queue may be released after Finalize: the code has to stay loaded.
        HMODULE self;
        GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_PIN | GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS, L"any address in this DLL", &self);
        server_.Start([this](const std::wstring& name, const Args& args) { return CallTool(name, args); });
        return S_OK;
    } catch (...) {
        return E_FAIL;
    }

    HRESULT WINAPI Finalize() override {
        *alive_ = false;
        server_.Stop();
        tools_.Disconnect();
        threads_.Reset();
        return S_OK;
    }

    void WINAPI SystemNotification(int, IUnknown*) override {}

private:
    // Runs work on AIMP's main thread and waits for it, without ever blocking AIMP's shutdown.
    Outcome RunOnMain(std::function<std::wstring()> work) {
        struct Call {
            std::mutex mutex;
            std::condition_variable done;
            bool started = false, finished = false, abandoned = false;
            Outcome outcome;
        };
        const auto call = std::make_shared<Call>();
        ComPtr<IAIMPTask> task;
        task.Attach(new LambdaTask([alive = alive_, call, work = std::move(work)] {
            {
                std::lock_guard lock(call->mutex);
                if (call->abandoned) {
                    return; // the agent was told that nothing happened
                }
                call->started = true;
            }
            Outcome outcome{ L"AIMP is closing.", true };
            if (*alive) {
                try {
                    outcome = { work(), false };
                } catch (const std::exception& error) {
                    outcome = { Wide(error.what()), true };
                } catch (...) {
                    outcome = { L"AIMP failed while doing this.", true };
                }
            }
            std::lock_guard lock(call->mutex);
            call->outcome = std::move(outcome), call->finished = true;
            call->done.notify_all();
        }));
        if (FAILED(threads_->ExecuteInMainThread(task.Get(), 0))) {
            return { L"AIMP did not accept the request.", true };
        }
        task.Reset();
        std::unique_lock lock(call->mutex);
        for (int waited = 0; !call->finished && !server_.Stopping() && waited < 300; ++waited) {
            call->done.wait_for(lock, 100ms);
            if (!call->finished && call.use_count() == 1) {
                return { L"AIMP failed while doing this.", true }; // an exception of AIMP's own ended the task: nobody will answer
            }
        }
        if (call->finished) {
            return call->outcome;
        }
        call->abandoned = true;
        return { call->started ? L"AIMP is still working on this after 30 s. Check the result before asking again."
                               : L"AIMP has been busy for 30 s; nothing was done. Try again later.", true };
    }

    // Transport commands take effect a moment later: wait for the player to change, then report it.
    Outcome CallTool(const std::wstring& name, Args args) {
        try {
            Tools::CheckFiles(name, args);
        } catch (const ToolError& error) {
            return { Wide(error.what()), true };
        }
        const bool settles = name == L"player_control" || name == L"play";
        std::pair<std::wstring, double> before;
        const auto playing = [this] {
            const auto now = std::make_shared<std::pair<std::wstring, double>>();
            RunOnMain([this, now] { *now = tools_.Signature(); return std::wstring(); });
            return *now;
        };
        if (settles) {
            before = playing();
        }
        Outcome outcome = RunOnMain([this, name, args] { return tools_.Run(name, args); });
        if (!settles || outcome.second || (name == L"player_control" && !outcome.first.empty())) {
            return outcome;
        }
        for (int i = 0; i < 30 && !server_.Stopping(); ++i) {
            std::this_thread::sleep_for(100ms);
            if (const auto now = playing(); now.first != before.first || now.second < before.second) {
                std::this_thread::sleep_for(150ms); // let the new track's tags load
                break;
            }
        }
        const Outcome status = RunOnMain([this] { return tools_.Status(); });
        return outcome.first.empty() || status.second ? status : Outcome{ Obj().Raw(L"added", outcome.first).Raw(L"status", status.first).Done(), false };
    }

    ComPtr<IAIMPServiceThreads> threads_;
    Tools tools_; // on AIMP's main thread
    std::shared_ptr<std::atomic<bool>> alive_ = std::make_shared<std::atomic<bool>>(true);
    Server server_;
};

} // namespace

#if defined(_M_IX86)
#pragma comment(linker, "/EXPORT:AIMPPluginGetHeader=_AIMPPluginGetHeader@4")
extern "C"
#else
extern "C" __declspec(dllexport)
#endif
HRESULT WINAPI AIMPPluginGetHeader(IAIMPPlugin** header) {
    if (!header) {
        return E_POINTER;
    }
    *header = new (std::nothrow) AimpMcpPlugin();
    return *header ? S_OK : E_OUTOFMEMORY;
}
