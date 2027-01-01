#include "search.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <ostream>
#include <string>
#include <utility>
#include <vector>

#include "eval.h"
#include "attacks.h"
#include "movegen.h"
#include "tt.h"

namespace {

constexpr int MATE_THRESHOLD = MATE_SCORE - 1000;
constexpr std::uint64_t TIME_CHECK_MASK = 2047;
constexpr int MAX_PLY = 128;
constexpr int CAPTURE_BASE = 10000;
constexpr int QUEEN_PROMOTION_BASE = 20000;
constexpr int PREVIOUS_BEST_BONUS = 1000000;
constexpr int TT_MOVE_BONUS = 2000000;
constexpr int FIRST_KILLER_SCORE = 9000;
constexpr int SECOND_KILLER_SCORE = 8900;
constexpr int HISTORY_LIMIT = 8000;
constexpr int HISTORY_BONUS_CAP = 1600;
constexpr int NULL_MOVE_MIN_DEPTH = 3;
constexpr int NULL_MOVE_DEEP_DEPTH = 6;
constexpr int LMR_MIN_DEPTH = 3;
constexpr int LMR_MIN_MOVE_INDEX = 3;
constexpr double LMR_BASE = 0.75;
constexpr double LMR_DIVISOR = 2.25;

using ScoreList = std::array<int, 256>;

std::string score_string(int score) {
    if (score > MATE_THRESHOLD) return "mate " + std::to_string((MATE_SCORE - score + 1) / 2);
    if (score < -MATE_THRESHOLD) return "mate -" + std::to_string((MATE_SCORE + score) / 2);
    return "cp " + std::to_string(score);
}

bool is_noisy(Move m) {
    return m.is_capture() || (m.is_promotion() && m.promotion_type() == QUEEN);
}

bool has_non_pawn_material(const Board& b, Color side) {
    Bitboard pieces = b.pieces[make_piece(side, KNIGHT)] | b.pieces[make_piece(side, BISHOP)] |
                      b.pieces[make_piece(side, ROOK)] | b.pieces[make_piece(side, QUEEN)];
    return pieces != 0;
}


Bitboard see_attackers_to(const std::array<Bitboard, PIECE_COUNT>& pieces,
                          Bitboard occupied, Square target) {
    Bitboard attackers = 0;
    attackers |= PAWN_ATTACKS[BLACK][target] & pieces[W_PAWN];
    attackers |= PAWN_ATTACKS[WHITE][target] & pieces[B_PAWN];
    attackers |= KNIGHT_ATTACKS[target] & (pieces[W_KNIGHT] | pieces[B_KNIGHT]);
    attackers |= KING_ATTACKS[target] & (pieces[W_KING] | pieces[B_KING]);
    Bitboard diagonal = pieces[W_BISHOP] | pieces[B_BISHOP] |
                        pieces[W_QUEEN] | pieces[B_QUEEN];
    Bitboard straight = pieces[W_ROOK] | pieces[B_ROOK] |
                        pieces[W_QUEEN] | pieces[B_QUEEN];
    attackers |= bishop_attacks(target, occupied) & diagonal;
    attackers |= rook_attacks(target, occupied) & straight;
    return attackers;
}

int static_exchange_eval_impl(const Board& board, Move move) {
    if (!move.is_capture()) return 0;
    Piece moving = board.mailbox[move.from()];
    if (moving == NO_PIECE) return 0;

    Color us = board.side_to_move;
    Color side = us == WHITE ? BLACK : WHITE;
    PieceType victim_type = move.flags() == EP_CAPTURE
                                ? PAWN
                                : type_of(board.mailbox[move.to()]);
    if (move.flags() != EP_CAPTURE && board.mailbox[move.to()] == NO_PIECE) return 0;

    std::array<Bitboard, PIECE_COUNT> pieces = board.pieces;
    Bitboard occupied = board.occupied;
    Square captured_square = move.flags() == EP_CAPTURE
                                 ? move.to() + (us == WHITE ? -8 : 8)
                                 : move.to();
    pieces[make_piece(us, type_of(moving))] &= ~square_bb(move.from());
    occupied &= ~square_bb(move.from());
    pieces[make_piece(side, victim_type)] &= ~square_bb(captured_square);
    occupied &= ~square_bb(captured_square);

    PieceType occupant_type = move.is_promotion() ? move.promotion_type() : type_of(moving);
    pieces[make_piece(us, occupant_type)] |= square_bb(move.to());
    occupied |= square_bb(move.to());

    int gain[32]{};
    gain[0] = piece_value(victim_type);
    if (move.is_promotion()) gain[0] += piece_value(occupant_type) - piece_value(PAWN);

    int depth = 0;
    while (depth < 30) {
        Bitboard attackers = see_attackers_to(pieces, occupied, move.to()) & pieces[make_piece(side, PAWN)];
        PieceType attacker_type = PAWN;
        if (!attackers) {
            attackers = see_attackers_to(pieces, occupied, move.to()) & pieces[make_piece(side, KNIGHT)];
            attacker_type = KNIGHT;
        }
        if (!attackers) {
            attackers = see_attackers_to(pieces, occupied, move.to()) & pieces[make_piece(side, BISHOP)];
            attacker_type = BISHOP;
        }
        if (!attackers) {
            attackers = see_attackers_to(pieces, occupied, move.to()) & pieces[make_piece(side, ROOK)];
            attacker_type = ROOK;
        }
        if (!attackers) {
            attackers = see_attackers_to(pieces, occupied, move.to()) & pieces[make_piece(side, QUEEN)];
            attacker_type = QUEEN;
        }
        if (!attackers) {
            attackers = see_attackers_to(pieces, occupied, move.to()) & pieces[make_piece(side, KING)];
            attacker_type = KING;
        }
        if (!attackers) break;

        Square from = lsb(attackers);
        ++depth;
        gain[depth] = piece_value(occupant_type) - gain[depth - 1];
        pieces[make_piece(us, occupant_type)] &= ~square_bb(move.to());
        pieces[make_piece(side, attacker_type)] &= ~square_bb(from);
        occupied &= ~square_bb(from);
        pieces[make_piece(side, attacker_type)] |= square_bb(move.to());
        occupant_type = attacker_type;
        Color old_us = us;
        us = side;
        side = old_us;
        if (std::max(-gain[depth - 1], gain[depth]) < 0) break;
    }

    while (depth > 0) {
        gain[depth - 1] = -std::max(-gain[depth - 1], gain[depth]);
        --depth;
    }
    return gain[0];
}

int order_score(const Board& b, Move m) {
    int score = 0;
    if (m.is_capture()) {
        PieceType victim = (m.flags() == EP_CAPTURE) ? PAWN : type_of(b.mailbox[m.to()]);
        PieceType attacker = type_of(b.mailbox[m.from()]);
        score += CAPTURE_BASE + 10 * victim - attacker;
    }
    if (m.is_promotion() && m.promotion_type() == QUEEN) score += QUEEN_PROMOTION_BASE;
    return score;
}

void score_moves(const Board& b, const MoveList& list, ScoreList& scores) {
    for (int i = 0; i < list.count; ++i) scores[i] = order_score(b, list.moves[i]);
}

void pick_best(MoveList& list, ScoreList& scores, int from) {
    int best = from;
    for (int i = from + 1; i < list.count; ++i) {
        if (scores[i] > scores[best]) best = i;
    }
    if (best != from) {
        std::swap(list.moves[from], list.moves[best]);
        std::swap(scores[from], scores[best]);
    }
}

int late_move_reduction(int depth, int move_index) {
    double reduction = LMR_BASE + std::log(depth) * std::log(move_index + 1) / LMR_DIVISOR;
    return std::clamp(static_cast<int>(reduction), 1, depth - 2);
}

class PathGuard {
public:
    PathGuard(std::vector<std::uint64_t>& path, std::uint64_t hash) : path_(path) {
        path_.push_back(hash);
    }
    ~PathGuard() { path_.pop_back(); }
    PathGuard(const PathGuard&) = delete;
    PathGuard& operator=(const PathGuard&) = delete;

private:
    std::vector<std::uint64_t>& path_;
};

class Searcher {
public:
    Searcher(Board& board, const SearchLimits& limits, const std::vector<std::uint64_t>& history,
             TranspositionTable* tt)
        : board_(board), limits_(limits), start_(Clock::now()), path_(history), tt_(tt) {
        path_.reserve(history.size() + MAX_PLY + 2);
    }

