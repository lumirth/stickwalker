/* Connect owns the foreground from the two prepared LCD frames until a
 * game action or an abort. Each operation below follows the turns on air.
 * Addresses come from the operation, never from an unchecked packet. */
#include "pokewalker_host.h"
#include "port_internal.h"
#include "record_io.h"
#include "project.h"
#include "application/pw_eeprom_m95512.h"
#include "application/pw_friend.h"
#include "application/pw_pictogram_menu.h"
#include "application/pw_nt7508.h"
#include "startup/h8_resetprg.h"
#include "support/ir.h"
#include "support/lib_common.h"
#include <string.h>

enum {
  PROBE = 0xfc, RESPONSE = 0xfa, ACK = 0xf8, CLOSE = 0xf4,
  WAIT_US = 97687,
  TIMEOUTS = 20
};

typedef enum { SEARCHING, ANSWERED, ACK_SENT, LINKED } Phase;

typedef struct {
  u8 frame[PW_IR_CAPACITY];
  unsigned length;
  u32 token;
  u8 result;
  u8 receipt;
  bool finishing;
  bool partnerMayAct;
  bool saveFailed;
  bool heard;
  u32 grace;
  uint64_t start;
} Link;

u8 *IrPayload(void)
{
  return g_work.irc.packet + IR_HEADER_BYTES;
}

static u16 sum(const u8 *p, unsigned length)
{
  u32 value = 2;
  for (unsigned i = 0; i < length; ++i) {
    if (i != 2 && i != 3) value += (u32)p[i] << ((i & 1) ? 0 : 8);
  }
  value = (u16)value + (value >> 16);
  return value + (value >> 16);
}

static bool intact(const u8 *p, unsigned length)
{
  return length >= IR_HEADER_BYTES && length <= IR_HEADER_BYTES + IR_PAYLOAD_BYTES &&
      sum(p, length) == (p[2] | p[3] << 8);
}

static bool transmit(Link *l, u8 cmd, u8 arg, const void *data, unsigned n)
{
  u8 p[IR_HEADER_BYTES + IR_PAYLOAD_BYTES];
  if (n > IR_PAYLOAD_BYTES) return false;
  p[0] = cmd;
  p[1] = arg;
  memcpy(p + 4, &l->token, 4);
  if (n) memcpy(p + 8, data, n);
  u16 check = sum(p, n + 8);
  p[2] = check;
  p[3] = check >> 8;
  for (unsigned i = 0; i < n + 8; ++i) p[i] ^= PW_IR_TRANSPORT_XOR;
  // A first sighting after a quiet interval can catch a moving
  // beam. Give it about four more degrees at 300°/s before inviting
  // the longer reply. The other player is listening for at least 97 ms.
  bool aligning = (cmd == RESPONSE || cmd == ACK) && pw_host_now_us() - l->start >= WAIT_US;
  return pw_host_ir_send(p, n + 8, aligning ? 14 : 0);
}

static bool send(Link *l, u8 cmd, u8 arg, const void *data, unsigned n)
{
  DisplaySelectBank(((pw_host_now_us() - l->start) / 500000) & 1);
  if (!pw_host_exchange_step()) {
    l->saveFailed = true;
    return false;
  }
  // Return and Collect close at the DS on the pong. A walker can
  // finish as soon as it sees our first PEER_START. In each case
  // the local save still needs one more message from the partner.
  if (cmd == IR_CMD_PEER_START ||
      (cmd == IR_CMD_PING_REPLY && (l->receipt == IR_CMD_WALK_END_ACK ||
                                   l->receipt == IR_CMD_GIFT_COLLECTION_ACK)))
    l->partnerMayAct = true;
  return transmit(l, cmd, arg, data, n);
}

static bool reply(Link *l, u8 cmd)
{
  return send(l, cmd, IR_WALKER_PARAMETER, NULL, 0);
}

