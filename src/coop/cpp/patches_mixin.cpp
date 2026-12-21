// patches_mixin.cpp - C handlers for mixin.inject_c calls in patches.lua
// Built as mods/coop/coop.dll; loaded before init.lua via _META.dlls.
// gmp_bind rewrites GetMainPlayer slot by caller return address for
// p2panels/leveltransition/rtctransition; other handlers cover RTC
// capture/latch, panel camera cleanup and enemy visibility.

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
uintptr_t g_camera_slot34 = 0;
constexpr uintptr_t kPreferredBase = 0x400000;

// RTC state block offsets (state_block("rtc", 256), shared with patches.lua)
constexpr int kRtcIdx = 0;
constexpr int kRtcValid = 1;
constexpr int kRtcLocked = 3;
constexpr int kRtcRecDone = 75;
constexpr int kRtcPendIdx = 200;
constexpr int kRtcPendValid = 201;
constexpr int kRtcScriptedPtr = 204;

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

// Charm music state (state_block("charm", 64))
constexpr size_t kCharmBlockSize = 64;
struct CharmState {
  uint32_t world;
  uint8_t owner_p1;
  uint8_t participating[4];
  uint8_t shown[4];
  uint8_t pad[3];
  uint32_t seq_next;
  uint32_t slot_seq[4];
  uint32_t slot_agent[4];
};
static_assert(sizeof(CharmState) == 52, "charm state size mismatch");

// Enemy target cache (state_block("enemytgt", 10240))
constexpr size_t kEnemyTgtBlockSize = 10240;
constexpr int kEnemyTgtSlots = 256;
constexpr int kEnemyTgtStride = 40;
constexpr int kEnemyCtxMax = 16;

struct EnemyTargetEntry {
  uint32_t agent;
  uint32_t pawn;
  uint32_t slot;
  uint32_t seq;
  float pos[3];
  float score;
  uint32_t reserved0;
  uint32_t reserved1;
};

static_assert(sizeof(EnemyTargetEntry) == kEnemyTgtStride,
              "enemy target entry size mismatch");

enum class OwnerReg { None, Esi, EsiMinus3dc, EsiMinus54, Ebx, Edi, Tls };

struct GmpRule {
  uintptr_t ra;
  OwnerReg reg;
  bool by_vol;
};

thread_local uint32_t g_tpl_capture = 0;
thread_local uint32_t g_enemy_stack[kEnemyCtxMax] = {};
thread_local int g_enemy_depth = 0;
thread_local bool g_enemy_selecting = false;

typedef uint32_t (*GmpFn)(void *, int) WMTK_COOP_THISCALL;
typedef uint32_t (*NbFn)();
typedef uint32_t (*IsDeadFn)(void *, int) WMTK_COOP_THISCALL;
typedef void (*FacingFn)(void *, float *) WMTK_COOP_THISCALL;
typedef void (*FastPtrsFn)(void *) WMTK_COOP_THISCALL;
typedef uint32_t ResolveHandleImpl(void *, const uint32_t *) WMTK_COOP_THISCALL;
using ResolveHandleFn = ResolveHandleImpl *;
typedef uint32_t (*Slot34Fn)(void *, int) WMTK_COOP_THISCALL;
typedef uint32_t GetCameraNodeImpl(void *) WMTK_COOP_THISCALL;
using GetCameraNodeFn = GetCameraNodeImpl *;
typedef uint32_t DummyGenVisibleImpl(void *, uint32_t, uint32_t,
                                     uint32_t) WMTK_COOP_THISCALL;
using DummyGenVisibleFn = DummyGenVisibleImpl *;
typedef uint32_t (*MusicGetFn)(void *) WMTK_COOP_THISCALL;
typedef uint32_t (*IsMusicActiveFn)(void *) WMTK_COOP_THISCALL;
typedef uint32_t (*GetMusicIdFn)(void *, int) WMTK_COOP_THISCALL;
typedef void (*DialogWindowFn)(void *) WMTK_COOP_THISCALL;
typedef void *(*MapItemCtorFn)(void *, const float *, uint32_t,
                               uint32_t)WMTK_COOP_THISCALL;
typedef void (*MapItemVecFn)(void *, const float *) WMTK_COOP_THISCALL;
typedef void (*MapDrawFn)(void *, void *, uint32_t,
                          uint32_t) WMTK_COOP_THISCALL;

