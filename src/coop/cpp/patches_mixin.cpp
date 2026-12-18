// patches_mixin.cpp - C handlers for mixin.inject_c calls in patches.lua
// Built as the external wmtk-coop mod DLL (mods/coop/coop.dll), loaded by
// wmtk core before the mod init.lua via _META.dlls. One handler rewrites
// GetMainPlayer's slot argument by caller return address, replacing ~20
// hand-built cave binds:
//   p2panels binds      -> panel want/saved (slot42 activator)
//   leveltransition     -> entering pawn index (edi=&handle at head)
//   rtctransition binds -> RTC activator index while valid, else 0

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX

#include <wmtk/mixin_api.h>
#include <wmtk/mod_api.h>

#include <algorithm>
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <vector>

#if defined(_MSC_VER)
#define WMTK_COOP_THISCALL __thiscall
#else
#define WMTK_COOP_THISCALL __attribute__((thiscall))
#endif

#if defined(_WIN32)
#define WMTK_MOD_EXPORT __declspec(dllexport)
#else
#define WMTK_MOD_EXPORT
#endif

namespace {

const WmtkApi *g_api = nullptr;
uintptr_t g_exe_base = 0;
constexpr uintptr_t kPreferredBase = 0x400000;

// RTC state block offsets (state_block("rtc", 256), shared with patches.lua)
constexpr int kRtcIdx = 0;
constexpr int kRtcValid = 1;
// Pending capture for the next RTC Start (captures during a running RTC arm
// the following RTC without changing the active attribution)
constexpr int kRtcPendIdx = 200;
constexpr int kRtcPendValid = 201;
constexpr int kRtcPendSite = 202;

// Shared panel state block offsets (state_block("p2panel", 64))
constexpr int kPanelWant = 0;
constexpr int kPanelSaved = 1;
constexpr int kPanelActive = 2;

typedef uint32_t (*GmpFn)(void *, int) WMTK_COOP_THISCALL;
typedef uint32_t (*NbFn)();
typedef uint32_t ResolveHandleImpl(void *, const uint32_t *) WMTK_COOP_THISCALL;
using ResolveHandleFn = ResolveHandleImpl *;
typedef uint32_t (*Slot34Fn)(void *, int) WMTK_COOP_THISCALL;

GmpFn g_gmp = nullptr;
NbFn g_nb = nullptr;
ResolveHandleFn g_resolve_handle = nullptr;

std::vector<uintptr_t> g_gwants;
std::vector<uintptr_t> g_lsaves;
std::vector<uintptr_t> g_rtcs;
uintptr_t g_leveltrans_ret = 0;

uintptr_t runtime_of_pref(uintptr_t pref) {
  if (g_exe_base == 0)
    return 0;
  return g_exe_base + (pref - kPreferredBase);
}

uint8_t *state_block(const char *name, size_t size) {
  if (g_api == nullptr || g_api->state_block == nullptr)
    return nullptr;
  return static_cast<uint8_t *>(g_api->state_block(name, size));
}

bool read_u8(uintptr_t addr, uint8_t &out) {
  return g_api != nullptr && g_api->mem_read != nullptr &&
         g_api->mem_read(addr, &out, sizeof(out)) != 0;
}

bool read_u32(uintptr_t addr, uint32_t &out) {
  return g_api != nullptr && g_api->mem_read != nullptr &&
         g_api->mem_read(addr, &out, sizeof(out)) != 0;
}

bool write_u8(uintptr_t addr, uint8_t value) {
  return g_api != nullptr && g_api->mem_write != nullptr &&
         g_api->mem_write(addr, &value, sizeof(value)) != 0;
}

bool write_u32(uintptr_t addr, uint32_t value) {
  return g_api != nullptr && g_api->mem_write != nullptr &&
         g_api->mem_write(addr, &value, sizeof(value)) != 0;
}

void *global_object(const char *name) {
  if (g_api == nullptr || g_api->resolve_va == nullptr)
    return nullptr;
  const uintptr_t var = g_api->resolve_va(name);
  uint32_t obj = 0;
  if (var == 0 || !read_u32(var, obj))
    return nullptr;
  return reinterpret_cast<void *>(static_cast<uintptr_t>(obj));
}

const uint32_t *as_handle_ptr(uint32_t addr) {
  return reinterpret_cast<const uint32_t *>(static_cast<uintptr_t>(addr));
}

uint32_t resolve_handle(void *lvl, const uint32_t *handle) {
  return g_resolve_handle != nullptr ? g_resolve_handle(lvl, handle) : 0;
}

void log_warn(const char *fmt, ...) {
  if (g_api == nullptr || g_api->log_msg == nullptr)
    return;
  char buf[256];
  va_list args;
  va_start(args, fmt);
  std::vsnprintf(buf, sizeof(buf), fmt, args);
  va_end(args);
  g_api->log_msg(3, buf);
}

std::vector<uintptr_t> resolve_sorted(const uint32_t *prefs, size_t n) {
  std::vector<uintptr_t> out;
  out.reserve(n);
  for (size_t i = 0; i < n; ++i)
    out.push_back(runtime_of_pref(prefs[i]));
  std::sort(out.begin(), out.end());
  return out;
}

bool in_set(const std::vector<uintptr_t> &set, uintptr_t v) {
  return std::binary_search(set.begin(), set.end(), v);
}

int32_t clamp3(uint8_t v) { return v <= 3 ? v : 0; }

int gmp_bind(WmtkHookCtx *ctx) {
  const uintptr_t ra = ctx->return_addr;
  if (in_set(g_gwants, ra) || in_set(g_lsaves, ra)) {
    const auto *panel =
        static_cast<const uint8_t *>(g_api->state_block("p2panel", 64));
    uint8_t v = in_set(g_gwants, ra) ? panel[kPanelWant] : panel[kPanelSaved];
    wmtk_ctx_set_arg(ctx, 0, static_cast<uint32_t>(clamp3(v)));
    return WMTK_ACT_PASS;
  }
  if (in_set(g_rtcs, ra)) {
    const auto *rtc =
        static_cast<const uint8_t *>(g_api->state_block("rtc", 256));
    uint32_t slot =
        (rtc[kRtcValid] != 0 && rtc[kRtcIdx] <= 3) ? rtc[kRtcIdx] : 0;
    wmtk_ctx_set_arg(ctx, 0, slot);
    return WMTK_ACT_PASS;
  }
  if (ra == g_leveltrans_ret) {
    // edi = &entering handle (callee-saved, intact at callee head)
    uint32_t slot = 0;
    uint32_t handle = 0;
    void *lvl = global_object("level");
    if (lvl != nullptr && g_resolve_handle != nullptr &&
        read_u32(ctx->edi, handle) && handle != 0) {
      uint32_t pawn = resolve_handle(lvl, &handle);
      uint32_t flags = 0;
      uint32_t idx = 0;
      if (pawn != 0 && read_u32(pawn + 0x5c, flags) && (flags & 8) != 0 &&
          read_u32(pawn + 0x128, idx) && idx <= 3)
        slot = idx;
    }
    wmtk_ctx_set_arg(ctx, 0, slot);
    return WMTK_ACT_PASS;
  }
  return WMTK_ACT_PASS;
}

// RTC capture: slot36/38/ev6380/inside entry hooks. These fire on the
// volume/physics thread, so they must not enter Lua (old asm caves ran
// inline on the calling thread). Resolves the entering pawn and stores
// actidx/valid/armed into the rtc state block (offsets: idx0 valid1
// ctr2 locked3 armed4 site5); kind36 also checks vol+0x70 already-fired
int rtc_capture_impl(WmtkHookCtx *ctx, int kind, int site_id) {
  log_warn("wmtk.rtcdbg: cap%d entry ecx=0x%X", kind,
           static_cast<unsigned>(ctx->ecx));
  auto *blk = state_block("rtc", 256);
  if (blk == nullptr)
    return WMTK_ACT_PASS;
  if (kind == 36) {
    uint8_t fired = 0;
    if (!read_u8(ctx->ecx + 0x70, fired) || fired != 0)
      return WMTK_ACT_PASS;
  }
  const uint32_t handle_ptr = wmtk_ctx_arg(ctx, 0);
  log_warn("wmtk.rtcdbg: cap%d handle_ptr=0x%X ecx=0x%X", kind,
           static_cast<unsigned>(handle_ptr), static_cast<unsigned>(ctx->ecx));
  uint32_t handle = 0;
  void *lvl = global_object("level");
  if (lvl == nullptr || g_resolve_handle == nullptr ||
      !read_u32(handle_ptr, handle) || handle == 0)
    return WMTK_ACT_PASS;
  const uint32_t pawn = resolve_handle(lvl, &handle);
  uint32_t flags = 0;
  uint32_t idx = 0;
  if (pawn == 0 || !read_u32(pawn + 0x5c, flags) || (flags & 8) == 0 ||
      !read_u32(pawn + 0x128, idx) || idx > 3)
    return WMTK_ACT_PASS;
  log_warn("wmtk.rtcdbg: cap%d pawn=0x%X idx=%d", kind,
           static_cast<unsigned>(pawn), static_cast<int>(idx));
  blk[kRtcPendIdx] = static_cast<uint8_t>(idx);
  blk[kRtcPendValid] = 1;
  blk[kRtcPendSite] = static_cast<uint8_t>(site_id);
  blk[2] = static_cast<uint8_t>(blk[2] + 1);
  return WMTK_ACT_PASS;
}

int rtc_cap36(WmtkHookCtx *ctx) { return rtc_capture_impl(ctx, 36, 1); }
int rtc_cap38(WmtkHookCtx *ctx) { return rtc_capture_impl(ctx, 38, 2); }
int rtc_cap6380(WmtkHookCtx *ctx) { return rtc_capture_impl(ctx, 6380, 3); }
int rtc_capinside(WmtkHookCtx *ctx) { return rtc_capture_impl(ctx, 37, 4); }

// RTC latch hooks as C handlers: EndRTC/Start can be reached from Lua
// via KillRTC/exec inside a deferred coroutine - entering the main Lua
// stack from there corrupts the coroutine. State writes only, no Lua
int rtc_start_latch(WmtkHookCtx *ctx) {
  auto *blk = state_block("rtc", 256);
  if (blk == nullptr)
    return WMTK_ACT_PASS;
  blk[3] = 1;
  blk[76] = 0;
  blk[7] = 0;
  blk[75] = 0;
  uint32_t idx = 0;
  if (blk[kRtcPendValid] != 0 && blk[kRtcPendIdx] <= 3) {
    blk[kRtcIdx] = blk[kRtcPendIdx];
    blk[kRtcValid] = 1;
    blk[5] = blk[kRtcPendSite];
    idx = blk[kRtcIdx];
  } else {
    blk[kRtcValid] = 0;
  }
  blk[4] = 0;
  blk[kRtcPendIdx] = 0;
  blk[kRtcPendValid] = 0;
  blk[kRtcPendSite] = 0;
  // stash RtcScripted_G pointer (agent+0x68 handle) for Lua on_frame; the
  // viewport index (+0x20) is rewritten there after Start body initializes it
  uint32_t handle = 0;
  uint32_t scripted = 0;
  void *lvl = global_object("level");
  if (lvl != nullptr && g_resolve_handle != nullptr && ctx->ecx != 0 &&
      read_u32(ctx->ecx + 0x68, handle) && handle != 0)
    scripted = resolve_handle(lvl, &handle);
  write_u32(reinterpret_cast<uintptr_t>(blk + 204), scripted);
  return WMTK_ACT_PASS;
}

int rtc_end_head(WmtkHookCtx *ctx) {
  (void)ctx;
  auto *blk = state_block("rtc", 256);
  if (blk == nullptr)
    return WMTK_ACT_PASS;
  blk[3] = 0;
  blk[76] = 1;
  blk[4] = 0;
  blk[7] = 0;
  blk[75] = 0;
  return WMTK_ACT_PASS;
}

int rtc_end_ret(WmtkHookCtx *ctx) {
  (void)ctx;
  auto *blk = state_block("rtc", 256);
  if (blk == nullptr)
    return WMTK_ACT_PASS;
  blk[1] = 0;
  blk[3] = 0;
  blk[4] = 0;
  blk[76] = 0;
  blk[7] = 0;
  blk[75] = 0;
  return WMTK_ACT_PASS;
}

// basev31 (UnSetUpMission head): clear activator camobj fixed state at
// template end. C handler because this fires per-template during level
// unload - Lua callback latency there races teardown order and a
// following template's ChangeState lands on a destroyed dialog
uint32_t camobj_of(uint32_t idx) {
  void *gd = global_object("game_data");
  void *lvl = global_object("level");
  if (gd == nullptr || lvl == nullptr || g_resolve_handle == nullptr ||
      g_gmp == nullptr)
    return 0;
  const uint32_t mid = g_gmp(gd, static_cast<int>(idx));
  if (mid == 0)
    return 0;
  const uint32_t agent = resolve_handle(lvl, as_handle_ptr(mid + 0x70));
  if (agent == 0)
    return 0;
  uint32_t pawn = 0;
  if (!read_u32(agent + 0x4a4, pawn) || pawn == 0)
    return 0;
  const uint32_t entity = resolve_handle(lvl, as_handle_ptr(pawn + 0x58));
  if (entity == 0)
    return 0;
  uint32_t cell = 0;
  if (!read_u32(entity + 0x118, cell) || cell == 0)
    return 0;
  const uint32_t user = resolve_handle(lvl, as_handle_ptr(cell + idx * 4));
  if (user == 0)
    return 0;
  uint32_t vt = 0;
  if (!read_u32(user, vt) || vt != runtime_of_pref(0x7b3874))
    return 0;
  uint32_t fn = 0;
  if (!read_u32(vt + 0x88, fn) || fn != runtime_of_pref(0x401210))
    return 0;
  const uint32_t field = reinterpret_cast<Slot34Fn>(static_cast<uintptr_t>(fn))(
      reinterpret_cast<void *>(static_cast<uintptr_t>(user)), -1);
  if (field == 0)
    return 0;
  return resolve_handle(lvl, as_handle_ptr(field));
}

int cam_clear_unsetup(WmtkHookCtx *ctx) {
  auto *panel = state_block("p2panel", 64);
  if (panel == nullptr)
    return WMTK_ACT_PASS;
  const uint8_t param = static_cast<uint8_t>(wmtk_ctx_arg(ctx, 0));
  if (param != 0 && panel[kPanelActive] == 0)
    return WMTK_ACT_PASS;
  if (g_nb == nullptr || g_nb() < 2)
    return WMTK_ACT_PASS;
  panel[kPanelActive] = 0;
  const uint32_t want = panel[kPanelWant] <= 3 ? panel[kPanelWant] : 0;
  const uint32_t cam = camobj_of(want);
  if (cam != 0) {
    write_u32(cam + 0xd4, 0xd);
    write_u32(cam + 0xd8, 0);
    write_u8(cam + 0xdc, 0);
    write_u32(cam + 0x4e0, 0);
    write_u32(cam + 0x4e4, 0);
    write_u32(cam + 0x4ec, 0);
    for (int i = 0; i < 25; ++i)
      write_u32(cam + 0xe0 + i * 4, 0);
  }
  return WMTK_ACT_PASS;
}

void init_runtime() {
  const uintptr_t tsc = g_api->resolve_va("tsc_state");
  if (tsc != 0)
    g_exe_base = tsc - (0x92e738 - kPreferredBase);
  g_gmp = reinterpret_cast<GmpFn>(
      g_api->resolve_va("ScriptManager_G::GetMainPlayer"));
  g_nb =
      reinterpret_cast<NbFn>(g_api->resolve_va("ScriptManager_G::GetNbPlayer"));
  g_resolve_handle =
      reinterpret_cast<ResolveHandleFn>(g_api->resolve_va("resolve_handle"));
  if (g_exe_base == 0 || g_gmp == nullptr || g_nb == nullptr ||
      g_resolve_handle == nullptr)
    log_warn(
        "wmtk.coop: failed to resolve core addresses (base=0x%X gmp=0x%X "
        "nb=0x%X getptr=0x%X)",
        static_cast<unsigned>(g_exe_base),
        static_cast<unsigned>(reinterpret_cast<uintptr_t>(g_gmp)),
        static_cast<unsigned>(reinterpret_cast<uintptr_t>(g_nb)),
        static_cast<unsigned>(reinterpret_cast<uintptr_t>(g_resolve_handle)));
}

void register_handlers() {
  static constexpr uint32_t kGwantsPref[] = {
      0x6d6aa1, 0x6d9a16, 0x6d9a8b, 0x6dd0e3, 0x6e3628, 0x6e38d0, 0x6e3a65,
      0x6e7db0, 0x6eb4e1, 0x6ebf62, 0x6ec021, 0x6ec8c1, 0x6ed347, 0x6ed996,
      0x6f08c7, 0x6f1a07, 0x6f1a7e, 0x6fee23, 0x7003a4, 0x700c07,
  };
  static constexpr uint32_t kLSavesPref[] = {0x6e3aef, 0x6e3b05, 0x6e3b3f};
  static constexpr uint32_t kRtcsPref[] = {
      0x694ca7, 0x695ad6, 0x696c8a, 0x696e91, 0x6999f0, 0x699a2c, 0x699b91,
      0x69b5e7, 0x69b649, 0x69b6a7, 0x69c981, 0x69c9a4, 0x69d4a2, 0x69ec86,
  };
  g_gwants = resolve_sorted(kGwantsPref, std::size(kGwantsPref));
  g_lsaves = resolve_sorted(kLSavesPref, std::size(kLSavesPref));
  g_rtcs = resolve_sorted(kRtcsPref, std::size(kRtcsPref));
  g_leveltrans_ret = runtime_of_pref(0x6c51c1);
  g_api->register_c("gmp_bind", &gmp_bind);
  g_api->register_c("rtc_cap36", &rtc_cap36);
  g_api->register_c("rtc_cap38", &rtc_cap38);
  g_api->register_c("rtc_cap6380", &rtc_cap6380);
  g_api->register_c("rtc_capinside", &rtc_capinside);
  g_api->register_c("rtc_start_latch", &rtc_start_latch);
  g_api->register_c("rtc_end_head", &rtc_end_head);
  g_api->register_c("rtc_end_ret", &rtc_end_ret);
  g_api->register_c("cam_clear_unsetup", &cam_clear_unsetup);
}

} // namespace

extern "C" WMTK_MOD_EXPORT void wmtk_dll_register(const WmtkApi *api) {
  if (api == nullptr || api->version != WMTK_MOD_ABI_VERSION ||
      api->size < sizeof(WmtkApi))
    return;
  g_api = api;
  init_runtime();
  register_handlers();
}
