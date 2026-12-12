#pragma once
#include "hgss.h"

// Synthetic console records in the wire format, shared by the optical bench
// and game tests. PRNG payloads alternate with sparse tiles and repeated motifs.
void console_data(HgssJob *job, uint32_t seed, bool packed);
void check_strolls(void);
