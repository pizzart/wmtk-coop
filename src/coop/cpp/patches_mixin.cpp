// patches_mixin.cpp - C handlers for mixin.inject_c calls in patches.lua
// Built as mods/coop/coop.dll; loaded before init.lua via _META.dlls.
// gmp_bind rewrites GetMainPlayer slot by caller return address for
// p2panels/leveltransition/rtctransition; other handlers cover RTC
// capture/latch, panel camera cleanup and enemy visibility.

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX

#include <wmtk/mixin_api.h>
#include <wmtk/mod_api.h>

#if defined(_WIN32)
#include <windows.h>
#endif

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

enum class GmpBindKind : uint8_t { Want, Saved, Rtc, Enemy };

struct GmpBindEntry {
  uintptr_t ra;
  GmpBindKind kind;
  OwnerReg reg;
  bool by_vol;
};

thread_local uint32_t g_tpl_capture = 0;
thread_local uint32_t g_enemy_stack[kEnemyCtxMax] = {};
thread_local int g_enemy_depth = 0;
thread_local int g_enemy_nb_cached = -1;
thread_local bool g_enemy_selecting = false;

typedef uint32_t(WMTK_COOP_THISCALL *GmpFn)(void *, int);
typedef uint32_t (*NbFn)();
typedef uint32_t(WMTK_COOP_THISCALL *IsDeadFn)(void *, int);
typedef void(WMTK_COOP_THISCALL *FacingFn)(void *, float *);
typedef void(WMTK_COOP_THISCALL *FastPtrsFn)(void *);
typedef uint32_t(WMTK_COOP_THISCALL *ResolveHandleFn)(void *, const uint32_t *);
typedef uint32_t(WMTK_COOP_THISCALL *Slot34Fn)(void *, int);
typedef uint32_t(WMTK_COOP_THISCALL *GetCameraNodeFn)(void *);
typedef float(WMTK_COOP_THISCALL *BotRangeFn)(void *, uint32_t);
typedef uint32_t(WMTK_COOP_THISCALL *DummyGenVisibleFn)(void *, uint32_t,
                                                        uint32_t, uint32_t);
typedef uint32_t(WMTK_COOP_THISCALL *MusicGetFn)(void *);
typedef uint32_t(WMTK_COOP_THISCALL *IsMusicActiveFn)(void *);
typedef uint32_t(WMTK_COOP_THISCALL *GetMusicIdFn)(void *, int);
typedef void(WMTK_COOP_THISCALL *DialogWindowFn)(void *);
typedef void *(WMTK_COOP_THISCALL *MapItemCtorFn)(void *, const float *,
                                                  uint32_t, uint32_t);
typedef void(WMTK_COOP_THISCALL *MapItemVecFn)(void *, const float *);
typedef void(WMTK_COOP_THISCALL *MapDrawFn)(void *, void *, uint32_t, uint32_t);

GmpFn g_gmp = nullptr;
NbFn g_nb = nullptr;
IsDeadFn g_is_dead = nullptr;
FacingFn g_facing = nullptr;
FastPtrsFn g_fastptr = nullptr;
ResolveHandleFn g_resolve_handle = nullptr;
GetCameraNodeFn g_get_camera_node = nullptr;
DummyGenVisibleFn g_dummy_visible = nullptr;
BotRangeFn g_bot_range = nullptr;
uint32_t g_command_state_get = 0;
GetMusicIdFn g_get_music_id = nullptr;
IsMusicActiveFn g_is_music_active = nullptr;
DialogWindowFn g_show_window = nullptr;
DialogWindowFn g_hide_window = nullptr;
MapItemCtorFn g_map_item_ctor = nullptr;
MapItemVecFn g_map_item_setvec = nullptr;
MapDrawFn g_map_draw = nullptr;

std::vector<GmpBindEntry> g_gmp_binds; // sorted by ra, one lookup per call
uintptr_t g_leveltrans_ret = 0;
uint32_t g_enemy_seq = 0;

// Player count for MP gates: uses the ctx-enter cached value inside an
// enemy ctx, otherwise calls GetNbPlayer. Coop handlers gate on < 2 so
// the native SP path runs untouched in single-player
int mp_count() {
  if (g_enemy_depth > 0 && g_enemy_nb_cached >= 0)
    return g_enemy_nb_cached;
  return g_nb != nullptr ? static_cast<int>(g_nb()) : 0;
}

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

// State blocks are process-lifetime stable; caching avoids a string-keyed
// map lookup on hot paths (gmp_bind fires on every GetMainPlayer call)
uint8_t *panel_block_ptr() {
  static uint8_t *p = nullptr;
  if (p == nullptr)
    p = state_block("p2panel", 64);
  return p;
}

uint8_t *rtc_block_ptr() {
  static uint8_t *p = nullptr;
  if (p == nullptr)
    p = state_block("rtc", 256);
  return p;
}

bool read_u32(uintptr_t addr, uint32_t &out) {
  return g_api != nullptr && g_api->mem_read != nullptr &&
         g_api->mem_read(addr, &out, sizeof(out)) != 0;
}

bool read_bytes(uintptr_t addr, void *out, size_t size) {
  return g_api != nullptr && g_api->mem_read != nullptr &&
         g_api->mem_read(addr, out, size) != 0;
}

