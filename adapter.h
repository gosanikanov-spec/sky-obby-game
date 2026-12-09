// adapter.h: a network adapter's IPv4 address, shared by platform.h and platform_win.cpp.
#pragma once
#include <cstdint>
#include <string>
#include <vector>

struct Adapter { uint32_t addr, broadcast; bool loopback; };

// This computer's IPv4 addresses and broadcast addresses; optionally the default gateway.
std::vector<Adapter> Adapters(std::string* gateway = nullptr);