// Separate SPI writes for a terminal command and F4 can share a burst.
// Check both headers, both tokens and the exact length before splitting.
static bool closed_together(const Link *l, unsigned n)
{
  const u8 *b = l->frame;
  if (n < 16 || b[n - 8] != CLOSE || b[n - 7] != IR_CONSOLE_PARAMETER ||
      !intact(b + n - 8, 8) || memcmp(b + n - 4, &l->token, 4)) return false;
  switch (b[0]) {
  case IR_CMD_RESET_ALL:
    return n == 16 + DEVICE_ID_BYTES;
  case IR_CMD_GIFT_REJECTED:
    return n == 16 + sizeof(DeviceStatus);
  case IR_CMD_WALK_START_REJECTED:
  case IR_CMD_WALK_END_REJECTED:
  case IR_CMD_WALK_UPDATE_REJECTED:
  case IR_CMD_WALK_END_COMMIT:
  case IR_CMD_GIFT_COLLECTION_COMMIT:
    return n == 16;
  default:
    return false;
  }
}

static int decode(Link *l, int n, Phase phase)
{
  if (n > PW_IR_CAPACITY) return 0;
  for (int i = 0; i < n; ++i) l->frame[i] ^= PW_IR_TRANSPORT_XOR;
  if (n == 1) return (phase == SEARCHING || phase == ACK_SENT) && l->frame[0] == PROBE;
  // A walker can receive our probe during its random wait. It sends
  // its own probe before answering ours. Keep the complete FA/02 and
  // validate it just like a standalone response.
  if (phase == SEARCHING && n == 1 + IR_HEADER_BYTES && l->frame[0] == PROBE &&
      l->frame[1] == RESPONSE && l->frame[2] == IR_WALKER_PARAMETER) {
    memmove(l->frame, l->frame + 1, IR_HEADER_BYTES);
    n = IR_HEADER_BYTES;
  }
  if (phase == LINKED && closed_together(l, n)) n -= 8;
  if (!intact(l->frame, n)) return 0;
  if (phase == LINKED || phase == ACK_SENT) {
    if (memcmp(l->frame + 4, &l->token, 4)) return 0;
    if (l->frame[0] == IR_CMD_PEER_ALREADY_RECORDED && n == 8)
      l->result = IR_RESULT_PEER_ALREADY_SEEN;
  } else if (n != IR_HEADER_BYTES || l->frame[0] != (phase == SEARCHING ? RESPONSE : ACK) ||
             (l->frame[1] != IR_WALKER_PARAMETER &&
              (phase != SEARCHING || l->frame[1] != IR_CONSOLE_PARAMETER))) {
    return 0;
  }
  l->length = n - IR_HEADER_BYTES;
  return n;
}

// One inactivity period can contain many UART bursts. A rejected
// electrical trigger costs only the time it used. Give an unrelated
// byte the walker's fresh idle interval, with one interval of extra
// time shared by the entire search so continuous traffic cannot trap it.
static int listen(Link *l, u32 wait_us, Phase phase)
{
  uint64_t now = pw_host_now_us(), deadline = now + wait_us;
  do {
    int n = pw_host_ir_receive(l->frame, deadline - now);
    if (n == PW_IR_CANCELLED || (!l->finishing && pw_host_ir_cancel())) {
      l->result = IR_RESULT_NONE;
      return PW_IR_CANCELLED;
    }
    if (!n) return 0;
    if (n > 0) {
      l->heard = true;
      int size = decode(l, n, phase);
      if (size) return size;
    }
    now = pw_host_now_us();
    if (n > 0 && (phase == SEARCHING || phase == ANSWERED) && now + WAIT_US > deadline) {
      u32 extra = now + WAIT_US - deadline;
      if (extra > l->grace) extra = l->grace;
      deadline += extra;
      l->grace -= extra;
    }
  } while (now < deadline);
  return 0;
}

static bool receive(Link *l)
{
  return listen(l, WAIT_US, LINKED) >= IR_HEADER_BYTES;
}

static bool packet(const Link *l, u8 cmd, u8 arg, unsigned length)
{
  return l->frame[0] == cmd && l->frame[1] == arg && l->length == length;
}

static bool expect(Link *l, u8 cmd, u8 arg, unsigned length)
{
  return receive(l) && packet(l, cmd, arg, length);
}

