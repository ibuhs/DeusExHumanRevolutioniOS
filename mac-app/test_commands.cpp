// Engine commands for the macOS build only; the iOS app does not contain them.
//
// "cmd <text>" in the input script (input_script.cpp) queues a command here, which the game's main
// thread runs at the start of its next frame:
//
//   peek <hex> [words]         print guest memory; a leading * follows a pointer first
//   poke <hex> <hex>           store a word
//   hold <hex> <hex>           store a word every frame ("hold off" ends it)
//   maps                       print the map table: number, name
//   map <n or name> [spawn]    load a map as the scripts do, swapping the disc where it needs that
//   where                      print the map under way
//
// Addresses belong to default.xex 0.0.0.23 (title 535107FA, both discs).

#include "deusexhr_pch.h"

#include <mach/mach.h>
#include <mach/mach_vm.h>

#include <cstdio>
#include <mutex>
#include <sstream>
#include <string>
#include <utility>
#include <vector>

namespace {
std::mutex g_lock;
std::vector<std::string> g_commands;
std::vector<std::pair<std::string, uint32_t>> g_held;

constexpr uint32_t kMapTable = 0x83350FD8;  // pointer to the count, then 132-byte entries that begin with the name
constexpr uint32_t kMapEntry = 132;
constexpr uint32_t kTracker = 0x83D14220;   // +44 the map's name, +173 a load has been asked for
constexpr uint32_t kSpawnMap = 0x82ED5E64;  // what the scripts store before the call
constexpr uint32_t kNewMap = 2;

bool Readable(uint8_t* base, uint32_t address) {
  if (address < 0x40000000 || address % 4) return false;
  uint32_t word;
  mach_vm_size_t got = 0;
  return mach_vm_read_overwrite(mach_task_self(), reinterpret_cast<mach_vm_address_t>(REX_RAW_ADDR(address)), 4,
                                reinterpret_cast<mach_vm_address_t>(&word), &got) == KERN_SUCCESS;
}

// "82770000", "*82770000+e0" or "**82770000+18+40": each * follows one pointer, after which the
// next offset is added. Returns 0 when a pointer on the way is not one.
uint32_t Resolve(uint8_t* base, const std::string& text) {
  size_t stars = text.find_first_not_of('*');
  if (stars == std::string::npos) return 0;
  std::istringstream parts(text.substr(stars));
  std::string part;
  uint32_t at = 0;
  for (size_t i = 0; std::getline(parts, part, '+'); ++i) {
    if (i > 0 && i <= stars) {
      if (!Readable(base, at)) return 0;
      at = REX_LOAD_U32(at);
    }
    at += static_cast<uint32_t>(std::strtoul(part.c_str(), nullptr, 16));
  }
  return Readable(base, at) ? at : 0;
}

std::string Text(uint8_t* base, uint32_t at) {
  std::string text;
  if (!Readable(base, at & ~3u)) return text;
  for (; text.size() < 120; ++at) {
    const char c = static_cast<char>(REX_LOAD_U8(at));
    if (c < 32 || c > 126) break;
    text += c;
  }
  return text;
}

std::string MapName(uint8_t* base, uint32_t index) {
  const uint32_t table = REX_LOAD_U32(kMapTable);
  return table && Readable(base, table + index * kMapEntry) ? Text(base, table + index * kMapEntry + 4) : "";
}

uint32_t Maps(uint8_t* base) {
  const uint32_t table = REX_LOAD_U32(kMapTable);
  return table ? REX_LOAD_U32(table) + 1 : 0;
}

}  // namespace

REX_EXTERN(sub_825F0CF8);  // (&map number, new game, &spawn point, how)

namespace {
void Run(PPCContext& ctx, uint8_t* base, const std::string& text) {
  std::istringstream words(text);
  std::string name, where, value;
  words >> name;
  if (name == "peek") {
    uint32_t count = 16;
    words >> where >> count;
    const uint32_t at = Resolve(base, where);
    if (!at) {
      std::fprintf(stderr, "peek %s: not readable\n", where.c_str());
      return;
    }
    for (uint32_t i = 0; i < count && Readable(base, at + 4 * i); ++i) {
      if (i % 8 == 0) std::fprintf(stderr, "%speek %08X:", i ? "\n" : "", at + 4 * i);
      const uint32_t word = REX_LOAD_U32(at + 4 * i);
      const std::string there = Text(base, word);
      std::fprintf(stderr, there.size() > 3 ? " %08X\"%s\"" : " %08X", word, there.c_str());
    }
    std::fprintf(stderr, "\n");
  } else if (name == "poke" || name == "hold") {
    words >> where >> value;
    if (where == "off") {
      g_held.clear();
      return;
    }
    const uint32_t word = static_cast<uint32_t>(std::strtoul(value.c_str(), nullptr, 16));
    if (name == "hold") {
      g_held.emplace_back(where, word);
    } else if (const uint32_t at = Resolve(base, where)) {
      REX_STORE_U32(at, word);
    }
  } else if (name == "maps") {
    for (uint32_t i = 0; i < Maps(base); ++i) {
      const std::string map = MapName(base, i);
      if (!map.empty()) std::fprintf(stderr, "map %u %s\n", i, map.c_str());
    }
  } else if (name == "map") {
    uint32_t spawn = 0, index = 0;
    words >> value >> spawn;
    if (value.find_first_not_of("0123456789") == std::string::npos) {
      index = static_cast<uint32_t>(std::stoul(value));
    } else {
      while (index < Maps(base) && strcasecmp(MapName(base, index).c_str(), value.c_str()) != 0) ++index;
    }
    if (index >= Maps(base) || MapName(base, index).empty()) {
      std::fprintf(stderr, "map %s: none\n", value.c_str());
      return;
    }
    std::fprintf(stderr, "map %u: %s\n", index, MapName(base, index).c_str());
    const PPCContext saved = ctx;
    ctx.r1.u64 = saved.r1.u32 - 256;
    const uint32_t arguments = ctx.r1.u32 + 128;
    REX_STORE_U32(arguments, index);
    REX_STORE_U32(arguments + 4, spawn);
    REX_STORE_U32(kSpawnMap, 0);
    ctx.r3.u64 = arguments;
    ctx.r4.u64 = 1;
    ctx.r5.u64 = arguments + 4;
    ctx.r6.u64 = kNewMap;
    sub_825F0CF8(ctx, base);
    ctx = saved;
  } else if (name == "where") {
    std::fprintf(stderr, "where: %s, load asked for %u\n", Text(base, kTracker + 44).c_str(),
                 REX_LOAD_U8(kTracker + 173));
  } else {
    std::fprintf(stderr, "no command: %s\n", text.c_str());
  }
}
}  // namespace

void RunEngineCommand(const std::string& text) {
  std::lock_guard lock(g_lock);
  g_commands.push_back(text);
}

// Called in every pass of the game's main loop, and by loading screens, which must not be disturbed.
REX_EXTERN(__imp__sub_8272E5B0);
REX_HOOK_RAW(sub_8272E5B0) {
  if (static_cast<uint32_t>(ctx.lr) == 0x824F2F3C) {
    std::vector<std::string> commands;
    {
      std::lock_guard lock(g_lock);
      commands.swap(g_commands);
    }
    for (const std::string& command : commands) Run(ctx, base, command);
    for (const auto& [where, word] : g_held) {
      if (const uint32_t at = Resolve(base, where)) REX_STORE_U32(at, word);
    }
  }
  __imp__sub_8272E5B0(ctx, base);
}