bool write_bytes(uintptr_t addr, const void *data, size_t size) {
  return g_api != nullptr && g_api->mem_write != nullptr &&
         g_api->mem_write(addr, data, size) != 0;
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

// g_scriptManager/gData singletons are process-stable; caching avoids a
// resolve_va name search plus a safe-read syscall per enemy slot check
void *game_data_ptr() {
  static void *p = nullptr;
  if (p == nullptr)
    p = global_object("g_scriptManager");
  return p;
}

void *level_ptr() {
  static void *p = nullptr;
  if (p == nullptr)
    p = global_object("gData");
  return p;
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

int32_t clamp3(uint8_t v) { return v <= 3 ? v : 0; }

// Owner table access + panel global owner refresh
uint8_t *owner_block() {
  static uint8_t *p = nullptr;
  if (p == nullptr)
    p = state_block("p2owner", kOwnerBlockSize);
  return p;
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
  if (mp_count() < 2)
    return WMTK_ACT_PASS;
  g_tpl_capture = ctx->ecx;
  return WMTK_ACT_PASS;
}

// --- enemy target selection
EnemyTargetEntry *enemy_tgt_block() {
  return reinterpret_cast<EnemyTargetEntry *>(
      state_block("enemytgt", kEnemyTgtBlockSize));
}

EnemyTargetEntry *enemy_tgt_find(uint32_t agent, bool create) {
  // Same-agent lookups repeat back-to-back (selection per GMP override);
  // memoize the last hit, validated against the entry agent field so
  // eviction/reuse of the slot falls back to the full scan
  static thread_local EnemyTargetEntry *memo_entry = nullptr;
  static thread_local uint32_t memo_agent = 0;
  if (agent == memo_agent && memo_entry != nullptr &&
      memo_entry->agent == agent)
    return memo_entry;
  auto *blk = enemy_tgt_block();
  if (blk == nullptr || agent == 0)
    return nullptr;
  EnemyTargetEntry *empty = nullptr;
  EnemyTargetEntry *oldest = nullptr;
  EnemyTargetEntry *found = nullptr;
  for (int i = 0; i < kEnemyTgtSlots; ++i) {
    EnemyTargetEntry *e = blk + i;
    if (e->agent == agent) {
      found = e;
      break;
    }
    if (e->agent == 0 && empty == nullptr)
      empty = e;
    if (oldest == nullptr || e->seq < oldest->seq)
      oldest = e;
  }
  if (found == nullptr && create) {
    found = empty != nullptr ? empty : oldest;
    if (found != nullptr) {
      std::memset(found, 0, sizeof(*found));
      found->agent = agent;
      found->slot = 0xffffffffu;
    }
  }
  if (found != nullptr) {
    memo_entry = found;
    memo_agent = agent;
  }
  return found;
}

bool enemy_player_pos(uint32_t mid, float out[3]) {
  if (mid == 0 || g_resolve_handle == nullptr)
    return false;
  void *hm = level_ptr();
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
  return read_bytes(node + 0x30, out, 3 * sizeof(float));
}

bool enemy_agent_pos(uint32_t agent, float out[3]) {
  uint32_t wrapper = 0;
  if (!read_u32(agent + 0x4a8, wrapper) || wrapper == 0) {
    if (g_fastptr != nullptr)
      g_fastptr(reinterpret_cast<void *>(static_cast<uintptr_t>(agent)));
    if (!read_u32(agent + 0x4a8, wrapper) || wrapper == 0)
      return read_bytes(agent + 0x9e8, out, 3 * sizeof(float));
  }
  uint32_t node = 0;
  if (!read_u32(wrapper + 0x78, node) || node == 0)
    return read_bytes(agent + 0x9e8, out, 3 * sizeof(float));
  return read_bytes(node + 0x30, out, 3 * sizeof(float));
}

bool enemy_player_valid(int slot, uint32_t &mid, float pos[3]) {
  if (g_gmp == nullptr || g_is_dead == nullptr || slot < 0 || slot > 3)
    return false;
  void *gd = game_data_ptr();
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

// Player count fetched once at ctx_enter; GetNbPlayer resolves the world
// handle array, so avoid calling it per GetMainPlayer override
int enemy_nb() { return mp_count(); }

// Forward declare charm state accessor (definition later in charm section)
CharmState *charm_block();

int enemy_select_target(uint32_t agent, float out_pos[3]) {
  EnemyTargetEntry *entry = enemy_tgt_find(agent, true);
  if (entry == nullptr)
    return -1;
  if (enemy_nb() < 2) {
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
  int nb = enemy_nb();
  if (nb > 4)
    nb = 4;

  // Charm mode has bot-enemy priority: only actively participating charm
  // players enter the candidate pool. One player -> that player; two ->
  // nearest/front among charm participants. This supersedes sticky and
  // normal nearest/front hysteresis, so it follows music ownership.
  CharmState *charm = charm_block();
  bool charm_active[4] = {};
  int charm_count = 0;
  if (charm != nullptr) {
    for (int slot = 0; slot < nb; ++slot) {
      if (charm->participating[slot] != 0) {
        charm_active[slot] = true;
        ++charm_count;
      }
    }
  }

  for (int slot = 0; slot < nb; ++slot) {
    uint32_t mid = 0;
    float ppos[3] = {};
    if (!enemy_player_valid(slot, mid, ppos))
      continue;
    if (charm_count > 0) {
      if (!charm_active[slot])
        continue;
      // sub_620c00 normal bot follow gate: player charm flag
      uint32_t player_move = 0;
      uint32_t charm_flag = 0;
      if (read_u32(static_cast<uintptr_t>(mid) + 0x84, player_move) &&
          player_move != 0)
        read_bytes(static_cast<uintptr_t>(player_move) + 0xdbc, &charm_flag, 1);
      if (charm_flag == 0)
        continue;

      // state object = CreaturesMove_G::GetCurrentCommandState(agent)
      // range getter = state_vtable[0x40](state,0)
      uint32_t state = 0;
      if (g_command_state_get != 0) {
        typedef uint32_t(WMTK_COOP_THISCALL * GetStateFn)(void *);
        state = reinterpret_cast<GetStateFn>(g_command_state_get)(
            reinterpret_cast<void *>(static_cast<uintptr_t>(agent)));
      }
      if (state != 0) {
        uint32_t vt = 0;
        uint32_t range_fn_pref = 0;
        if (read_u32(static_cast<uintptr_t>(state), vt) && vt != 0 &&
            read_u32(static_cast<uintptr_t>(vt) + 0x40, range_fn_pref) &&
            range_fn_pref != 0) {
          g_bot_range = reinterpret_cast<BotRangeFn>(
              static_cast<uintptr_t>(range_fn_pref));
          float range = g_bot_range(
              reinterpret_cast<void *>(static_cast<uintptr_t>(state)), 0);
          float dx0 = ppos[0] - epos[0];
          float dy0 = ppos[1] - epos[1];
          float dz0 = ppos[2] - epos[2];
          float dist2 = dx0 * dx0 + dy0 * dy0 + dz0 * dz0;
          if (range >= 0.0f && dist2 > range * range)
            continue;
        }
      }
    }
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
  // Sticky only if it truly is a better/local candidate. RTC must never
  // exclude P1/P2: P1 remains eligible immediately after P2 exits RTC.
  // Reset sticky entry when the player is no longer in the candidate set.
  bool sticky_present = false;
  if (entry->slot <= 3) {
    for (int i = 0; i < count; ++i) {
      if (static_cast<uint32_t>(cands[i].slot) == entry->slot) {
        sticky_present = true;
        if (cands[i].score <= cands[best].score * 1.25f + 0.5f)
          chosen = i;
        break;
      }
    }
  }
  if (!sticky_present)
    entry->slot = 0xffffffffu;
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
  if (agent == 0 || enemy_nb() < 2)
    return -1;
  // Re-select on every override: a per-update cached slot can go stale
  // within a long-lived ctx span and stick to the wrong player
  float pos[3] = {};
  return enemy_select_target(agent, pos);
}

int enemy_ctx_enter(WmtkHookCtx *ctx) {
  uint32_t agent = 0;
  uint32_t thisp = ctx->ecx;
  g_enemy_nb_cached = -1;
  // SP: no push (leave is a no-op at depth 0), native path untouched
  if (g_nb != nullptr) {
    g_enemy_nb_cached = static_cast<int>(g_nb());
    if (g_enemy_nb_cached < 2) {
      g_enemy_nb_cached = -1;
      return WMTK_ACT_PASS;
    }
  }
  uint32_t pawn = 0;
  uint32_t flags = 0;
  if (read_u32(thisp + 0x4a4, pawn) && pawn != 0 &&
      read_u32(pawn + 0x5c, flags) && (flags & 0x200) != 0)
    agent = thisp;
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
  g_enemy_nb_cached = -1;
  // SP: no push (leave is a no-op at depth 0), native path untouched
  if (g_nb != nullptr) {
    g_enemy_nb_cached = static_cast<int>(g_nb());
    if (g_enemy_nb_cached < 2) {
      g_enemy_nb_cached = -1;
      return WMTK_ACT_PASS;
    }
  }
  uint32_t cand = 0;
  uint32_t pawn = 0;
  uint32_t flags = 0;
  if (read_u32(state + 0x1c, cand) && cand != 0 &&
      read_u32(cand + 0x4a4, pawn) && pawn != 0 &&
      read_u32(pawn + 0x5c, flags) && (flags & 0x200) != 0)
    agent = cand;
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
  const uint32_t enemy = enemy_top_agent();
  if (enemy == 0 || enemy_nb() < 2)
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

// Installed at=call (shift=before): stack arg0 sits at [orig_esp] at
// the call site, not at orig_esp+4 as at a head hook
void gmp_set_slot_arg(WmtkHookCtx *ctx, uint32_t slot) {
  *reinterpret_cast<uint32_t *>(static_cast<uintptr_t>(ctx->orig_esp)) = slot;
}

int gmp_bind(WmtkHookCtx *ctx) {
  if (mp_count() < 2)
    return WMTK_ACT_PASS;
  const uintptr_t ra = ctx->return_addr;
  // Installed per GetMainPlayer call site (at=call), so this only runs at
  // bind sites. Single sorted-table lookup over all bind kinds (sites are
  // disjoint), keyed by cont (call+5 = the old return address). Enemy AI
  // calls the same sites repeatedly, so memoize the last RA (table is
  // fixed after register)
  static thread_local uintptr_t memo_ra = 0;
  static thread_local size_t memo_idx = static_cast<size_t>(-1);
  const GmpBindEntry *bind = nullptr;
  if (ra == memo_ra && memo_idx != static_cast<size_t>(-1) &&
      memo_idx < g_gmp_binds.size() && g_gmp_binds[memo_idx].ra == ra) {
    bind = &g_gmp_binds[memo_idx];
  } else {
    size_t lo = 0;
    size_t hi = g_gmp_binds.size();
    while (lo < hi) {
      const size_t mid = lo + (hi - lo) / 2;
      if (g_gmp_binds[mid].ra < ra)
        lo = mid + 1;
      else
        hi = mid;
    }
    if (lo < g_gmp_binds.size() && g_gmp_binds[lo].ra == ra) {
      bind = &g_gmp_binds[lo];
      memo_idx = lo;
    } else {
      memo_idx = static_cast<size_t>(-1);
    }
    memo_ra = ra;
  }
  if (bind == nullptr) {
    if (ra == g_leveltrans_ret) {
      // edi = &entering handle (callee-saved, intact at callee head)
      uint32_t slot = 0;
      uint32_t handle = 0;
      void *lvl = level_ptr();
      if (lvl != nullptr && g_resolve_handle != nullptr &&
          read_u32(ctx->edi, handle) && handle != 0) {
        uint32_t pawn = resolve_handle(lvl, &handle);
        uint32_t flags = 0;
        uint32_t idx = 0;
        if (pawn != 0 && read_u32(pawn + 0x5c, flags) && (flags & 8) != 0 &&
            read_u32(pawn + 0x128, idx) && idx <= 3)
          slot = idx;
      }
      gmp_set_slot_arg(ctx, slot);
    } else {
      // Handler only runs at installed bind call sites, so a miss means
      // the site nth resolved to a different GetMainPlayer call
      static thread_local int miss_warned = 0;
      if (miss_warned < 4) {
        ++miss_warned;
        const uintptr_t pref =
            g_exe_base != 0 ? ra - g_exe_base + kPreferredBase : ra;
        log_warn("wmtk.coop: gmp_bind call-site miss ra=0x%X (nth wrong?)",
                 static_cast<unsigned>(pref));
      }
    }
    return WMTK_ACT_PASS;
  }
  switch (bind->kind) {
  case GmpBindKind::Want:
  case GmpBindKind::Saved: {
    const bool is_saved = bind->kind == GmpBindKind::Saved;
    const uint8_t *panel = panel_block_ptr();
    uint8_t v = panel != nullptr
                    ? (is_saved ? panel[kPanelSaved] : panel[kPanelWant])
                    : 0;
    uint32_t key = 0;
    switch (bind->reg) {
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
    uint8_t owner = 0;
    uint8_t saved = 0;
    if (key != 0 && owner_lookup(key, bind->by_vol, owner, saved))
      v = is_saved ? saved : owner;
    gmp_set_slot_arg(ctx, static_cast<uint32_t>(clamp3(v)));
    return WMTK_ACT_PASS;
  }
  case GmpBindKind::Rtc: {
    const uint8_t *rtc = rtc_block_ptr();
    uint32_t slot = (rtc != nullptr && rtc[kRtcValid] != 0 && rtc[kRtcIdx] <= 3)
                        ? rtc[kRtcIdx]
                        : 0;
    gmp_set_slot_arg(ctx, slot);
    return WMTK_ACT_PASS;
  }
  case GmpBindKind::Enemy: {
    const uint32_t agent = enemy_top_agent();
    if (agent == 0)
      return WMTK_ACT_PASS;
    const int slot = enemy_get_slot(agent);
    if (slot >= 0 && slot <= 3)
      gmp_set_slot_arg(ctx, static_cast<uint32_t>(slot));
    return WMTK_ACT_PASS;
  }
  }
  return WMTK_ACT_PASS;
}

// RTC capture entry hooks fire on the volume thread, so they only touch
// the state block. Every player entry captures a pending slot for Start.
int rtc_capture(WmtkHookCtx *ctx) {
  if (mp_count() < 2)
    return WMTK_ACT_PASS;
  auto *blk = state_block("rtc", 256);
  if (blk == nullptr)
    return WMTK_ACT_PASS;
  const uint32_t handle_ptr = wmtk_ctx_arg(ctx, 0);
  uint32_t handle = 0;
  void *lvl = global_object("gData");
  if (lvl == nullptr || g_resolve_handle == nullptr ||
      !read_u32(handle_ptr, handle) || handle == 0)
    return WMTK_ACT_PASS;
  const uint32_t pawn = resolve_handle(lvl, &handle);
  uint32_t flags = 0;
  uint32_t idx = 0;
  if (pawn == 0 || !read_u32(pawn + 0x5c, flags) || (flags & 8) == 0 ||
      !read_u32(pawn + 0x128, idx) || idx > 3)
    return WMTK_ACT_PASS;
  g_api->log_msg(3, "volume rtc entered");
  blk[kRtcPendIdx] = static_cast<uint8_t>(idx);
  blk[kRtcPendValid] = 1;
  return WMTK_ACT_PASS;
}

// RTC Start latch: C handler because Start may run inside a Lua coroutine
uint32_t camobj_of(uint32_t idx);

int rtc_camera_end_clear(WmtkHookCtx *ctx) {
  (void)ctx;
  if (mp_count() < 2)
    return WMTK_ACT_PASS;
  auto *rtc = rtc_block_ptr();
  if (rtc == nullptr || rtc[kRtcValid] == 0 || rtc[kRtcIdx] > 3)
    return WMTK_ACT_PASS;
  const uint32_t cam = camobj_of(rtc[kRtcIdx]);
  if (cam != 0) {
    write_u32(cam + 0xd4, 0xd);
    write_u32(cam + 0xd8, 0);
    write_u8(cam + 0xdc, 0);
    write_u32(cam + 0x4e0, 0);
    write_u32(cam + 0x4e4, 0);
    write_u32(cam + 0x4ec, 0);
  }
  return WMTK_ACT_PASS;
}

int rtc_start_latch(WmtkHookCtx *ctx) {
  if (mp_count() < 2)
    return WMTK_ACT_PASS;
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
  void *lvl = global_object("gData");
  if (lvl != nullptr && g_resolve_handle != nullptr && ctx->ecx != 0 &&
      read_u32(ctx->ecx + 0x68, handle) && handle != 0)
    scripted = resolve_handle(lvl, &handle);
  write_u32(reinterpret_cast<uintptr_t>(blk) + kRtcScriptedPtr, scripted);
  // Start body may dispatch GTM camera bind before Lua on_frame runs;
  // force the RTC viewport index before Start body executes
  if (scripted != 0 && blk[kRtcValid] != 0 && blk[kRtcIdx] <= 3)
    write_u32(scripted + 0x20, blk[kRtcIdx]);
  return WMTK_ACT_PASS;
}

// Clear activator camobj fixed state at template end via C handler (unload
// timing makes a Lua callback race teardown order)
uint32_t camobj_of(uint32_t idx) {
  void *gd = global_object("g_scriptManager");
  void *lvl = global_object("gData");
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
static_assert(sizeof(CamVisData) == 16, "cam vis data size mismatch");

// Per-vfunc_13-call cache: hook fires per generator, camera data is built
// once by the engine before the loop and is constant for the whole call
struct DummyGenCallCache {
  uint32_t dg = 0;
  uint32_t gens = 0;
  bool mp_tried = false;
  bool mp = false;
  bool world_tried = false;
  void *lvl = nullptr;
  uint32_t count = 0;
  uint32_t cam_array = 0;
  CamVisData slots[4]{};
  uint32_t slot_tried = 0;
  uint32_t slot_ok = 0;
  // Native camera-0 frame saved at cache reset; restored per generator
  // because a previous generator's slot-camera write pollutes the frame
  // for all later generators in the same vfunc_13 call (P1-only spawns
  // after the first P2-visible generator never tested camera 0)
  CamVisData cam0_frame{};
  bool cam0_saved = false;
};
thread_local DummyGenCallCache g_dg_call;

bool cam_vis_for_slot(void *lvl, uint32_t cam_array, int idx, CamVisData &out) {
  if (cam_array == 0)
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
  float vec[6] = {};
  if (!read_bytes(comp + 0x574, vec, sizeof(vec)))
    return false;
  const float tx = vec[0];
  const float ty = vec[1];
  const float tz = vec[2];
  const float px = vec[3];
  const float py = vec[4];
  const float pz = vec[5];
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

// Wrapper owner slot for the map currently being drawn/updated. Native
// active-volume lookup sub_6cbb30 always passes ecx=0, so P2 maps used
// P1's MapVolume (level part + projection culling). Head hooks on the
// wrapper entry points set this TLS slot; the volume hook overrides ecx.
thread_local int g_map_owner_slot = -1;
thread_local uint32_t g_map_last_wrapper = 0;
thread_local uint32_t g_map_last_dialog = 0;
thread_local int g_map_last_slot = -1;

// dialog = wrapper+0x10; igp = dialog+0x7c; slot = igp+0x1294
int minimap_slot_for_wrapper(uint32_t wrapper) {
  if (wrapper == 0)
    return -1;
  uint32_t dialog = 0;
  if (!read_u32(static_cast<uintptr_t>(wrapper) + 0x10, dialog) || dialog == 0)
    return -1;
  if (wrapper == g_map_last_wrapper && dialog == g_map_last_dialog)
    return g_map_last_slot;
  int slot = -1;
  uint32_t igp = 0;
  if (read_u32(static_cast<uintptr_t>(dialog) + 0x7c, igp) && igp != 0) {
    uint32_t idx = 0;
    if (read_u32(static_cast<uintptr_t>(igp) + 0x1294, idx) && idx <= 3)
      slot = static_cast<int>(idx);
  }
  if (slot < 0 && g_gmp != nullptr && g_resolve_handle != nullptr &&
      mp_count() >= 2) {
    void *gd = game_data_ptr();
    void *hm = level_ptr();
    if (gd != nullptr && hm != nullptr) {
      const int nb = mp_count() > 4 ? 4 : mp_count();
      for (int i = 0; i < nb; ++i) {
        const uint32_t mid = g_gmp(gd, i);
        if (mid == 0)
          continue;
        const uint32_t igp2 = resolve_handle(hm, as_handle_ptr(mid + 0xf8));
        uint32_t arr = 0;
        uint32_t dlg = 0;
        if (igp2 == 0 || !read_u32(static_cast<uintptr_t>(igp2) + 0x9c, arr) ||
            arr == 0 || !read_u32(static_cast<uintptr_t>(arr), dlg))
          continue;
        if (dlg == dialog) {
          slot = i;
          break;
        }
      }
    }
  }
  g_map_last_wrapper = wrapper;
  g_map_last_dialog = dialog;
  g_map_last_slot = slot;
  return slot;
}

uint32_t minimap_wrapper_for_slot(int slot) {
  if (slot < 0 || slot > 3 || g_gmp == nullptr || g_resolve_handle == nullptr)
    return 0;
  void *gd = game_data_ptr();
  void *hm = level_ptr();
  if (gd == nullptr || hm == nullptr)
    return 0;
  const uint32_t mid = g_gmp(gd, slot);
  if (mid == 0)
    return 0;
  const uint32_t igp = resolve_handle(hm, as_handle_ptr(mid + 0xf8));
  uint32_t arr = 0;
  uint32_t dialog = 0;
  uint32_t wrapper = 0;
  if (igp == 0 || !read_u32(static_cast<uintptr_t>(igp) + 0x9c, arr) ||
      arr == 0 || !read_u32(static_cast<uintptr_t>(arr), dialog) ||
      dialog == 0 || !read_u32(static_cast<uintptr_t>(dialog) + 0x90, wrapper))
    return 0;
  return wrapper;
}

int minimap_owner_set_wrapper(WmtkHookCtx *ctx) {
  g_map_owner_slot = mp_count() >= 2 ? minimap_slot_for_wrapper(ctx->ecx) : -1;
  return WMTK_ACT_PASS;
}

int minimap_owner_set_arg(WmtkHookCtx *ctx) {
  g_map_owner_slot =
      mp_count() >= 2 ? minimap_slot_for_wrapper(wmtk_ctx_arg(ctx, 0)) : -1;
  return WMTK_ACT_PASS;
}

int minimap_active_volume(WmtkHookCtx *ctx) {
  if (g_map_owner_slot >= 0)
    ctx->ecx = static_cast<uint32_t>(g_map_owner_slot);
  return WMTK_ACT_PASS;
}

// Marker bitmap handles live in igp+0xb9c[60], filled by
// InitAfterSharedLoad only for the global front object; per-player igps
// stay zeroed, so sub_739530 returns on the null handle for P2+. Copy
// missing entries from slot 0's igp (cached per igp pair, rechecked via
// entries 0 and 0x22 against igp reuse after level reload).
thread_local uint32_t g_map_fill_owner = 0;
thread_local uint32_t g_map_fill_src = 0;
thread_local uint32_t g_map_fill_check0 = 0;
thread_local uint32_t g_map_fill_check22 = 0;

uint32_t minimap_igp_of_wrapper(uint32_t wrapper) {
  uint32_t dialog = 0;
  uint32_t igp = 0;
  if (wrapper == 0 ||
      !read_u32(static_cast<uintptr_t>(wrapper) + 0x10, dialog) ||
      dialog == 0 || !read_u32(static_cast<uintptr_t>(dialog) + 0x7c, igp))
    return 0;
  return igp;
}

void minimap_fill_bitmap_handles(uint32_t wrapper) {
  const uint32_t owner_igp = minimap_igp_of_wrapper(wrapper);
  if (owner_igp == 0)
    return;
  const uint32_t src_wrapper = minimap_wrapper_for_slot(0);
  const uint32_t src_igp = minimap_igp_of_wrapper(src_wrapper);
  if (src_igp == 0 || src_igp == owner_igp)
    return;
  if (owner_igp == g_map_fill_owner && src_igp == g_map_fill_src &&
      g_map_fill_check22 != 0) {
    uint32_t c0 = 0;
    uint32_t c22 = 0;
    if (read_u32(static_cast<uintptr_t>(owner_igp) + 0xb9c, c0) &&
        read_u32(static_cast<uintptr_t>(owner_igp) + 0xb9c + 0x22 * 4, c22) &&
        c0 == g_map_fill_check0 && c22 == g_map_fill_check22)
      return;
  }
  uint32_t src_arr[60] = {};
  uint32_t own_arr[60] = {};
  if (!read_bytes(static_cast<uintptr_t>(src_igp) + 0xb9c, src_arr,
                  sizeof(src_arr)) ||
      !read_bytes(static_cast<uintptr_t>(owner_igp) + 0xb9c, own_arr,
                  sizeof(own_arr)))
    return;
  bool changed = false;
  for (int i = 0; i < 60; ++i) {
    if (own_arr[i] == 0 && src_arr[i] != 0) {
      own_arr[i] = src_arr[i];
      changed = true;
    }
  }
  if (changed)
    write_bytes(static_cast<uintptr_t>(owner_igp) + 0xb9c, own_arr,
                sizeof(own_arr));
  if (own_arr[0x22] != 0) {
    g_map_fill_owner = owner_igp;
    g_map_fill_src = src_igp;
    g_map_fill_check0 = own_arr[0];
    g_map_fill_check22 = own_arr[0x22];
  }
}

bool minimap_list_has_tracked(uint32_t data, uint32_t count, uint32_t tracked) {
  for (uint32_t i = 0; i < count; ++i) {
    uint32_t t = 0;
    if (read_u32(static_cast<uintptr_t>(data) + i * 0x30 + 0x14, t) &&
        t == tracked)
      return true;
  }
  return false;
}

// Stored mission/enemy/goal markers are only added to slot 0's minimap
// list (callers resolve GetMainPlayer(0)). At list-draw time, also draw
// slot 0's items against this wrapper (owner volume/projection apply).
int minimap_mirror(WmtkHookCtx *ctx) {
  if (mp_count() < 2 || g_map_draw == nullptr)
    return WMTK_ACT_PASS;
  const uint32_t wrapper = ctx->ecx;
  if (wrapper == 0)
    return WMTK_ACT_PASS;
  const int owner = minimap_slot_for_wrapper(wrapper);
  if (owner < 1)
    return WMTK_ACT_PASS;
  minimap_fill_bitmap_handles(wrapper);
  const uint32_t source = minimap_wrapper_for_slot(0);
  if (source == 0 || source == wrapper)
    return WMTK_ACT_PASS;
  uint32_t src_hdr[2] = {0, 0};
  uint32_t own_hdr[2] = {0, 0};
  if (!read_bytes(static_cast<uintptr_t>(source) + 4, src_hdr,
                  sizeof(src_hdr)) ||
      src_hdr[1] < 0x10000)
    return WMTK_ACT_PASS;
  const uint32_t src_count = src_hdr[0] >> 0xe;
  if (src_count == 0 || src_count > 512)
    return WMTK_ACT_PASS;
  uint32_t own_count = 0;
  uint32_t own_data = 0;
  if (read_bytes(static_cast<uintptr_t>(wrapper) + 4, own_hdr,
                 sizeof(own_hdr)) &&
      own_hdr[1] >= 0x10000) {
    own_count = own_hdr[0] >> 0xe;
    if (own_count > 512)
      own_count = 512;
    own_data = own_hdr[1];
  }
  const uint32_t arg0 = wmtk_ctx_arg(ctx, 0);
  const uint32_t arg1 = wmtk_ctx_arg(ctx, 1);
  for (uint32_t i = 0; i < src_count; ++i) {
    const uint32_t item = src_hdr[1] + i * 0x30;
    uint32_t tracked = 0;
    if (!read_u32(static_cast<uintptr_t>(item) + 0x14, tracked))
      continue;
    if (tracked != 0 && own_data != 0 &&
        minimap_list_has_tracked(own_data, own_count, tracked))
      continue;
    g_map_draw(reinterpret_cast<void *>(static_cast<uintptr_t>(item)),
               reinterpret_cast<void *>(static_cast<uintptr_t>(wrapper)), arg0,
               arg1);
  }
  return WMTK_ACT_PASS;
}

int minimap_other(WmtkHookCtx *ctx) {
  const uint32_t wrapper = ctx->ecx;
  if (wrapper == 0 || g_nb == nullptr || g_gmp == nullptr ||
      g_resolve_handle == nullptr || g_facing == nullptr ||
      g_map_item_ctor == nullptr || g_map_item_setvec == nullptr ||
      g_map_draw == nullptr)
    return WMTK_ACT_PASS;
  const int nb = mp_count();
  if (nb < 2)
    return WMTK_ACT_PASS;
  void *gd = game_data_ptr();
  void *hm = level_ptr();
  if (gd == nullptr || hm == nullptr)
    return WMTK_ACT_PASS;
  g_map_owner_slot = minimap_slot_for_wrapper(wrapper);
  if (g_map_owner_slot >= 1)
    minimap_fill_bitmap_handles(wrapper);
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

// sub_630500 viewport transform hardcodes viewport 0 (base+4). For
// marker draws (return addr 0x739729 via ebp frame), select the owner
// viewport instead: obj = base + 4 + owner*0x1a4 (following add +4).
void minimap_vp_common(WmtkHookCtx *ctx, bool site2) {
  uint32_t ret = 0;
  const bool marker = read_u32(static_cast<uintptr_t>(ctx->ebp) + 4, ret) &&
                      static_cast<uintptr_t>(ret) == runtime_of_pref(0x739729);
  const int vp = (marker && g_map_owner_slot >= 1) ? g_map_owner_slot : 0;
  uint32_t base = 0;
  read_u32(runtime_of_pref(0x92e73c), base);
  const uint32_t val = base + static_cast<uint32_t>(vp) * 0x1a4;
  if (site2)
    ctx->esi = val;
  else
    ctx->edi = val;
}

int minimap_vp_site1(WmtkHookCtx *ctx) {
  minimap_vp_common(ctx, false);
  return WMTK_ACT_PASS;
}

int minimap_vp_site2(WmtkHookCtx *ctx) {
  minimap_vp_common(ctx, true);
  return WMTK_ACT_PASS;
}

// sub_630500 2D-submit path (drawinfo byte0==0) submits quads in
// absolute coords with no viewport transform, so P2 markers land on
// P1's minimap. At the sub_739530 call site, offset rect x by
// (owner viewport x - viewport0 x) when drawinfo byte0==0 (2D submit).
int minimap_branch_a_offset(WmtkHookCtx *ctx) {
  // at=call shift=before: stack arg0 (drawinfo ptr) sits at [orig_esp]
  uint32_t info = 0;
  if (!read_u32(static_cast<uintptr_t>(ctx->orig_esp), info) || info == 0)
    return WMTK_ACT_PASS;
  if (g_map_owner_slot < 1)
    return WMTK_ACT_PASS;
  uint8_t first = 1;
  read_bytes(info, &first, 1);
  if (first != 0)
    return WMTK_ACT_PASS;
  uint32_t base = 0;
  if (!read_u32(runtime_of_pref(0x92e73c), base) || base == 0)
    return WMTK_ACT_PASS;
  auto vp_x = [](uintptr_t vp, float &out_f) {
    uint32_t bits = 0;
    if (!read_u32(vp, bits))
      return false;
    out_f = static_cast<float>(static_cast<int32_t>(bits));
    return true;
  };
  float x0 = 0.0f;
  float x1 = 0.0f;
  if (!vp_x(static_cast<uintptr_t>(base) + 4, x0) ||
      !vp_x(static_cast<uintptr_t>(base) + 4 + 0x1a4, x1))
    return WMTK_ACT_PASS;
  const float delta = x1 - x0;
  if (delta == 0.0f)
    return WMTK_ACT_PASS;
  float rect_x0 = 0.0f;
  float rect_x1 = 0.0f;
  if (!read_f32(static_cast<uintptr_t>(info) + 0x38, rect_x0) ||
      !read_f32(static_cast<uintptr_t>(info) + 0x40, rect_x1))
    return WMTK_ACT_PASS;
  write_f32(static_cast<uintptr_t>(info) + 0x38, rect_x0 + delta);
  write_f32(static_cast<uintptr_t>(info) + 0x40, rect_x1 + delta);
  return WMTK_ACT_PASS;
}

// Camera-0 node read in DummyGenerator_G::vfunc_13: native derefs the
// resolved node without a null check; cutscene/as-P2 camera changes can
// leave the camera engine node handle invalid -> skip generator update
int dummygen_cam0_node(WmtkHookCtx *ctx) {
  if (ctx->eax < 0x10000) {
    ctx->eax = 0;
    return WMTK_ACT_PASS;
  }
  uint32_t comp = 0;
  ctx->eax =
      read_u32(static_cast<uintptr_t>(ctx->eax) + 0x130, comp) ? comp : 0;
  return WMTK_ACT_PASS;
}

int dummygen_vis(WmtkHookCtx *ctx) {
  const uint32_t dg = ctx->edi;
  DummyGenCallCache &cache = g_dg_call;
  // ebp is the generator loop index (0 on first iteration) and resets the
  // per-call cache; dg mismatch guards re-entrant/other instances
  if (ctx->ebp == 0 || cache.dg != dg) {
    cache = DummyGenCallCache{};
    cache.dg = dg;
    cache.cam0_saved = read_bytes(ctx->orig_esp + 0x28, &cache.cam0_frame,
                                  sizeof(cache.cam0_frame));
  }
  // Restore native camera-0 frame (previous generator may have
  // overwritten shelf with a slot camera) before any test/pass
  if (cache.cam0_saved)
    write_bytes(ctx->orig_esp + 0x28, &cache.cam0_frame,
                sizeof(cache.cam0_frame));
  uint32_t gens = cache.gens;
  if (gens == 0) {
    if (!read_u32(static_cast<uintptr_t>(dg) + 0x30, gens))
      return WMTK_ACT_PASS;
    cache.gens = gens;
  }
  ctx->edx = gens;
  uint32_t gen = 0;
  if (!read_u32(static_cast<uintptr_t>(gens) + ctx->ebp * 4, gen)) {
    ctx->esi = 0;
    return WMTK_ACT_PASS;
  }
  ctx->esi = gen;
  if (gen == 0)
    return WMTK_ACT_PASS;
  // SP: native camera-0 path only; edx/esi above already replicate the
  // stolen insns this redirect site consumed. MP check cached per call
  if (!cache.mp_tried) {
    cache.mp_tried = true;
    cache.mp = mp_count() >= 2;
  }
  if (!cache.mp)
    return WMTK_ACT_PASS;
  // gen header: +0x34 creature handle, +0x3c state; only states 1/2 reach
  // the engine visibility test, all other states need no camera work
  struct GenHeader {
    uint32_t handle;
    uint32_t field_38;
    uint32_t state;
  };
  GenHeader hdr{};
  if (!read_bytes(static_cast<uintptr_t>(gen) + 0x34, &hdr, sizeof(hdr)))
    return WMTK_ACT_PASS;
  if (hdr.state != 1 && hdr.state != 2)
    return WMTK_ACT_PASS;
  if (g_resolve_handle == nullptr || g_dummy_visible == nullptr)
    return WMTK_ACT_PASS;
  if (!cache.world_tried) {
    cache.world_tried = true;
    cache.lvl = global_object("gData");
    if (cache.lvl == nullptr)
      return WMTK_ACT_PASS;
    const uint32_t world = resolve_handle(cache.lvl, as_handle_ptr(dg + 0x28));
    if (world == 0)
      return WMTK_ACT_PASS;
    // one read covering cam_array (+0x118) and player count (+0x164)
    uint8_t wbuf[0x50] = {};
    if (!read_bytes(static_cast<uintptr_t>(world) + 0x118, wbuf, sizeof(wbuf)))
      return WMTK_ACT_PASS;
    std::memcpy(&cache.cam_array, wbuf, sizeof(cache.cam_array));
    uint32_t count = 0;
    std::memcpy(&count, wbuf + 0x4c, sizeof(count));
    cache.count = count > 4 ? 4 : count;
  }
  if (cache.count < 2 || cache.cam_array == 0)
    return WMTK_ACT_PASS;
  void *lvl = cache.lvl;
  uint32_t pos = 0;
  if (hdr.state == 1) {
    pos = gen + 0x8;
  } else {
    const uint32_t v1 = resolve_handle(lvl, &hdr.handle);
    if (v1 == 0)
      return WMTK_ACT_PASS;
    const uint32_t v2 = resolve_handle(lvl, as_handle_ptr(v1 + 0x54));
    if (v2 == 0)
      return WMTK_ACT_PASS;
    uint32_t node = 0;
    if (!read_u32(static_cast<uintptr_t>(v2) + 0x78, node) || node == 0)
      return WMTK_ACT_PASS;
    pos = node + 0x30;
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
  for (uint32_t i = 1; i < cache.count; ++i) {
    const uint32_t bit = 1u << i;
    CamVisData *cd = nullptr;
    if ((cache.slot_tried & bit) != 0) {
      if ((cache.slot_ok & bit) == 0)
        continue;
      cd = &cache.slots[i];
    } else {
      cache.slot_tried |= bit;
      if (!cam_vis_for_slot(lvl, cache.cam_array, static_cast<int>(i),
                            cache.slots[i]))
        continue;
      cache.slot_ok |= bit;
      cd = &cache.slots[i];
    }
    const uint32_t data_ptr =
        static_cast<uint32_t>(reinterpret_cast<uintptr_t>(cd));
    if ((g_dummy_visible(reinterpret_cast<void *>(static_cast<uintptr_t>(gen)),
                         pos, data_ptr, out_ptr) &
         0xff) == 0)
      continue;
    write_bytes(frame + 0x28, cd, sizeof(*cd));
    break;
  }
  return WMTK_ACT_PASS;
}

// MissionSuccess sets ChangeState(5) before this launch-context check.
// If a panel-owned minigame is nested under another player's mission,
// P1's manager context fails the parent check and returns at 0x6d7824,
// leaving win animation active without MissionTemplate_G::vfunc_14.
constexpr uintptr_t kMissionSuccessFinish = 0x6d78cb;
constexpr uintptr_t kMissionSuccessReturn = 0x6d7824;
constexpr uintptr_t kMissionSuccessContinue = 0x6d7886;

int minigame_success_gate(WmtkHookCtx *ctx) {
  if (mp_count() >= 2) {
    uint8_t *own = owner_block();
    uint8_t *entry = owner_entry_by_tpl(own, ctx->ebp);
    if (entry != nullptr && entry[kOwnerActive] != 0) {
      ctx->action = WMTK_ACT_JUMP;
      ctx->jump_target =
          static_cast<uint32_t>(runtime_of_pref(kMissionSuccessFinish));
      return WMTK_ACT_PASS;
    }
  }
  uint32_t mission_type = 0;
  if (!read_u32(static_cast<uintptr_t>(ctx->esi) + 0x40, mission_type) ||
      mission_type != 0x29) {
    ctx->action = WMTK_ACT_JUMP;
    ctx->jump_target =
        static_cast<uint32_t>(runtime_of_pref(kMissionSuccessReturn));
    return WMTK_ACT_PASS;
  }
  ctx->action = WMTK_ACT_JUMP;
  ctx->jump_target =
      static_cast<uint32_t>(runtime_of_pref(kMissionSuccessContinue));
  return WMTK_ACT_PASS;
}

int cam_clear_unsetup(WmtkHookCtx *ctx) {
  if (mp_count() < 2)
    return WMTK_ACT_PASS;
  auto *panel = panel_block_ptr();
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
  void *gd = global_object("g_scriptManager");
  void *hm = global_object("gData");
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
  void *gd = global_object("g_scriptManager");
  void *hm = global_object("gData");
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
  if (mp_count() < 2)
    return WMTK_ACT_PASS;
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

int magnet_reset(WmtkHookCtx *ctx) {
  // CS_Class_ATTRACTED::vfunc_2 native exits only when move-agent
  // +0x948 &0x20000 clears. Thrown-cube/RTC teardown can leave it set.
  uint32_t state = ctx->ecx;
  uint32_t agent = 0;
  if (read_u32(static_cast<uintptr_t>(state) + 0x1c, agent) && agent != 0) {
    uint32_t flags = 0;
    if (read_u32(static_cast<uintptr_t>(agent) + 0x948, flags))
      write_u32(static_cast<uintptr_t>(agent) + 0x948, flags & ~0x20000u);
  }
  return WMTK_ACT_PASS;
}

// --- panel color animation keep
// ObjectsGameClip_Z::UpdateObjectActivity culls AnimatedAgent PlayAnim
// objects per split-screen viewport and turns the PlayAnim off when the
// object is not visible/sized in any viewport (e.g. CheckerLamp in a half
// viewport). CheckerLamp then never receives its transition-end message,
// keeps its busy byte set, and the panel win timer stalls. Keep
// IT_CheckbColorAgent animations running in MP.
int panel_color_anim_keep(WmtkHookCtx *ctx) {
  if (mp_count() < 2)
    return WMTK_ACT_PASS;
  const uint32_t agent = ctx->ecx;
  // IT_CheckbColorAgent_G vtable (RTTI 0x8c31b4)
  const uintptr_t checkb_vt = runtime_of_pref(0x7bff3c);
  uint32_t vt = 0;
  if (agent < 0x10000 || !read_u32(static_cast<uintptr_t>(agent), vt) ||
      vt != checkb_vt)
    return WMTK_ACT_PASS;
  // AnimatedAgent_Z::vfunc_15 activates PlayAnim around +0x64
  typedef void(WMTK_COOP_THISCALL * AnimActivateFn)(void *);
  const uintptr_t activate_addr = runtime_of_pref(0x42f090);
  if (activate_addr != 0)
    reinterpret_cast<AnimActivateFn>(activate_addr)(
        reinterpret_cast<void *>(static_cast<uintptr_t>(agent)));
  ctx->ret_lo = 0;
  ctx->action = WMTK_ACT_EXIT;
  return WMTK_ACT_PASS;
}

int script_message_queue_guard(WmtkHookCtx *ctx) {
  // ABC_ScriptManager::GetNewMessage at 0x4B3948:
  // native pops head[+0x1404], and assumes the stale count[+0x1410]
  // entry has a non-null message. If a linked-list entry remains with
  // head null, normalize count to 0 and return through function tail.
  uint32_t entry = ctx->ecx;
  uint32_t head = 0;
  uint32_t count = 0;
  const bool has_head =
      entry != 0 && read_u32(static_cast<uintptr_t>(entry) + 0x1404, head);
  const bool has_count =
      entry != 0 && read_u32(static_cast<uintptr_t>(entry) + 0x1410, count);
  // Count/head consistency is stronger than head-only: stale count without
  // a live head, or impossible count, must never fall into GetNewMessage
  // pop path. Cap matches queue telemetry (normally small, not 65k+).
  if (has_head && has_count && head >= 0x10000 && count > 0 && count <= 4096) {
    ctx->eax = head;
    return WMTK_ACT_PASS;
  }
  if (entry != 0) {
    write_u32(static_cast<uintptr_t>(entry) + 0x1404, 0);
    write_u32(static_cast<uintptr_t>(entry) + 0x1410, 0);
  }
  static thread_local int repaired = 0;
  if (repaired++ < 8)
    log_warn("[zzmsg] repaired queue entry=0x%X head=0x%X count=%u read=%d/%d",
             entry, head, count, has_head ? 1 : 0, has_count ? 1 : 0);
  // Continue the list-iterator epilogue with EAX=0. Jumping to 0x4b397c
  // skips its ECX/EDX setup and writes through stale registers.
  ctx->eax = 0;
  ctx->action = WMTK_ACT_JUMP;
  ctx->jump_target = runtime_of_pref(0x4b3969);
  return WMTK_ACT_PASS;
}

int charm_exit(WmtkHookCtx *ctx) {
  if (mp_count() < 2)
    return WMTK_ACT_PASS;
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

// Enemy state node resolve helper (sub_619ac0): resolves the state owner's
// scene node via move agent+0x20 handle and the node array. Seen crashing
// with the handle already released (GetPtr returns 0 -> read [0+0xb8]) when
// a state FirstFrameInState runs on a stale enemy; fall back to the agent's
// wrapper node instead of crashing and re-run the same lookups otherwise
int enemy_state_node(WmtkHookCtx *ctx) {
  const uint32_t state = ctx->ecx;
  uint32_t result = 0;
  uint32_t agent = 0;
  void *lvl = level_ptr();
  bool fallback = false;
  if (lvl != nullptr && g_resolve_handle != nullptr &&
      read_u32(state + 0x10, agent) && agent >= 0x10000) {
    uint32_t vt = 0;
    uint32_t fn = 0;
    if (read_u32(agent, vt) && vt >= 0x10000 && read_u32(vt + 0xa0, fn) &&
        fn != 0) {
      typedef uint32_t(WMTK_COOP_THISCALL * CellPtrFn)(void *, uint32_t);
      const uint32_t cell = reinterpret_cast<CellPtrFn>(static_cast<uintptr_t>(
          fn))(reinterpret_cast<void *>(static_cast<uintptr_t>(agent)), 0);
      if (cell >= 0x10000) {
        const uint32_t obj = resolve_handle(lvl, as_handle_ptr(cell));
        if (obj != 0) {
          const uintptr_t mgr_var = runtime_of_pref(0x92e744);
          uint32_t mgr = 0;
          uint32_t arr = 0;
          uint16_t raw = 0;
          if (mgr_var != 0 && read_u32(mgr_var, mgr) && mgr != 0 &&
              read_u32(mgr + 8, arr) && arr != 0 &&
              read_bytes(obj + 0xb8, &raw, sizeof(raw))) {
            const int32_t idx = static_cast<int16_t>(raw);
            result = resolve_handle(
                lvl, as_handle_ptr(arr + static_cast<uint32_t>(idx * 4)));
          }
        }
      }
    }
    if (result == 0) {
      // handle released/stale: use the move agent's scene wrapper node
      uint32_t wrapper = 0;
      uint32_t node = 0;
      if (read_u32(agent + 0x4a8, wrapper) && wrapper >= 0x10000 &&
          read_u32(wrapper + 0x78, node) && node >= 0x10000) {
        result = node;
      }
      fallback = true;
    }
  }
  if (result == 0) {
    static uint8_t *fake = nullptr;
    if (fake == nullptr)
      fake = state_block("enemynode", 256);
    result = static_cast<uint32_t>(reinterpret_cast<uintptr_t>(fake));
    fallback = true;
  }
  if (fallback) {
    static thread_local int warned = 0;
    if (warned < 4) {
      ++warned;
      log_warn("wmtk.coop: enemy_state_node fallback state=0x%X agent=0x%X "
               "result=0x%X",
               state, agent, result);
    }
  }
  ctx->ret_lo = result;
  ctx->action = WMTK_ACT_EXIT;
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
  g_command_state_get = runtime_of_pref(0x5f6d30);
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
  struct BindRule {
    uint32_t pref;
    OwnerReg reg;
    bool by_vol;
  };
  static constexpr BindRule kBindRules[] = {
      {0x6d6aa1, OwnerReg::Esi, false},
      {0x6d9a16, OwnerReg::Esi, false},
      {0x6d9a8b, OwnerReg::EsiMinus54, true},
      {0x6e3628, OwnerReg::Tls, false},
      {0x6e38d0, OwnerReg::Esi, false},
      {0x6e3a65, OwnerReg::Ebx, false},
      {0x6e3aef, OwnerReg::Tls, false},
      {0x6e3b05, OwnerReg::Tls, false},
      {0x6e3b3f, OwnerReg::Tls, false},
      {0x6e7db0, OwnerReg::EsiMinus3dc, false},
      {0x6eb4e1, OwnerReg::Esi, false},
      {0x6ebf62, OwnerReg::Ebx, false},
      {0x6ec021, OwnerReg::Edi, false},
      {0x6ec8c1, OwnerReg::Esi, false},
      {0x6ed347, OwnerReg::Esi, false},
      {0x6ed996, OwnerReg::Edi, false},
      {0x6f08c7, OwnerReg::Esi, false},
      {0x6f1a07, OwnerReg::Esi, false},
      {0x6f1a7e, OwnerReg::Tls, false},
      {0x6fee23, OwnerReg::Esi, false},
      {0x7003a4, OwnerReg::Esi, false},
      {0x700c07, OwnerReg::Esi, false},
  };
  auto rule_for = [](uint32_t pref) {
    for (const auto &r : kBindRules)
      if (r.pref == pref)
        return r;
    return BindRule{0, OwnerReg::None, false};
  };
  g_gmp_binds.clear();
  auto push_kind = [&rule_for](const uint32_t *prefs, size_t n,
                               GmpBindKind kind) {
    for (size_t i = 0; i < n; ++i) {
      const BindRule r = kind == GmpBindKind::Want || kind == GmpBindKind::Saved
                             ? rule_for(prefs[i])
                             : BindRule{0, OwnerReg::None, false};
      g_gmp_binds.push_back({runtime_of_pref(prefs[i]), kind, r.reg, r.by_vol});
    }
  };
  push_kind(kGwantsPref, std::size(kGwantsPref), GmpBindKind::Want);
  push_kind(kLSavesPref, std::size(kLSavesPref), GmpBindKind::Saved);
  push_kind(kRtcsPref, std::size(kRtcsPref), GmpBindKind::Rtc);
  push_kind(kEnemyGmpPref, std::size(kEnemyGmpPref), GmpBindKind::Enemy);
  std::sort(
      g_gmp_binds.begin(), g_gmp_binds.end(),
      [](const GmpBindEntry &a, const GmpBindEntry &b) { return a.ra < b.ra; });
  g_leveltrans_ret = runtime_of_pref(0x6c51c1);
  g_api->register_c("gmp_bind", &gmp_bind);
  g_api->register_c("p2_tpl_capture", &p2_tpl_capture);
  g_api->register_c("minigame_success_gate", &minigame_success_gate);
  g_api->register_c("rtc_cap36", &rtc_capture);
  g_api->register_c("rtc_cap38", &rtc_capture);
  g_api->register_c("rtc_cap6380", &rtc_capture);
  g_api->register_c("rtc_capinside", &rtc_capture);
  g_api->register_c("rtc_start_latch", &rtc_start_latch);
  g_api->register_c("rtc_camera_end_clear", &rtc_camera_end_clear);
  g_api->register_c("cam_clear_unsetup", &cam_clear_unsetup);
  g_api->register_c("dummygen_vis", &dummygen_vis);
  g_api->register_c("dummygen_cam0_node", &dummygen_cam0_node);
  g_api->register_c("enemy_ctx_enter", &enemy_ctx_enter);
  g_api->register_c("enemy_ctx_leave", &enemy_ctx_leave);
  g_api->register_c("enemy_state_ctx_enter", &enemy_state_ctx_enter);
  g_api->register_c("enemy_target_ptr_626340", &enemy_target_ptr_626340);
  g_api->register_c("enemy_target_ptr_6263e0", &enemy_target_ptr_6263e0);
  g_api->register_c("enemy_state_node", &enemy_state_node);
  g_api->register_c("charm_enter", &charm_enter);
  g_api->register_c("charm_exit", &charm_exit);
  g_api->register_c("script_message_queue_guard", &script_message_queue_guard);
  g_api->register_c("panel_color_anim_keep", &panel_color_anim_keep);

  g_api->register_c("minimap_other", &minimap_other);
  g_api->register_c("minimap_mirror", &minimap_mirror);
  g_api->register_c("minimap_owner_set_wrapper", &minimap_owner_set_wrapper);
  g_api->register_c("minimap_owner_set_arg", &minimap_owner_set_arg);
  g_api->register_c("minimap_active_volume", &minimap_active_volume);
  g_api->register_c("minimap_vp_site1", &minimap_vp_site1);
  g_api->register_c("minimap_vp_site2", &minimap_vp_site2);
  g_api->register_c("minimap_branch_a_offset", &minimap_branch_a_offset);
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
