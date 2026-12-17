# Public-domain and GNU games that are not Working (2026-12-17)

FreeDOS 1.4 games with a public-domain or GNU licence that run as 16-bit DOS programs were tried on ManiOS through `dosrun`. The others in FreeDOS 1.4 (Bolitaire, Boom, Emeritus Pong, EW Snake, FancyMines, IVAN, Liquid War, Mirror Magic, The Mistral Report, NGE Nibbles, TETRIS Queen, Vertigo, Wing) are DJGPP programs that need DPMI, which dosrun does not have.

## EV4DE (Broken)

- Tried: `EV4DE.EXE` through a launcher in its directory, ManiOS 1.0.1
- Observed: `dosrun: EV4DE.EXE: can't run opcode EE (at 1970:7336)`, `unsupported OUT port 03C4, AL=02`: it programs the VGA sequencer (planar EGA/VGA graphics).

## GNU Chess display builds

- Tried: `GNUCHESN.EXE`
- Observed: draws its board with ANSI escape sequences (the package asks for NANSI.SYS), which dosrun shows as text. The package ships the raw build GNUCHESR.EXE, which is Working.