    SearchResult run(std::ostream* info);

private:
    using Clock = std::chrono::steady_clock;

    long long elapsed_ms() const {
        return std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - start_).count();
    }

    void check_time() {
        if (can_stop_ && limits_.hard_ms > 0 && elapsed_ms() >= limits_.hard_ms) stopped_ = true;
    }

    bool is_repetition() const;
    void order_moves(const MoveList& list, ScoreList& scores, Move tt_move, int ply) const;
    void update_history(Move m, int bonus);
    void reward_cutoff(const MoveList& list, int tried, int depth, int ply);
    int negamax(int depth, int alpha, int beta, int ply, bool allow_null);
    int quiescence(int alpha, int beta, int ply);

    Board& board_;
    SearchLimits limits_;
    Clock::time_point start_;
    std::vector<std::uint64_t> path_;
    TranspositionTable* tt_;
    std::array<std::array<Move, 2>, MAX_PLY + 2> killers_{};
    std::array<std::array<std::array<int, 64>, 64>, COLOR_NB> history_{};
    std::uint64_t nodes_ = 0;
    bool stopped_ = false;
    bool can_stop_ = false;
};

int Searcher::quiescence(int alpha, int beta, int ply) {
    ++nodes_;
    if ((nodes_ & TIME_CHECK_MASK) == 0) check_time();
    if (stopped_) return 0;
    if (ply >= MAX_PLY) return evaluate(board_);

    Color us = board_.side_to_move;
    bool checked = in_check(board_, us);

    MoveList list;
    if (checked) {
        generate_legal(board_, list);
        if (list.count == 0) return -MATE_SCORE + ply;
        if (board_.halfmove_clock >= 100) return 0;
    } else {
        if (board_.halfmove_clock >= 100) return 0;
        generate_pseudo_legal(board_, list);
    }

    int best = -INF_SCORE;
    if (!checked) {
        int stand_pat = evaluate(board_);
        if (stand_pat >= beta) return stand_pat;
        best = stand_pat;
        if (stand_pat > alpha) alpha = stand_pat;
    }

    ScoreList scores;
    score_moves(board_, list, scores);

    for (int i = 0; i < list.count; ++i) {
        pick_best(list, scores, i);
        Move m = list.moves[i];
        if (!checked && !is_noisy(m)) break;
        if (!checked && m.is_capture() && !m.is_promotion() && static_exchange_eval_impl(board_, m) < 0) continue;

        Undo u = board_.make_move(m);
        if (in_check(board_, us)) {
            board_.unmake_move(m, u);
            continue;
        }
        int score = -quiescence(-beta, -alpha, ply + 1);
        board_.unmake_move(m, u);
        if (stopped_) return 0;

        if (score > best) {
            best = score;
            if (score > alpha) alpha = score;
        }
        if (alpha >= beta) break;
    }
    return best;
}