GmpFn g_gmp = nullptr;
NbFn g_nb = nullptr;
IsDeadFn g_is_dead = nullptr;
FacingFn g_facing = nullptr;
FastPtrsFn g_fastptr = nullptr;
ResolveHandleFn g_resolve_handle = nullptr;
GetCameraNodeFn g_get_camera_node = nullptr;
DummyGenVisibleFn g_dummy_visible = nullptr;
GetMusicIdFn g_get_music_id = nullptr;
IsMusicActiveFn g_is_music_active = nullptr;
DialogWindowFn g_show_window = nullptr;
DialogWindowFn g_hide_window = nullptr;
MapItemCtorFn g_map_item_ctor = nullptr;
MapItemVecFn g_map_item_setvec = nullptr;
MapDrawFn g_map_draw = nullptr;

std::vector<uintptr_t> g_gwants;
std::vector<uintptr_t> g_lsaves;
std::vector<uintptr_t> g_rtcs;
std::vector<uintptr_t> g_enemy_gmp;
std::vector<GmpRule> g_gmp_rules;
uintptr_t g_leveltrans_ret = 0;
uint32_t g_enemy_seq = 0;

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

// Owner table access + panel global owner refresh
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

// --- enemy target selection
EnemyTargetEntry *enemy_tgt_block() {
  return reinterpret_cast<EnemyTargetEntry *>(
      state_block("enemytgt", kEnemyTgtBlockSize));
}

EnemyTargetEntry *enemy_tgt_find(uint32_t agent, bool create) {
  auto *blk = enemy_tgt_block();
  if (blk == nullptr || agent == 0)
    return nullptr;
  EnemyTargetEntry *empty = nullptr;
  EnemyTargetEntry *oldest = nullptr;
  for (int i = 0; i < kEnemyTgtSlots; ++i) {
    EnemyTargetEntry *e = blk + i;
    if (e->agent == agent)
      return e;
    if (e->agent == 0 && empty == nullptr)
      empty = e;
    if (oldest == nullptr || e->seq < oldest->seq)
      oldest = e;
  }
  if (!create)
    return nullptr;
  EnemyTargetEntry *e = empty != nullptr ? empty : oldest;
  if (e == nullptr)
    return nullptr;
  std::memset(e, 0, sizeof(*e));
  e->agent = agent;
  e->slot = 0xffffffffu;
  return e;
}

bool enemy_player_pos(uint32_t mid, float out[3]) {
  if (mid == 0 || g_resolve_handle == nullptr)
    return false;
  void *hm = global_object("level");
  if (hm == nullptr)
    return false;
  uint32_t entity = 0;
  if (!read_u32(mid + 0x88, entity) || entity == 0) {
    entity = resolve_handle(hm, as_handle_ptr(mid + 0x54));
    if (entity == 0)
      return false;
  }
  uint32_t node = 0;
  if (!read_u32(entity + 0x78, node) || node == 0)
    return false;
  return read_f32(node + 0x30, out[0]) && read_f32(node + 0x34, out[1]) &&
         read_f32(node + 0x38, out[2]);
}

bool enemy_agent_pos(uint32_t agent, float out[3]) {
  uint32_t wrapper = 0;
  if (!read_u32(agent + 0x4a8, wrapper) || wrapper == 0) {
    if (g_fastptr != nullptr)
      g_fastptr(reinterpret_cast<void *>(static_cast<uintptr_t>(agent)));
    if (!read_u32(agent + 0x4a8, wrapper) || wrapper == 0)
      return read_f32(agent + 0x9e8, out[0]) &&
             read_f32(agent + 0x9ec, out[1]) && read_f32(agent + 0x9f0, out[2]);
  }
  uint32_t node = 0;
  if (!read_u32(wrapper + 0x78, node) || node == 0)
    return read_f32(agent + 0x9e8, out[0]) && read_f32(agent + 0x9ec, out[1]) &&
           read_f32(agent + 0x9f0, out[2]);
  return read_f32(node + 0x30, out[0]) && read_f32(node + 0x34, out[1]) &&
         read_f32(node + 0x38, out[2]);
}

bool enemy_rtc_slot(int slot) {
  auto *rtc = state_block("rtc", 256);
  return rtc != nullptr && rtc[kRtcValid] != 0 && rtc[kRtcLocked] != 0 &&
         rtc[kRtcIdx] == slot;
}

bool enemy_player_valid(int slot, uint32_t &mid, float pos[3]) {
  if (g_gmp == nullptr || g_is_dead == nullptr || slot < 0 || slot > 3)
    return false;
  if (enemy_rtc_slot(slot))
    return false;
  void *gd = global_object("game_data");
  if (gd == nullptr)
    return false;
  mid = g_gmp(gd, slot);
  if (mid == 0)
    return false;
  uint32_t gate = 0;
  if (!read_u32(mid + 0x118, gate) || gate != 0)
    return false;
  if ((g_is_dead(gd, slot) & 0xff) != 0)
    return false;
  return enemy_player_pos(mid, pos);
}

