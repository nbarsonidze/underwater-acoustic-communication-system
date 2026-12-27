"""Classic Hangman rules and a preview of the receiver's board."""

from dataclasses import dataclass, replace

from PIL import Image, ImageDraw

from protocol import HANGMAN_COMMAND
from round_display import GLYPHS, SCREEN_MASK, SIZE


ALPHABET = "ABCDEFGHIJKLMNOPQRSTUVWXYZ"
MAX_WORD_LENGTH = 12
MAX_MISSES = 6


@dataclass(frozen=True)
class Round:
    word: str
    guesses: int = 0

    @classmethod
    def start(cls, word):
        word = word.strip()
        if not 1 <= len(word) <= MAX_WORD_LENGTH or not word.isascii() or not word.isalpha():
            raise ValueError("Enter a secret word of 1–12 letters (A–Z).")
        return cls(word.upper())

    def tried(self, letter):
        return bool(self.guesses & (1 << ALPHABET.index(letter)))

    @property
    def misses(self):
        return sum(self.tried(letter) and letter not in self.word for letter in ALPHABET)

    @property
    def won(self):
        return all(self.tried(letter) for letter in self.word)

    @property
    def lost(self):
        return self.misses == MAX_MISSES

    @property
    def visible_word(self):
        if self.lost:
            return self.word
        return "".join(letter if self.tried(letter) else "-" for letter in self.word)

    def guess(self, letter):
        if self.won or self.lost or self.tried(letter):
            return self
        return replace(self, guesses=self.guesses | (1 << ALPHABET.index(letter)))

    def encode(self):
        return bytes([HANGMAN_COMMAND]) + self.guesses.to_bytes(4, "little") + self.word.encode("ascii")


def preview(board):
    """Draw the same layout as RoundOutput::hangman on the 240 px round screen."""
    screen = Image.new("RGB", (SIZE, SIZE), "black")
    draw = ImageDraw.Draw(screen)

    def line(start, end):
        draw.line((start, end), fill="white", width=2)

    def lettering(value, top, scale):
        left = (SIZE - len(value) * 8 * scale) // 2
        for i, letter in enumerate(value):
            offset = (ord(letter) - 32) * 8
            for y, bits in enumerate(GLYPHS[offset:offset + 8]):
                for x in range(8):
                    if bits & (1 << x):
                        px, py = left + (i * 8 + x) * scale, top + y * scale
                        draw.rectangle((px, py, px + scale - 1, py + scale - 1), fill="white")

    lettering("HANGMAN", 23, 2)
    for start, end in (((59, 151), (180, 151)), ((76, 151), (76, 49)),
                       ((76, 49), (142, 49)), ((142, 49), (142, 67))):
        line(start, end)
    misses = board.misses
    if misses:
        draw.ellipse((130, 67, 154, 91), outline="white", width=2)
    for stage, (start, end) in enumerate((
            ((142, 91), (142, 119)), ((142, 97), (124, 109)), ((142, 97), (160, 109)),
            ((142, 119), (128, 138)), ((142, 119), (156, 138))), start=2):
        if misses >= stage:
            line(start, end)
    lettering(board.visible_word, 168, 2)
    if board.won:
        lettering("YOU WON!", 196, 2)
    elif board.lost:
        lettering("YOU LOST", 196, 2)
    screen.putalpha(SCREEN_MASK)
    return screen