bool Searcher::is_repetition() const {
    std::size_t reach = std::min<std::size_t>(static_cast<std::size_t>(board_.halfmove_clock),
                                              path_.size());
    for (std::size_t back = 2; back <= reach; back += 2) {
        if (path_[path_.size() - back] == board_.hash) return true;
    }
    return false;
}

void Searcher::order_moves(const MoveList& list, ScoreList& scores, Move tt_move, int ply) const {
    int side = board_.side_to_move;
    for (int i = 0; i < list.count; ++i) {
        Move m = list.moves[i];
        int score = order_score(board_, m);
        if (!is_noisy(m)) {
            if (m == killers_[ply][0]) {
                score = FIRST_KILLER_SCORE;
            } else if (m == killers_[ply][1]) {
                score = SECOND_KILLER_SCORE;
            } else {
                score = history_[side][m.from()][m.to()];
            }
        }
        if (tt_move.data != 0 && m == tt_move) score += TT_MOVE_BONUS;
        scores[i] = score;
    }
}

void Searcher::update_history(Move m, int bonus) {
    int& entry = history_[board_.side_to_move][m.from()][m.to()];
    entry += bonus - entry * std::abs(bonus) / HISTORY_LIMIT;
}

void Searcher::reward_cutoff(const MoveList& list, int tried, int depth, int ply) {
    Move cutoff = list.moves[tried];
    if (is_noisy(cutoff)) return;

    if (!(killers_[ply][0] == cutoff)) {
        killers_[ply][1] = killers_[ply][0];
        killers_[ply][0] = cutoff;
    }

    int bonus = std::min(depth * depth, HISTORY_BONUS_CAP);
    update_history(cutoff, bonus);
    for (int i = 0; i < tried; ++i) {
        if (!is_noisy(list.moves[i])) update_history(list.moves[i], -bonus);
    }
}

