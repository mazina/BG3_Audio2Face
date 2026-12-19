#pragma once
#include <windows.h>
#include <cstdio>

static void WriteStartupConsole(const char* message) noexcept {
    HANDLE output = GetStdHandle(STD_OUTPUT_HANDLE);
    if (!output || output == INVALID_HANDLE_VALUE) return;
    char line[2048];
    int length = std::snprintf(line, sizeof(line), "[Audio2Face] %.2000s\r\n", message);
    DWORD written;
    if (length > 0) WriteConsoleA(output, line, static_cast<DWORD>(length), &written, nullptr);
}
