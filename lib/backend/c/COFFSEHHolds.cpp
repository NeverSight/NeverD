//===- COFFSEHHolds.cpp - Keeping values over a faulting __try ------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Reads the statements of a printed `__try` back and finds the places its
/// hold needs an edge at.
//===----------------------------------------------------------------------===//

#include "COFFSEHHolds.h"

#include "COFFSEHFaults.h"
#include "COFFSEHTransfer.h"
#include "CSourceRecorder.h"
#include "X86/X86SEHStates.h"

#include "neverd/backend/Limits.h"

#include "llvm/ADT/DenseMap.h"
#include "llvm/ADT/STLExtras.h"
#include "llvm/ADT/SmallVector.h"
#include "llvm/ADT/StringMap.h"
#include "llvm/ADT/StringSwitch.h"
#include "llvm/Support/SaveAndRestore.h"

#include <deque>

namespace neverd::c_stub {

using csyntax::Token;
using csyntax::TokenKind;

namespace {

constexpr llvm::StringLiteral EmptyEdge = "__neverd_seh_edge();";
/// One that is a call, for a definition that cannot have an inline assembly.
constexpr llvm::StringLiteral CalledEdge = "__neverd_seh_hold();";

/// Whether control does not come back from \p Name, which is no call Clang
/// sees a way to the handler in.
bool endsControl(llvm::StringRef Name) {
  return llvm::StringSwitch<bool>(Name)
      .Cases({"__assume", "__builtin_trap", "__builtin_unreachable",
              "__builtin_verbose_trap", "__fastfail", "__ud2"},
             true)
      .Default(false);
}

/// Finds the edges of a definition's holds, and on 32-bit x86 those that put
/// the number right that tells the runtime which `__try` the code is in
/// (X86SEHStates.h).
class EdgeFinder {
public:
  EdgeFinder(llvm::StringRef Text, llvm::ArrayRef<Token> Tokens,
             const llvm::StringSet<> *Routines)
      : Text(Text), Tokens(Tokens), Routines(Routines) {}

  bool find();
  /// The same for the definition whose first token is the first one from the
  /// byte \p From on, with the numbers of all its `__try`s.
  bool findWithStates(size_t From);
  SEHEdges take();

private:
  /// The body of a `__try`, by its braces.
  struct Region {
    size_t Begin;
    size_t End;

    bool contains(size_t At) const { return Begin < At && At < End; }
  };
  /// What is known of the number where the code goes on, by all the ways
  /// that lead there. What holds for one of them holds where they meet.
  struct Number {
    /// Whether any way leads there. Alone it says that a call wrote the
    /// number last, and the right one.
    bool Reached = false;
    /// Whether it may be another one.
    bool Unsure = false;
    /// Whether a loop, a jump or a handler lies behind that call. Clang then
    /// may have written the number of the next call already.
    bool Loose = false;
    /// Whether, if so, something may have raised since.
    bool Raised = false;

    Number &operator|=(const Number &Other) {
      Reached |= Other.Reached;
      Unsure |= Other.Unsure;
      Loose |= Other.Loose;
      Raised |= Other.Raised;
      return *this;
    }
    bool operator==(const Number &) const = default;
  };
  /// The number behind a call that wrote the right one.
  static constexpr Number Settled{true, false, false, false};
  /// What is known where nothing is.
  static constexpr Number Unknown{true, true, true, true};
  /// What the jumps of one kind go to.
  struct Exit {
    /// The bodies of `__try`s it stands in.
    unsigned Tries = 0;
    Number State;
  };
  /// Where an edge can go before what runs next: the statement from \p Begin
  /// to \p End. The end says nothing of one that stands in a list.
  struct Place {
    size_t Begin;
    size_t End;
    bool InList;
  };
  /// What a statement of one function stands in.
  struct Around {
    /// The innermost region with a hold.
    const Region *Held = nullptr;
    /// Whether the statement a `break`, and the loop a `continue` belongs to
    /// lies in that region too.
    bool Breaks = false;
    bool Continues = false;
    /// The bodies of `__try`s around it, up to the function it is in.
    unsigned Tries = 0;
    /// Whether a block around it in the innermost of them has a variable. Its
    /// life ends with a jump out.
    bool Variables = false;
    /// What the choice of a `switch` leaves to its labels.
    Number Choice = Unknown;
    Exit *Break = nullptr;
    Exit *Continue = nullptr;
    Exit *Leave = nullptr;
  };
  struct Jump {
    size_t Begin;
    size_t End;
    const Region *From;
    bool InList;
    /// Whether nothing is between it and a call that is a way to the handler.
    bool AfterCall;
  };

  bool isPunctuator(size_t At, llvm::StringRef Spelling) const {
    return Tokens[At].isPunctuator(Spelling);
  }
  bool isWord(size_t At, llvm::StringRef Spelling) const {
    return Tokens[At].is(TokenKind::Identifier, Spelling);
  }

  bool matchBrackets();
  /// Put in the edges before the jumps, now that each label is known.
  void edgesBeforeJumps();
  /// Whether \p At is the `__try` of a region with a hold.
  bool beginsHeld(size_t At) const;

