"""Track the cells visible after FTXUI's full and incremental redraws."""

import codecs
import re
import unicodedata


# CSI cursor and style commands, plus the terminal queries and titles that
# FTXUI and ConPTY can send between frames. Reads can split any sequence.
ESCAPE = re.compile(r"\x1b(?:\[([0-?]*[ -/]*)([@-~])|[P\]].*?(?:\x07|\x1b\\)|[^\[P\]])", re.S)


class TerminalScreen:
    def __init__(self, columns, rows):
        self.decoder = codecs.getincrementaldecoder("utf-8")("replace")
        self.pending = ""
        self.synchronized = False
        self.paste_query = False
        self.resize(columns, rows)

    def resize(self, columns, rows):
        self.columns, self.rows = columns, rows
        self.cells = [[" "] * columns for _ in range(rows)]
        self.x = self.y = 0

    def control(self, args, command):
        if args == "?2026":
            self.synchronized = command == "h"
        elif args == "?2004$" and command == "p":
            self.paste_query = True
        elif args == "?1049" and command == "h":
            self.resize(self.columns, self.rows)
        elif command in ("H", "f"):
            row, column = (args.split(";") + [""])[:2]
            self.y, self.x = int(row or 1) - 1, int(column or 1) - 1
        elif command in ("A", "B", "C", "D", "G", "d"):
            n = int(args or 1)
            if command in ("A", "B"):
                self.y += n if command == "B" else -n
            elif command in ("C", "D"):
                self.x += n if command == "C" else -n
            elif command == "G":
                self.x = n - 1
            else:
                self.y = n - 1
        elif command == "J" and args == "2":
            self.cells = [[" "] * self.columns for _ in range(self.rows)]
        elif command in ("K", "X"):
            start = 0 if command == "K" and args == "2" else self.x
            end = self.columns if command == "K" else min(self.columns, start + int(args or 1))
            self.cells[self.y][start:end] = [" "] * (end - start)
        else:
            return
        self.x = max(0, min(self.x, self.columns - 1))
        self.y = max(0, min(self.y, self.rows - 1))

    def feed(self, data):
        text = self.pending + self.decoder.decode(data)
        i = 0
        while i < len(text):
            char = text[i]
            if char == "\x1b":
                match = ESCAPE.match(text, i)
                if not match:
                    break
                self.control(*match.groups())
                i = match.end()
                continue
            i += 1
            if char == "\r":
                self.x = 0
            elif char == "\n":
                self.y = min(self.rows - 1, self.y + 1)
            elif char >= " ":
                row = self.cells[self.y]
                if unicodedata.combining(char):
                    if self.x:
                        row[self.x - 1] += char
                    continue
                width = 2 if unicodedata.east_asian_width(char) in ("W", "F") else 1
                row[self.x] = char
                if width == 2 and self.x + 1 < self.columns:
                    row[self.x + 1] = ""
                self.x = min(self.columns - 1, self.x + width)
        self.pending = text[i:]

    def text(self):
        return "\n".join("".join(row) for row in self.cells)
