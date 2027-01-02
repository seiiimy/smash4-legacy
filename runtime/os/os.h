// The console's system functions, written by us. The generated code calls them by number; bind() connects
// each name the game imports. A function that is not written yet stops the program with its name.
//
// Behavior comes from devkitPro wut's headers and from reading how Cemu behaves. No code was copied.
// Everything they remember lives in guest memory (OS_AREA), so save states hold it.
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include "../sched/sync.h"
#include <string>

namespace os {
using ppc::Context;

// Guest addresses the game itself never uses, below its code
constexpr uint32_t NATIVE = 0x00010000;       // addresses that stand for our C++ functions
constexpr uint32_t OS_AREA = 0x00100000;
constexpr uint32_t SYSTEM_INFO = OS_AREA + 0x000;
constexpr uint32_t BASE_TIME = OS_AREA + 0x040;          // the date at start, in ticks since 2000
constexpr uint32_t BASE_HEAPS = OS_AREA + 0x060;         // MEM1, MEM2 and foreground heap handles
constexpr uint32_t DYNLOAD_ALLOC = OS_AREA + 0x080;      // the game's alloc and free for loading libraries
constexpr uint32_t ENDED = OS_AREA + 0x090;              // 1 after exit(), then its code
constexpr uint32_t PROGRAM_ARGS = OS_AREA + 0x0A0;
constexpr uint32_t LC_STATE = OS_AREA + 0x100;           // per core: 32 block marks, blocks in use, DMA count
constexpr uint32_t GHS_LOCK = OS_AREA + 0x200;
constexpr uint32_t PREINIT_ARGS = OS_AREA + 0x240;
constexpr uint32_t ALARM_LIST = OS_AREA + 0x400;         // up to MAX_ALARMS of {alarm, core}
constexpr uint32_t MAX_ALARMS = 128;
constexpr uint32_t DEFAULT_THREADS = OS_AREA + 0x1000;   // three of the console's thread objects
constexpr uint32_t ALARM_THREADS = OS_AREA + 0x3000;     // and three that run alarms
constexpr uint32_t FILE_LOCKS = OS_AREA + 0x5000, FILE_LOCK_IDS = OS_AREA + 0x7000;   // the C library's 100 streams
constexpr uint32_t THREAD_STEP = 0x800;
constexpr uint32_t FILE_THREAD = OS_AREA + 0x4800;       // runs file commands that do not wait
constexpr uint32_t FS_STATE = OS_AREA + 0x10000;
constexpr uint32_t GX2_STATE = OS_AREA + 0x20000, SCREEN_THREAD = OS_AREA + 0x21000;
constexpr uint32_t PAD_STATE = OS_AREA + 0x22000, PAD_THREAD = OS_AREA + 0x24000;
constexpr uint32_t SOUND_THREAD = OS_AREA + 0x30000, MIXER_STATE = OS_AREA + 0x80000, SOUND_STATE = OS_AREA + 0x40000, SOUND_SIZE = 0x40000;
constexpr uint32_t MIXER_SIZE = 0x11000;
constexpr uint32_t ACCOUNT = 0x80000001;                 // the one player account's number, as in a folder name
constexpr uint32_t STACKS = 0x00200000, STACK_STEP = 0x00100000;

struct Entry { const char* name; ppc::Fn fn; };
struct Module { const char* name; const Entry* list; int count; };
extern const Module threads_module, memory_module, system_module, files_module, saves_module, gx2_module, vpad_module, padscore_module, hpad_module, proc_ui_module, sound_module, mixer_module;
extern const Module act_module, ac_module, acp_module, aoc_module, fp_module, ndm_module, nfp_module, temp_module, uds_module, sockets_module, curl_module, olv_module, boss_module;
extern const Module zlib_module, dmae_module, mic_module, sysapp_module, misc_module, h264_module;

// ---- for writing them: arguments and results where the console puts them ----
inline uint32_t arg(Context& c, int n) { return c.r[3 + n]; }
inline uint64_t arg64(Context& c, int n) { return (uint64_t)c.r[3 + n] << 32 | c.r[4 + n]; }   // n is 0, 2, 4 or 6
inline void ret(Context& c, uint32_t v) { c.r[3] = v; }
inline void ret64(Context& c, uint64_t v) { c.r[3] = (uint32_t)(v >> 32); c.r[4] = (uint32_t)v; }
uint32_t rd32(uint32_t a);
void wr32(uint32_t a, uint32_t v);
uint64_t rd64(uint32_t a);
void wr64(uint32_t a, uint64_t v);
void fill(Context& c, uint32_t at, uint8_t v, uint32_t n);
void copy(Context& c, uint32_t to, uint32_t from, uint32_t n);
std::string text(Context& c, uint32_t at);              // gone before any wait: see scheduler.h
uint32_t call_guest(Context& c, uint32_t fn, uint32_t a = 0, uint32_t b = 0, uint32_t d = 0);
uint32_t native(ppc::Fn fn);                             // a guest address for one of our functions
[[noreturn]] void stop(Context& c, const char* what);

// printf as the console's compiler passes arguments. `first` is the first argument after the format.
std::string format(Context& c, uint32_t fmt, int first);
std::string format_list(Context& c, uint32_t fmt, uint32_t va_list);

uint64_t time_now();                                     // OSGetTime
uint32_t heap_create(Context& c, uint32_t at, uint32_t size, uint32_t flags);
uint32_t heap_alloc(Context& c, uint32_t heap, uint32_t size, int32_t align);
void heap_free(Context& c, uint32_t heap, uint32_t block);
uint32_t game_data_end();
void init_memory(Context& c);
void init_threads(Context& c);
void init_system(Context& c);
void init_files(Context& c);
void init_gx2(Context& c);
void init_pads(Context& c);
void init_network(Context& c);
void register_sound_callbacks();
void register_online_callbacks();
uint32_t variable(const char* name);                     // where the game expects one of the system's variables, or 0
bool make_thread(Context& c, uint32_t t, uint32_t entry, uint32_t argc, uint32_t argv, uint32_t stack, uint32_t size, int priority, uint32_t attr);

// ---- starting a game ----
struct Options {
  uint64_t start_time = 0;                               // ticks since 2000. Online, both players must use the same
  const char* game = nullptr;                            // the .wua or extracted title folder(s)
  const char* saves = nullptr;                           // folder for save data. Without it nothing is kept. See disk::store
  bool probe_update_only = false;                        // missing base game, for startup diagnostics only
  const char* partial_archives = nullptr;                 // allowlisted files only, no complete base
  bool legacy_profile = false;                            // explicit offline selection only
  const char* legacy_outfits = nullptr;                    // validated private pack, never a profile default
  bool legacy_auto_landing = false;                       // offline US v304 experimental rule
  bool legacy_jump_startup = false;                       // opt-in movement profile only
  const char* legacy_dash = nullptr;                       // optional private, prepared movement table
  bool read_only_saves = false;                          // never create or attach a host destination
  bool legacy_run = false;                               // opt-in acceleration and speed cap from legacy_dash
  bool legacy_walk = false;                              // walking acceleration and speed cap
  bool legacy_traction = false;                          // shared ground friction, including braking
  bool legacy_air_drift = false;                         // horizontal acceleration, cap and air friction
  bool legacy_fall_speed = false;                        // ordinary and fast descent speeds together
  bool legacy_gravity = false;                           // gravity plus calibrated full and short jump heights
  bool legacy_jump_momentum = false;                     // horizontal takeoff impulse, carry and cap
  bool valid_landing() const {
    if ((legacy_jump_startup || legacy_run || legacy_walk || legacy_traction ||
         legacy_air_drift || legacy_fall_speed || legacy_gravity || legacy_jump_momentum) && !legacy_dash) return false;
    if (!legacy_auto_landing && !legacy_dash) return true;
    return legacy_profile && game && *game && !probe_update_only && !partial_archives &&
           (!legacy_dash || *legacy_dash);
  }
  bool valid_outfits() const {
    return !legacy_outfits || (legacy_profile && *legacy_outfits && game && *game && !probe_update_only && !partial_archives);
  }
};
// ---- controllers: the host sets them between runs, and nothing else reads real devices ----
enum class PadKind : uint32_t { None, GamePad, Pro, GameCube };
enum PadButton : uint32_t { PAD_A = 1, PAD_B = 2, PAD_X = 4, PAD_Y = 8, PAD_L = 16, PAD_R = 32, PAD_ZL = 64, PAD_ZR = 128, PAD_PLUS = 256, PAD_MINUS = 512, PAD_HOME = 1024,
  PAD_UP = 2048, PAD_DOWN = 4096, PAD_LEFT = 8192, PAD_RIGHT = 16384, PAD_STICK_L = 32768, PAD_STICK_R = 65536 };
struct Pad {                                             // a GameCube Z is PAD_ZR, its Start is PAD_PLUS
  PadKind kind = PadKind::None;
  uint32_t buttons = 0;
  float left_x = 0, left_y = 0, right_x = 0, right_y = 0;   // -1 to 1, up and right are positive
  float left_trigger = 0, right_trigger = 0;             // 0 to 1, GameCube only
};
constexpr int MAX_PADS = 8;
void set_pad(int number, const Pad& pad);                // the number is also the console's channel

extern void (*file_note)(const char* what, const char* path, int result);   // told about file commands that fail
bool boot(const char* image, const Options& options);    // everything ready; sched::run() then plays it
int bind();                                              // returns how many functions are not written yet
extern void (*print)(const char*, size_t);               // the game's messages. nullptr: dropped, as when playing a frame again
bool written(const char* module, const char* name);
ppc::Fn function(const char* module, const char* name);  // nullptr: not written. For tests
bool finished(uint32_t* code);                           // the game called exit()
#ifdef S4_TRACE_WAITS
struct DisplayCounts { uint32_t asked, shown, syncs; };
DisplayCounts display_counts();
#endif
uint32_t swaps();                                        // how many pictures the game has asked to show
}  // namespace os
