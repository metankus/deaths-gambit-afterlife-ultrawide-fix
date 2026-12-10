#pragma once
void LogOpen(const wchar_t* path);
void LogLine(const char* fmt, ...);
void LogClose();
