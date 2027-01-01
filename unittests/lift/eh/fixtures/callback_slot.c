/* The callback may replace *Slot. Preserve the pointer read before it ran
   as well as the returned pointer and the one in the slot afterwards. */
#include "callback_slot.h"

unsigned apply(unsigned A, unsigned B, unsigned C, unsigned D, Action Fn,
               Word **Slot, Word *Next) {
  Word *Before = *Slot;
  Word *Result = Fn(A, B, C, D, Slot, Next);
  Word *After = *Slot;
  ((unsigned char *)Result)[2] ^= (unsigned char)B;
  ((unsigned char *)After)[6] ^= (unsigned char)C;
  ((unsigned char *)Before)[0] ^= (unsigned char)D;
  return (Before == Result) + 2 * (After == Next) + 4 * (After == Result) +
         8 * (After == Before);
}
