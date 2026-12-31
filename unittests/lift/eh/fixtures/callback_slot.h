/* Shared declaration for the caller and the wrapper in their separate units. */
#ifndef NEVERD_FIXTURES_CALLBACK_SLOT_H
#define NEVERD_FIXTURES_CALLBACK_SLOT_H

typedef unsigned long long Word;
typedef Word *(*Action)(unsigned, unsigned, unsigned, unsigned, Word **,
                        Word *);

unsigned apply(unsigned A, unsigned B, unsigned C, unsigned D, Action Fn,
               Word **Slot, Word *Next);

#endif