int enemy_select_target(uint32_t agent, float out_pos[3]) {
  EnemyTargetEntry *entry = enemy_tgt_find(agent, true);
  if (entry == nullptr)
    return -1;
  if (g_nb == nullptr || g_nb() < 2) {
    entry->slot = 0xffffffffu;
    return -1;
  }
  if (g_enemy_selecting)
    return entry->slot <= 3 ? static_cast<int>(entry->slot) : -1;
  g_enemy_selecting = true;
  struct SelectGuard {
    bool &flag;
    ~SelectGuard() { flag = false; }
  } guard{g_enemy_selecting};

  float epos[3] = {};
  if (!enemy_agent_pos(agent, epos)) {
    entry->slot = 0xffffffffu;
    return -1;
  }
  float face[3] = {0.0f, 0.0f, 0.0f};
  if (g_facing != nullptr)
    g_facing(reinterpret_cast<void *>(static_cast<uintptr_t>(agent)), face);
  float flen =
      std::sqrt(face[0] * face[0] + face[1] * face[1] + face[2] * face[2]);
  if (flen > 1e-6f) {
    face[0] /= flen;
    face[1] /= flen;
    face[2] /= flen;
  } else {
    flen = 0.0f;
  }

  struct Cand {
    int slot;
    float pos[3];
    float score;
  };
  Cand cands[4];
  int count = 0;
  int nb = static_cast<int>(g_nb());
  if (nb > 4)
    nb = 4;
  for (int slot = 0; slot < nb; ++slot) {
    uint32_t mid = 0;
    float ppos[3] = {};
    if (!enemy_player_valid(slot, mid, ppos))
      continue;
    float dx = ppos[0] - epos[0];
    float dy = ppos[1] - epos[1];
    float dz = ppos[2] - epos[2];
    float dist = std::sqrt(dx * dx + dy * dy + dz * dz);
    if (dist < 1e-4f)
      dist = 1e-4f;
    float front = flen > 0.0f
                      ? (dx * face[0] + dy * face[1] + dz * face[2]) / dist
                      : 0.0f;
    if (front < 0.0f)
      front = 0.0f;
    if (front > 1.0f)
      front = 1.0f;
    cands[count].slot = slot;
    cands[count].pos[0] = ppos[0];
    cands[count].pos[1] = ppos[1];
    cands[count].pos[2] = ppos[2];
    cands[count].score = dist * (1.25f - 0.45f * front);
    ++count;
  }
  if (count == 0) {
    entry->slot = 0xffffffffu;
    entry->seq = ++g_enemy_seq;
    return -1;
  }
  int best = 0;
  for (int i = 1; i < count; ++i)
    if (cands[i].score < cands[best].score)
      best = i;
  int chosen = best;
  if (entry->slot <= 3) {
    for (int i = 0; i < count; ++i) {
      if (static_cast<uint32_t>(cands[i].slot) == entry->slot) {
        if (cands[i].score <= cands[best].score * 1.25f + 0.5f)
          chosen = i;
        break;
      }
    }
  }
  uint32_t pawn = 0;
  read_u32(agent + 0x4a4, pawn);
  entry->pawn = pawn;
  entry->slot = static_cast<uint32_t>(cands[chosen].slot);
  entry->pos[0] = cands[chosen].pos[0];
  entry->pos[1] = cands[chosen].pos[1];
  entry->pos[2] = cands[chosen].pos[2];
  entry->score = cands[chosen].score;
  entry->seq = ++g_enemy_seq;
  if (out_pos != nullptr) {
    out_pos[0] = entry->pos[0];
    out_pos[1] = entry->pos[1];
    out_pos[2] = entry->pos[2];
  }
  return cands[chosen].slot;
}

int enemy_get_slot(uint32_t agent) {
  if (agent == 0 || g_nb == nullptr || g_nb() < 2)
    return -1;
  float pos[3] = {};
  return enemy_select_target(agent, pos);
}

int enemy_ctx_enter(WmtkHookCtx *ctx) {
  uint32_t agent = 0;
  uint32_t thisp = ctx->ecx;
  if (thisp >= 0x10000 && g_nb != nullptr && g_nb() >= 2) {
    uint32_t pawn = 0;
    uint32_t flags = 0;
    if (read_u32(thisp + 0x4a4, pawn) && pawn != 0 &&
        read_u32(pawn + 0x5c, flags) && (flags & 0x200) != 0)
      agent = thisp;
  }
  if (g_enemy_depth < kEnemyCtxMax)
    g_enemy_stack[g_enemy_depth] = agent;
  ++g_enemy_depth;
  return WMTK_ACT_PASS;
}

