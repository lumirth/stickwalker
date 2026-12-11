#include "types.h"
#include <stddef.h>
#include "pokewalker_host.h"
#include "project.h"
#include "support/lib_common.h"
#include "support/scratch.h"

/* Native pointers for scratch storage. */
static _Alignas(8) u8 scratch_buffer[2048];
void pw_port_ScratchReset(void)
{
  g_state.scratchCursor = 0;
}
extern __typeof__(pw_port_ScratchReset) ScratchReset
  __attribute__((alias("pw_port_ScratchReset")));

void *pw_port_ScratchAlloc(u16 byteCount)
{
  u16 at = g_state.scratchCursor;
  u32 next = (u32)at + byteCount;
  if (next > sizeof(scratch_buffer)) {
    pw_host_fault("Pokewalker scratch capacity exceeded");
    return scratch_buffer;
  }
  g_state.scratchCursor = (u16)((next + 3) & ~3u);
  return scratch_buffer + at;
}
extern __typeof__(pw_port_ScratchAlloc) ScratchAlloc
  __attribute__((alias("pw_port_ScratchAlloc")));
