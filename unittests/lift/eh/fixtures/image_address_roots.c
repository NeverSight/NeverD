/* Separate translation unit. The caller can only learn these addresses
   from the result registers, even when it is optimized. */
static const char Label[] = "kept";
static const unsigned Values[] = {65, 66, 67, 68};
static unsigned Current[] = {7, 11, 13};

const char *label(void) { return Label; }
const unsigned *values(void) { return Values + 1; }
unsigned *current(void) { return Current + 1; }
const unsigned *word_at(unsigned Index) { return Values + (Index & 3); }
const char *text_at(unsigned Index) { return Label + (Index & 3); }