static void status(DeviceStatus *s)
{
  EepromMirrorRead(EEPROM_STATUS_PRIMARY, EEPROM_STATUS_BACKUP, (u8 *)s, sizeof(*s));
}

static bool send_status(Link *l, u8 cmd, DeviceStatus s)
{
  pw_mirror_swap(EEPROM_STATUS_PRIMARY, &s, sizeof(s));
  return send(l, cmd, IR_WALKER_PARAMETER, &s, sizeof(s));
}

// A proposed action can be expensive. Run it inside the private working
// image before the final turn. Only its matching command can publish it.
static void prepare(u8 action)
{
  g_state.irResult = IR_RESULT_NONE;
  g_work.irc.work.completionAction = action;
  IrComplete();
  EepromMirrorWrite(EEPROM_SAVE_PRIMARY, EEPROM_SAVE_BACKUP,
                    (u8 *)&g_state.save, sizeof(g_state.save));
  pw_checkpoint();
}

static bool unpack(const u8 *src, unsigned n, u8 page[128])
{
  if (n < 5 || src[0] != 0x10 || src[1] != 128 || src[2] || src[3]) return false;
  unsigned in = 4, out = 0;
  while (out < 128) {
    if (in >= n) return false;
    u8 flags = src[in++];
    for (unsigned bit = 128; bit && out < 128; bit >>= 1) {
      if (in >= n) return false;
      if (flags & bit) {
        if (in + 2 > n) return false;
        unsigned run = (src[in] >> 4) + 3;
        unsigned back = ((src[in] & 15) << 8) + src[in + 1] + 1;
        if (back > out || run > 128 - out) return false;
        in += 2;
        while (run--) {
          page[out] = page[out - back];
          out++;
        }
      } else {
        page[out++] = src[in++];
      }
    }
  }
  return n - in < 4; // Word padding from the DS compressor.
}

static bool upload(Link *l, unsigned dest, unsigned active, unsigned size)
{
  for (unsigned off = 0; off < size; off += 128) {
    unsigned a = dest + off;
    unsigned n = size - off < 128 ? size - off : 128;
    if (!receive(l) || l->frame[1] != a >> 8) return false;
    unsigned count = l->length;
    u8 page[128];
    const u8 *data = l->frame + 8;
    if (l->frame[0] == (a & 128)) {
      if (count != 128) {
        if (!unpack(data, count, page)) return false;
        data = page;
      }
      count = 128;
    } else if (l->frame[0] != ((a & 128) | IR_CMD_PAGE_WRITE_A) ||
               (count != n && count != 128)) {
      return false;
    }
    pw_eeprom_write_raw(a, data, count);
    // Both copies are private. The final native page copy now only needs
    // to change padding, so publication fits in the last turn.
    if (active != dest) pw_eeprom_write_raw(active + off, data, count);
    if (!send(l, IR_CMD_PAGE_REPLY, a >> 8, NULL, 0)) return false;
  }
  return true;
}

static bool serve(Link *l, unsigned address, unsigned length)
{
  while (length) {
    unsigned n = length < 128 ? length : 128;
    const u8 *p = l->frame + 8;
    if (!expect(l, IR_CMD_EEPROM_READ, IR_WALKER_PARAMETER, 3) ||
        (p[0] << 8 | p[1]) != address || p[2] != n) return false;
    u8 page[128];
    pw_eeprom_read_raw(address, page, n);
    if (!send(l, IR_CMD_EEPROM_REPLY, IR_WALKER_PARAMETER, page, n)) return false;
    address += n;
    length -= n;
  }
  return true;
}

static bool same_trainer(const DeviceStatus *local, const DeviceStatus *remote, bool returning)
{
  if (!local->registered || !!local->hasPokemon != returning ||
      local->trainerIdLe != remote->trainerIdLe ||
      local->consoleProtocolLevel > remote->consoleProtocolLevel) return false;
  if (returning)
    return local->pokemonCompatibilityLe == remote->pokemonCompatibilityLe &&
        !((local->pokemonGameVersionLe ^ remote->pokemonGameVersionLe) & ~3u);
  return local->consoleCompatibilityLe == remote->consoleCompatibilityLe &&
      !((local->gameVersionLe ^ remote->gameVersionLe) & ~3u);
}

