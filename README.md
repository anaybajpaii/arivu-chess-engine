# Arivu

Arivu is a UCI chess engine written from scratch in C++20. The name is the Tamil word for knowledge. It is a learning project: every part (move generation, evaluation, search) is implemented from first principles, with tests and strength measurements kept alongside the code.

Its distinctive feature is **explain mode**: after searching, Arivu can say in plain English why it chose its move, what it expects to happen, and why it rejected the alternatives. Every statement is computed from the position, not filled in from a template.

Status: the engine plays complete, legal games and works in any UCI GUI. It is a young engine with a simple evaluation and is far weaker than Stockfish. It has no published Elo rating yet (see Strength).

## Features

**Board and move generation**
- Bitboards with a mailbox mirror
- 16-bit move encoding
- Pseudo-legal move generation with a make/unmake legality filter
- Perft verified against python-chess

**Evaluation**
- Material plus piece-square tables, with the king blending from a middlegame table to an endgame table by game phase
- The score is available as separate material, placement and king terms, which explain mode uses

**Search**
- Negamax alpha-beta (fail-soft) with iterative deepening
- Quiescence search with MVV-LVA ordering
- Mate scores adjusted by ply
- Soft and hard time limits
- Zobrist hashing
- Repetition detection, including history from the UCI `position ... moves` command (the first repetition is scored as a draw)
- Transposition table with bound types, mate-score ply adjustment, TT move ordering and depth-preferred replacement with aging
- Killer moves (two per ply) and a history heuristic for quiet-move ordering
- Null-move pruning (reduction 2, or 3 from depth 6), skipped when in check, near mate scores, and in pawn endings

**Explain mode**
- What the move does: capture, promotion, castling, check or checkmate, change in piece placement
- The main reason: forced mate, material won, placement, king position, or "no single factor stands out"
- The line the engine expects, with material and evaluation changes along it
- Why not the others: every legal move is re-scored at a shallow depth, and the best alternatives and tempting captures are shown with the reason each is worse

**UCI**
- Works with Cute Chess and lichess-bot
- Options: `Hash` (size in MB), `Clear Hash` and `Explain` (default off)
- Command: `explain [depth N]`

## Build

Requires a C++20 compiler. Tested with g++ 16.1.0 (MSYS2) on Windows 11.

```
g++ -std=c++20 -O2 -Wall -Wextra -Isrc src/main.cpp src/perft.cpp src/uci.cpp src/search.cpp src/eval.cpp src/board.cpp src/attacks.cpp src/movegen.cpp src/tt.cpp src/explain.cpp -o arivu
```

On Linux or macOS the same command works. The binary is then `./arivu`.

To use Arivu in a GUI, add the executable as a UCI engine. For Cute Chess: Tools, Settings, Engines, Add, then set the command to the path of the executable and the protocol to UCI.

## Usage

```
arivu                          UCI mode, for chess GUIs
arivu perft <depth> [fen]
arivu divide <depth> [fen]
arivu explain <depth> [fen]    search to <depth>, then explain the chosen move
```

## Explain mode

From the command line:

```
.\arivu explain 5 "r4rk1/1pp1qppp/p1np1n2/2b1pb2/4P3/2NP1N2/PPP1BPPP/R2Q1RK1 w - - 0 10"
```

```
I chose e4f5 (pawn e4 to f5, capturing a bishop). My search at depth 5 scores it -0.44 for me, so I am slightly worse.
What the move does: captures a bishop with the pawn.
Main reason: it wins material (I win a bishop and a pawn, I lose a pawn (net +330 cp)).
Line I expect: e4f5 e7d7 f3h4 g7g5 f5g6.
Along that line: I win a bishop and a pawn, I lose a pawn (net +330 cp); evaluation change for me: material +330 cp, placement -21 cp, king +0 cp.
Why not the others? Rechecked every legal move at depth 5; the chosen move scores -0.44 there.
  d3d4 (pawn d3 to d4): -3.29 (-285 cp vs chosen); material ends 320 cp worse than in the chosen line (I win a bishop and a pawn, I lose a knight and a pawn).
  c3a4 (knight c3 to a4): -3.36 (-292 cp vs chosen); material ends 320 cp worse than in the chosen line (I win a bishop, I lose a knight).
  f3e5 (knight f3 to e5, capturing a pawn): -3.38 (-294 cp vs chosen); material ends 330 cp worse than in the chosen line (I win a knight and a pawn, I lose a knight and a pawn).
```

In a GUI session, send `explain` after a `go`, or `explain depth N` (2 to 10). The text arrives as `info string explain ...` lines, which GUIs ignore. Setting the `Explain` option to `true` prints an explanation before every `bestmove`.

Keep `Explain` off during games. It re-scores every legal move, which takes about one to three seconds on a busy position, and that time comes off the clock. It never changes the move that is played.

How far to trust the text:
- The expected line is read from the transposition table, so it can end early or differ slightly from the exact principal variation.
- The alternatives are compared at a shallow depth (5 by default), not the full search depth. If an alternative looked better there, the output says so.
- Material totals include the captures that follow the end of the line, but nothing beyond that.
- The evaluation is simple (material, piece-square tables, king position), so the reasons are limited to what it measures.

## Tests

The tests have their own entry point and are built from the same engine sources:

```
g++ -std=c++20 -O2 -Wall -Wextra -Isrc src/tests.cpp src/perft.cpp src/uci.cpp src/search.cpp src/eval.cpp src/board.cpp src/attacks.cpp src/movegen.cpp src/tt.cpp src/explain.cpp -o arivu_tests
.\arivu_tests.exe
```

About 260 checks run in under a minute. They include:
- perft counts compared against python-chess
- mutation testing of the test suite
- alpha-beta compared with a naive minimax for equal results (with null-move pruning switched off, since pruning changes node counts by design)
- transposition table on versus off, as a differential test
- null-move make/unmake, hash consistency and soundness checks
- explain mode content checks on known positions
- runs under ASan and UBSan

Python tools are tested separately: `tools/test_elo.py` and `tools/test_match.py`.

## Strength

Arivu has not been given a rating yet. Strength is measured two ways, and the numbers will be recorded here and in `LOG.md` with error bars when the runs finish:

- **Lichess:** the engine plays rated games through lichess-bot. Setup is described in `docs/`.
- **Self-play and gauntlets:** `tools/match.py` runs scripted matches from an openings file at 300+3, and `tools/elo.py` converts the results to an Elo difference with an error bar. Each engine change is compared with the previous version this way.

Everything tried, including what did not help, is in `LOG.md`.

## Repository layout

```
src/        engine sources, explain mode and the test suite
tools/      Python match runner, Elo calculation, openings
docs/       Lichess setup and measurement method
LOG.md      running log of what was tried, what failed and what was learned
```

## Roadmap

- Measured strength: a rated Lichess run and a documented self-play comparison
- A one-page technical writeup with results and plots

## Credits

Engine and code written by Anay Bajpai (anaybajpaii). Claude (Anthropic) wrote the tests in working sessions in which I set the design, reviewed each change and ran every measurement.

## License

MIT. See [LICENSE](LICENSE).