// State object (ecx) +0x1c holds the owner move agent; used around
// CS_Class_ELEC::MessageEvent, which runs from Enemies_G message dispatch
// outside the normal update hooks
int enemy_state_ctx_enter(WmtkHookCtx *ctx) {
  uint32_t agent = 0;
  uint32_t state = ctx->ecx;
  if (state >= 0x10000 && g_nb != nullptr && g_nb() >= 2) {
    uint32_t cand = 0;
    uint32_t pawn = 0;
    uint32_t flags = 0;
    if (read_u32(state + 0x1c, cand) && cand != 0 &&
        read_u32(cand + 0x4a4, pawn) && pawn != 0 &&
        read_u32(pawn + 0x5c, flags) && (flags & 0x200) != 0)
      agent = cand;
  }
  if (g_enemy_depth < kEnemyCtxMax)
    g_enemy_stack[g_enemy_depth] = agent;
  ++g_enemy_depth;
  return WMTK_ACT_PASS;
}

uint32_t enemy_top_agent() {
  if (g_enemy_depth <= 0)
    return 0;
  int idx = g_enemy_depth - 1;
  if (idx >= kEnemyCtxMax)
    idx = kEnemyCtxMax - 1;
  return g_enemy_stack[idx];
}

int enemy_ctx_leave(WmtkHookCtx *ctx) {
  (void)ctx;
  if (g_enemy_depth > 0)
    --g_enemy_depth;
  return WMTK_ACT_PASS;
}

int enemy_target_ptr(WmtkHookCtx *ctx, uint32_t jump_pref) {
  const uint32_t world = ctx->eax;
  // redirect=true consumes the stolen add eax,0x11c: always replicate on pass
  ctx->eax = world + 0x11c;
  if (g_nb == nullptr || g_nb() < 2)
    return WMTK_ACT_PASS;
  const uint32_t enemy = enemy_top_agent();
  if (enemy == 0)
    return WMTK_ACT_PASS;
  const int slot = enemy_get_slot(enemy);
  if (slot <= 0 || slot > 3)
    return WMTK_ACT_PASS;
  uint32_t array = 0;
  if (world == 0 || !read_u32(world + 0x120, array) || array == 0)
    return WMTK_ACT_PASS;
  ctx->eax = array + static_cast<uint32_t>(slot) * 4;
  ctx->action = WMTK_ACT_JUMP;
  ctx->jump_target = static_cast<uint32_t>(runtime_of_pref(jump_pref));
  return WMTK_ACT_PASS;
}

int enemy_target_ptr_626340(WmtkHookCtx *ctx) {
  return enemy_target_ptr(ctx, 0x626377);
}

int enemy_target_ptr_6263e0(WmtkHookCtx *ctx) {
  return enemy_target_ptr(ctx, 0x626479);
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
  if (in_set(g_enemy_gmp, ra)) {
    if (g_nb == nullptr || g_nb() < 2)
      return WMTK_ACT_PASS;
    uint32_t agent = enemy_top_agent();
    if (agent == 0)
      return WMTK_ACT_PASS;
    const int slot = enemy_get_slot(agent);
    if (slot >= 0 && slot <= 3)
      wmtk_ctx_set_arg(ctx, 0, static_cast<uint32_t>(slot));
    return WMTK_ACT_PASS;
  }
  return WMTK_ACT_PASS;
}

// RTC capture entry hooks fire on the volume thread, so they only touch
// the state block. Every player entry captures a pending slot for Start.
int rtc_capture(WmtkHookCtx *ctx) {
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
  return WMTK_ACT_PASS;
}

// RTC Start latch: C handler because Start may run inside a Lua coroutine
int rtc_start_latch(WmtkHookCtx *ctx) {
  auto *blk = state_block("rtc", 256);
  if (blk == nullptr)
    return WMTK_ACT_PASS;
  blk[kRtcLocked] = 1;
  blk[kRtcRecDone] = 0;
  if (blk[kRtcPendValid] != 0 && blk[kRtcPendIdx] <= 3) {
    blk[kRtcIdx] = blk[kRtcPendIdx];
    blk[kRtcValid] = 1;
  } else {
    blk[kRtcValid] = 0;
  }
  blk[kRtcPendIdx] = 0;
  blk[kRtcPendValid] = 0;
  // stash RtcScripted_G pointer (agent+0x68 handle) for Lua on_frame
  uint32_t handle = 0;
  uint32_t scripted = 0;
  void *lvl = global_object("level");
  if (lvl != nullptr && g_resolve_handle != nullptr && ctx->ecx != 0 &&
      read_u32(ctx->ecx + 0x68, handle) && handle != 0)
    scripted = resolve_handle(lvl, &handle);
  write_u32(reinterpret_cast<uintptr_t>(blk) + kRtcScriptedPtr, scripted);
  return WMTK_ACT_PASS;
}

