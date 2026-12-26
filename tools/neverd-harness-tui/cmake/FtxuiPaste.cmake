# FTXUI 6.1.9 maps CR to Return before a client can see whether its source
# was a CRLF pair. Keep the originals in a source override or download intact.
# Adapt only the terminal build's input and glyph conversion code.
include_guard(GLOBAL)

function(neverd_ftxui_source target path)
  get_target_property(source_dir ${target} SOURCE_DIR)
  set(source "${source_dir}/${path}")
  set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${source}")
  file(READ "${source}" contents)
  set(index 2)
  while(index LESS ARGC)
    set(before "${ARGV${index}}")
    math(EXPR index "${index}+1")
    set(after "${ARGV${index}}")
    math(EXPR index "${index}+1")
    string(FIND "${contents}" "${before}" match)
    if(match EQUAL -1)
      message(FATAL_ERROR "The FTXUI paste adaptation does not match ${source}")
    endif()
    string(REPLACE "${before}" "${after}" contents "${contents}")
  endwhile()
  set(copy "${CMAKE_CURRENT_BINARY_DIR}/ftxui-paste/${path}")
  file(CONFIGURE OUTPUT "${copy}" CONTENT "${contents}" @ONLY)

  get_target_property(sources ${target} SOURCES)
  list(FIND sources "${path}" index)
  if(index EQUAL -1)
    list(FIND sources "${source}" index)
  endif()
  if(index EQUAL -1)
    message(FATAL_ERROR "Cannot locate ${path} on the FTXUI ${target} target")
  endif()
  list(REMOVE_AT sources ${index})
  list(INSERT sources ${index} "${copy}")
  set_property(TARGET ${target} PROPERTY SOURCES "${sources}")
endfunction()

neverd_ftxui_source(component src/ftxui/component/terminal_input_parser.hpp
  [[  int timeout_ = 0;]] [[  int timeout_ = 0;
  bool bracketed_paste_ = false;]])
# Upstream's optional parser tests instantiate the same private class.
foreach(consumer component ftxui-tests ftxui-terminal_input_parser_test_fuzzer)
  if(TARGET ${consumer})
    target_include_directories(${consumer} BEFORE PRIVATE "${CMAKE_CURRENT_BINARY_DIR}/ftxui-paste/src")
  endif()
endforeach()
neverd_ftxui_source(component src/ftxui/component/terminal_input_parser.cpp
  [[      auto it = g_uniformize.find(pending_);]] [[      if (pending_ == "\x1b[200~") {
        bracketed_paste_ = true;
      } else if (pending_ == "\x1b[201~") {
        bracketed_paste_ = false;
      }
      // The client normalizes a literal CR or CRLF as one newline in a paste.
      auto it = bracketed_paste_ && pending_ == "\r" ? g_uniformize.end()
                                                     : g_uniformize.find(pending_);]])

# A tab in the draft is one editable glyph. Show its location without writing
# the terminal control byte to the screen or changing the text sent by Harness.
neverd_ftxui_source(screen src/ftxui/screen/string.cpp
  [[return ucs != LINE_FEED;]] [[return ucs != LINE_FEED && ucs != '\t';]]
  [[const std::string append = input.substr(start, end - start);]]
  [[const std::string append = codepoint == '\t' ? "\xe2\x87\xa5" : input.substr(start, end - start);]])

# ReadConsoleInputW supplies one UTF-16 code unit per keyboard record. The two
# halves of a supplementary character can even arrive in separate batches.
if(WIN32)
  neverd_ftxui_source(component src/ftxui/component/screen_interactive.cpp
    [[  auto console = GetStdHandle(STD_INPUT_HANDLE);
  auto parser = TerminalInputParser(out->Clone());]]
    [[  auto console = GetStdHandle(STD_INPUT_HANDLE);
  auto parser = TerminalInputParser(out->Clone());
  wchar_t pending_high_surrogate = 0;]]
    [[          std::wstring wstring;
          wstring += key_event.uChar.UnicodeChar;]]
    [[          const wchar_t unit = key_event.uChar.UnicodeChar;
          const bool low = unit >= 0xdc00 && unit <= 0xdfff;
          std::wstring wstring;
          if (pending_high_surrogate) {
            wstring += low ? pending_high_surrogate : L'\ufffd';
            pending_high_surrogate = 0;
          }
          if (unit >= 0xd800 && unit <= 0xdbff) {
            pending_high_surrogate = unit;
          } else {
            wstring += low && wstring.empty() ? L'\ufffd' : unit;
          }]]
    [[    }
  }
}

#elif defined(__EMSCRIPTEN__)
#include <emscripten.h>]]
    [[    }
  }
  if (pending_high_surrogate) {
    for (char byte : to_string(L"\ufffd")) {
      parser.Add(byte);
    }
  }
}

#elif defined(__EMSCRIPTEN__)
#include <emscripten.h>]])
endif()