  // Each of these reads what begins at \p At and leaves \p At behind it. They
  // answer false where it is nothing they know.
  bool statement(size_t &At, Around Here, bool InList, bool AfterCall = false);
  bool list(size_t &At, Around Here);
  bool labels(size_t &At, const Around &Here, bool &Any);
  bool branch(size_t &At, Around Here, bool InList);
  bool loop(size_t &At, Around Here, bool InList);
  bool choice(size_t &At, Around Here, bool InList);
  bool guarded(size_t &At, Around Here);
  bool leaves(size_t &At, Around Here, bool InList, bool AfterCall);
  bool plain(size_t &At, Around Here, bool InList, bool AfterCall);
  /// The declaration from \p Begin to its `;` at \p End.
  bool declaration(size_t Begin, size_t End, const Around &Here,
                   const Place &Statement);

  /// Whether the statement from \p Begin to its `;` before \p End is a call
  /// the compiler keeps, which is a way to the handler itself.
  bool isKeptCall(size_t Begin, size_t End) const;
  /// Whether computing the tokens from \p Begin to \p End cannot fault.
  bool cannotFault(size_t Begin, size_t End) const;

  void insert(size_t At, const llvm::Twine &What) {
    Insertions.push_back({At, What.str()});
  }
  size_t endOf(size_t At) const {
    return Tokens[At].Offset + Tokens[At].Text.size();
  }
  /// The blanks the line that \p Offset lies on begins with.
  std::string indentation(size_t Offset) const;
  /// Put an edge before the statement from \p Begin to \p End, which stands
  /// in a list of them or is all another one runs.
  void edgeBefore(size_t Begin, size_t End, bool InList);
  /// Put one into the body, from \p Begin to \p End, of a loop.
  void edgeInto(size_t Begin, size_t End);
  /// Put one before each part of the tokens from \p Begin to \p End that
  /// control does not come back from.
  void edgesBeforeEnds(size_t Begin, size_t End, const Around &Here);

  /// The code of the tokens from \p Begin to \p End runs next, and, where
  /// \p Leaves, then what has another number. An edge it needs goes to
  /// \p Before, or into the expression they are. \p Edged says that one is
  /// there.
  void runs(size_t Begin, size_t End, const Around &Here,
            std::optional<Place> Before = std::nullopt, bool Edged = false,
            bool Leaves = false);
  /// What begins at \p Begin leads to a call with another number, and ends
  /// before \p End. Put an edge before it where Clang may write that too early.
  /// \returns whether it did.
  bool settleBefore(size_t Begin, size_t End, bool InList);
  /// Control leaves for what \p To stands for.
  void leaveFor(Exit *To, const Around &Here);
  /// What the number is behind the end of the blocks around \p Here, or a jump
  /// out of them.
  Number behindBlocks(const Around &Here) const {
    Number Behind = State;
    Behind.Unsure |= States && Here.Variables && State.Reached;
    return Behind;
  }
  /// What the ways bring to the label or the loop at \p Head, but for the
  /// one from what stands before it.
  Number broughtTo(size_t Head) const {
    return EveryHeadUnknown ? Unknown : Heads.lookup(Head);
  }
  /// One of them brings \p Taken.
  void bring(size_t Head, const Number &Taken) {
    Number Known = broughtTo(Head);
    Known |= Taken;
    if (Known == broughtTo(Head))
      return;
    Heads[Head] = Known;
    Done = false;
  }

  llvm::StringRef Text;
  llvm::ArrayRef<Token> Tokens;
  const llvm::StringSet<> *Routines;
  /// What an edge is here.
  llvm::StringRef Edge = EmptyEdge;
  /// For each opening bracket its closing one.
  std::vector<size_t> Close;
  std::deque<Region> Regions;
  std::vector<Jump> Jumps;
  llvm::StringMap<size_t> Labels;
  std::vector<TextInsertion> Insertions;
  X86UnwindingCalls Calls = 0;
  unsigned Depth = 0;

