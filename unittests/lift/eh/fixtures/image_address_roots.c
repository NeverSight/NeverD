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

static const char OtherLabel[] = "blue";
const char *root(int Alt) { return Alt ? OtherLabel : Label; }
const char *part(int Alt, unsigned Index) {
  const char *P = Alt ? OtherLabel : Label;
  return P + (Index & 3);
}

static const unsigned Grid[] = {1,  2,  3,  4,  8,  9,  12,  17,
                                20, 33, 44, 59, 80, 92, 105, 128};
const unsigned *grid(void) { return Grid; }
const unsigned *cell(unsigned Row, unsigned Col) {
  const unsigned *Base = Grid + (Row & 3) * 4;
  return Base + (Col & 3);
}

const unsigned *back(unsigned Row, unsigned Col) {
  const unsigned *End = Grid + (Row & 3) * 4 + 3;
  return End - (Col & 3);
}

static const char *SavedText;
static const unsigned *SavedWords;
void save_readonly(unsigned Index) {
  SavedText = Label + (Index & 3);
  SavedWords = Values + (Index & 3);
}
const char *load_text(void) { return SavedText; }
const unsigned *load_words(void) { return SavedWords; }
void publish_readonly(const char **Text, const unsigned **Words) {
  *Text = Label + 1;
  *Words = Values + 2;
}

const unsigned *spilled_value(unsigned Index) {
  const unsigned *volatile P = Values + 2;
  return P + (Index & 1);
}

static volatile unsigned Queries;
unsigned queries(void) { return Queries; }
const char *optional_text(unsigned Present) {
  ++Queries;
  return Present ? Label + 1 : 0;
}
const unsigned *optional_values(unsigned Present) {
  return Present ? Values + 2 : 0;
}

const unsigned *default_value(const unsigned *Other) {
  return Other ? Other : Values + 2;
}

extern const unsigned *request_word(void);
const unsigned *requested(unsigned Fetch) {
  const unsigned *Word = Fetch ? request_word() : Values + 2;
  ++Queries;
  return Word;
}

/* Both paths call request_word. Only one returns the call result. */
const unsigned *after_request(unsigned UseResult) {
  const unsigned *Word = request_word();
  return UseResult ? Word : Values + 2;
}

extern unsigned replace_word(const unsigned **Slot, unsigned Pick);
const unsigned *before_replace(const unsigned **Slot, unsigned Pick) {
  const unsigned *Saved = *Slot;
  return replace_word(Slot, Pick) ? Saved : Values + 2;
}

static const unsigned *Previous;
const unsigned *exchanged(unsigned Pick, const unsigned *Next) {
  const unsigned *Result;
  if (Pick == 0)
    Result = Values + 2;
  else if (Pick == 1)
    Result = Previous;
  else
    Result = request_word();
  Previous = Next;
  return Result;
}
