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
#include <cmath>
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

// Per-template panel attribution block (state_block("p2owner", 1024))
constexpr size_t kOwnerBlockSize = 1024;
constexpr int kOwnerSlots = 32;
constexpr int kOwnerEntrySize = 16;
constexpr int kOwnerTpl = 0;
constexpr int kOwnerVol = 4;
constexpr int kOwnerOwner = 8;
constexpr int kOwnerSaved = 9;
constexpr int kOwnerActive = 10;
constexpr int kOwnerSeq = 12;

enum class OwnerReg { None, Esi, EsiMinus3dc, EsiMinus54, Ebx, Edi, Tls };

struct GmpRule {
  uintptr_t ra;
  OwnerReg reg;
  bool by_vol;
};

thread_local uint32_t g_tpl_capture = 0;

typedef uint32_t (*GmpFn)(void *, int) WMTK_COOP_THISCALL;
typedef uint32_t (*NbFn)();
typedef uint32_t ResolveHandleImpl(void *, const uint32_t *) WMTK_COOP_THISCALL;
using ResolveHandleFn = ResolveHandleImpl *;
typedef uint32_t (*Slot34Fn)(void *, int) WMTK_COOP_THISCALL;
typedef uint32_t GetCameraNodeImpl(void *) WMTK_COOP_THISCALL;
using GetCameraNodeFn = GetCameraNodeImpl *;
typedef uint32_t DummyGenVisibleImpl(void *, uint32_t, uint32_t,
                                     uint32_t) WMTK_COOP_THISCALL;
using DummyGenVisibleFn = DummyGenVisibleImpl *;

GmpFn g_gmp = nullptr;
NbFn g_nb = nullptr;
ResolveHandleFn g_resolve_handle = nullptr;
GetCameraNodeFn g_get_camera_node = nullptr;
DummyGenVisibleFn g_dummy_visible = nullptr;

std::vector<uintptr_t> g_gwants;
std::vector<uintptr_t> g_lsaves;
std::vector<uintptr_t> g_rtcs;
std::vector<GmpRule> g_gmp_rules;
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

