#include "eval.h"

#include <algorithm>
#include <array>

#include "attacks.h"
#include "bitboard.h"

namespace {

constexpr std::array<int, PIECE_TYPE_NB> PIECE_VALUE = {100, 320, 330, 500, 900, 0};
constexpr std::array<int, PIECE_TYPE_NB> MOBILITY_BASELINE = {0, 4, 6, 7, 13, 0};
constexpr std::array<int, PIECE_TYPE_NB> MOBILITY_MIDDLEGAME = {0, 4, 5, 2, 1, 0};
constexpr std::array<int, PIECE_TYPE_NB> MOBILITY_ENDGAME = {0, 4, 5, 4, 2, 0};
constexpr int BISHOP_PAIR_MIDDLEGAME = 30;
constexpr int BISHOP_PAIR_ENDGAME = 50;
constexpr std::array<int, 8> PASSED_MIDDLEGAME = {0, 5, 5, 10, 20, 40, 70, 0};
constexpr std::array<int, 8> PASSED_ENDGAME = {0, 10, 15, 30, 50, 80, 130, 0};
constexpr int DOUBLED_MIDDLEGAME = 10;
constexpr int DOUBLED_ENDGAME = 20;
constexpr int ISOLATED_MIDDLEGAME = 12;
constexpr int ISOLATED_ENDGAME = 12;
constexpr Bitboard FILE_A_SQUARES = 0x0101010101010101ULL;
constexpr Bitboard FILE_H_SQUARES = 0x8080808080808080ULL;
constexpr int MAX_PHASE = 6400;

int file_centrality(Square s) { return std::min(file_of(s), 7 - file_of(s)); }

int rank_centrality(Square s) { return std::min(rank_of(s), 7 - rank_of(s)); }

int centrality(Square s) { return file_centrality(s) + rank_centrality(s); }

int piece_square_value(PieceType pt, Square s) {
    int rank = rank_of(s);
    switch (pt) {
        case PAWN:
            return (rank == 0 || rank == 7) ? 0 : 5 * (rank - 1) + 2 * file_centrality(s);
        case KNIGHT: return 10 * centrality(s) - 30;
        case BISHOP: return 5 * centrality(s) - 15;
        case ROOK: return 2 * file_centrality(s) + (rank == 6 ? 15 : 0);
        case QUEEN: return 3 * centrality(s) - 9;
        default: return 0;
    }
}

int king_middlegame_value(Square s) {
    int file = file_of(s);
    int rank = rank_of(s);
    int castled_bonus = (rank == 0 && (file == 1 || file == 2 || file == 6)) ? 10 : 0;
    return -20 * rank + castled_bonus;
}

int king_endgame_value(Square s) { return 8 * centrality(s) - 24; }

struct Tables {
    std::array<std::array<int, 64>, PIECE_TYPE_NB> piece{};
    std::array<int, 64> king_middlegame{};
    std::array<int, 64> king_endgame{};
    std::array<std::array<Bitboard, 64>, COLOR_NB> ahead{};
    std::array<std::array<Bitboard, 64>, COLOR_NB> passed{};
    std::array<Bitboard, 8> neighbours{};
};

const Tables TABLES = [] {
    Tables t;
    for (Square s = 0; s < 64; ++s) {
        for (int pt = PAWN; pt <= QUEEN; ++pt) {
            t.piece[pt][s] = piece_square_value(static_cast<PieceType>(pt), s);
        }
        t.king_middlegame[s] = king_middlegame_value(s);
        t.king_endgame[s] = king_endgame_value(s);
    }
    for (int file = 0; file < 8; ++file) {
        if (file > 0) t.neighbours[file] |= FILE_A_SQUARES << (file - 1);
        if (file < 7) t.neighbours[file] |= FILE_A_SQUARES << (file + 1);
    }
    for (Square s = 0; s < 64; ++s) {
        for (Square target = 0; target < 64; ++target) {
            int files_apart = file_of(target) - file_of(s);
            if (files_apart < -1 || files_apart > 1) continue;
            Color color = rank_of(target) > rank_of(s) ? WHITE : BLACK;
            if (rank_of(target) == rank_of(s)) continue;
            t.passed[color][s] |= square_bb(target);
            if (files_apart == 0) t.ahead[color][s] |= square_bb(target);
        }
    }
    return t;
}();

Bitboard pawn_attack_span(Bitboard pawns, Color color) {
    if (color == WHITE) {
        return ((pawns & ~FILE_A_SQUARES) << 7) | ((pawns & ~FILE_H_SQUARES) << 9);
    }
    return ((pawns & ~FILE_A_SQUARES) >> 9) | ((pawns & ~FILE_H_SQUARES) >> 7);
}

Bitboard piece_attacks(PieceType pt, Square s, Bitboard occupied) {
    switch (pt) {
        case KNIGHT: return KNIGHT_ATTACKS[s];
        case BISHOP: return bishop_attacks(s, occupied);
        case ROOK: return rook_attacks(s, occupied);
        case QUEEN: return queen_attacks(s, occupied);
        default: return 0;
    }
}

constexpr int PAWN_SHIELD_BONUS = 10;
constexpr int MISSING_SHIELD_PENALTY = 8;
constexpr int OPEN_FILE_PENALTY = 10;
constexpr int SEMI_OPEN_FILE_PENALTY = 5;
constexpr int MAX_KING_ATTACK_PENALTY = 90;

int king_safety_value(const Board& b, Color color) {
    Bitboard king_bb = b.pieces[make_piece(color, KING)];
    if (!king_bb) return 0;

    const Square king = lsb(king_bb);
    const int king_file = file_of(king);
    const int king_rank = rank_of(king);
    const Color enemy = color == WHITE ? BLACK : WHITE;
    const int forward = color == WHITE ? 1 : -1;
    const Bitboard own_pawns = b.pieces[make_piece(color, PAWN)];
    const Bitboard enemy_pawns = b.pieces[make_piece(enemy, PAWN)];
    int score = 0;

    // Reward a nearby pawn shield; penalise missing pawns in front of the king.
    for (int df = -1; df <= 1; ++df) {
        const int file = king_file + df;
        const int shield_rank = king_rank + forward;
        if (file < 0 || file >= 8 || shield_rank < 0 || shield_rank >= 8) continue;
        const Square shield = make_square(file, shield_rank);
        score += (own_pawns & square_bb(shield)) ? PAWN_SHIELD_BONUS
                                                  : -MISSING_SHIELD_PENALTY;
    }

    // Open and semi-open files adjacent to the king are potential entry lanes.
    for (int df = -1; df <= 1; ++df) {
        const int file = king_file + df;
        if (file < 0 || file >= 8) continue;
        const Bitboard file_mask = FILE_A_SQUARES << file;
        const bool own_pawn = (own_pawns & file_mask) != 0;
        const bool enemy_pawn = (enemy_pawns & file_mask) != 0;
        if (!own_pawn) score -= enemy_pawn ? SEMI_OPEN_FILE_PENALTY
                                           : OPEN_FILE_PENALTY;
    }

    // Count enemy attacks on the king square and its immediate neighbourhood.
    const Bitboard king_zone = KING_ATTACKS[king] | square_bb(king);
    int attackers = 0;
    int attack_units = 0;
    constexpr int weights[PIECE_TYPE_NB] = {1, 2, 2, 3, 5, 0};

    for (int pt = PAWN; pt <= QUEEN; ++pt) {
        Bitboard pieces = b.pieces[make_piece(enemy, static_cast<PieceType>(pt))];
        while (pieces) {
            const Square from = pop_lsb(pieces);
            Bitboard attacks = 0;
            if (pt == PAWN) {
                attacks = PAWN_ATTACKS[enemy][from];
            } else {
                attacks = piece_attacks(static_cast<PieceType>(pt), from, b.occupied);
            }
            const int hits = popcount(attacks & king_zone);
            if (hits > 0) {
                ++attackers;
                attack_units += weights[pt] + std::min(hits - 1, 2);
            }
        }
    }

    if (attackers >= 2) {
        const int danger = attack_units * attack_units;
        score -= std::min(danger, MAX_KING_ATTACK_PENALTY);
    }
    return score;
}

}