static bool record_matches(const u8 id[DEVICE_ID_BYTES], unsigned address)
{
  u8 saved[DEVICE_ID_BYTES];
  pw_eeprom_read_raw(address + offsetof(PeerRecords, deviceId), saved, sizeof(saved));
  return !memcmp(saved, id, sizeof(saved));
}

static bool console(Link *l)
{
  DeviceStatus self;
  status(&self);
  self.totalSteps = g_state.save.totalSteps;
  EepromWrite(EEPROM_WALK + offsetof(WalkData, watts), &g_state.save.watts, 2);
  if (!send_status(l, IR_CMD_STATUS_REPLY, self) || !receive(l)) return false;
  u8 request = l->frame[0];
  if (request == IR_CMD_WALK_START_REJECTED || request == IR_CMD_WALK_END_REJECTED ||
      request == IR_CMD_WALK_UPDATE_REJECTED || request == IR_CMD_GIFT_REJECTED) {
    l->result = IR_RESULT_REJECTED;
    return false;
  }
  if (!packet(l, request, IR_CONSOLE_PARAMETER, sizeof(DeviceStatus))) return false;
  DeviceStatus trainer;
  memcpy(&trainer, l->frame + 8, sizeof(trainer));
  u8 commit;
  switch (request) {
  case IR_CMD_WALK_START_REQUEST:
    if (self.registered) return false;
    commit = IR_CMD_WALK_START_COMMIT;
    l->receipt = commit;
    break;
  case IR_CMD_WALK_UPDATE_REQUEST:
    if (!same_trainer(&self, &trainer, false)) return false;
    commit = IR_CMD_WALK_UPDATE_COMMIT;
    l->receipt = commit;
    break;
  case IR_CMD_WALK_END_REQUEST:
    if (!same_trainer(&self, &trainer, true)) return false;
    commit = IR_CMD_WALK_END_COMMIT;
    l->receipt = IR_CMD_WALK_END_ACK;
    break;
  case IR_CMD_GIFT_REQUEST:
    if (!self.registered || self.consoleProtocolLevel > trainer.consoleProtocolLevel) return false;
    commit = IR_CMD_GIFT_COLLECTION_COMMIT;
    l->receipt = IR_CMD_GIFT_COLLECTION_ACK;
    break;
  default:
    return false;
  }
  memcpy(IrPayload(), &trainer, sizeof(trainer));
  StatusApplyTime();
  if (!reply(l, request + 2)) return false;
  if (request == IR_CMD_WALK_START_REQUEST &&
      !upload(l, EEPROM_UI, EEPROM_UI, 0x8c50)) return false;
  if (request == IR_CMD_WALK_START_REQUEST || request == IR_CMD_WALK_UPDATE_REQUEST) {
    if (!upload(l, EEPROM_COURSE_TEMP, EEPROM_COURSE, 0x28be) ||
        !upload(l, EEPROM_RECORD_TEMP, EEPROM_OWN_RECORDS, sizeof(PeerRecords)) ||
        !record_matches(self.deviceId, EEPROM_RECORD_TEMP)) return false;
  }
  if (request == IR_CMD_WALK_END_REQUEST && !serve(l, EEPROM_COURSE, 42)) return false;
  if (request != IR_CMD_WALK_START_REQUEST) {
    if (!serve(l, EEPROM_WALK, sizeof(WalkData))) return false;
    if (request != IR_CMD_GIFT_REQUEST && !serve(l, EEPROM_EVENTS, EEPROM_EVENT_BYTES)) return false;
    if (request != IR_CMD_WALK_UPDATE_REQUEST &&
        !serve(l, EEPROM_PEER_RECORDS + sizeof(PeerRecords),
               PEER_HISTORY_SLOTS * sizeof(PeerRecords))) return false;
  }
  if (!expect(l, IR_CMD_PING_REQUEST, IR_CONSOLE_PARAMETER, 0)) return false;
  l->finishing = true;
  prepare(commit);
  return reply(l, IR_CMD_PING_REPLY) && expect(l, commit, IR_CONSOLE_PARAMETER, 0);
}

