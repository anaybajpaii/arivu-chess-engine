#pragma once

#include "board.h"

struct EvalTerms {
    int material = 0;
    int placement = 0;
    int king = 0;

    int total() const { return material + placement + king; }
};

EvalTerms evaluate_terms(const Board& board);
int evaluate(const Board& board);
int piece_value(PieceType type);
int placement_value(Piece piece, Square square);