EvalTerms evaluate_terms(const Board& b) {
    int material[COLOR_NB] = {0, 0};
    int placement[COLOR_NB] = {0, 0};
    int activity_mg[COLOR_NB] = {0, 0};
    int activity_eg[COLOR_NB] = {0, 0};
    int king_mg[COLOR_NB] = {0, 0};
    int king_eg[COLOR_NB] = {0, 0};
    int phase = 0;

    for (int c = WHITE; c < COLOR_NB; ++c) {
        Color color = static_cast<Color>(c);
        Color enemy = color == WHITE ? BLACK : WHITE;
        Bitboard guarded = pawn_attack_span(b.pieces[make_piece(enemy, PAWN)], enemy);
        Bitboard available = ~(b.occupancy[color] | guarded);

        for (int pt = PAWN; pt <= QUEEN; ++pt) {
            Bitboard pieces = b.pieces[make_piece(color, static_cast<PieceType>(pt))];
            while (pieces) {
                Square s = pop_lsb(pieces);
                Square relative = (color == WHITE) ? s : (s ^ 56);
                material[c] += PIECE_VALUE[pt];
                placement[c] += TABLES.piece[pt][relative];
                if (pt != PAWN) {
                    phase += PIECE_VALUE[pt];
                    Bitboard reach = piece_attacks(static_cast<PieceType>(pt), s, b.occupied);
                    int moves = popcount(reach & available) - MOBILITY_BASELINE[pt];
                    activity_mg[c] += MOBILITY_MIDDLEGAME[pt] * moves;
                    activity_eg[c] += MOBILITY_ENDGAME[pt] * moves;
                }
            }
        }

        Bitboard own_pawns = b.pieces[make_piece(color, PAWN)];
        Bitboard enemy_pawns = b.pieces[make_piece(enemy, PAWN)];
        Bitboard remaining = own_pawns;
        while (remaining) {
            Square s = pop_lsb(remaining);
            int relative_rank = color == WHITE ? rank_of(s) : 7 - rank_of(s);
            bool blocked_by_own = (own_pawns & TABLES.ahead[c][s]) != 0;
            if (!blocked_by_own && !(enemy_pawns & TABLES.passed[c][s])) {
                activity_mg[c] += PASSED_MIDDLEGAME[relative_rank];
                activity_eg[c] += PASSED_ENDGAME[relative_rank];
            }
            if (blocked_by_own) {
                activity_mg[c] -= DOUBLED_MIDDLEGAME;
                activity_eg[c] -= DOUBLED_ENDGAME;
            }
            if (!(own_pawns & TABLES.neighbours[file_of(s)])) {
                activity_mg[c] -= ISOLATED_MIDDLEGAME;
                activity_eg[c] -= ISOLATED_ENDGAME;
            }
        }

        if (popcount(b.pieces[make_piece(color, BISHOP)]) >= 2) {
            activity_mg[c] += BISHOP_PAIR_MIDDLEGAME;
            activity_eg[c] += BISHOP_PAIR_ENDGAME;
        }

        Bitboard king = b.pieces[make_piece(color, KING)];
        if (king) {
            Square s = lsb(king);
            Square relative = (color == WHITE) ? s : (s ^ 56);
            king_mg[c] = TABLES.king_middlegame[relative] + king_safety_value(b, color);
            king_eg[c] = TABLES.king_endgame[relative];
        }
    }

    phase = std::min(phase, MAX_PHASE);

    int king[COLOR_NB];
    for (int c = WHITE; c < COLOR_NB; ++c) {
        king[c] = (king_mg[c] * phase + king_eg[c] * (MAX_PHASE - phase)) / MAX_PHASE;
        placement[c] += (activity_mg[c] * phase + activity_eg[c] * (MAX_PHASE - phase)) / MAX_PHASE;
    }

    int sign = b.side_to_move == WHITE ? 1 : -1;
    EvalTerms terms;
    terms.material = sign * (material[WHITE] - material[BLACK]);
    terms.placement = sign * (placement[WHITE] - placement[BLACK]);
    terms.king = sign * (king[WHITE] - king[BLACK]);
    return terms;
}

int evaluate(const Board& b) { return evaluate_terms(b).total(); }

int piece_value(PieceType type) { return type == KING ? 0 : PIECE_VALUE[type]; }

int placement_value(Piece piece, Square s) {
    Color color = color_of(piece);
    Square relative = (color == WHITE) ? s : (s ^ 56);
    PieceType type = type_of(piece);
    if (type == KING) return TABLES.king_middlegame[relative];
    return TABLES.piece[type][relative];
}