typedef struct {
  u16 source, destination, bytes;
} Transfer;

static const Transfer artwork[] = {
  {EEPROM_COURSE + offsetof(CourseResources, pokemonImage), EEPROM_PEER_IMAGE,
   sizeof(((CourseResources *)0)->pokemonImage)},
  {EEPROM_COURSE + offsetof(CourseResources, pokemonName), EEPROM_PEER_NAME,
   sizeof(((CourseResources *)0)->pokemonName)},
  {EEPROM_OWN_RECORDS, EEPROM_PEER_RECORDS, sizeof(PeerRecords)}
};

// The walker which answered the probe pushes all three regions, then
// requests its partner's equivalents. Each direction has one outstanding page.
static bool trade(Link *l, bool lead, bool receiving)
{
  for (unsigned i = 0; i < sizeof(artwork) / sizeof(*artwork); ++i) {
    Transfer t = artwork[i];
    if (!lead && !receiving) {
      if (!serve(l, t.source, t.bytes)) return false;
      continue;
    }
    for (unsigned off = 0; off < t.bytes; off += 128) {
      unsigned src = t.source + off, dst = t.destination + off;
      unsigned n = t.bytes - off < 128 ? t.bytes - off : 128;
      u8 cmd = IR_CMD_PAGE_WRITE_A | (dst & 128);
      if (!receiving) {
        u8 data[128];
        pw_eeprom_read_raw(src, data, n);
        if (!send(l, cmd, dst >> 8, data, n) ||
            !expect(l, IR_CMD_PAGE_REPLY, dst >> 8, 0)) return false;
        continue;
      }
      if (lead) {
        u8 read[3] = {src >> 8, src, n};
        if (!send(l, IR_CMD_EEPROM_READ, IR_WALKER_PARAMETER, read, 3) ||
            !expect(l, IR_CMD_EEPROM_REPLY, IR_WALKER_PARAMETER, n)) return false;
      } else if (!expect(l, cmd, dst >> 8, n)) {
        return false;
      }
      pw_eeprom_write_raw(dst, l->frame + 8, n);
      if (t.destination == EEPROM_PEER_RECORDS)
        pw_eeprom_write_raw(dst + sizeof(PeerRecords), l->frame + 8, n);
      if (!lead && !send(l, IR_CMD_PAGE_REPLY, dst >> 8, NULL, 0)) return false;
    }
  }
  return true;
}

static void peer_info(PeerInfo *info, const DeviceStatus *self)
{
  Pokemon p;
  pw_eeprom_read_raw(EEPROM_COURSE, &p, sizeof(p));
  info->dailySteps = __builtin_bswap32(g_state.dailySteps);
  info->hourSteps = __builtin_bswap16(g_state.hourSteps);
  info->fixedFacing = p.fixedFacing;
  info->idLe = p.idLe;
  info->form = p.form;
  info->sex = p.sex;
  info->shiny = p.shiny;
  info->compatibilityLe = self->consoleCompatibilityLe;
  info->gameVersionLe = self->gameVersionLe;
  memcpy(info->trainerName, self->trainerNameData, sizeof(info->trainerName));
  pw_eeprom_read_raw(EEPROM_COURSE + offsetof(Course, nickname), info->nickname,
                     sizeof(info->nickname));
}