// Clear activator camobj fixed state at template end via C handler (unload
// timing makes a Lua callback race teardown order)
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
  if (!read_u32(vt + 0x88, fn) || fn != g_camera_slot34)
    return 0;
  const uint32_t field = reinterpret_cast<Slot34Fn>(static_cast<uintptr_t>(fn))(
      reinterpret_cast<void *>(static_cast<uintptr_t>(user)), -1);
  if (field == 0)
    return 0;
  return resolve_handle(lvl, as_handle_ptr(field));
}

// dummygen: DummyGenerator_G::vfunc_13 builds enemy visibility from camera 0;
// when camera 0 cannot see the generator, try the other player cameras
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
  if (!read_u32(vt + 0x88, fn) || fn != g_camera_slot34)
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

// --- minimap other-player markers
// Native sub_739740 draws only slot 0. Replicate its CItemWallE marker for
// slots 1..nb-1 against the same map wrapper/animation args, then PASS so
// native draws slot 0 too.
struct MapItem {
  uint32_t vtbl;
  float color[4];
  uint32_t tracked;
  float fallback_pos[3];
  uint32_t icon;
  float scale;
  uint32_t flag;
  float facing[3];
  uint32_t pad;
};
static_assert(sizeof(MapItem) == 0x40, "map item size mismatch");

