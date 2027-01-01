#!/usr/bin/env python3
"""
record.py - make the moving pictures of the README.

    python3 tools/readme-gif/record.py unix     FOLDER docs/images/readme/unix.gif
    python3 tools/readme-gif/record.py sintran  FOLDER docs/images/readme/sintran.gif
    python3 tools/readme-gif/record.py debugger FOLDER docs/images/readme/debugger.gif

nd500x really runs, in a terminal of its own (a pty) that no window shows, and everything on
the picture is what it printed. Pauses are made shorter. A picture of the best moment stands
first, so that a page which has not started the animation shows something worth seeing.

FOLDER is a scratch folder that holds, before the start:
    unix       NDIX.IMG     the Unix disk, a copy: it is written to
    sintran    sin/         a SINTRAN root, see docs/get-started.md; nd500x.ini names it
    debugger   sin/         the same folder, after the sintran scene has made WAVE.DOM

Linux only. Needs: pip install pillow pyte
"""
import fcntl, os, pty, re, select, signal, struct, sys, termios, time
import pyte
from PIL import Image, ImageDraw, ImageFont

HERE = os.path.dirname(os.path.abspath(__file__))
PROGRAM = os.environ.get("ND500X_EXE") or os.path.join(HERE, "..", "..", "build", "bin", "nd500x")
MONO = "/usr/share/fonts/truetype/dejavu/DejaVuSansMono.ttf"
SANS = "/usr/share/fonts/truetype/dejavu/DejaVuSans-Bold.ttf"
COLS, ROWS, SIZE, EDGE, TOP, FOOT = 80, 24, 17, 16, 34, 42
BACK, TEXT = (17, 20, 24), (214, 219, 224)
BUTTONS = ((237, 106, 94), (245, 191, 79), (97, 197, 84))
COLOURS = {"black": (90, 98, 108), "red": (240, 113, 120), "green": (140, 205, 130), "brown": (230, 190, 100),
           "blue": (110, 165, 240), "magenta": (200, 145, 225), "cyan": (95, 200, 205), "white": (230, 233, 236),
           "brightblack": (125, 134, 145), "default": TEXT}


class Session:
    """A program in a terminal of its own. Remembers every piece of output and how long to show it."""

    def __init__(self, arguments, folder):
        self.events, self.seen, self.hidden = [], "", False
        self.pid, self.fd = pty.fork()
        if self.pid == 0:
            os.environ["TERM"] = "vt100"
            os.chdir(folder)
            os.execv(PROGRAM, [PROGRAM] + arguments)
        fcntl.ioctl(self.fd, termios.TIOCSWINSZ, struct.pack("HHHH", ROWS, COLS, 0, 0))

    def close(self):
        os.kill(self.pid, signal.SIGKILL)
        os.waitpid(self.pid, 0)

    def read(self, seconds, until=None, limit=.12):
        """Collect output for some seconds, or until a pattern has come. limit: the longest pause that is shown."""
        end, before = time.time() + seconds, time.time()
        while time.time() < end:
            if until and re.search(until, self.seen):
                self.seen = ""
                return
            if select.select([self.fd], [], [], .02)[0]:
                try:
                    data = os.read(self.fd, 4096).decode("latin-1").replace("\0", "")
                except OSError:
                    break
                now = time.time()
                self.events.append((0 if self.hidden else min(now - before, limit), "hide" if self.hidden else "out", data))
                before, self.seen = now, self.seen + data
        if until:
            raise SystemExit("never saw %r, only %r" % (until, self.seen[-500:]))

    def type(self, text, until=None, pace=.045, seconds=30, enter="\r"):
        self.seen = ""
        for letter in text:
            os.write(self.fd, letter.encode())
            self.read(.025 if pace else .004)
            self.events.append((pace, "out", ""))
        self.pause(.25 if pace else 0)
        self.seen = ""
        os.write(self.fd, enter.encode())
        self.read(seconds if until else .3, until)

    def pause(self, seconds): self.events.append((seconds, "out", ""))
    def caption(self, text): self.events.append((0, "caption", text))
    def best(self): self.events.append((0, "best", ""))
    def still(self, name): self.events.append((0, "still", name))
    def clear(self): self.events.append((0, "out", "\x1b[2J\x1b[H"))


MANDEL = r'''main()
{
    double x, y, a, b, t;
    int n;

    for (y = 1.2; y > -1.25; y -= 0.12) {
        for (x = -2.1; x < 0.8; x += 0.04) {
            a = b = 0;
            for (n = 0; n < 40 && a*a + b*b < 4; n++) {
                t = a*a - b*b + x;
                b = 2*a*b + y;
                a = t;
            }
            putchar(" .,:;+*%&$"[n/4 > 9 ? 9 : n/4]);
        }
        putchar('\n');
    }
}'''

