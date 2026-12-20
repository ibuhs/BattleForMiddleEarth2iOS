// Engine commands for the macOS build only; the iOS app does not contain them.
//
// BFME2_OPEN in the environment opens a place at the start, past the logos and the menus, the way the
// developers' own start file and "-file" option do it (sub_821AC9B0):
//
//   mission <campaign> <mission> [0-2]   GOOD_CAMPAIGN or EVIL_CAMPAIGN, a mission from game.ini, difficulty
//   map <name>                           a skirmish on a map, e.g. "map MAP WOR Rohan_CONSOLE"
//
// "cmd <text>" in the input script (input_script.cpp) queues a command here, which the game's main
// thread runs at the start of its next frame:
//
//   mission ..., msg <type> [numbers]    the same, or any message for the engine's message stream
//   peek <hex> [words], poke <hex> <hex> guest memory
//
// Addresses belong to default.xex 0.0.0.6 (title 454107DF, media 15EBA2C6).

#include "bfme2_pch.h"

#include <cstdio>
#include <cstdlib>
#include <mutex>
#include <sstream>
#include <string>
#include <vector>

REX_EXTERN(sub_8223E840);  // string = string
REX_EXTERN(sub_82153DA0);  // string = C string
REX_EXTERN(sub_82501138);  // campaign number by name
REX_EXTERN(sub_82501238);  // checks a mission of a campaign and returns its name
REX_EXTERN(sub_821AB160);  // adds a number to a message

namespace {
std::mutex g_lock;
std::vector<std::string> g_commands;

constexpr uint32_t kGlobalData = 0x82B26E88;
constexpr uint32_t kMessageStream = 0x82B26E98;
constexpr uint32_t kLinearCampaigns = 0x82B816C4;
constexpr uint32_t kStartLinearCampaign = 36;

bool Readable(uint32_t address) {
  return address % 4 == 0 && ((address >= 0x40000000 && address < 0x80000000) ||
                              (address >= 0x82000000 && address < 0x82C20000) ||
                              (address >= 0xA0000000 && address < 0xFFFF0000));
}

// Every call below works on a copy of the registers with a stack frame of its own.
struct Guest {
  PPCContext& ctx;
  uint8_t* base;
  PPCContext saved;
  uint32_t scratch;
  Guest(PPCContext& c, uint8_t* b) : ctx(c), base(b), saved(c) {
    ctx.r1.u64 -= 4096;
    scratch = ctx.r1.u32 + 1024;
  }
  ~Guest() { ctx = saved; }