  /// What the text does to the number, where Clang keeps one.
  std::optional<X86SEHStates> States;
  Number State = Settled;
  std::vector<Region> Bodies;
  /// Each `goto`, and the number it takes along.
  std::vector<std::pair<size_t, Number>> Ways;
  /// What the readings so far found that the ways bring to each label and
  /// loop.
  llvm::DenseMap<size_t, Number> Heads;
  bool EveryHeadUnknown = false;
  bool Done = true;
};

bool EdgeFinder::matchBrackets() {
  Close.assign(Tokens.size(), 0);
  llvm::SmallVector<size_t, 16> Open;
  for (size_t I = 0; I < Tokens.size(); ++I) {
    if (Tokens[I].Kind != TokenKind::Punctuator)
      continue;
    const llvm::StringRef Opening =
        llvm::StringSwitch<llvm::StringRef>(Tokens[I].Text)
            .Case(")", "(")
            .Case("]", "[")
            .Case("}", "{")
            .Default("");
    if (isPunctuator(I, "(") || isPunctuator(I, "[") || isPunctuator(I, "{")) {
      Open.push_back(I);
    } else if (!Opening.empty()) {
      if (Open.empty() || Tokens[Open.back()].Text != Opening)
        return false;
      Close[Open.pop_back_val()] = I;
    }
  }
  return Open.empty();
}

bool EdgeFinder::beginsHeld(size_t At) const {
  return isWord(At, "__try") && isPunctuator(At + 1, "{") &&
         isWord(At + 2, SEHHoldName);
}

bool EdgeFinder::find() {
  if (!matchBrackets())
    return false;
  size_t Holds = llvm::count_if(Tokens, [](const Token &T) {
    return T.is(TokenKind::Identifier, SEHHoldName);
  });
  for (size_t At = 0; Holds && At < Tokens.size();) {
    if (!beginsHeld(At)) {
      ++At;
      continue;
    }
    if (!guarded(At, {}))
      return false;
  }
  // Each hold begins a region that was read.
  return Regions.size() == Holds;
}

bool EdgeFinder::findWithStates(size_t From) {
  if (!matchBrackets())
    return false;
  States.emplace(Tokens, Close, Routines);
  if (!X86SEHStates::allowsAssembly(Tokens))
    Edge = CalledEdge;
  const size_t Holds = llvm::count_if(Tokens, [](const Token &T) {
    return T.is(TokenKind::Identifier, SEHHoldName);
  });
  size_t Body = 0;
  while (Tokens[Body].Kind != TokenKind::End &&
         (Tokens[Body].Offset < From || !isPunctuator(Body, "{")))
    ++Body;
  if (Tokens[Body].Kind == TokenKind::End)
    return false;
  // What a way brings to a label or to the head of a loop is known once it
  // was read. Each reading but the last finds more of that.
  for (unsigned Reading = 0;; ++Reading) {
    Regions.clear();
    Jumps.clear();
    Labels.clear();
    Insertions.clear();
    Calls = 0;
    Bodies.clear();
    Ways.clear();
    State = Settled;
    Done = true;
    size_t At = Body;
    if (!list(At, {}))
      return false;
    for (const auto &[Goto, Taken] : Ways) {
      const auto Label = Labels.find(Tokens[Goto + 1].Text);
      if (Label == Labels.end())
        return false;
      Number Brought = Taken;
      Brought.Unsure |=
          Taken.Reached &&
          llvm::any_of(Bodies, [&, Goto = Goto](const Region &Try) {
            return Try.contains(Goto) && !Try.contains(Label->second);
          });
      bring(Label->second, Brought);
    }
    if (Done)
      return Regions.size() == Holds;
    EveryHeadUnknown = Reading == limits::backend::kMaxSEHStateReadings;
  }
}

void EdgeFinder::edgesBeforeJumps() {
  for (const Jump &J : Jumps) {
    const auto Label = Labels.find(Tokens[J.Begin + 1].Text);
    const bool Onward = Label != Labels.end() && Label->second > J.Begin &&
                        Label->second < J.From->End;
    if (!Onward && !J.AfterCall)
      edgeBefore(J.Begin, J.End, J.InList);
  }
}

SEHEdges EdgeFinder::take() {
  edgesBeforeJumps();
  llvm::stable_sort(Insertions,
                    [](const TextInsertion &A, const TextInsertion &B) {
                      return A.At < B.At;
                    });
  return {std::move(Insertions), Calls};
}

std::string EdgeFinder::indentation(size_t Offset) const {
  const size_t Line = Text.rfind('\n', Offset);
  std::string Blanks;
  for (size_t I = Line == llvm::StringRef::npos || Line >= Offset ? 0
                                                                  : Line + 1;
       I < Text.size();) {
    if (const size_t Mark = CSourceRecorder::markLength(Text.substr(I)))
      I += Mark;
    else if (Text[I] == ' ' || Text[I] == '\t')
      Blanks += Text[I++];
    else
      break;
  }
  return Blanks;
}

void EdgeFinder::edgeBefore(size_t Begin, size_t End, bool InList) {
  const Token &First = Tokens[Begin];
  if (!InList) {
    insert(First.Offset, "{ " + Edge + " ");
    insert(endOf(End - 1), " }");
  } else if (First.LineStart) {
    const size_t Line = Text.rfind('\n', First.Offset);
    size_t At = Line == llvm::StringRef::npos ? 0 : Line + 1;
    // What is printed before has no part in it.
    At += CSourceRecorder::endMarksLength(Text.substr(At));
    insert(At, indentation(First.Offset) +
                   (First.isPunctuator("}") ? "    " : "") + Edge + "\n");
  } else {
    insert(First.Offset, Edge + " ");
  }
}

void EdgeFinder::edgeInto(size_t Begin, size_t End) {
  if (isPunctuator(Begin, "{"))
    insert(endOf(Begin),
           "\n" + indentation(Tokens[Begin].Offset) + "    " + Edge);
  else
    edgeBefore(Begin, End, /*InList=*/false);
}

void EdgeFinder::edgesBeforeEnds(size_t Begin, size_t End, const Around &Here) {
  if (!Here.Held)
    return;
  for (size_t I = Begin; I < End; ++I)
    if (Tokens[I].Kind == TokenKind::Identifier &&
        endsControl(Tokens[I].Text) && isPunctuator(I + 1, "(")) {
      insert(Tokens[I].Offset, "(" + Edge.drop_back() + ", ");
      insert(endOf(Close[I + 1]), ")");
    }
}

bool EdgeFinder::isKeptCall(size_t Begin, size_t End) const {
  const Token &Callee = Tokens[Begin];
  return Callee.Kind == TokenKind::Identifier && isPunctuator(Begin + 1, "(") &&
         Close[Begin + 1] + 2 == End && isKeptRoutine(Callee.Text, Routines);
}

void EdgeFinder::runs(size_t Begin, size_t End, const Around &Here,
                      std::optional<Place> Before, bool Edged, bool Leaves) {
  if (!States || !State.Reached)
    return;
  using Effect = X86SEHStates::Effect;
  const bool Raises = States->mayRaise(Begin, End, /*InTry=*/Here.Tries != 0);
  // Elsewhere nothing makes it wrong: what is no `__try` has the number that
  // an assembly is given.
  const Effect Does = Here.Tries ? States->effectOf(Begin, End) : Effect::None;
  if (Edged) {
    State = Settled;
  } else if ((State.Unsure && Raises) ||
             ((Leaves || Does == Effect::Loses) &&
              (State.Raised || (State.Loose && Raises)))) {
    if (Before) {
      edgeBefore(Before->Begin, Before->End, Before->InList);
    } else {
      insert(Tokens[Begin].Offset, "(" + Edge.drop_back() + ", ");
      insert(endOf(End - 1), ")");
    }
    State = Settled;
  }
  State.Raised |= State.Loose && Raises;
  if (!Here.Tries)
    return;
  Calls |= States->makeUnwinding(
      Begin, End,
      [&](size_t At, const llvm::Twine &What) { insert(At, What); });
  switch (Does) {
  case Effect::None:
    break;
  case Effect::Sets:
    State = Settled;
    break;
  case Effect::Loses:
    State = Settled;
    State.Unsure = true;
    break;
  }
}

bool EdgeFinder::settleBefore(size_t Begin, size_t End, bool InList) {
  if (!States || !State.Raised)
    return false;
  edgeBefore(Begin, End, InList);
  State = Settled;
  return true;
}

void EdgeFinder::leaveFor(Exit *To, const Around &Here) {
  if (To) {
    To->State |= behindBlocks(Here);
    To->State.Unsure |= State.Reached && Here.Tries != To->Tries;
  }
  State = {};
}

bool EdgeFinder::cannotFault(size_t Begin, size_t End) const {
  for (size_t I = Begin; I < End; ++I) {
    const Token &T = Tokens[I];
    if (T.Kind == TokenKind::Identifier) {
      if (isPunctuator(I + 1, "(") && !endsControl(T.Text))
        return false;
      continue;
    }
    if (T.Kind != TokenKind::Punctuator)
      continue;
    if (T.Text == "[" || T.Text == "/" || T.Text == "%" || T.Text == "{" ||
        (T.Text == "->" && !(States && I && States->isOwnPointer(I - 1))))
      return false;
    // A `*` that is no part of a cast to a pointer, and does not multiply.
    if (T.Text == "*" && !isPunctuator(I + 1, ")") &&
        !isPunctuator(I + 1, "*") &&
        (I == Begin || Tokens[I - 1].Kind == TokenKind::Punctuator) &&
        !(States && States->ownAddressAt(I + 1)))
      return false;
  }
  return true;
}

bool EdgeFinder::labels(size_t &At, const Around &Here, bool &Any) {
  while (Tokens[At].Kind == TokenKind::Identifier) {
    if (isWord(At, "case")) {
      for (++At; !isPunctuator(At, ":"); ++At) {
        if (Tokens[At].Kind == TokenKind::End || isPunctuator(At, ";") ||
            isPunctuator(At, "{") || isPunctuator(At, "?"))
          return false;
        if (Close[At])
          At = Close[At];
      }
      State |= Here.Choice;
    } else if (!isPunctuator(At + 1, ":")) {
      break;
    } else if (!isWord(At, "default")) {
      // One name for two places tells of neither.
      if (!Labels.try_emplace(Tokens[At].Text, At).second)
        return false;
      // A jump back may make a loop of it.
      State |= broughtTo(At);
      State.Loose |= State.Reached;
      ++At;
    } else {
      State |= Here.Choice;
      ++At;
    }
    ++At;
    Any = true;
  }
  return true;
}

bool EdgeFinder::list(size_t &At, Around Here) {
  const size_t End = Close[At];
  bool Declares = false;
  // Whether every way to the next statement comes from a call that is a way
  // to the handler.
  bool AfterCall = false;
  for (++At; At < End;) {
    bool Labelled = false;
    if (!labels(At, Here, Labelled))
      return false;
    if (At >= End)
      break;
    const size_t Begin = At;
    if (!statement(At, Here, /*InList=*/true, AfterCall && !Labelled))
      return false;
    AfterCall = isKeptCall(Begin, At);
    if (States && Here.Tries && States->declares(Begin))
      Here.Variables = Declares = true;
  }
  if (At != End)
    return false;
  ++At;
  if (Declares) {
    settleBefore(End, End, /*InList=*/true);
    State = behindBlocks(Here);
  }
  return true;
}

bool EdgeFinder::branch(size_t &At, Around Here, bool InList) {
  std::optional<Place> Before;
  if (InList)
    Before = {At, At, InList};
  // What the arms leave behind them.
  Number Behind;
  while (true) {
    const size_t Test = At + 1;
    if (!isPunctuator(Test, "("))
      return false;
    edgesBeforeEnds(Test, Close[Test], Here);
    runs(Test + 1, Close[Test], Here, Before);
    const Number Tested = State;
    At = Close[Test] + 1;
    if (!statement(At, Here, /*InList=*/false))
      return false;
    Behind |= State;
    State = Tested;
    if (!isWord(At, "else"))
      break;
    ++At;
    if (!isWord(At, "if")) {
      if (!statement(At, Here, /*InList=*/false))
        return false;
      break;
    }
    // The test behind an `else` runs behind the one before it.
    Before.reset();
  }
  State |= Behind;
  return true;
}

bool EdgeFinder::loop(size_t &At, Around Here, bool InList) {
  const size_t Loop = At;
  const bool Tested = isWord(At, "do");
  // The test of the loop, and for a `for` what runs before the next one.
  size_t Test = At + 1, TestEnd = 0, Step = 0, StepEnd = 0;
  const auto Always = [&] {
    return Test == TestEnd ||
           (Test + 1 == TestEnd && Tokens[Test].Kind == TokenKind::Number &&
            Tokens[Test].Text != "0");
  };
  // What the state is where the loop ends by its test.
  Number Ended;
  const auto RunTest = [&] {
    runs(Test, TestEnd, Here);
    if (!Always())
      Ended |= State;
  };
  // `do ... while (0)` comes by once.
  bool Repeats = true;
  if (Tested) {
    if (!isPunctuator(At + 1, "{"))
      return false;
    const size_t While = Close[At + 1] + 1;
    Repeats = !(isWord(While, "while") && isPunctuator(While + 1, "(") &&
                Close[While + 1] == While + 3 &&
                Tokens[While + 2].is(TokenKind::Number, "0"));
  }
  // Each other round then begins with an edge. None comes without a call.
  const bool Edged = Here.Held && Repeats;
  // A jump may lead into it past its head.
  const auto Enter = [&] {
    State |= broughtTo(Loop);
    State.Loose |= State.Reached && Repeats && !Edged;
  };
  if (!Tested) {
    const size_t Open = At + 1;
    if (!isPunctuator(Open, "("))
      return false;
    edgesBeforeEnds(Open, Close[Open], Here);
    ++Test;
    TestEnd = Close[Open];
    if (isWord(At, "for")) {
      llvm::SmallVector<size_t, 2> Ends;
      for (size_t I = Test; I < Close[Open]; ++I) {
        if (Close[I])
          I = Close[I];
        else if (isPunctuator(I, ";"))
          Ends.push_back(I);
      }
      if (Ends.size() != 2 || (States && States->declares(Test)))
        return false;
      std::optional<Place> Before;
      if (InList)
        Before = {Loop, Loop, InList};
      runs(Test, Ends[0], Here, Before);
      Test = Ends[0] + 1;
      TestEnd = Ends[1];
      Step = Ends[1] + 1;
      StepEnd = Close[Open];
    }
    Enter();
    RunTest();
    At = Close[Open];
  } else {
    Enter();
  }
  ++At;
  const size_t Begin = At;
  if (Edged && State.Reached)
    State = Settled;
  Around Inside = Here;
  Inside.Breaks = Inside.Continues = true;
  Exit Break{Here.Tries, {}}, Continue{Here.Tries, {}};
  Inside.Break = &Break;
  Inside.Continue = &Continue;
  if (!statement(At, Inside, /*InList=*/false))
    return false;
  State |= Continue.State;
  const size_t End = At;
  if (Tested) {
    const size_t Open = At + 1;
    if (!isWord(At, "while") || !isPunctuator(Open, "("))
      return false;
    edgesBeforeEnds(Open, Close[Open], Here);
    Test = Open + 1;
    TestEnd = Close[Open];
    RunTest();
    At = Close[Open] + 1;
    if (!isPunctuator(At, ";"))
      return false;
    ++At;
    if (!Repeats) {
      State = Ended;
      State |= Break.State;
      return true;
    }
  } else if (Step) {
    runs(Step, StepEnd, Here);
  }
  bring(Loop, State);
  State = Ended;
  State |= Break.State;
  if (Edged)
    edgeInto(Begin, End);
  return true;
}

bool EdgeFinder::choice(size_t &At, Around Here, bool InList) {
  const size_t Open = At + 1;
  if (!isPunctuator(Open, "("))
    return false;
  std::optional<Place> Before;
  if (InList)
    Before = {At, At, InList};
  edgesBeforeEnds(Open, Close[Open], Here);
  runs(Open + 1, Close[Open], Here, Before);
  const Number Chosen = State;
  At = Close[Open] + 1;
  Exit Break{Here.Tries, {}};
  Around Inside = Here;
  Inside.Breaks = true;
  Inside.Choice = Chosen;
  Inside.Break = &Break;
  if (!statement(At, Inside, /*InList=*/false))
    return false;
  State |= Break.State;
  State |= Chosen;
  return true;
}

bool EdgeFinder::guarded(size_t &At, Around Here) {
  Around Inside = Here;
  if (beginsHeld(At)) {
    Regions.push_back({At + 1, Close[At + 1]});
    Inside.Held = &Regions.back();
    Inside.Breaks = Inside.Continues = false;
  }
  ++At;
  if (!isPunctuator(At, "{"))
    return false;
  // Clang writes the number of the `__try` where it begins.
  const bool Reached = State.Reached;
  if (Reached)
    State = Settled;
  Bodies.push_back({At, Close[At]});
  const bool Empty = Close[At] == At + 1;
  Exit Leave{Here.Tries, {}};
  Inside.Tries = Here.Tries + 1;
  Inside.Variables = false;
  Inside.Leave = &Leave;
  if (!list(At, Inside))
    return false;
  // Whether control goes on behind the end of the body.
  const bool Ends = State.Reached || Leave.State.Reached;
  if (isWord(At, "__except")) {
    // The runtime enters a handler with the number of what is around the
    // `__try`, which Clang does not know.
    State = {Reached, false, Reached, false};
    // The filter is a function of its own.
    if (!isPunctuator(At + 1, "("))
      return false;
    const size_t Filter = At + 2;
    At = Close[At + 1] + 1;
    if (!isPunctuator(At, "{") || !list(At, Here))
      return false;
    // Up to the next call the code is still in the `__try`. One that never
    // handles anything leaves that to what is around it.
    const bool Passes = Empty && Close[Filter - 1] == Filter + 1 &&
                        Tokens[Filter].is(TokenKind::Number, "0");
    if (Ends)
      State |= {true, !Passes, true, false};
    return true;
  }
  // So is what a `__finally` runs. In a `__try` that is called. Elsewhere it
  // may be expanded, and then runs with the number the body ends with.
  if (!isWord(At, "__finally") || !isPunctuator(At + 1, "{"))
    return false;
  ++At;
  const bool Called = Here.Tries != 0;
  State = {Reached, Reached && !Called, Reached && !Called, false};
  if (!list(At, {}))
    return false;
  if (!Ends)
    State = {};
  else if (Called)
    State = Settled;
  return true;
}

bool EdgeFinder::leaves(size_t &At, Around Here, bool InList, bool AfterCall) {
  const size_t Begin = At;
  while (!isPunctuator(At, ";")) {
    if (Tokens[At].Kind == TokenKind::End || isPunctuator(At, "}"))
      return false;
    At = Close[At] ? Close[At] + 1 : At + 1;
  }
  const size_t End = At++;
  if (isWord(Begin, "goto")) {
    if (Tokens[Begin + 1].Kind != TokenKind::Identifier)
      return false;
    if (Here.Tries && settleBefore(Begin, At, InList))
      AfterCall = true;
    if (Here.Held)
      Jumps.push_back({Begin, At, Here.Held, InList, AfterCall});
    Ways.push_back({Begin, behindBlocks(Here)});
    State = {};
    return true;
  }
  if (isWord(Begin, "return")) {
    const Place Statement{Begin, At, InList};
    if (!Here.Held) {
      runs(Begin + 1, End, Here, Statement, /*Edged=*/false,
           /*Leaves=*/Here.Tries != 0);
      State = {};
      return true;
    }
    // What the result needs is computed behind the edge.
    if (!cannotFault(Begin + 1, End))
      return false;
    edgesBeforeEnds(Begin + 1, End, Here);
    if (!AfterCall)
      edgeBefore(Begin, At, InList);
    runs(Begin + 1, End, Here, Statement, /*Edged=*/true);
    State = {};
    return true;
  }
  if (End != Begin + 1)
    return false;
  // A `__leave` goes to the end of the innermost `__try`.
  Exit *To = isWord(Begin, "__leave") ? Here.Leave
             : isWord(Begin, "break") ? Here.Break
                                      : Here.Continue;
  if (!isWord(Begin, "__leave") && Here.Held && !AfterCall &&
      !(isWord(Begin, "break") ? Here.Breaks : Here.Continues)) {
    edgeBefore(Begin, At, InList);
    if (State.Reached)
      State = Settled;
  } else if (Here.Tries && (Here.Variables || (To && To->Tries != Here.Tries &&
                                               !isWord(Begin, "__leave")))) {
    settleBefore(Begin, At, InList);
  }
  leaveFor(To, Here);
  return true;
}

bool EdgeFinder::plain(size_t &At, Around Here, bool InList, bool AfterCall) {
  const size_t Begin = At;
  while (!isPunctuator(At, ";")) {
    if (Tokens[At].Kind == TokenKind::End || isPunctuator(At, "}"))
      return false;
    At = Close[At] ? Close[At] + 1 : At + 1;
  }
  const size_t End = At++;
  // A statement in an expression goes on behind it, but for one that jumps.
  bool Loops = false;
  for (size_t I = Begin; I < End; ++I) {
    if (Tokens[I].Kind != TokenKind::Identifier)
      continue;
    const llvm::StringRef Word = Tokens[I].Text;
    if (Word == "goto" || Word == "return" || Word == "__leave" ||
        Word == "__try" || Word == "asm" || Word == "else")
      return false;
    Loops |=
        Word == "for" || Word == "while" || Word == "do" || Word == "switch";
    if (!Loops && (Word == "break" || Word == "continue"))
      return false;
  }
  const Place Statement{Begin, At, InList};
  if (States && States->declares(Begin)) {
    edgesBeforeEnds(Begin, End, Here);
    return declaration(Begin, End, Here, Statement);
  }
  const bool EndsHere = Tokens[Begin].Kind == TokenKind::Identifier &&
                        endsControl(Tokens[Begin].Text) &&
                        isPunctuator(Begin + 1, "(") &&
                        Close[Begin + 1] + 1 == End;
  if (Here.Held && InList && EndsHere) {
    edgesBeforeEnds(Begin + 1, End, Here);
    if (!AfterCall)
      edgeBefore(Begin, At, /*InList=*/true);
    runs(Begin, End, Here, Statement, /*Edged=*/true);
  } else {
    edgesBeforeEnds(Begin, End, Here);
    runs(Begin, End, Here, Statement);
  }
  if (EndsHere)
    State = {};
  return true;
}

bool EdgeFinder::declaration(size_t Begin, size_t End, const Around &Here,
                             const Place &Statement) {
  // To Clang the life of a variable begins with a call, which comes before
  // its first value.
  if (Here.Tries && State.Reached) {
    settleBefore(Statement.Begin, Statement.End, Statement.InList);
    State = Settled;
    State.Unsure = true;
  }
  const auto Skip = [&](size_t &At, llvm::StringRef Stop) {
    while (At < End && !isPunctuator(At, Stop))
      At = Close[At] ? Close[At] + 1 : At + 1;
  };
  for (size_t At = Begin;;) {
    Skip(At, "=");
    if (At >= End)
      return true;
    const size_t Value = ++At;
    Skip(At, ",");
    if (!Here.Tries) {
      runs(Value, At, Here, Statement);
      continue;
    }
    // No edge fits between the life and the values of a list.
    if (isPunctuator(Value, "{") && States->mayRaise(Value, At, /*InTry=*/true))
      return false;
    runs(Value, At, Here);
  }
}

bool EdgeFinder::statement(size_t &At, Around Here, bool InList,
                           bool AfterCall) {
  const llvm::SaveAndRestore<unsigned> Deeper(Depth, Depth + 1);
  if (Depth > limits::backend::kMaxSEHHoldNesting)
    return false;
  if (!InList) {
    bool Any = false;
    if (!labels(At, Here, Any))
      return false;
  }
  if (isPunctuator(At, "{"))
    return list(At, Here);
  if (isPunctuator(At, ";")) {
    ++At;
    return true;
  }
  if (Tokens[At].Kind != TokenKind::Identifier)
    return plain(At, Here, InList, AfterCall);
  const llvm::StringRef Word = Tokens[At].Text;
  if (Word == "if")
    return branch(At, Here, InList);
  if (Word == "while" || Word == "do" || Word == "for")
    return loop(At, Here, InList);
  if (Word == "switch")
    return choice(At, Here, InList);
  if (Word == "__try") {
    const size_t Begin = At;
    const bool Raised = States && State.Raised;
    if (!guarded(At, Here))
      return false;
    if (Raised)
      edgeBefore(Begin, At, InList);
    return true;
  }
  if (Word == "goto" || Word == "return" || Word == "break" ||
      Word == "continue" || Word == "__leave")
    return leaves(At, Here, InList, AfterCall);
  // Microsoft's form of an assembly ends with its brace.
  if (Word == "__asm" && isPunctuator(At + 1, "{")) {
    const size_t Begin = At;
    At = Close[At + 1] + 1;
    const auto Instruction = States && State.Reached && Here.Tries
                                 ? States->raisingInstruction(Begin)
                                 : std::nullopt;
    // Clang reads the other form, whichever edge goes around it.
    if (Instruction)
      insert(endOf(InList && isPunctuator(At, ";") ? At : At - 1),
             "\n#endif\n");
    runs(Begin, At, Here, Place{Begin, At, InList});
    if (Instruction)
      insert(Tokens[Begin].Offset, "\n" + ClangWinEH +
                                       indentation(Tokens[Begin].Offset) +
                                       "__asm__ volatile(\"" + *Instruction +
                                       "\" ::: \"unwind\");\n#else\n" +
                                       indentation(Tokens[Begin].Offset));
    return true;
  }
  return plain(At, Here, InList, AfterCall);
}

} // namespace

bool isKeptRoutine(llvm::StringRef Name, const llvm::StringSet<> *Routines) {
  const bool Reserved =
      Name.starts_with("_") || Name.starts_with_insensitive("neverd_");
  return (!Reserved || (Routines && Routines->contains(Name))) &&
         !isCompilerKnownRoutine(Name);
}

std::optional<PrintedDefinition> PrintedDefinition::read(llvm::StringRef Text) {
  PrintedDefinition Printed;
  Printed.Blanked = std::make_unique<std::string>(Text.str());
  std::string &Blanked = *Printed.Blanked;
  for (size_t I = 0; I < Blanked.size();) {
    const size_t Mark = CSourceRecorder::markLength(Text.substr(I));
    Blanked.replace(I, Mark, Mark, ' ');
    I += Mark ? Mark : 1;
  }
  // One entry for each condition around a token: whether it is the one of
  // what is printed for Clang, and whether its other branch has begun.
  struct Condition {
    bool Clang;
    bool Else = false;
  };
  llvm::SmallVector<Condition, 4> Around;
  bool Balanced = true;
  llvm::Error Failed =
      csyntax::forEachToken(Blanked, [&](const csyntax::Token &T) {
        if (T.Kind == TokenKind::Comment)
          return;
        if (T.Kind == TokenKind::Directive) {
          const llvm::StringRef Name = T.Text.drop_front().ltrim();
          if (Name.starts_with("if")) {
            Around.push_back({T.Text.rtrim() == ClangWinEH.rtrim()});
          } else if (Name.starts_with("el")) {
            if (Around.empty())
              Balanced = false;
            else
              Around.back().Else = true;
          } else if (Name.starts_with("endif")) {
            if (Around.empty())
              Balanced = false;
            else
              Around.pop_back();
          }
          return;
        }
        if (llvm::none_of(Around,
                          [](const Condition &C) { return C.Clang && C.Else; }))
          Printed.Tokens.push_back(T);
      });
  if (Failed) {
    llvm::consumeError(std::move(Failed));
    return std::nullopt;
  }
  if (!Balanced || !Around.empty())
    return std::nullopt;
  return Printed;
}

std::optional<size_t> PrintedDefinition::guarded(size_t From) const {
  size_t Begin = 0;
  while (Tokens[Begin].Kind != TokenKind::End && Tokens[Begin].Offset < From)
    ++Begin;
  unsigned Depth = 0;
  for (size_t At = Begin; Tokens[At].Kind != TokenKind::End; ++At) {
    if (Tokens[At].is(TokenKind::Identifier, "__try"))
      return Begin;
    if (Tokens[At].isPunctuator("{"))
      ++Depth;
    else if (Tokens[At].isPunctuator("}") && Depth)
      --Depth;
    else if (!Tokens[At].isPunctuator(";"))
      continue;
    if (!Depth)
      Begin = At + 1;
  }
  return std::nullopt;
}

std::optional<SEHEdges> placeSEHEdges(llvm::StringRef Definition,
                                      const PrintedDefinition &Printed,
                                      const llvm::StringSet<> *Routines,
                                      std::optional<size_t> NumberedFrom) {
  EdgeFinder Finder(Definition, Printed.tokens(), Routines);
  if (!(NumberedFrom ? Finder.findWithStates(*NumberedFrom) : Finder.find()))
    return std::nullopt;
  return Finder.take();
}

FinishedDefinition
finishHeldDefinition(std::string &Text, const HeldDefinition &Held,
                     llvm::function_ref<bool(llvm::ArrayRef<Token>)> General) {
  FinishedDefinition Finished;
  std::vector<TextInsertion> &Insertions = Finished.Insertions;
  // Where a hold is missing the number still has to be right.
  FaultCare Care = Held.Complete ? Held.Care : FaultCare::InMemory;
  TextInsertion Words{Held.WordsAt, {}};
  llvm::raw_string_ostream WordsOS(Words.Text);
  const auto Printed = PrintedDefinition::read(Text);
  size_t First = 0;
  if (Printed) {
    const auto Guarded = Printed->guarded(Held.WordsAt);
    if (!Guarded)
      return Finished;
    First = *Guarded;
    // Where it is not the first one they are to go before.
    if (First && Printed->tokens()[First - 1].Offset >= Held.WordsAt)
      Words.At = Printed->tokens()[First].Offset;
  }
  auto Edges = Printed && (Held.Complete || Held.Numbered)
                   ? placeSEHEdges(Text, *Printed, Held.Routines,
                                   Held.Numbered ? std::optional(Words.At)
                                                 : std::nullopt)
                   : std::nullopt;
  if (Edges) {
    Insertions = std::move(Edges->Insertions);
    Finished.Names.Calls = Edges->Calls;
  } else if (Care == FaultCare::Held) {
    Care = FaultCare::InMemory;
  }
  Finished.Names.Holds = Care == FaultCare::Held || !Insertions.empty() ||
                         llvm::StringRef(Text).contains(SEHHoldName);
  if (Care == FaultCare::Held)
    WordsOS << (General(Printed->tokens().drop_front(First))
                    ? "__neverd_seh_held __neverd_seh_general\n"
                    : "__neverd_seh_held\n");
  else
    writeFaultCare(WordsOS, Care);
  Insertions.insert(
      llvm::upper_bound(Insertions, Words,
                        [](const TextInsertion &A, const TextInsertion &B) {
                          return A.At < B.At;
                        }),
      std::move(Words));

  size_t Size = Text.size();
  for (const TextInsertion &Insertion : Insertions)
    Size += Insertion.Text.size();
  std::string Into;
  Into.reserve(Size);
  size_t From = 0;
  for (const TextInsertion &Insertion : Insertions) {
    Into.append(Text, From, Insertion.At - From);
    Into += Insertion.Text;
    From = Insertion.At;
  }
  Into.append(Text, From);
  Text = std::move(Into);
  return Finished;
}

} // namespace neverd::c_stub
