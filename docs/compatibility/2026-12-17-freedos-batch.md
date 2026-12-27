# FreeDOS 1.4 batch: programs that are not Working (2026-12-17)

Tried on ManiOS 1.0.1 (kernel sha256 `0ef6a301b71951f9b44e6e6ceb3b0350e06ba829e2456b1a46f6ba5a0cc85993`) in QEMU i386, 486 CPU, 64 MiB RAM, on disposable FAT16 images, through `dosrun`. The Working programs of the same batch have scripted workflows; their results are in [2026-12-17-freedos-batch.json](2026-12-17-freedos-batch.json).

<a id="freedos-debug"></a>
## FreeDOS DEBUG (Partial)

- Tried: `DEBUG`, `a 100`, four instructions, `g`
- Observed: The A command assembles (`mov ah,2` to `int 20` at 1592:0100), but G stops: DEBUG saves registers with a 386 POPAD (operand-size prefix 66h), which dosrun does not run.

<a id="freedos-blwcbc"></a>
## BLW-CBC (Partial)

- Tried: `BLW-CBC E ManiOSKey SECRET.TXT`, then `BLW-CBC D ManiOSKey SECRET.BFC`
- Observed: Encrypting SECRET.TXT writes SECRET.BFC (56 bytes). Decrypting restores the text but leaves 19 padding bytes after it: dosrun cannot shorten an open file.

<a id="freedos-move"></a>
## FreeDOS MOVE (Broken)

- Tried: `MOVE MV1.TXT MVDEST`, `MOVE 'C:\MV1.TXT' 'C:\MVDEST'`
- Observed: `MOVE MV1.TXT MVDEST` and `MOVE C:\MV1.TXT C:\MVDEST` both report "[Source path not found]" for a file that exists; nothing is moved.

<a id="freedos-slicer"></a>
## File Slicer (Broken)

- Tried: `dosrun --env 'TEMP=C:\TMP' SLICER.EXE /f TEST /c SL1.TXT SL2.BIN`
- Observed: Stops with "FATAL ERROR: TEMP directory required." although TEMP=C:\TMP is set (SvarCOM's SET shows it) and the directory exists.

<a id="freedos-svarcom"></a>
## SvarCOM (Partial)

- Tried: `COMMAND.COM /C SET`, `/C DIR SUBD`, `/C ECHO made by svarcom > SV.TXT`
- Observed: `COMMAND.COM /C SET` and `/C ECHO` work, but `/C DIR` prints "Function number invalid", and output redirected with > also receives the screen's escape codes.

<a id="freedos-sudoku86"></a>
## sudoku86 (Unsupported)

- Tried: `SUDOKU86.EXE`
- Observed: Exits with "Error: no mouse detected!": dosrun has no mouse driver.

<a id="freedos-blkdrop"></a>
## BlockDrop (Unsupported)

- Tried: `BLKDROP.EXE`
- Observed: Exits with "unable to find the mouse ... Fatal Error #243: mouse driver failure": dosrun has no mouse driver.

<a id="freedos-vitetris"></a>
## Vitetris (16-bit) (Unsupported)

- Tried: `TETRIS16.EXE`
- Observed: TETRIS16.EXE draws with ANSI escape sequences, which dosrun shows as text: it has no ANSI.SYS.

<a id="freedos-senet"></a>
## Senet (Broken)

- Tried: `SENET.EXE`
- Observed: Stops at an IN from VGA port 03CDh (opcode EC at 1010:6E66), which dosrun does not emulate.

<a id="freedos-dosdef"></a>
## DOS Defender (Unsupported)

- Tried: `DOSDEF.COM`
- Observed: Its first instruction is a 386 call with an operand-size prefix (66h), which dosrun does not run.

<a id="freedos-flpybird"></a>
## Floppy Bird (Partial)

- Tried: `FLPYBIRD.COM`, Space, Esc, q, F10
- Observed: Draws and animates the game in VGA mode 13h, but neither PS/2 nor serial keys reach it, so it cannot be played or left (^C ends it).

<a id="freedos-psrinvad"></a>
## INVADERS (Partial)

- Tried: `INVADERS.COM`, Enter, Space, Esc
- Observed: Draws the title and scoring screens in VGA mode 13h, but neither PS/2 nor serial keys start the game or leave it (^C ends it).

<a id="freedos-smiley"></a>
## Smiley (Partial)

- Tried: `SMILEY.EXE`, arrows, Esc, q
- Observed: Draws the playing field in VGA mode 13h, but neither PS/2 nor serial keys reach it (^C ends it).

<a id="freedos-zmiy"></a>
## zmiy (Partial)

- Tried: `ZMIY.EXE`, arrows, Esc, y
- Observed: Draws the snake field (score, level, speed) and quits on Esc then Y; steering the snake was not verified.

<a id="freedos-hangman"></a>
## Hangman (Partial)

- Tried: `HANGMAN.EXE`, Enter, letters
- Observed: The menu draws, but Enter over PS/2 or serial does not start a game.

<a id="freedos-row4"></a>
## Four in a row (Partial)

- Tried: `ROW4T.COM`, 1, 4, q
- Observed: The menu draws and Q quits; starting a game with 1 was not verified.