static bool meet(Link *l, bool lead)
{
  DeviceStatus self, other;
  status(&self);
  if (lead) {
    if (!send_status(l, IR_CMD_PEER_STATUS_REQUEST, self) || !receive(l)) return false;
    if (packet(l, IR_CMD_PEER_ALREADY_RECORDED, IR_WALKER_PARAMETER, 0)) {
      l->result = IR_RESULT_PEER_ALREADY_SEEN;
      return false;
    }
    if (!packet(l, IR_CMD_PEER_STATUS_REPLY, IR_WALKER_PARAMETER, sizeof(other))) return false;
  }
  memcpy(&other, l->frame + 8, sizeof(other));
  bool compatible = self.registered && other.registered && other.hasPokemon &&
      self.peerProtocol == other.peerProtocol && !other.firmwareCompatibility;
  if (!compatible || !self.hasPokemon) {
    if (!lead) send_status(l, IR_CMD_PEER_STATUS_REPLY, self);
    l->result = compatible ? IR_RESULT_NO_POKEMON : IR_RESULT_REJECTED;
    return false;
  }
  if (!memcmp(self.deviceId, other.deviceId, DEVICE_ID_BYTES) || SeenPeer(other.deviceId)) {
    reply(l, IR_CMD_PEER_ALREADY_RECORDED);
    l->result = IR_RESULT_PEER_ALREADY_SEEN;
    return false;
  }
  // Rotate while we still own the turn. The first page can follow
  // immediately after our status reply. Abort restores all ten records.
  PeerStoreHistory();
  if (!lead && !send_status(l, IR_CMD_PEER_STATUS_REPLY, self)) return false;
  if (!trade(l, lead, !lead) || !trade(l, lead, lead) ||
      !record_matches(other.deviceId, EEPROM_PEER_RECORDS)) return false;

  PeerInfo info;
  if (!lead && !expect(l, IR_CMD_PEER_INFO, IR_WALKER_PARAMETER, sizeof(info))) return false;
  // Construction preserves the two unused bytes of the preceding payload.
  memcpy(&info, l->frame + 8, sizeof(info));
  peer_info(&info, &self);
  if (lead && (!send(l, IR_CMD_PEER_INFO, IR_WALKER_PARAMETER, &info, sizeof(info)) ||
               !expect(l, IR_CMD_PEER_INFO, IR_WALKER_PARAMETER, sizeof(info)))) return false;
  pw_eeprom_write_raw(EEPROM_PEER_INFO, l->frame + 8, sizeof(info));
  l->finishing = true;
  prepare(IR_CMD_PEER_START);
  if (lead) {
    if (!reply(l, IR_CMD_PEER_START)) return false;
  } else {
    l->receipt = IR_CMD_PEER_START;
    if (!send(l, IR_CMD_PEER_INFO, IR_WALKER_PARAMETER, &info, sizeof(info))) return false;
  }
  return expect(l, IR_CMD_PEER_START, IR_WALKER_PARAMETER, 0);
}

static bool discover(Link *l)
{
  // Identical game saves can have identical random states. Break symmetry
  // between simultaneous probes without advancing the game's PRNG on success.
  u8 id[DEVICE_ID_BYTES];
  pw_host_device_id(id);
  u32 phase = l->start ^ (l->start >> 32);
  for (unsigned i = 0; i < sizeof(id); ++i) phase = (phase ^ id[i]) * 16777619u;
  l->token = __builtin_bswap32(g_state.randomState);
  l->grace = WAIT_US;
  for (unsigned expiry = 1; expiry <= TIMEOUTS; ++expiry) {
    const u8 probe = PROBE ^ PW_IR_TRANSPORT_XOR;
    DisplaySelectBank(((pw_host_now_us() - l->start) / 500000) & 1);
    if (!pw_host_ir_send(&probe, 1, 0)) return false;
    // Rotate through the whole word. With identical saves, distinct
    // words must yield a different wait within eight simultaneous ties.
    u32 slot = (phase >> 28) ^ ((g_state.randomState >> 5) & 15u);
    u32 backoff = expiry < TIMEOUTS ? slot * 96u : 0;
    u32 wait = WAIT_US + (backoff * 1000000u >> 15);
    int n = listen(l, wait, SEARCHING);
    if (n == PW_IR_CANCELLED) return false;
    if (n == IR_HEADER_BYTES) {
      u8 kind = l->frame[1];
      u32 theirs;
      memcpy(&theirs, l->frame + 4, 4);
      if (!reply(l, ACK)) return false;
      l->token ^= theirs;
      if (kind == IR_CONSOLE_PARAMETER) {
        if (!receive(l)) return false;
        if (packet(l, IR_CMD_STATUS_REQUEST, kind, 0)) return console(l);
        // HGSS's confirmed reset is a distinct first command. It carries
        // the console's entropy and closes without waiting for our ID.
        if (!packet(l, IR_CMD_RESET_ALL, kind, DEVICE_ID_BYTES)) return false;
        l->partnerMayAct = true;
        prepare(IR_CMD_RESET_ALL);
        l->receipt = IR_CMD_RESET_ALL;
        return true;
      }
      // If our F8 never reached the walker, its next FC can arrive
      // after the full watch timeout and random pause. Until the first
      // command we can still answer it using our own token.
      n = listen(l, 150000, ACK_SENT);
      if (n != 1)
        return n >= IR_HEADER_BYTES &&
            packet(l, IR_CMD_PEER_STATUS_REQUEST, kind, sizeof(DeviceStatus)) && meet(l, false);
      l->token ^= theirs;
    }
    if (n == 1) {
      if (!reply(l, RESPONSE)) return false;
      n = listen(l, wait, ANSWERED);
      if (n == PW_IR_CANCELLED) return false;
      if (n == IR_HEADER_BYTES) {
        u32 theirs;
        memcpy(&theirs, l->frame + 4, 4);
        l->token ^= theirs;
        return meet(l, true);
      }
    }
    if (expiry < TIMEOUTS) {
      RandomNext();
      phase = (phase << 4) | (phase >> 28);
    }
  }
  l->result = l->heard ? IR_RESULT_CONNECTION_ERROR : IR_RESULT_NO_RESPONSE;
  return false;
}