int Searcher::negamax(int depth, int alpha, int beta, int ply, bool allow_null) {
    if (ply > 0 && is_repetition()) return 0;
    if (depth <= 0) return quiescence(alpha, beta, ply);

    ++nodes_;
    if ((nodes_ & TIME_CHECK_MASK) == 0) check_time();
    if (stopped_) return 0;

    Color us = board_.side_to_move;
    bool checked = in_check(board_, us);

    MoveList list;
    generate_legal(board_, list);
    if (list.count == 0) return checked ? -MATE_SCORE + ply : 0;
    if (board_.halfmove_clock >= 100) return 0;

    Move tt_move;
    if (tt_) {
        TTEntry entry;
        if (tt_->probe(board_.hash, entry)) {
            tt_move = entry.move;
            if (entry.depth >= depth) {
                int tt_score = score_from_tt(entry.score, ply);
                if (entry.bound == BOUND_EXACT) return tt_score;
                if (entry.bound == BOUND_LOWER && tt_score >= beta) return tt_score;
                if (entry.bound == BOUND_UPPER && tt_score <= alpha) return tt_score;
            }
        }
    }

    PathGuard guard(path_, board_.hash);

    if (allow_null && limits_.null_move && ply > 0 && depth >= NULL_MOVE_MIN_DEPTH && !checked &&
        beta < MATE_THRESHOLD && has_non_pawn_material(board_, us) && evaluate(board_) >= beta) {
        int reduction = depth >= NULL_MOVE_DEEP_DEPTH ? 3 : 2;
        Undo null_undo = board_.make_null_move();
        int null_score = -negamax(depth - 1 - reduction, -beta, -beta + 1, ply + 1, false);
        board_.unmake_null_move(null_undo);
        if (stopped_) return 0;
        if (null_score >= beta) return null_score >= MATE_THRESHOLD ? beta : null_score;
    }

    ScoreList scores;
    order_moves(list, scores, tt_move, ply);

    int original_alpha = alpha;
    int best = -INF_SCORE;
    Move best_move;
    for (int i = 0; i < list.count; ++i) {
        pick_best(list, scores, i);
        Move m = list.moves[i];
        bool candidate = limits_.late_move_reductions && limits_.hard_ms > 0 && best > -MATE_THRESHOLD &&
                         depth >= LMR_MIN_DEPTH && i >= LMR_MIN_MOVE_INDEX && !checked &&
                         !is_noisy(m) && !(m == killers_[ply][0]) && !(m == killers_[ply][1]);
        Undo u = board_.make_move(m);
        int reduction = 0;
        if (candidate && !in_check(board_, board_.side_to_move)) {
            reduction = late_move_reduction(depth, i);
        }
        int score = 0;
        if (i == 0) {
            score = -negamax(depth - 1, -beta, -alpha, ply + 1, true);
        } else {
            if (reduction > 0) {
                score = -negamax(depth - 1 - reduction, -alpha - 1, -alpha, ply + 1, true);
            }
            if (reduction == 0 || score > alpha) {
                score = -negamax(depth - 1, -alpha - 1, -alpha, ply + 1, true);
            }
            if (score > alpha && score < beta) {
                score = -negamax(depth - 1, -beta, -alpha, ply + 1, true);
            }
        }
        board_.unmake_move(m, u);
        if (stopped_) return 0;

        if (score > best) {
            best = score;
            best_move = m;
            if (score > alpha) alpha = score;
        }
        if (alpha >= beta) {
            reward_cutoff(list, i, depth, ply);
            break;
        }
    }

    if (tt_) {
        Bound bound = BOUND_EXACT;
        if (best <= original_alpha) {
            bound = BOUND_UPPER;
        } else if (best >= beta) {
            bound = BOUND_LOWER;
        }
        tt_->store(board_.hash, bound == BOUND_UPPER ? Move() : best_move,
                   score_to_tt(best, ply), depth, bound);
    }
    return best;
}

