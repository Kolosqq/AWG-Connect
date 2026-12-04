#pragma once

#include <string>

std::string exchangeWindowsUapiCommand(const wchar_t *pipeName, std::string command, unsigned int timeoutMs);