bool pw_connect_prompt(void)
{
  switch (g_state.view) {
  case VIEW_HOME:
    return !g_state.flags.bits.registered;
  case VIEW_MAIN_MENU:
    return g_state.menuSelection == MENU_CONNECT;
  case VIEW_IR_RESULT:
    return g_state.irResult == IR_RESULT_NO_RESPONSE || g_state.irResult == IR_RESULT_CONNECTION_ERROR;
  default:
    return false;
  }
}

bool pw_showing_ir_result(void)
{
  return g_state.view == VIEW_IR_RESULT;
}

void IrBegin(void)
{
  g_state.events.bits.irRequested = 0;
  g_state.irResult = IR_RESULT_NONE;
}

void IrProtocolTick(void)
{
  RuntimeState before = g_state;
  PresentationState screen = g_ui;
  Link l = {.result = IR_RESULT_CONNECTION_ERROR};
  bool editing = pw_save_changes() && pw_host_exchange_begin();
  bool opened = pw_host_ir_start(editing);
  l.start = pw_host_now_us();
  bool complete = editing && opened && discover(&l);
  bool durable = editing && pw_host_exchange_end(complete);
  bool committed = complete && durable;
  u8 result = committed ? IR_RESULT_NONE
      : complete || (editing && !durable) ? IR_RESULT_CONNECTION_ERROR : l.result;
  PwIrOutcome outcome = l.partnerMayAct ? PW_IR_CHECK_PARTNER : PW_IR_UNCHANGED;
  if (committed) {
    outcome = PW_IR_SAVED;
    pw_eeprom_mark_clean();
    if (l.receipt == IR_CMD_RESET_ALL) {
      u8 id[DEVICE_ID_BYTES];
      EepromMirrorRead(EEPROM_ID_PRIMARY, EEPROM_ID_BACKUP, id, sizeof(id));
      if (!transmit(&l, l.receipt, IR_WALKER_PARAMETER, id, sizeof(id)))
        outcome = PW_IR_REPLY_FAILED;
    } else if (l.receipt && !transmit(&l, l.receipt, IR_WALKER_PARAMETER, NULL, 0)) {
      outcome = PW_IR_REPLY_FAILED;
    }
  } else {
    u32 random = g_state.randomState;
    g_state = before;
    g_ui = screen;
    if (editing) {
      pw_restore_runtime();
      pw_eeprom_mark_clean();
    }
    g_state.randomState = random;
    g_state.irResult = result;
    g_work.irc.work.completionAction = IR_ACTION_NONE;
    IrComplete();
  }
  pw_host_ir_stop(result, outcome, !durable || l.saveFailed);
}
