#pragma once
bool LogOpen(const wchar_t* path); // false: the file could not be created
void LogLine(const char* fmt, ...);
void LogClose();