  uint32_t Text(const std::string& text) {
    const uint32_t at = scratch;
    for (size_t i = 0; i <= text.size(); ++i) {
      REX_STORE_U8(at + i, i < text.size() ? static_cast<uint8_t>(text[i]) : 0);
    }
    scratch += (text.size() + 16) & ~15u;
    return at;
  }
  uint32_t Word(uint32_t value) {
    const uint32_t at = scratch;
    REX_STORE_U32(at, value);
    scratch += 16;
    return at;
  }
  void SetString(uint32_t string, const std::string& text) {
    ctx.r4.u64 = Text(text);
    ctx.r3.u64 = string;
    sub_82153DA0(ctx, base);
  }
  void Message(uint32_t type, const std::vector<uint32_t>& numbers) {
    const uint32_t stream = REX_LOAD_U32(kMessageStream);
    ctx.r3.u64 = stream;
    ctx.r4.u64 = type;
    const uint32_t append = REX_LOAD_U32(REX_LOAD_U32(stream) + 72);
    REX_CALL_INDIRECT_FUNC(append);
    const uint32_t message = ctx.r3.u32;
    for (const uint32_t number : numbers) {
      ctx.r3.u64 = message;
      ctx.r4.u64 = number;
      sub_821AB160(ctx, base);
    }
  }
};

void Mission(PPCContext& ctx, uint8_t* base, const std::string& campaign, const std::string& mission,
             uint32_t difficulty) {
  Guest guest(ctx, base);
  const uint32_t data = REX_LOAD_U32(kGlobalData);
  const uint32_t name = guest.Word(0), which = guest.Word(0), found = guest.Word(0);
  guest.SetString(name, campaign);
  ctx.r3.u64 = REX_LOAD_U32(kLinearCampaigns);
  ctx.r4.u64 = name;
  sub_82501138(ctx, base);
  const uint32_t number = ctx.r3.u32;
  if (number == 0xFFFFFFFF) {
    std::fprintf(stderr, "mission: no campaign %s\n", campaign.c_str());
    return;
  }
  REX_STORE_U32(which, number);
  guest.SetString(name, mission);
  ctx.r3.u64 = found;
  ctx.r4.u64 = REX_LOAD_U32(kLinearCampaigns);
  ctx.r5.u64 = which;
  ctx.r6.u64 = name;
  sub_82501238(ctx, base);
  ctx.r3.u64 = data + 4548;
  ctx.r4.u64 = found;
  sub_8223E840(ctx, base);
  guest.SetString(data + 2784, "LOADING_MAP_THROUGH_CAMPAIGN");
  REX_STORE_U8(data + 2792, 1);
  REX_STORE_U8(data + 2836, 0);
  REX_STORE_U8(data + 2838, 0);
  guest.Message(kStartLinearCampaign, {number, difficulty});
  std::fprintf(stderr, "mission: %s %s\n", campaign.c_str(), mission.c_str());
}

void Run(PPCContext& ctx, uint8_t* base, const std::string& text) {
  std::istringstream words(text);
  std::string name;
  words >> name;
  if (name == "mission") {
    std::string campaign, mission;
    uint32_t difficulty = 1;
    words >> campaign >> mission >> difficulty;
    Mission(ctx, base, campaign, mission, difficulty);
  } else if (name == "map") {
    std::string map;
    std::getline(words >> std::ws, map);
    Guest guest(ctx, base);
    const uint32_t data = REX_LOAD_U32(kGlobalData);
    guest.SetString(data + 2784, "Maps\\" + map + "\\" + map + ".map");
    REX_STORE_U8(data + 2836, 0);
    REX_STORE_U8(data + 2838, 0);
  } else if (name == "msg") {
    uint32_t type = 0, number = 0;
    std::vector<uint32_t> numbers;
    words >> type;
    while (words >> number) numbers.push_back(number);
    Guest(ctx, base).Message(type, numbers);
  } else if (name == "peek") {
    std::string at;
    int count = 4;
    words >> at >> count;
    uint32_t address = static_cast<uint32_t>(std::strtoul(at.c_str(), nullptr, 16));
    for (int i = 0; i < count && Readable(address); ++i, address += 4) {
      std::fprintf(stderr, "%08X: %08X\n", address, REX_LOAD_U32(address));
    }
  } else if (name == "poke") {
    std::string at, value;
    words >> at >> value;
    const uint32_t address = static_cast<uint32_t>(std::strtoul(at.c_str(), nullptr, 16));
    if (Readable(address)) {
      REX_STORE_U32(address, static_cast<uint32_t>(std::strtoul(value.c_str(), nullptr, 16)));
    }
  } else {
    std::fprintf(stderr, "unknown command: %s\n", text.c_str());
  }
}
}  // namespace

void RunEngineCommand(const std::string& text) {
  std::lock_guard lock(g_lock);
  g_commands.push_back(text);
}

REX_EXTERN(__imp__sub_821AC9B0);
REX_HOOK_RAW(sub_821AC9B0) {
  if (const char* open = std::getenv("BFME2_OPEN"); open && *open) {
    Run(ctx, base, open);
  }
  __imp__sub_821AC9B0(ctx, base);
}

REX_EXTERN(__imp__sub_821A0DB8);
REX_HOOK_RAW(sub_821A0DB8) {
  std::vector<std::string> commands;
  {
    std::lock_guard lock(g_lock);
    commands.swap(g_commands);
  }
  for (const std::string& command : commands) {
    Run(ctx, base, command);
  }
  __imp__sub_821A0DB8(ctx, base);
}
