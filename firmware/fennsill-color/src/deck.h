#pragma once

#include <stddef.h>
#include <stdint.h>

// One scheduled card replaces the card with the same slot. An empty slot is
// the one-shot card in front of the deck. At most 5 cards.
// deck_store returns 1 stored, 0 malformed, -1 deck full.
int deck_store(const uint8_t *blob, size_t len);
bool deck_active();
void deck_poll();