SearchResult Searcher::run(std::ostream* info) {
    SearchResult result;

    MoveList root;
    generate_legal(board_, root);
    if (root.count == 0) {
        result.score = in_check(board_, board_.side_to_move) ? -MATE_SCORE : 0;
        return result;
    }

    result.found = true;
    result.best = root.moves[0];
    if (root.count == 1) return result;

    ScoreList root_scores;
    PathGuard root_guard(path_, board_.hash);

    for (int depth = 1; depth <= limits_.max_depth; ++depth) {
        order_moves(root, root_scores, Move(), 0);
        for (int i = 0; i < root.count; ++i) {
            if (root.moves[i] == result.best) root_scores[i] += PREVIOUS_BEST_BONUS;
        }

        int alpha = -INF_SCORE;
        int iteration_score = -INF_SCORE;
        Move iteration_best = result.best;

        for (int i = 0; i < root.count; ++i) {
            pick_best(root, root_scores, i);
            Move m = root.moves[i];
            Undo u = board_.make_move(m);
            int score;
            if (i == 0) {
                score = -negamax(depth - 1, -INF_SCORE, -alpha, 1, true);
            } else {
                score = -negamax(depth - 1, -alpha - 1, -alpha, 1, true);
                if (score > alpha) {
                    score = -negamax(depth - 1, -INF_SCORE, -alpha, 1, true);
                }
            }
            board_.unmake_move(m, u);
            if (stopped_) break;

            if (score > iteration_score) {
                iteration_score = score;
                iteration_best = m;
                if (score > alpha) alpha = score;
            }
        }
        if (stopped_) break;

        result.best = iteration_best;
        result.score = iteration_score;
        result.depth = depth;
        can_stop_ = true;

        if (info) {
            long long ms = elapsed_ms();
            std::uint64_t nps = nodes_ * 1000 / static_cast<std::uint64_t>(std::max(1LL, ms));
            *info << "info depth " << depth << " score " << score_string(iteration_score)
                  << " nodes " << nodes_ << " nps " << nps;
            if (tt_) *info << " hashfull " << tt_->hashfull();
            *info << " time " << ms << " pv " << iteration_best.to_uci() << "\n" << std::flush;
        }

        if (iteration_score > MATE_THRESHOLD) break;
        if (limits_.soft_ms > 0 && elapsed_ms() >= limits_.soft_ms) break;
    }

    result.nodes = nodes_;
    return result;
}

}

int static_exchange_eval(const Board& board, Move move) {
    return static_exchange_eval_impl(board, move);
}

SearchResult search(Board& board, const SearchLimits& limits, std::ostream* info,
                    const std::vector<std::uint64_t>& history, TranspositionTable* tt) {
    if (tt) tt->new_search();
    Searcher searcher(board, limits, history, tt);
    return searcher.run(info);
}