int minimap_other(WmtkHookCtx *ctx) {
  const uint32_t wrapper = ctx->ecx;
  if (wrapper == 0 || g_nb == nullptr || g_gmp == nullptr ||
      g_resolve_handle == nullptr || g_facing == nullptr ||
      g_map_item_ctor == nullptr || g_map_item_setvec == nullptr ||
      g_map_draw == nullptr)
    return WMTK_ACT_PASS;
  const int nb = g_nb();
  if (nb < 2)
    return WMTK_ACT_PASS;
  void *gd = global_object("game_data");
  void *hm = global_object("level");
  if (gd == nullptr || hm == nullptr)
    return WMTK_ACT_PASS;
  const uint32_t arg0 = wmtk_ctx_arg(ctx, 0);
  const uint32_t arg1 = wmtk_ctx_arg(ctx, 1);
  const int count = nb > 4 ? 4 : nb;
  const float white[4] = {1.0f, 1.0f, 1.0f, 1.0f};
  for (int slot = 1; slot < count; ++slot) {
    const uint32_t mid = g_gmp(gd, slot);
    if (mid == 0)
      continue;
    const uint32_t igp = resolve_handle(hm, as_handle_ptr(mid + 0xf8));
    if (igp == 0)
      continue;
    const uint32_t world = resolve_handle(hm, as_handle_ptr(igp + 0x1298));
    if (world == 0)
      continue;
    uint32_t slot_arr = 0;
    if (!read_u32(static_cast<uintptr_t>(world) + 0x128, slot_arr) ||
        slot_arr == 0)
      continue;
    const uint32_t player = resolve_handle(
        hm, as_handle_ptr(slot_arr + static_cast<uint32_t>(slot) * 4));
    if (player == 0)
      continue;
    uint32_t move = 0;
    if (!read_u32(static_cast<uintptr_t>(player) + 0x84, move) || move == 0)
      continue;
    float facing[3] = {0.0f, 0.0f, 0.0f};
    g_facing(reinterpret_cast<void *>(static_cast<uintptr_t>(move)), facing);
    const uint32_t tracked = resolve_handle(hm, as_handle_ptr(player + 0x54));
    if (tracked == 0)
      continue;
    MapItem item{};
    g_map_item_ctor(&item, white, tracked, 0x22);
    g_map_item_setvec(&item, facing);
    g_map_draw(&item, reinterpret_cast<void *>(static_cast<uintptr_t>(wrapper)),
               arg0, arg1);
  }
  return WMTK_ACT_PASS;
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

// --- charm music mode
CharmState *charm_block() {
  return reinterpret_cast<CharmState *>(state_block("charm", kCharmBlockSize));
}

int charm_owner(const CharmState *st) {
  return st->owner_p1 != 0 ? static_cast<int>(st->owner_p1) - 1 : -1;
}

void charm_set_owner(CharmState *st, int slot) {
  st->owner_p1 = slot >= 0 ? static_cast<uint8_t>(slot + 1) : 0;
}

int charm_slot(uint32_t agent) {
  uint32_t pawn = 0;
  uint32_t idx = 0;
  if (!read_u32(static_cast<uintptr_t>(agent) + 0x4a4, pawn) || pawn == 0)
    return -1;
  if (!read_u32(static_cast<uintptr_t>(pawn) + 0x128, idx) || idx > 3)
    return -1;
  return static_cast<int>(idx);
}

CharmState *charm_prepare(uint32_t agent) {
  auto *st = charm_block();
  if (st == nullptr || g_nb == nullptr || g_resolve_handle == nullptr)
    return nullptr;
  void *gd = global_object("game_data");
  void *hm = global_object("level");
  if (gd == nullptr || hm == nullptr)
    return nullptr;
  uint32_t wh = 0;
  if (!read_u32(reinterpret_cast<uintptr_t>(gd) + 0x4d4, wh))
    return nullptr;
  const uint32_t world = resolve_handle(hm, &wh);
  if (st->world != world) {
    std::memset(st, 0, sizeof(*st));
    st->world = world;
  }
  if (world == 0)
    return nullptr;
  if (g_nb() < 2) {
    std::memset(st, 0, sizeof(*st));
    st->world = world;
    return nullptr;
  }
  return st;
}

void charm_bind_agent(CharmState *st, int slot, uint32_t agent) {
  if (st->slot_agent[slot] != 0 && st->slot_agent[slot] != agent) {
    st->participating[slot] = 0;
    st->shown[slot] = 0;
    st->slot_seq[slot] = 0;
    if (charm_owner(st) == slot)
      charm_set_owner(st, -1);
  }
  st->slot_agent[slot] = agent;
}

uint32_t charm_music_get(uint32_t mgr) {
  if (mgr == 0)
    return 0;
  uint32_t vt = 0;
  uint32_t fn = 0;
  if (!read_u32(static_cast<uintptr_t>(mgr), vt) || vt == 0 ||
      !read_u32(static_cast<uintptr_t>(vt) + 0x40, fn) || fn == 0)
    return 0;
  return reinterpret_cast<MusicGetFn>(static_cast<uintptr_t>(fn))(
      reinterpret_cast<void *>(static_cast<uintptr_t>(mgr)));
}

uint32_t charm_dialog12(int slot) {
  if (slot < 0 || slot > 3 || g_gmp == nullptr || g_resolve_handle == nullptr)
    return 0;
  void *gd = global_object("game_data");
  void *hm = global_object("level");
  if (gd == nullptr || hm == nullptr)
    return 0;
  const uint32_t mid = g_gmp(gd, slot);
  if (mid == 0)
    return 0;
  const uint32_t igp = resolve_handle(hm, as_handle_ptr(mid + 0xf8));
  if (igp == 0)
    return 0;
  uint32_t arr = 0;
  uint32_t dlg = 0;
  if (!read_u32(static_cast<uintptr_t>(igp) + 0x9c, arr) || arr == 0 ||
      !read_u32(static_cast<uintptr_t>(arr) + 0x12 * 4, dlg))
    return 0;
  return dlg;
}

void charm_hud_show(CharmState *st, int slot) {
  if (slot < 0 || slot > 3)
    return;
  const uint32_t dlg = charm_dialog12(slot);
  if (dlg != 0 && g_show_window != nullptr)
    g_show_window(reinterpret_cast<void *>(static_cast<uintptr_t>(dlg)));
  st->shown[slot] = 1;
}

void charm_hud_hide(CharmState *st, int slot) {
  if (slot < 0 || slot > 3 || st == nullptr || st->shown[slot] == 0)
    return;
  const uint32_t dlg = charm_dialog12(slot);
  if (dlg != 0 && g_hide_window != nullptr)
    g_hide_window(reinterpret_cast<void *>(static_cast<uintptr_t>(dlg)));
  st->shown[slot] = 0;
}

void charm_bump(CharmState *st, int slot) {
  st->slot_seq[slot] = ++st->seq_next;
}

int charm_enter(WmtkHookCtx *ctx) {
  const uint32_t agent = ctx->esi;
  const uint32_t active = g_is_music_active != nullptr
                              ? (g_is_music_active(reinterpret_cast<void *>(
                                     static_cast<uintptr_t>(agent))) &
                                 0xff)
                              : 0;
  ctx->eax = active;
  const int slot = charm_slot(agent);
  if (slot < 0)
    return WMTK_ACT_PASS;
  auto *st = charm_prepare(agent);
  if (st == nullptr)
    return WMTK_ACT_PASS;
  charm_bind_agent(st, slot, agent);
  if (active == 0) {
    if (charm_music_get(ctx->edi) != 0) {
      const int old = charm_owner(st);
      if (old >= 0 && old != slot && st->shown[old] != 0)
        charm_hud_hide(st, old);
      charm_set_owner(st, slot);
      charm_bump(st, slot);
      st->participating[slot] = 1;
      st->shown[slot] = 1;
    }
    return WMTK_ACT_PASS;
  }
  const int owner = charm_owner(st);
  if (st->participating[slot] != 0) {
    if (owner != slot) {
      write_u8(static_cast<uintptr_t>(agent) + 0xdbc, 1);
      ctx->action = WMTK_ACT_JUMP;
      ctx->jump_target = static_cast<uint32_t>(runtime_of_pref(0x612d0d));
    }
    return WMTK_ACT_PASS;
  }
  if (owner == slot) {
    st->participating[slot] = 1;
    return WMTK_ACT_PASS;
  }
  if (owner >= 0 && st->shown[owner] != 0)
    charm_hud_hide(st, owner);
  charm_set_owner(st, slot);
  charm_bump(st, slot);
  st->participating[slot] = 1;
  st->shown[slot] = 1;
  write_f32(static_cast<uintptr_t>(agent) + 0xdb8, 0.0f);
  ctx->action = WMTK_ACT_JUMP;
  ctx->jump_target = static_cast<uint32_t>(runtime_of_pref(0x612aa4));
  return WMTK_ACT_PASS;
}

int charm_exit(WmtkHookCtx *ctx) {
  const uint32_t agent = ctx->esi;
  const int slot = charm_slot(agent);
  if (slot < 0)
    return WMTK_ACT_PASS;
  auto *st = charm_prepare(agent);
  if (st == nullptr)
    return WMTK_ACT_PASS;
  charm_bind_agent(st, slot, agent);
  st->participating[slot] = 0;
  const int owner = charm_owner(st);
  int other = -1;
  for (int i = 0; i < 4; ++i) {
    if (i == slot || st->participating[i] == 0)
      continue;
    if (other < 0 || st->slot_seq[i] >= st->slot_seq[other])
      other = i;
  }
  if (other >= 0) {
    if (owner == slot) {
      charm_hud_hide(st, slot);
      charm_set_owner(st, other);
      charm_hud_show(st, other);
    } else if (st->shown[slot] != 0) {
      charm_hud_hide(st, slot);
    }
    ctx->action = WMTK_ACT_JUMP;
    ctx->jump_target = static_cast<uint32_t>(runtime_of_pref(0x612d0d));
    return WMTK_ACT_PASS;
  }
  if (owner != slot) {
    if (st->shown[slot] != 0)
      charm_hud_hide(st, slot);
    ctx->action = WMTK_ACT_JUMP;
    ctx->jump_target = static_cast<uint32_t>(runtime_of_pref(0x612d0d));
    return WMTK_ACT_PASS;
  }
  const uint32_t cur = charm_music_get(ctx->edi);
  uint32_t level0 = 0;
  if (g_get_music_id != nullptr)
    level0 = g_get_music_id(
        reinterpret_cast<void *>(static_cast<uintptr_t>(st->world)), 0);
  float timer = 0.0f;
  read_f32(static_cast<uintptr_t>(agent) + 0xdb8, timer);
  const bool restoring = cur != 0 && cur != level0 && timer > 1.5f;
  if (restoring) {
    st->shown[slot] = 0;
    charm_set_owner(st, -1);
  } else if (cur == 0 || cur == level0) {
    charm_hud_hide(st, slot);
    charm_set_owner(st, -1);
  }
  return WMTK_ACT_PASS;
}

void init_runtime() {
  g_exe_base = g_api->exe_base != nullptr
                   ? static_cast<uintptr_t>(g_api->exe_base())
                   : 0;
  g_gmp = reinterpret_cast<GmpFn>(
      g_api->resolve_va("ScriptManager_G::GetMainPlayer"));
  g_nb =
      reinterpret_cast<NbFn>(g_api->resolve_va("ScriptManager_G::GetNbPlayer"));
  g_resolve_handle =
      reinterpret_cast<ResolveHandleFn>(g_api->resolve_va("resolve_handle"));
  g_get_camera_node = reinterpret_cast<GetCameraNodeFn>(
      g_api->resolve_va("CameraEngine_Z::GetCameraNode"));
  g_camera_slot34 = g_api->resolve_va("CameraAgent_G::Init");
  g_dummy_visible =
      reinterpret_cast<DummyGenVisibleFn>(runtime_of_pref(0x74a470));
  g_is_dead = reinterpret_cast<IsDeadFn>(
      g_api->resolve_va("ScriptManager_G::IsPlayerDead"));
  g_facing = reinterpret_cast<FacingFn>(
      g_api->resolve_va("CreaturesMove_G::GetFacingDirection"));
  g_fastptr = reinterpret_cast<FastPtrsFn>(
      g_api->resolve_va("CreaturesMove_G::UpdateFastPtrs"));
  g_get_music_id = reinterpret_cast<GetMusicIdFn>(
      g_api->resolve_va("LevelData_G::GetMusicId"));
  g_is_music_active = reinterpret_cast<IsMusicActiveFn>(
      g_api->resolve_va("PlayerMove_G::IsMusicModeActive"));
  g_show_window = reinterpret_cast<DialogWindowFn>(
      g_api->resolve_va("DialogInGame_G::ShowWindow"));
  g_hide_window = reinterpret_cast<DialogWindowFn>(
      g_api->resolve_va("DialogInGame_G::HideWindow"));
  g_map_item_ctor = reinterpret_cast<MapItemCtorFn>(runtime_of_pref(0x738f50));
  g_map_item_setvec = reinterpret_cast<MapItemVecFn>(runtime_of_pref(0x738f80));
  g_map_draw = reinterpret_cast<MapDrawFn>(runtime_of_pref(0x739530));
  if (g_exe_base == 0 || g_gmp == nullptr || g_nb == nullptr ||
      g_resolve_handle == nullptr || g_get_camera_node == nullptr ||
      g_camera_slot34 == 0 || g_dummy_visible == nullptr ||
      g_get_music_id == nullptr || g_is_music_active == nullptr ||
      g_show_window == nullptr || g_hide_window == nullptr)
    log_warn(
        "wmtk.coop: failed to resolve core addresses (base=0x%X gmp=0x%X "
        "nb=0x%X getptr=0x%X camnode=0x%X slot34=0x%X dgvis=0x%X)",
        static_cast<unsigned>(g_exe_base),
        static_cast<unsigned>(reinterpret_cast<uintptr_t>(g_gmp)),
        static_cast<unsigned>(reinterpret_cast<uintptr_t>(g_nb)),
        static_cast<unsigned>(reinterpret_cast<uintptr_t>(g_resolve_handle)),
        static_cast<unsigned>(reinterpret_cast<uintptr_t>(g_get_camera_node)),
        static_cast<unsigned>(g_camera_slot34),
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
  // call+5 return addresses of GetMainPlayer(0) sites in enemy AI
  static constexpr uint32_t kEnemyGmpPref[] = {
      0x5f770d, 0x5f83d7, 0x5f88ec, 0x5f8b1c, 0x5f926a, 0x5f93c2, 0x5f955a,
      0x616341, 0x61652b, 0x616561, 0x6165a2, 0x616670, 0x6166c7, 0x61762c,
      0x6180cc, 0x61830f, 0x619010, 0x6191a6, 0x61922d, 0x619597, 0x61a079,
      0x61a953, 0x61aaf0, 0x61abf4, 0x61ade4, 0x61af0c, 0x61b5fa, 0x61bab5,
      0x61bc84, 0x61c27b, 0x61c5c7, 0x61cc73, 0x61ce7a, 0x61d0eb, 0x61d448,
      0x61deb8, 0x61e1bd, 0x61f014, 0x61f863, 0x6202f3, 0x620390, 0x6205f8,
      0x620a95, 0x620b82, 0x620c35, 0x6211c9, 0x621269, 0x6213ea, 0x621d4c,
      0x6224cb, 0x622c19, 0x622d38, 0x623c31,
  };
  g_gwants = resolve_sorted(kGwantsPref, std::size(kGwantsPref));
  g_lsaves = resolve_sorted(kLSavesPref, std::size(kLSavesPref));
  g_rtcs = resolve_sorted(kRtcsPref, std::size(kRtcsPref));
  g_enemy_gmp = resolve_sorted(kEnemyGmpPref, std::size(kEnemyGmpPref));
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
  g_api->register_c("rtc_cap36", &rtc_capture);
  g_api->register_c("rtc_cap38", &rtc_capture);
  g_api->register_c("rtc_cap6380", &rtc_capture);
  g_api->register_c("rtc_capinside", &rtc_capture);
  g_api->register_c("rtc_start_latch", &rtc_start_latch);
  g_api->register_c("cam_clear_unsetup", &cam_clear_unsetup);
  g_api->register_c("dummygen_vis", &dummygen_vis);
  g_api->register_c("enemy_ctx_enter", &enemy_ctx_enter);
  g_api->register_c("enemy_ctx_leave", &enemy_ctx_leave);
  g_api->register_c("enemy_state_ctx_enter", &enemy_state_ctx_enter);
  g_api->register_c("enemy_target_ptr_626340", &enemy_target_ptr_626340);
  g_api->register_c("enemy_target_ptr_6263e0", &enemy_target_ptr_6263e0);
  g_api->register_c("charm_enter", &charm_enter);
  g_api->register_c("charm_exit", &charm_exit);
  g_api->register_c("minimap_other", &minimap_other);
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
