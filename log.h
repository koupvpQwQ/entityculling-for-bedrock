#pragma once
#include <windows.h>
#include <cstdio>
#include <cstdarg>
#include <cstdint>
#include <mutex>
#include <string>
#include <vector>
#include <atomic>

namespace logdetail
{
    struct State
    {
        std::mutex               m;
        std::vector<std::string> q;
        HANDLE                   ev = nullptr;
        std::atomic<bool>        stop{ false };
    };
    inline State& S() { static State* s = new State(); return *s; }

    inline DWORD WINAPI Pump(LPVOID)
    {
        State& s = S();
        std::vector<std::string> local;
        while (!s.stop.load())
        {
            WaitForSingleObject(s.ev, 200);
            {
                std::lock_guard<std::mutex> g(s.m);
                local.swap(s.q);
            }
            for (auto& l : local) OutputDebugStringA(l.c_str());
            local.clear();
        }
        return 0;
    }

    inline bool Start()
    {
        State& s = S();
        s.ev = CreateEventA(nullptr, FALSE, FALSE, nullptr);
        HANDLE th = CreateThread(nullptr, 0, Pump, nullptr, 0, nullptr);
        if (th) CloseHandle(th);
        return true;
    }
}

inline void LogStop() { logdetail::S().stop = true; }

inline void Logf(const char* fmt, ...)
{
    static bool started = logdetail::Start();
    (void)started;

    char body[800];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(body, sizeof(body), fmt, ap);
    va_end(ap);

    char line[900];
    snprintf(line, sizeof(line), "[bedrockshader] %s\n", body);

    auto& s = logdetail::S();
    bool wasEmpty;
    {
        std::lock_guard<std::mutex> g(s.m);
        if (s.q.size() > 20000) return;     
        wasEmpty = s.q.empty();
        s.q.emplace_back(line);
    }
    if (wasEmpty) SetEvent(s.ev);
}