bool read_f32(uintptr_t addr, float &out) {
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

bool write_f32(uintptr_t addr, float value) {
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

uint8_t *owner_block() {
  return static_cast<uint8_t *>(state_block("p2owner", kOwnerBlockSize));
}

bool owner_lookup(uint32_t key, bool by_vol, uint8_t &owner, uint8_t &saved) {
  if (key == 0)
    return false;
  auto *blk = owner_block();
  if (blk == nullptr)
    return false;
  for (int i = 0; i < kOwnerSlots; ++i) {
    uint8_t *e = blk + i * kOwnerEntrySize;
    uint32_t tpl = 0;
    uint32_t vol = 0;
    std::memcpy(&tpl, e + kOwnerTpl, sizeof(tpl));
    std::memcpy(&vol, e + kOwnerVol, sizeof(vol));
    if ((!by_vol && tpl == key) || (by_vol && vol == key)) {
      owner = e[kOwnerOwner];
      saved = e[kOwnerSaved];
      return true;
    }
  }
  return false;
}

uint8_t *owner_entry_by_tpl(uint8_t *blk, uint32_t tpl) {
  if (blk == nullptr || tpl == 0)
    return nullptr;
  for (int i = 0; i < kOwnerSlots; ++i) {
    uint8_t *e = blk + i * kOwnerEntrySize;
    uint32_t t = 0;
    std::memcpy(&t, e + kOwnerTpl, sizeof(t));
    if (t == tpl)
      return e;
  }
  return nullptr;
}

uint8_t *owner_entry_by_vol(uint8_t *blk, uint32_t vol) {
  if (blk == nullptr || vol == 0)
    return nullptr;
  for (int i = 0; i < kOwnerSlots; ++i) {
    uint8_t *e = blk + i * kOwnerEntrySize;
    uint32_t v = 0;
    std::memcpy(&v, e + kOwnerVol, sizeof(v));
    if (v == vol)
      return e;
  }
  return nullptr;
}

void owner_refresh_global(uint8_t *own, uint8_t *panel) {
  if (own == nullptr || panel == nullptr)
    return;
  uint32_t best_seq = 0;
  int best_owner = -1;
  for (int i = 0; i < kOwnerSlots; ++i) {
    uint8_t *e = own + i * kOwnerEntrySize;
    if (e[kOwnerActive] == 0)
      continue;
    uint32_t seq = 0;
    std::memcpy(&seq, e + kOwnerSeq, sizeof(seq));
    if (best_owner < 0 || seq > best_seq) {
      best_seq = seq;
      best_owner = e[kOwnerOwner];
    }
  }
  if (best_owner >= 0) {
    panel[kPanelWant] = static_cast<uint8_t>(clamp3(best_owner));
    panel[kPanelActive] = 1;
  } else {
    panel[kPanelWant] = 0;
    panel[kPanelActive] = 0;
  }
}

int p2_tpl_capture(WmtkHookCtx *ctx) {
  g_tpl_capture = ctx->ecx;
  return WMTK_ACT_PASS;
}

int gmp_bind(WmtkHookCtx *ctx) {
  const uintptr_t ra = ctx->return_addr;
  if (in_set(g_gwants, ra) || in_set(g_lsaves, ra)) {
    const auto *panel =
        static_cast<const uint8_t *>(g_api->state_block("p2panel", 64));
    const bool is_saved = in_set(g_lsaves, ra);
    uint8_t v = panel != nullptr
                    ? (is_saved ? panel[kPanelSaved] : panel[kPanelWant])
                    : 0;
    uint32_t key = 0;
    bool by_vol = false;
    for (const auto &rule : g_gmp_rules) {
      if (rule.ra != ra)
        continue;
      by_vol = rule.by_vol;
      switch (rule.reg) {
      case OwnerReg::Esi:
        key = ctx->esi;
        break;
      case OwnerReg::EsiMinus3dc:
        key = ctx->esi - 0x3dc;
        break;
      case OwnerReg::EsiMinus54:
        key = ctx->esi - 0x54;
        break;
      case OwnerReg::Ebx:
        key = ctx->ebx;
        break;
      case OwnerReg::Edi:
        key = ctx->edi;
        break;
      case OwnerReg::Tls:
        key = g_tpl_capture;
        break;
      default:
        key = 0;
        break;
      }
      break;
    }
    uint8_t owner = 0;
    uint8_t saved = 0;
    if (key != 0 && owner_lookup(key, by_vol, owner, saved))
      v = is_saved ? saved : owner;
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
// ctr2 locked3 armed4 site5). slot36's vol+0x70 gate guards only the
// original preload body; capture must record every player entry (second
// player entering an already-fired volume still supplies attribution).
int rtc_capture_impl(WmtkHookCtx *ctx, int kind, int site_id) {
  auto *blk = state_block("rtc", 256);
  if (blk == nullptr)
    return WMTK_ACT_PASS;
  const uint32_t handle_ptr = wmtk_ctx_arg(ctx, 0);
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

// dummygen: DummyGenerator_G::vfunc_13 (0x749e70) builds enemy
// generator visibility data from cameraAgentHandles[0] only. Hook loop
// head 0x749ff6 (mov edx,[edi+0x30]; mov esi,[edx+ebp*4]) and, when
// camera 0 cannot see the generator, try the remaining player cameras.
// On any hit write that camera's {Camera_Z*, dir} into vfunc_13 frame
// locals esp+0x28..0x34; the original sub_74a470 call then accepts it
struct CamVisData {
  uint32_t cam;
  float dir[3];
};

bool cam_vis_for_slot(void *lvl, uint32_t world, int idx, CamVisData &out) {
  uint32_t cam_array = 0;
  if (!read_u32(static_cast<uintptr_t>(world) + 0x118, cam_array) ||
      cam_array == 0)
    return false;
  const uint32_t agent =
      resolve_handle(lvl, as_handle_ptr(cam_array + idx * 4));
  if (agent == 0)
    return false;
  uint32_t vt = 0;
  if (!read_u32(agent, vt) || vt != runtime_of_pref(0x7b3874))
    return false;
  uint32_t fn = 0;
  if (!read_u32(vt + 0x88, fn) || fn != runtime_of_pref(0x401210))
    return false;
  const uint32_t cam = resolve_handle(lvl, as_handle_ptr(agent + 0x60));
  if (cam == 0 || g_get_camera_node == nullptr)
    return false;
  const uint32_t node_cell =
      g_get_camera_node(reinterpret_cast<void *>(static_cast<uintptr_t>(cam)));
  if (node_cell == 0)
    return false;
  const uint32_t node = resolve_handle(lvl, as_handle_ptr(node_cell));
  if (node == 0)
    return false;
  uint32_t comp = 0;
  if (!read_u32(node + 0x130, comp) || comp == 0)
    return false;
  float tx, ty, tz, px, py, pz;
  if (!read_f32(comp + 0x574, tx) || !read_f32(comp + 0x578, ty) ||
      !read_f32(comp + 0x57c, tz) || !read_f32(comp + 0x580, px) ||
      !read_f32(comp + 0x584, py) || !read_f32(comp + 0x588, pz))
    return false;
  float dx = tx - px;
  float dy = ty - py;
  float dz = tz - pz;
  const float len = std::sqrt(dx * dx + dy * dy + dz * dz);
  if (len > 0.0f) {
    const float inv = 1.0f / len;
    dx *= inv;
    dy *= inv;
    dz *= inv;
  }
  out.cam = comp;
  out.dir[0] = dx;
  out.dir[1] = dy;
  out.dir[2] = dz;
  return true;
}

int dummygen_vis(WmtkHookCtx *ctx) {
  uint32_t gens = 0;
  if (!read_u32(static_cast<uintptr_t>(ctx->edi) + 0x30, gens))
    return WMTK_ACT_PASS;
  ctx->edx = gens;
  uint32_t gen = 0;
  if (!read_u32(static_cast<uintptr_t>(gens) + ctx->ebp * 4, gen)) {
    ctx->esi = 0;
    return WMTK_ACT_PASS;
  }
  ctx->esi = gen;
  if (gen == 0)
    return WMTK_ACT_PASS;
  void *lvl = global_object("level");
  if (lvl == nullptr || g_resolve_handle == nullptr ||
      g_dummy_visible == nullptr)
    return WMTK_ACT_PASS;
  const uint32_t dg = ctx->edi;
  const uint32_t world = resolve_handle(lvl, as_handle_ptr(dg + 0x28));
  if (world == 0)
    return WMTK_ACT_PASS;
  uint32_t count = 0;
  if (!read_u32(static_cast<uintptr_t>(world) + 0x164, count) || count < 2)
    return WMTK_ACT_PASS;
  if (count > 4)
    count = 4;
  uint32_t state = 0;
  if (!read_u32(static_cast<uintptr_t>(gen) + 0x3c, state))
    return WMTK_ACT_PASS;
  uint32_t pos = 0;
  if (state == 1) {
    pos = gen + 0x8;
  } else if (state == 2) {
    const uint32_t v1 = resolve_handle(lvl, as_handle_ptr(gen + 0x34));
    if (v1 == 0)
      return WMTK_ACT_PASS;
    const uint32_t v2 = resolve_handle(lvl, as_handle_ptr(v1 + 0x54));
    if (v2 == 0)
      return WMTK_ACT_PASS;
    uint32_t node = 0;
    if (!read_u32(static_cast<uintptr_t>(v2) + 0x78, node) || node == 0)
      return WMTK_ACT_PASS;
    pos = node + 0x30;
  } else {
    return WMTK_ACT_PASS;
  }
  const uint32_t frame = ctx->orig_esp;
  const uint32_t shelf = frame + 0x28;
  float dummy_out = 0.0f;
  const uint32_t out_ptr =
      static_cast<uint32_t>(reinterpret_cast<uintptr_t>(&dummy_out));
  if ((g_dummy_visible(reinterpret_cast<void *>(static_cast<uintptr_t>(gen)),
                       pos, shelf, out_ptr) &
       0xff) != 0)
    return WMTK_ACT_PASS;
  for (uint32_t i = 1; i < count; ++i) {
    CamVisData cd{};
    if (!cam_vis_for_slot(lvl, world, static_cast<int>(i), cd))
      continue;
    const uint32_t data_ptr =
        static_cast<uint32_t>(reinterpret_cast<uintptr_t>(&cd));
    if ((g_dummy_visible(reinterpret_cast<void *>(static_cast<uintptr_t>(gen)),
                         pos, data_ptr, out_ptr) &
         0xff) == 0)
      continue;
    write_u32(frame + 0x28, cd.cam);
    write_f32(frame + 0x2c, cd.dir[0]);
    write_f32(frame + 0x30, cd.dir[1]);
    write_f32(frame + 0x34, cd.dir[2]);
    break;
  }
  return WMTK_ACT_PASS;
}

int cam_clear_unsetup(WmtkHookCtx *ctx) {
  auto *panel = state_block("p2panel", 64);
  if (panel == nullptr)
    return WMTK_ACT_PASS;
  auto *own = owner_block();
  if (own == nullptr)
    return WMTK_ACT_PASS;
  uint8_t *entry = owner_entry_by_tpl(own, ctx->ecx);
  if (entry == nullptr) {
    uint32_t vol = 0;
    if (read_u32(static_cast<uintptr_t>(ctx->ecx) + 0x1c, vol))
      entry = owner_entry_by_vol(own, vol);
  }
  if (entry == nullptr || entry[kOwnerActive] == 0)
    return WMTK_ACT_PASS;
  entry[kOwnerActive] = 0;
  if (g_nb != nullptr && g_nb() >= 2) {
    const uint32_t want = clamp3(entry[kOwnerOwner]);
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
  }
  owner_refresh_global(own, panel);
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
  g_get_camera_node =
      reinterpret_cast<GetCameraNodeFn>(runtime_of_pref(0x40ae90));
  g_dummy_visible =
      reinterpret_cast<DummyGenVisibleFn>(runtime_of_pref(0x74a470));
  if (g_exe_base == 0 || g_gmp == nullptr || g_nb == nullptr ||
      g_resolve_handle == nullptr || g_get_camera_node == nullptr ||
      g_dummy_visible == nullptr)
    log_warn(
        "wmtk.coop: failed to resolve core addresses (base=0x%X gmp=0x%X "
        "nb=0x%X getptr=0x%X camnode=0x%X dgvis=0x%X)",
        static_cast<unsigned>(g_exe_base),
        static_cast<unsigned>(reinterpret_cast<uintptr_t>(g_gmp)),
        static_cast<unsigned>(reinterpret_cast<uintptr_t>(g_nb)),
        static_cast<unsigned>(reinterpret_cast<uintptr_t>(g_resolve_handle)),
        static_cast<unsigned>(reinterpret_cast<uintptr_t>(g_get_camera_node)),
        static_cast<unsigned>(reinterpret_cast<uintptr_t>(g_dummy_visible)));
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
  g_gmp_rules.clear();
  auto add_rule = [](uint32_t pref, OwnerReg reg, bool by_vol = false) {
    g_gmp_rules.push_back({runtime_of_pref(pref), reg, by_vol});
  };
  add_rule(0x6d6aa1, OwnerReg::Esi);
  add_rule(0x6d9a16, OwnerReg::Esi);
  add_rule(0x6d9a8b, OwnerReg::EsiMinus54, true);
  add_rule(0x6e3628, OwnerReg::Tls);
  add_rule(0x6e38d0, OwnerReg::Esi);
  add_rule(0x6e3a65, OwnerReg::Ebx);
  add_rule(0x6e3aef, OwnerReg::Tls);
  add_rule(0x6e3b05, OwnerReg::Tls);
  add_rule(0x6e3b3f, OwnerReg::Tls);
  add_rule(0x6e7db0, OwnerReg::EsiMinus3dc);
  add_rule(0x6eb4e1, OwnerReg::Esi);
  add_rule(0x6ebf62, OwnerReg::Ebx);
  add_rule(0x6ec021, OwnerReg::Edi);
  add_rule(0x6ec8c1, OwnerReg::Esi);
  add_rule(0x6ed347, OwnerReg::Esi);
  add_rule(0x6ed996, OwnerReg::Edi);
  add_rule(0x6f08c7, OwnerReg::Esi);
  add_rule(0x6f1a07, OwnerReg::Esi);
  add_rule(0x6f1a7e, OwnerReg::Tls);
  add_rule(0x6fee23, OwnerReg::Esi);
  add_rule(0x7003a4, OwnerReg::Esi);
  add_rule(0x700c07, OwnerReg::Esi);
  g_leveltrans_ret = runtime_of_pref(0x6c51c1);
  g_api->register_c("gmp_bind", &gmp_bind);
  g_api->register_c("p2_tpl_capture", &p2_tpl_capture);
  g_api->register_c("rtc_cap36", &rtc_cap36);
  g_api->register_c("rtc_cap38", &rtc_cap38);
  g_api->register_c("rtc_cap6380", &rtc_cap6380);
  g_api->register_c("rtc_capinside", &rtc_capinside);
  g_api->register_c("rtc_start_latch", &rtc_start_latch);
  g_api->register_c("rtc_end_head", &rtc_end_head);
  g_api->register_c("rtc_end_ret", &rtc_end_ret);
  g_api->register_c("cam_clear_unsetup", &cam_clear_unsetup);
  g_api->register_c("dummygen_vis", &dummygen_vis);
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