WAVE = ("main()\r\n{\r\n   int i, x, y;\r\n   x = 0;  y = 2400;\r\n   for (i = 0; i < 19; i++) {\r\n"
        "      printf(\"%*s\\n\", 40 + x / 80, \"*\");\r\n      x = x + y / 3;  y = y - x / 3;\r\n   }\r\n}\r\n")


def unix(folder):
    s = Session(["--ndix", "NDIX.IMG"], folder)
    s.hidden = True
    s.read(30, "connected to the guest[^\n]*\n")
    s.hidden = False
    s.clear()
    s.caption("NDIX, the Unix of Norsk Data from 1988, starts on the ND-5000")
    s.read(40, "login: $")
    s.type("root", "# $")
    s.hidden = True
    s.type("TERM=vt100; export TERM; clear", "# $", 0)
    s.hidden = False
    s.type("ls /usr/bin", "\n# $")
    s.pause(1.6)
    s.caption("A C program, written in vi")
    s.type("vi mandel.c")
    s.read(1)
    s.type("i", enter="")
    for line in MANDEL.split("\n"):
        s.type(line, pace=0)
        s.pause(.06)
    s.still("vi.png")
    s.pause(1)
    s.type("\x1b", enter="")
    s.type(":wq", "# $")
    s.caption("The C compiler of 1988 turns it into ND-500 code")
    s.type("cc -S mandel.c; sed -n 46,64p mandel.s", "\n# $")
    s.pause(2.2)
    s.type("cc -O mandel.c -o mandel", "\n# $")
    s.type("clear", "# $")
    s.caption("And the ND-5000 runs it")
    s.type("./mandel", "\n# $")
    s.best()
    s.pause(2)
    return s


def sintran(folder):
    with open(os.path.join(folder, "sin", "GUEST", "WAVE.C"), "w", newline="") as f:
        f.write(WAVE)
    for name in ("WAVE.CAT", "WAVE.LIST", "WAVE.NRF", "WAVE.DOM"):
        for more in ("", ".xat"):
            if os.path.exists(os.path.join(folder, "sin", "GUEST", name + more)):
                os.remove(os.path.join(folder, "sin", "GUEST", name + more))
    s = Session(["--monitor", "--config", "nd500x.ini"], folder)
    s.hidden = True
    s.read(5, "@ ?$")
    for name in ("CAT", "LIST", "NRF"):
        s.type("CREATE-FILE WAVE:%s,0" % name, "@ ?$", 0)
    s.hidden = False
    s.clear()
    s.caption("Norsk Data's own C compiler, from 10 January 1989")
    s.type("NC-A06", "NC: ?$")
    s.type("CHECK WAVE,WAVE,WAVE", "NC: ?$")
    s.type("GENERATE-CODE WAVE,WAVE", "NC: ?$")
    s.pause(.8)
    s.type("EXIT", "@ ?$")
    s.caption("The ND Linker, of the same day")
    s.type("LINKER-B01", r"NDL\(ADV\):")
    s.read(.5)
    for line in ('OPEN-DOMAIN "WAVE"', "LOAD WAVE", "SPECIAL-LOAD USLIB3,LIBRARY", "SPECIAL-LOAD NC-LIB,LIBRARY",
                 "SPECIAL-LOAD CAT-LIB,LIBRARY", "CLOSE"):
        s.type(line)
        s.read(.9)
    s.pause(1)
    s.type("EXIT", "@ ?$")
    s.clear()
    s.caption("The finished program runs by its name")
    s.type("WAVE", "@ ?$")
    s.best()
    s.pause(2)
    return s


def debugger(folder):
    s = Session(["--debug", "-ansi", "--config", "nd500x.ini"], folder)
    s.hidden = True
    s.read(1)
    # the C library stops once, when it asks for the time: the debugger has no clock for the CPU
    for command in ("set radix hex", "loaddom sin/GUEST/WAVE.DOM", "run", "", ""):
        s.type(command, pace=0)
        s.read(.8)
    s.hidden = False
    s.clear()
    s.caption("The C program from above, as ND-500 instructions")
    s.type("", enter="\r")
    s.type("d 0x08000057 1C")
    s.pause(2.4)
    s.caption("Stop inside the loop")
    s.type("bp 0x0800006F")
    s.type("continue")
    s.read(.8)
    s.type("")
    s.pause(.6)
    s.caption("One instruction at a time, and the stack frame of the next routine")
    for _ in range(3):
        s.type("step 1")
    s.type("sf")
    s.best()
    s.pause(2.4)
    return s


def draw(events, out):
    screen = pyte.Screen(COLS, ROWS)
    stream = pyte.Stream(screen)
    mono, sans, small = ImageFont.truetype(MONO, SIZE), ImageFont.truetype(SANS, 18), ImageFont.truetype(SANS, 14)
    wide, high = round(mono.getlength("M")), SIZE + 4
    width, height = COLS * wide + 2 * EDGE, TOP + ROWS * high + 2 * EDGE // 2 + FOOT
    caption, glyphs = [""], {}

    def glyph(letter, front, back):
        """One letter in its two colours, drawn once and kept: this makes the drawing fast."""
        if (letter, front, back) not in glyphs:
            g = Image.new("RGB", (wide, high), back)
            ImageDraw.Draw(g).text((0, 0), letter, font=mono, fill=front)
            glyphs[letter, front, back] = g
        return glyphs[letter, front, back]

    def state():
        """What the picture shows, to see whether a new one is needed."""
        return ([[tuple(c[:3]) + (c.reverse,) for c in (screen.buffer[y][x] for x in range(COLS))] for y in range(ROWS)],
                screen.cursor.x, screen.cursor.y, caption[0])

    def picture():
        im = Image.new("RGB", (width, height), BACK)
        d = ImageDraw.Draw(im)
        d.rectangle((0, 0, width, TOP), fill=(44, 50, 58))
        d.text((14, 8), "nd500x", font=small, fill=(225, 229, 233))
        for k, colour in enumerate(BUTTONS):
            d.ellipse((width - 70 + 20 * k, 11, width - 58 + 20 * k, 23), fill=colour)
        for y in range(ROWS):
            for x, c in screen.buffer[y].items():
                if x >= COLS: continue
                front, back = COLOURS.get(c.fg, TEXT), BACK
                if c.reverse: front, back = BACK, TEXT
                if c.data != " " or back != BACK:
                    im.paste(glyph(c.data, front, back), (EDGE + x * wide, TOP + EDGE // 2 + y * high))
        if not screen.cursor.hidden:
            px, py = EDGE + min(screen.cursor.x, COLS - 1) * wide, TOP + EDGE // 2 + screen.cursor.y * high
            d.rectangle((px, py + high - 4, px + wide, py + high - 2), fill=TEXT)
        d.rectangle((0, height - FOOT, width, height), fill=(30, 35, 41))
        d.text((EDGE, height - FOOT + 10), caption[0], font=sans, fill=(240, 242, 244))
        return im

    frames, lengths, waiting, best, last = [], [], 0., None, None
    for length, kind, data in events:
        waiting += length
        if waiting >= .08:
            now = state()
            if now == last: lengths[-1] += waiting
            else: frames.append(picture()); lengths.append(waiting)
            last = now
            waiting = 0.
        if kind == "caption": caption[0] = data
        elif kind == "best": best = picture()
        elif kind == "still": picture().save(os.path.join(os.path.dirname(out), data))
        else: stream.feed(data)
    frames.append(picture()); lengths.append(2.)
    frames.insert(0, best or frames[-1]); lengths.insert(0, 1.3)
    sheet = Image.new("RGB", (width, height * 4))
    for k, n in enumerate((0, len(frames) // 3, len(frames) * 2 // 3, len(frames) - 1)): sheet.paste(frames[n], (0, k * height))
    colours = sheet.quantize(44).getpalette()[:44 * 3] + [v for colour in BUTTONS for v in colour]
    palette = Image.new("P", (1, 1))
    palette.putpalette(colours + colours[:3] * (256 - len(colours) // 3))
    flat = [f.quantize(palette=palette, dither=Image.Dither.NONE) for f in frames]
    flat[0].save(out, save_all=True, append_images=flat[1:], loop=0, optimize=True, disposal=1,
                 duration=[max(20, round(t * 100) * 10) for t in lengths])
    (best or frames[-1]).save(os.path.splitext(out)[0] + ".png")
    print(os.path.basename(out), len(frames), "pictures", round(sum(lengths), 1), "s", os.path.getsize(out) // 1024, "kB", width, "x", height)


if __name__ == "__main__":
    if len(sys.argv) != 4 or sys.argv[1] not in ("unix", "sintran", "debugger"):
        raise SystemExit(__doc__)
    PROGRAM = os.path.abspath(PROGRAM)
    session = globals()[sys.argv[1]](os.path.abspath(sys.argv[2]))
    session.close()
    draw(session.events, sys.argv[3])
