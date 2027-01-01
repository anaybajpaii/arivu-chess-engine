#include <cctype>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <initializer_list>
#include <iostream>
#include <random>
#include <set>
#include <sstream>
#include <string>
#include <vector>

#include "attacks.h"
#include "bitboard.h"
#include "board.h"
#include "eval.h"
#include "explain.h"
#include "move.h"
#include "movegen.h"
#include "perft.h"
#include "search.h"
#include "tt.h"
#include "uci.h"
#include "zobrist.h"

namespace {

int failures = 0;

void check(bool ok, const std::string& name) {
    std::cout << (ok ? "PASS " : "FAIL ") << name << "\n";
    if (!ok) ++failures;
}

Square sq(const char* name) { return make_square(name[0] - 'a', name[1] - '1'); }

Bitboard bb(std::initializer_list<const char*> names) {
    Bitboard result = 0;
    for (const char* n : names) result |= square_bb(sq(n));
    return result;
}

MoveList moves_for(const std::string& fen) {
    Board b;
    b.set_fen(fen);
    MoveList list;
    generate_pseudo_legal(b, list);
    return list;
}

MoveList legal_for(const std::string& fen) {
    Board b;
    b.set_fen(fen);
    MoveList list;
    generate_legal(b, list);
    return list;
}

bool has_move(const MoveList& list, const std::string& uci, int flags) {
    for (const Move& m : list) {
        if (m.to_uci() == uci && m.flags() == flags) return true;
    }
    return false;
}

bool has_uci(const MoveList& list, const std::string& uci) {
    for (const Move& m : list) {
        if (m.to_uci() == uci) return true;
    }
    return false;
}

Move find_move(const MoveList& list, const std::string& uci) {
    for (const Move& m : list) {
        if (m.to_uci() == uci) return m;
    }
    return Move();
}

int promotion_count(const MoveList& list) {
    int n = 0;
    for (const Move& m : list) {
        if (m.is_promotion()) ++n;
    }
    return n;
}

std::string fen_after(const std::string& fen, const std::string& uci) {
    Board b;
    b.set_fen(fen);
    MoveList list;
    generate_legal(b, list);
    b.make_move(find_move(list, uci));
    return b.to_fen();
}

bool roundtrip(const std::string& fen) {
    Board b;
    b.set_fen(fen);
    Board original = b;
    MoveList first;
    generate_legal(b, first);
    for (const Move& m : first) {
        Undo u1 = b.make_move(m);
        Board after_first = b;
        MoveList second;
        generate_legal(b, second);
        for (const Move& r : second) {
            Undo u2 = b.make_move(r);
            b.unmake_move(r, u2);
            if (!(b == after_first)) return false;
        }
        b.unmake_move(m, u1);
        if (!(b == original)) return false;
    }
    return true;
}

std::uint64_t perft_of(const std::string& fen, int depth) {
    Board b;
    b.set_fen(fen);
    return perft(b, depth);
}

void check_perft(const std::string& name, const std::string& fen, int depth,
                 std::uint64_t expected) {
    std::uint64_t got = perft_of(fen, depth);
    check(got == expected, "perft " + name + " depth " + std::to_string(depth) + " = " +
                               std::to_string(expected));
}

std::string run_uci(const std::string& input) {
    std::istringstream in(input);
    std::ostringstream out;
    uci_loop(in, out);
    return out.str();
}

std::string bestmove_of(const std::string& output) {
    std::size_t pos = output.find("bestmove ");
    if (pos == std::string::npos) return "";
    std::istringstream ss(output.substr(pos + 9));
    std::string move;
    ss >> move;
    return move;
}

bool contains(const std::string& text, const std::string& part) {
    return text.find(part) != std::string::npos;
}

bool random_games_are_legal(int games, int max_plies) {
    for (int g = 0; g < games; ++g) {
        std::string moves;
        for (int ply = 0; ply < max_plies; ++ply) {
            std::string command = "position startpos";
            if (!moves.empty()) command += " moves" + moves;
            std::string output = run_uci(command + "\ngo depth 2\n");
            std::string move = bestmove_of(output);
            if (contains(output, "info string") || move.empty()) return false;
            if (move == "0000") break;
            moves += " " + move;
        }
    }
    return true;
}

std::string mirror_fen(const std::string& fen) {
    std::istringstream in(fen);
    std::string placement, side, castling, ep, rest;
    in >> placement >> side >> castling >> ep;
    std::getline(in, rest);

    std::vector<std::string> ranks;
    std::string current;
    for (char c : placement) {
        if (c == '/') {
            ranks.push_back(current);
            current.clear();
        } else {
            current += c;
        }
    }
    ranks.push_back(current);

    auto swap_case = [](char c) {
        unsigned char u = static_cast<unsigned char>(c);
        if (std::isupper(u)) return static_cast<char>(std::tolower(u));
        if (std::islower(u)) return static_cast<char>(std::toupper(u));
        return c;
    };

    std::string mirrored;
    for (std::size_t i = ranks.size(); i-- > 0;) {
        for (char c : ranks[i]) mirrored += swap_case(c);
        if (i > 0) mirrored += '/';
    }

    side = (side == "w") ? "b" : "w";
    for (char& c : castling) c = swap_case(c);
    if (ep != "-") ep[1] = static_cast<char>('1' + '8' - ep[1]);

    return mirrored + ' ' + side + ' ' + castling + ' ' + ep + rest;
}

int eval_of(const std::string& fen) {
    Board b;
    b.set_fen(fen);
    return evaluate(b);
}

bool eval_is_mirror_symmetric(const std::string& fen) {
    return eval_of(fen) == eval_of(mirror_fen(fen));
}

bool random_positions_are_mirror_symmetric(int games, int plies) {
    std::mt19937 gen(12345);
    for (int g = 0; g < games; ++g) {
        Board b;
        b.set_fen(START_FEN);
        for (int ply = 0; ply < plies; ++ply) {
            if (!eval_is_mirror_symmetric(b.to_fen())) return false;
            MoveList list;
            generate_legal(b, list);
            if (list.count == 0) break;
            std::uniform_int_distribution<int> pick(0, list.count - 1);
            b.make_move(list.moves[pick(gen)]);
        }
    }
    return true;
}

bool is_noisy_move(Move m) {
    return m.is_capture() || (m.is_promotion() && m.promotion_type() == QUEEN);
}

int reference_quiescence(Board& b, int ply, int alpha, int beta) {
    bool checked = in_check(b, b.side_to_move);
    MoveList legal;
    generate_legal(b, legal);

    if (checked) {
        if (legal.count == 0) return -MATE_SCORE + ply;
        if (b.halfmove_clock >= 100) return 0;
    } else if (b.halfmove_clock >= 100) {
        return 0;
    }

    int best = checked ? -INF_SCORE : evaluate(b);
    if (best >= beta) return best;
    if (best > alpha) alpha = best;

    for (const Move& m : legal) {
        if (!checked && !is_noisy_move(m)) continue;
        Undo u = b.make_move(m);
        int score = -reference_quiescence(b, ply + 1, -beta, -alpha);
        b.unmake_move(m, u);
        if (score > best) best = score;
        if (best > alpha) alpha = best;
        if (alpha >= beta) break;
    }
    return best;
}

int minimax(Board& b, int depth, int ply) {
    if (depth <= 0) return reference_quiescence(b, ply, -INF_SCORE, INF_SCORE);

    MoveList list;
    generate_legal(b, list);
    if (list.count == 0) return in_check(b, b.side_to_move) ? -MATE_SCORE + ply : 0;
    if (b.halfmove_clock >= 100) return 0;

    int best = -INF_SCORE;
    for (const Move& m : list) {
        Undo u = b.make_move(m);
        int score = -minimax(b, depth - 1, ply + 1);
        b.unmake_move(m, u);
        if (score > best) best = score;
    }
    return best;
}

bool search_matches_minimax(const std::string& fen, int depth) {
    Board b;
    b.set_fen(fen);
    Board original = b;

    SearchLimits limits;
    limits.max_depth = depth;
    limits.null_move = false;
    SearchResult result = search(b, limits, nullptr);

    bool unchanged = (b == original);
    int expected = minimax(b, depth, 0);
    return result.found && result.depth == depth && result.score == expected && unchanged;
}

std::string timed_uci(const std::string& input, long long& elapsed_ms) {
    auto begin = std::chrono::steady_clock::now();
    std::string output = run_uci(input);
    auto end = std::chrono::steady_clock::now();
    elapsed_ms = std::chrono::duration_cast<std::chrono::milliseconds>(end - begin).count();
    return output;
}

bool hash_is_consistent(Board& b, int depth) {
    if (b.hash != b.compute_hash()) return false;
    if (depth == 0) return true;
    MoveList list;
    generate_legal(b, list);
    for (const Move& m : list) {
        Board before = b;
        Undo u = b.make_move(m);
        bool ok = hash_is_consistent(b, depth - 1);
        b.unmake_move(m, u);
        if (!ok || !(b == before)) return false;
    }
    return true;
}

bool random_games_keep_hash_in_sync(int games, int max_plies) {
    std::mt19937 rng(12345);
    for (int g = 0; g < games; ++g) {
        Board b;
        b.set_fen(START_FEN);
        for (int ply = 0; ply < max_plies; ++ply) {
            if (b.hash != b.compute_hash()) return false;
            Board reloaded;
            reloaded.set_fen(b.to_fen());
            if (reloaded.hash != b.hash) return false;
            MoveList list;
            generate_legal(b, list);
            if (list.count == 0) break;
            b.make_move(list.moves[rng() % static_cast<unsigned>(list.count)]);
        }
    }
    return true;
}

std::uint64_t hash_after(const std::string& position_args) {
    Board b;
    std::vector<std::uint64_t> history;
    if (!parse_position(b, position_args, history)) return 0;
    return b.hash;
}

bool all_keys_are_distinct_and_nonzero() {
    std::set<std::uint64_t> seen;
    std::size_t expected = 0;
    for (const auto& per_piece : zobrist::KEYS.piece) {
        for (std::uint64_t key : per_piece) {
            seen.insert(key);
            ++expected;
        }
    }
    for (std::uint64_t key : zobrist::KEYS.castling) {
        seen.insert(key);
        ++expected;
    }
    for (std::uint64_t key : zobrist::KEYS.ep_file) {
        seen.insert(key);
        ++expected;
    }
    seen.insert(zobrist::KEYS.side);
    ++expected;
    return seen.size() == expected && seen.count(0) == 0;
}

std::vector<std::uint64_t> history_that_repeats_every_reply(const std::string& fen) {
    Board b;
    b.set_fen(fen);
    MoveList list;
    generate_legal(b, list);
    std::vector<std::uint64_t> history;
    for (const Move& m : list) {
        Undo u = b.make_move(m);
        history.push_back(0x0123456789ABCDEFULL);
        history.push_back(b.hash);
        b.unmake_move(m, u);
    }
    return history;
}

SearchResult fixed_depth_search(const std::string& fen, int depth, TranspositionTable* tt,
                                bool null_move = false) {
    Board b;
    b.set_fen(fen);
    SearchLimits limits;
    limits.max_depth = depth;
    limits.null_move = null_move;
    return search(b, limits, nullptr, {}, tt);
}

bool attacker_mates(Board& b, int n) {
    MoveList list;
    generate_legal(b, list);
    for (const Move& m : list) {
        Undo u = b.make_move(m);
        MoveList replies;
        generate_legal(b, replies);
        bool wins = false;
        if (replies.count == 0) {
            wins = in_check(b, b.side_to_move);
        } else if (n > 1) {
            wins = true;
            for (const Move& r : replies) {
                Undo v = b.make_move(r);
                bool ok = attacker_mates(b, n - 1);
                b.unmake_move(r, v);
                if (!ok) {
                    wins = false;
                    break;
                }
            }
        }
        b.unmake_move(m, u);
        if (wins) return true;
    }
    return false;
}

bool move_mates_in(const std::string& fen, const std::string& uci, int n) {
    Board b;
    b.set_fen(fen);
    MoveList list;
    generate_legal(b, list);
    Move m = find_move(list, uci);
    if (m.data == 0) return false;
    b.make_move(m);
    MoveList replies;
    generate_legal(b, replies);
    if (replies.count == 0) return in_check(b, b.side_to_move);
    if (n == 1) return false;
    for (const Move& r : replies) {
        Undo v = b.make_move(r);
        bool ok = attacker_mates(b, n - 1);
        b.unmake_move(r, v);
        if (!ok) return false;
    }
    return true;
}

bool null_move_round_trips(const std::string& fen) {
    Board b;
    b.set_fen(fen);
    Board before = b;
    Undo u = b.make_null_move();
    bool flipped = b.side_to_move != before.side_to_move && b.ep_square == NO_SQUARE &&
                   b.halfmove_clock == 0 && b.hash == b.compute_hash() &&
                   b.hash != before.hash;
    b.unmake_null_move(u);
    return flipped && b == before && b.hash == before.hash;
}

bool random_games_survive_null_moves(int games, int max_plies) {
    std::mt19937 rng(777);
    for (int g = 0; g < games; ++g) {
        Board b;
        b.set_fen(START_FEN);
        for (int ply = 0; ply < max_plies; ++ply) {
            if (!null_move_round_trips(b.to_fen())) return false;
            Board before = b;
            Undo first = b.make_null_move();
            MoveList list;
            generate_legal(b, list);
            if (list.count > 0) {
                Move m = list.moves[rng() % static_cast<unsigned>(list.count)];
                Undo second = b.make_move(m);
                if (b.hash != b.compute_hash()) return false;
                b.unmake_move(m, second);
            }
            b.unmake_null_move(first);
            if (!(b == before)) return false;
            MoveList real;
            generate_legal(b, real);
            if (real.count == 0) break;
            b.make_move(real.moves[rng() % static_cast<unsigned>(real.count)]);
        }
    }
    return true;
}

bool tt_search_matches_plain(const std::string& fen, int depth) {
    TranspositionTable tt(4);
    SearchResult plain = fixed_depth_search(fen, depth, nullptr);
    SearchResult with_tt = fixed_depth_search(fen, depth, &tt);
    return plain.found && with_tt.found && plain.score == with_tt.score &&
           with_tt.depth == plain.depth && with_tt.depth > 0;
}

int last_hashfull(const std::string& output) {
    std::size_t at = output.rfind(" hashfull ");
    if (at == std::string::npos) return -1;
    return std::stoi(output.substr(at + 10));
}

long long nodes_at_depth(const std::string& output, int depth) {
    std::string marker = "info depth " + std::to_string(depth) + " ";
    std::size_t line = output.find(marker);
    if (line == std::string::npos) return -1;
    std::size_t nodes = output.find(" nodes ", line);
    if (nodes == std::string::npos) return -1;
    return std::stoll(output.substr(nodes + 7));
}

std::string explain_text(const std::string& fen, int depth, bool* board_unchanged = nullptr) {
    Board b;
    b.set_fen(fen);
    TranspositionTable tt(8);
    SearchLimits limits;
    limits.max_depth = depth;
    SearchResult result = search(b, limits, nullptr, {}, &tt);
    Board before = b;
    std::string text;
    for (const std::string& line : explain_search(b, {}, result, &tt, depth)) text += line + "\n";
    if (board_unchanged) *board_unchanged = (b == before);
    return text;
}

bool terms_match_evaluate(int games, int plies) {
    std::mt19937 rng(4242);
    for (int g = 0; g < games; ++g) {
        Board b;
        b.set_fen(START_FEN);
        for (int ply = 0; ply < plies; ++ply) {
            EvalTerms terms = evaluate_terms(b);
            if (terms.total() != evaluate(b)) return false;
            Board mirrored;
            mirrored.set_fen(mirror_fen(b.to_fen()));
            EvalTerms other = evaluate_terms(mirrored);
            if (terms.material != other.material || terms.placement != other.placement ||
                terms.king != other.king)
                return false;
            MoveList list;
            generate_legal(b, list);
            if (list.count == 0) break;
            b.make_move(list.moves[rng() % static_cast<unsigned>(list.count)]);
        }
    }
    return true;
}

bool every_line_has_prefix(const std::string& output, const std::string& prefix) {
    std::istringstream in(output);
    int seen = 0;
    for (std::string line; std::getline(in, line);) {
        if (line.rfind("info string explain ", 0) == 0) {
            ++seen;
        } else if (line.rfind(prefix, 0) == 0) {
            return false;
        }
    }
    return seen > 0;
}

std::vector<int> listed_alternative_scores(const std::string& text) {
    std::vector<int> scores;
    std::istringstream in(text);
    for (std::string line; std::getline(in, line);) {
        if (line.rfind("  ", 0) != 0) continue;
        std::size_t at = line.find("): ");
        if (at == std::string::npos) continue;
        std::size_t start = at + 3;
        if (start >= line.size() || (line[start] != '+' && line[start] != '-')) continue;
        double pawns = std::stod(line.substr(start));
        scores.push_back(static_cast<int>(pawns * 100 + (pawns < 0 ? -0.5 : 0.5)));
    }
    return scores;
}

const char* KIWIPETE = "r3k2r/p1ppqpb1/bn2pnp1/3PN3/1p2P3/2N2Q1p/PPPBBPPP/R3K2R w KQkq - 0 1";
const char* POSITION_3 = "8/2p5/3p4/KP5r/1R3p1k/8/4P1P1/8 w - - 0 1";
const char* POSITION_4 = "r2q1rk1/pP1p2pp/Q4n2/bbp1p3/Np6/1B3NBn/pPPP1PPP/R3K2R b KQ - 0 1";
const char* POSITION_5 = "rnbq1k1r/pp1Pbppp/2p5/8/2B5/8/PPP1NnPP/RNBQK2R w KQ - 1 8";
const char* MIDDLEGAME = "r4rk1/1pp1qppp/p1np1n2/2b1pb2/4P3/2NP1N2/PPP1BPPP/R2Q1RK1 w - - 0 10";

}  // namespace

int main() {
    init_attacks();

    check(KNIGHT_ATTACKS[sq("e4")] == bb({"d6", "f6", "c5", "g5", "c3", "g3", "d2", "f2"}),
          "knight on e4");
    check(KNIGHT_ATTACKS[sq("a1")] == bb({"b3", "c2"}), "knight on a1");
    check(KING_ATTACKS[sq("a1")] == bb({"a2", "b1", "b2"}), "king on a1");
    check(popcount(KING_ATTACKS[sq("e4")]) == 8, "king on e4 has 8 squares");
    check(PAWN_ATTACKS[WHITE][sq("e4")] == bb({"d5", "f5"}), "white pawn on e4");
    check(PAWN_ATTACKS[WHITE][sq("a2")] == bb({"b3"}), "white pawn on a2 (edge)");
    check(PAWN_ATTACKS[BLACK][sq("h7")] == bb({"g6"}), "black pawn on h7 (edge)");

    check(rook_attacks(sq("d4"), bb({"d6", "b4"})) ==
              bb({"d5", "d6", "d3", "d2", "d1", "e4", "f4", "g4", "h4", "c4", "b4"}),
          "rook on d4 with blockers on d6 and b4");
    check(bishop_attacks(sq("d4"), bb({"f6"})) ==
              bb({"e5", "f6", "c5", "b6", "a7", "e3", "f2", "g1", "c3", "b2", "a1"}),
          "bishop on d4 with blocker on f6");
    check(popcount(rook_attacks(sq("a1"), 0)) == 14, "rook on a1, empty board");

    Board start;
    start.set_fen(START_FEN);
    check(is_square_attacked(start, sq("e3"), WHITE), "e3 attacked by white at start");
    check(!is_square_attacked(start, sq("e4"), WHITE), "e4 not attacked by white at start");
    check(is_square_attacked(start, sq("e6"), BLACK), "e6 attacked by black at start");
    check(!in_check(start, WHITE), "white not in check at start");

    Board checked;
    checked.set_fen("4k3/8/8/8/8/8/4r3/4K3 w - - 0 1");
    check(in_check(checked, WHITE), "white in check from rook on e2");

    check(moves_for(START_FEN).count == 20, "start position has 20 pseudo-legal moves");
    check(moves_for("r3k2r/8/8/8/8/8/8/R3K2R w KQkq - 0 1").count == 26,
          "castling test position has 26 moves");

    MoveList promo = moves_for("8/P7/8/8/8/8/8/k6K w - - 0 1");
    check(promo.count == 7, "promotion position has 7 moves");
    check(promotion_count(promo) == 4, "pawn on a7 has 4 promotions");
    check(has_move(promo, "a7a8q", PROMO_QUEEN), "a7a8q is generated");

    MoveList blocked = moves_for("4kr2/8/8/8/8/8/8/R3K2R w KQ - 0 1");
    check(!has_move(blocked, "e1g1", KING_CASTLE), "no short castle through attacked f1");
    check(has_move(blocked, "e1c1", QUEEN_CASTLE), "long castle still allowed");

    MoveList ep = moves_for("rnbqkbnr/ppp1pppp/8/8/3pP3/8/PPPP1PPP/RNBQKBNR b KQkq e3 0 3");
    check(has_move(ep, "d4e3", EP_CAPTURE), "en passant d4e3 is generated");

    check(fen_after(START_FEN, "e2e4") ==
              "rnbqkbnr/pppppppp/8/8/4P3/8/PPPP1PPP/RNBQKBNR b KQkq e3 0 1",
          "e2e4 sets the en passant square");
    check(fen_after("r3k2r/8/8/8/8/8/8/R3K2R w KQkq - 0 1", "e1g1") ==
              "r3k2r/8/8/8/8/8/8/R4RK1 b kq - 1 1",
          "short castling moves the rook and clears white rights");
    check(fen_after("r3k2r/8/8/8/8/8/8/R3K2R w KQkq - 0 1", "e1c1") ==
              "r3k2r/8/8/8/8/8/8/2KR3R b kq - 1 1",
          "long castling moves the rook and clears white rights");
    check(fen_after("r3k2r/8/8/8/8/8/8/R3K2R w KQkq - 0 1", "a1a8") ==
              "R3k2r/8/8/8/8/8/8/4K2R b Kk - 0 1",
          "capturing a rook clears both affected castling rights");
    check(fen_after("8/P7/8/8/8/8/8/k6K w - - 0 1", "a7a8q") == "Q7/8/8/8/8/8/8/k6K b - - 0 1",
          "promotion replaces the pawn with a queen");
    check(fen_after("rnbqkbnr/ppp1pppp/8/8/3pP3/8/PPPP1PPP/RNBQKBNR b KQkq e3 0 3", "d4e3") ==
              "rnbqkbnr/ppp1pppp/8/8/8/4p3/PPPP1PPP/RNBQKBNR w KQkq - 0 4",
          "en passant removes the captured pawn");

    check(roundtrip(START_FEN), "make/unmake roundtrip from the start position");
    check(roundtrip(KIWIPETE), "make/unmake roundtrip on Kiwipete");
    check(roundtrip(POSITION_3), "make/unmake roundtrip on position 3");
    check(roundtrip(POSITION_4), "make/unmake roundtrip on position 4");
    check(roundtrip(POSITION_5), "make/unmake roundtrip on position 5");
    check(roundtrip(MIDDLEGAME), "make/unmake roundtrip on a middlegame position");
    check(roundtrip("8/P7/8/8/8/8/8/k6K w - - 0 1"), "make/unmake roundtrip with promotions");
    check(roundtrip("rnbqkbnr/ppp1pppp/8/8/3pP3/8/PPPP1PPP/RNBQKBNR b KQkq e3 0 3"),
          "make/unmake roundtrip with en passant");

    check(legal_for(START_FEN).count == 20, "start position has 20 legal moves");
    check(legal_for(KIWIPETE).count == 48, "Kiwipete has 48 legal moves");
    check(legal_for(POSITION_3).count == 14, "position 3 has 14 legal moves");
    check(legal_for(POSITION_4).count == 6, "position 4 has 6 legal moves");
    check(legal_for(POSITION_5).count == 44, "position 5 has 44 legal moves");
    check(legal_for(MIDDLEGAME).count == 28, "middlegame position has 28 legal moves");

    MoveList pinned = legal_for("4k3/4r3/8/8/8/8/4N3/4K3 w - - 0 1");
    check(pinned.count == 4, "pinned knight leaves only the 4 king moves");
    check(!has_uci(pinned, "e2c3"), "pinned knight cannot move");

    MoveList evasions = legal_for("4k3/8/8/8/8/8/4r3/4K3 w - - 0 1");
    check(evasions.count == 3, "rook check leaves 3 legal moves");
    check(has_uci(evasions, "e1e2"), "king can capture the undefended checking rook");

    std::string ep_pin = "8/8/8/8/k2pP2R/8/8/4K3 b - e3 0 1";
    check(has_move(moves_for(ep_pin), "d4e3", EP_CAPTURE), "pinned en passant is pseudo-legal");
    check(!has_uci(legal_for(ep_pin), "d4e3"), "en passant that exposes the king is illegal");

    check_perft("start", START_FEN, 1, 20);
    check_perft("start", START_FEN, 2, 400);
    check_perft("start", START_FEN, 3, 8902);
    check_perft("start", START_FEN, 4, 197281);
    check_perft("start", START_FEN, 5, 4865609);

    check_perft("Kiwipete", KIWIPETE, 1, 48);
    check_perft("Kiwipete", KIWIPETE, 2, 2039);
    check_perft("Kiwipete", KIWIPETE, 3, 97862);
    check_perft("Kiwipete", KIWIPETE, 4, 4085603);

    check_perft("position 3", POSITION_3, 1, 14);
    check_perft("position 3", POSITION_3, 2, 191);
    check_perft("position 3", POSITION_3, 3, 2812);
    check_perft("position 3", POSITION_3, 4, 43238);
    check_perft("position 3", POSITION_3, 5, 674624);

    check_perft("position 4", POSITION_4, 1, 6);
    check_perft("position 4", POSITION_4, 2, 264);
    check_perft("position 4", POSITION_4, 3, 9467);
    check_perft("position 4", POSITION_4, 4, 422333);

    check_perft("position 5", POSITION_5, 1, 44);
    check_perft("position 5", POSITION_5, 2, 1486);
    check_perft("position 5", POSITION_5, 3, 62379);
    check_perft("position 5", POSITION_5, 4, 2103487);

    check_perft("middlegame", MIDDLEGAME, 1, 28);
    check_perft("middlegame", MIDDLEGAME, 2, 1335);
    check_perft("middlegame", MIDDLEGAME, 3, 38160);
    check_perft("middlegame", MIDDLEGAME, 4, 1727073);

    std::string handshake = run_uci("uci\nisready\nquit\n");
    check(contains(handshake, "id name Arivu"), "uci replies with the engine name");
    check(contains(handshake, "uciok"), "uci replies uciok");
    check(contains(handshake, "readyok"), "isready replies readyok");
    check(!contains(run_uci("quit\nisready\n"), "readyok"), "nothing is processed after quit");

    Board parsed;
    std::vector<std::uint64_t> parsed_history;
    check(parse_position(parsed, " startpos moves e2e4 e7e5 g1f3", parsed_history) &&
              parsed.to_fen() == "rnbqkbnr/pppp1ppp/8/4p3/4P3/5N2/PPPP1PPP/RNBQKB1R b KQkq - 1 2",
          "position startpos with moves");
    check(parse_position(parsed, " fen 4k3/8/8/8/8/8/4P3/4K3 w - - 0 1 moves e2e4", parsed_history) &&
              parsed.to_fen() == "4k3/8/8/8/4P3/8/8/4K3 b - e3 0 1",
          "position fen with moves");

    Board untouched;
    untouched.set_fen(START_FEN);
    Board attempt = untouched;
    check(!parse_position(attempt, " startpos moves e2e4 e2e5", parsed_history) && attempt == untouched,
          "an illegal move is rejected and leaves the board unchanged");
    check(!parse_position(attempt, " fen not a real fen", parsed_history) && attempt == untouched,
          "an invalid fen is rejected and leaves the board unchanged");

    std::string first_reply = run_uci("position startpos\ngo depth 2\n");
    check(has_uci(legal_for(START_FEN), bestmove_of(first_reply)),
          "go from the start position plays a legal move");
    check(bestmove_of(run_uci("position fen rnb1kbnr/pppp1ppp/8/4p3/6Pq/5P2/PPPPP2P/RNBQKBNR w KQkq - 1 3\ngo depth 2\n")) == "0000",
          "go in a checkmated position replies 0000");
    check(bestmove_of(run_uci("position fen 7k/5Q2/6K1/8/8/8/8/8 b - - 0 1\ngo depth 2\n")) == "0000",
          "go in a stalemated position replies 0000");
    check(random_games_are_legal(20, 150), "20 random games play only legal moves through uci");

    check(eval_of(START_FEN) == 0, "the start position evaluates to 0");
    check(eval_is_mirror_symmetric(KIWIPETE), "Kiwipete evaluates the same when mirrored");
    check(eval_is_mirror_symmetric(POSITION_3), "position 3 evaluates the same when mirrored");
    check(eval_is_mirror_symmetric(POSITION_4), "position 4 evaluates the same when mirrored");
    check(eval_is_mirror_symmetric(POSITION_5), "position 5 evaluates the same when mirrored");
    check(eval_is_mirror_symmetric(MIDDLEGAME),
          "the middlegame position evaluates the same when mirrored");
    check(random_positions_are_mirror_symmetric(5, 100),
          "500 random game positions evaluate the same when mirrored");

    int queen_up = eval_of("4k3/8/8/8/8/8/8/3QK3 w - - 0 1");
    check(queen_up >= 850 && queen_up <= 1000, "a queen up is worth about 900");
    check(eval_of("4k3/8/8/8/8/8/8/3QK3 b - - 0 1") == -queen_up,
          "the score flips sign with the side to move");
    check(eval_of("4k3/8/8/8/3N4/8/8/4K3 w - - 0 1") > eval_of("4k3/8/8/8/8/8/8/N3K3 w - - 0 1"),
          "a central knight beats a corner knight");
    check(eval_of("4k3/8/4P3/8/8/8/8/4K3 w - - 0 1") > eval_of("4k3/8/8/8/8/4P3/8/4K3 w - - 0 1"),
          "an advanced pawn beats a pawn on its third rank");
    check(eval_of("7k/8/8/8/3K4/8/8/8 w - - 0 1") > eval_of("7k/8/8/8/8/8/8/K7 w - - 0 1"),
          "in the endgame the king prefers the centre");
    check(eval_of("rnbqkbnr/pppppppp/8/8/8/4K3/PPPPPPPP/RNBQ1BNR w - - 0 1") < 0,
          "in the middlegame a king that walks out is penalised");
    {
        Board shielded;
        Board exposed;
        check(shielded.set_fen("r3k3/5ppp/8/8/8/8/5PPP/R5K1 w - - 0 1"),
              "king safety shielded test FEN parses");
        check(exposed.set_fen("r3k3/5ppp/8/8/8/8/5P1P/R5K1 w - - 0 1"),
              "king safety exposed test FEN parses");
        check(evaluate_terms(shielded).king > evaluate_terms(exposed).king,
              "pawn shield improves king safety evaluation");
    }

    check(bestmove_of(run_uci("position fen 6k1/5ppp/8/8/8/8/8/R3K3 w - - 0 1\ngo depth 2\n")) == "a1a8",
          "go plays mate in one");
    check(bestmove_of(run_uci("position fen 4k3/8/8/3q4/8/8/8/3RK3 w - - 0 1\ngo depth 2\n")) == "d1d5",
          "go captures a free queen");

    check(search_matches_minimax(START_FEN, 3), "alpha-beta matches plain minimax from the start");
    check(search_matches_minimax(POSITION_3, 4), "alpha-beta matches plain minimax on position 3");
    check(search_matches_minimax(POSITION_5, 1), "alpha-beta matches plain minimax on position 5");
    check(search_matches_minimax(MIDDLEGAME, 2),
          "alpha-beta matches plain minimax on the middlegame position");

    check(search_matches_minimax("7k/8/8/8/8/8/p5K1/8 w - - 0 1", 1),
          "alpha-beta matches plain minimax when a pawn can promote at the leaf");
    check(search_matches_minimax("8/P6k/8/8/8/8/6K1/8 b - - 0 1", 2),
          "alpha-beta matches plain minimax with a promotion at depth 2");
    {
        Board promo;
        promo.set_fen("7k/8/8/8/8/8/p5K1/8 w - - 0 1");
        SearchLimits limits;
        limits.max_depth = 1;
        SearchResult result = search(promo, limits, nullptr);
        check(result.found && result.score < -500, "quiescence sees the promotion that follows");
    }

    check(bestmove_of(run_uci("position fen 4k3/8/4p3/3p4/8/8/8/3QK3 w - - 0 1\ngo depth 1\n")) !=
              "d1d5",
          "quiescence stops a depth 1 search from grabbing a defended pawn");

    std::string depth_run = run_uci("position startpos\ngo depth 3\n");
    check(contains(depth_run, "info depth 3 ") && !contains(depth_run, "info depth 4 "),
          "go depth 3 stops at depth 3");

    std::string mate_one = run_uci("position fen 6k1/5ppp/8/8/8/8/8/R3K3 w - - 0 1\ngo depth 3\n");
    check(contains(mate_one, "score mate 1") && bestmove_of(mate_one) == "a1a8",
          "search reports mate in 1 and plays it");

    std::string mate_two = run_uci("position fen 7k/8/8/8/8/8/1R6/R6K w - - 0 1\ngo depth 5\n");
    std::string mate_two_move = bestmove_of(mate_two);
    check(contains(mate_two, "score mate 2") &&
              move_mates_in("7k/8/8/8/8/8/1R6/R6K w - - 0 1", mate_two_move, 2),
          "search finds mate in 2");
    check(!contains(mate_two, "info depth 4 "), "search stops once a mate is found");

    std::string mated = run_uci("position fen 8/8/8/2R5/8/6K1/7R/5k2 b - - 0 1\ngo depth 3\n");
    check(contains(mated, "score mate -1"), "search reports being mated in 1");

    check(bestmove_of(run_uci("position fen 4k3/8/4p3/3p4/8/8/8/3QK3 w - - 0 1\ngo depth 3\n")) !=
              "d1d5",
          "search does not take a defended pawn with the queen");

    std::string forced = run_uci("position fen 7k/1R6/8/8/8/8/8/R6K b - - 0 1\ngo depth 5\n");
    check(bestmove_of(forced) == "h8g8" && !contains(forced, "info depth"),
          "a single legal move is played without searching");

    Board fifty;
    fifty.set_fen("4k3/8/8/8/8/8/8/3QK3 w - - 99 80");
    SearchLimits fifty_limits;
    fifty_limits.max_depth = 2;
    check(search(fifty, fifty_limits, nullptr).score == 0, "search scores the fifty-move rule as a draw");


    {
        Board h;
        h.set_fen(START_FEN);
        check(h.hash != 0 && h.hash == h.compute_hash(), "the start position has a non-zero hash");
        check(all_keys_are_distinct_and_nonzero(), "all zobrist keys are distinct and non-zero");

        for (const char* fen : {START_FEN, KIWIPETE, POSITION_3, POSITION_4, POSITION_5, MIDDLEGAME}) {
            Board b;
            b.set_fen(fen);
            check(hash_is_consistent(b, 3),
                  std::string("incremental hash matches a full recompute to depth 3 from ") + fen);
        }
        check(random_games_keep_hash_in_sync(30, 200),
              "hash stays in sync with a recompute and a fen reload in random games");

        check(hash_after(" startpos moves g1f3 g8f6 b1c3 b8c6") ==
                  hash_after(" startpos moves b1c3 b8c6 g1f3 g8f6"),
              "transpositions reach the same hash");
        check(hash_after(" startpos moves g1f3 g8f6 f3g1 f6g8") == hash_after(" startpos"),
              "returning to the start position restores the hash");
        check(hash_after(" startpos moves e2e4") != hash_after(" startpos moves d2d4"),
              "different positions get different hashes");
        check(hash_after(" fen 4k3/8/8/8/8/8/8/4K3 w - - 0 1") !=
                  hash_after(" fen 4k3/8/8/8/8/8/8/4K3 b - - 0 1"),
              "the side to move changes the hash");
        check(hash_after(" fen r3k2r/8/8/8/8/8/8/R3K2R w KQkq - 0 1") !=
                  hash_after(" fen r3k2r/8/8/8/8/8/8/R3K2R w Kkq - 0 1"),
              "castling rights change the hash");
        check(hash_after(" fen 4k3/8/8/8/4Pp2/8/8/4K3 b - e3 0 1") !=
                  hash_after(" fen 4k3/8/8/8/4Pp2/8/8/4K3 b - - 0 1"),
              "an en passant square changes the hash");
        check(hash_after(" fen 4k3/8/8/8/8/8/8/4K3 w - - 0 1") ==
                  hash_after(" fen 4k3/8/8/8/8/8/8/4K3 w - - 37 90"),
              "the move counters do not change the hash");

        Board capture;
        capture.set_fen("4k3/8/8/3p4/4P3/8/8/4K3 w - - 0 1");
        Board before = capture;
        MoveList list;
        generate_legal(capture, list);
        bool restored = true;
        for (const Move& m : list) {
            Undo u = capture.make_move(m);
            capture.unmake_move(m, u);
            if (capture.hash != before.hash) restored = false;
        }
        check(restored, "unmake restores the hash");

        Board with_history;
        std::vector<std::uint64_t> history;
        check(parse_position(with_history, " startpos moves g1f3 g8f6 f3g1 f6g8", history) &&
                  history.size() == 4 && history[0] == with_history.hash,
              "position records the hash of every earlier position");
        check(parse_position(with_history, " startpos", history) && history.empty(),
              "position without moves has no history");
    }

    {
        const char* winning = "4k3/8/8/8/8/8/8/3QK3 w - - 90 80";
        Board b;
        b.set_fen(winning);
        SearchLimits limits;
        limits.max_depth = 1;
        int plain = search(b, limits, nullptr).score;
        int repeated = search(b, limits, nullptr, history_that_repeats_every_reply(winning)).score;
        check(plain > 500, "without history the queen is worth its value");
        check(repeated == 0, "a move that repeats an earlier position is scored as a draw");
    }

    {
        Board perpetual;
        perpetual.set_fen("6k1/8/5P2/5qp1/4Qr2/8/8/6K1 w - - 0 1");
        SearchLimits limits;
        limits.max_depth = 6;
        SearchResult result = search(perpetual, limits, nullptr);
        check(result.found && result.best.to_uci() == "e4e8" && result.score >= -50 &&
                  result.score <= 50,
              "search finds the perpetual check instead of losing");
    }

    {
        std::vector<std::uint64_t> shuffle_history;
        Board shuffle;
        check(parse_position(shuffle, " startpos moves g1f3 g8f6 f3g1", shuffle_history) &&
                  has_uci(legal_for("rnbqkb1r/pppppppp/5n2/8/8/8/PPPPPPPP/RNBQKBNR b KQkq - 2 2"),
                          "f6g8") &&
                  shuffle_history.size() == 3,
              "a shuffled opening position is parsed with its history");
        SearchLimits limits;
        limits.max_depth = 4;
        SearchResult result = search(shuffle, limits, nullptr, shuffle_history);
        check(result.found && has_uci(legal_for(shuffle.to_fen()), result.best.to_uci()),
              "search with game history returns a legal move");
    }

    {
        std::string base = "position fen 4k3/8/8/8/8/8/8/3QK3 w - - 0 1";
        std::string shuffled = run_uci(base + " moves d1d2 e8e7 d2d1\ngo depth 3\n");
        std::string fresh = run_uci("position fen 4k3/8/8/8/8/8/8/3QK3 b - - 3 1\ngo depth 3\n");
        check(bestmove_of(shuffled) == "e7e8" && contains(shuffled, "score cp 0 "),
              "uci passes the game history so the engine repeats the position to draw");
        check(!contains(fresh, "score cp 0 "), "the same kind of position without history is not a draw");
    }

    {
        TranspositionTable table(1);
        check(table.entry_count() == 65536, "a 1 MB table holds 65536 entries");
        table.resize(2);
        check(table.entry_count() == 131072, "resizing to 2 MB doubles the entry count");
        table.resize(1);

        Move first(sq("e2"), sq("e4"), DOUBLE_PUSH);
        Move second(sq("g1"), sq("f3"), QUIET);
        TTEntry entry;
        check(!table.probe(12345, entry), "an empty table has no entries");

        table.store(12345, first, -77, 6, BOUND_LOWER);
        check(table.probe(12345, entry) && entry.key == 12345 && entry.move == first &&
                  entry.score == -77 && entry.depth == 6 && entry.bound == BOUND_LOWER,
              "a stored entry comes back unchanged");
        check(!table.probe(12345 + table.entry_count(), entry),
              "a different key in the same slot is a miss");

        table.store(12345, Move(), 5, 4, BOUND_UPPER);
        check(table.probe(12345, entry) && entry.depth == 6 && entry.score == -77,
              "a shallower bound does not replace a deeper entry for the same position");
        table.store(12345, Move(), 9, 8, BOUND_UPPER);
        check(table.probe(12345, entry) && entry.depth == 8 && entry.score == 9 &&
                  entry.move == first,
              "a deeper entry replaces it and keeps the old move when it has none");
        table.store(12345, second, 3, 3, BOUND_EXACT);
        check(table.probe(12345, entry) && entry.score == 3 && entry.move == second,
              "an exact entry replaces a deeper bound for the same position");

        table.store(777, Move(), 1, 6, BOUND_LOWER);
        table.store(777, first, 2, 4, BOUND_UPPER);
        check(table.probe(777, entry) && entry.depth == 6 && entry.move == first,
              "a rejected shallow entry still supplies a missing move");

        std::uint64_t other = 12345 + table.entry_count();
        table.store(other, first, 1, 2, BOUND_EXACT);
        check(table.probe(12345, entry) && !table.probe(other, entry),
              "within one search a shallow entry does not evict a deep one");
        table.new_search();
        table.store(other, first, 1, 2, BOUND_EXACT);
        check(table.probe(other, entry) && !table.probe(12345, entry),
              "after a new search old entries can be replaced");

        table.clear();
        check(!table.probe(other, entry) && table.hashfull() == 0, "clear empties the table");
        for (std::uint64_t key = 0; key < 1000; ++key) table.store(key, first, 0, 1, BOUND_EXACT);
        check(table.hashfull() == 1000, "hashfull counts used entries in permille");
        table.new_search();
        check(table.hashfull() == 0, "hashfull ignores entries from earlier searches");

        check(score_to_tt(MATE_SCORE - 5, 3) == MATE_SCORE - 2, "a mate score is stored relative to the node");
        check(score_to_tt(-MATE_SCORE + 5, 3) == -MATE_SCORE + 2,
              "a mated score is stored relative to the node");
        check(score_from_tt(MATE_SCORE - 2, 1) == MATE_SCORE - 3, "a stored mate score is made relative to the root");
        check(score_from_tt(-MATE_SCORE + 2, 1) == -MATE_SCORE + 3,
              "a stored mated score is made relative to the root");
        bool roundtrip = true;
        for (int score : {-MATE_SCORE + 40, -5000, -1, 0, 1, 250, 5000, MATE_SCORE - 40}) {
            for (int ply = 0; ply < 20; ++ply) {
                if (score_from_tt(score_to_tt(score, ply), ply) != score) roundtrip = false;
            }
        }
        check(roundtrip, "scores survive a trip through the table at any ply");
        check(score_to_tt(137, 9) == 137 && score_from_tt(-137, 9) == -137,
              "ordinary scores are stored unchanged");
    }

    check(tt_search_matches_plain(START_FEN, 3), "the table does not change the score from the start");
    check(tt_search_matches_plain(KIWIPETE, 3), "the table does not change the score on Kiwipete");
    check(tt_search_matches_plain(POSITION_3, 4), "the table does not change the score on position 3");
    check(tt_search_matches_plain(POSITION_4, 3), "the table does not change the score on position 4");
    check(tt_search_matches_plain(POSITION_5, 3), "the table does not change the score on position 5");
    check(tt_search_matches_plain(MIDDLEGAME, 4),
          "the table does not change the score on the middlegame position");
    check(tt_search_matches_plain(START_FEN, 6), "the table does not change the score at depth 6");
    check(tt_search_matches_plain(KIWIPETE, 5), "the table does not change the score on Kiwipete at depth 5");
    check(tt_search_matches_plain(POSITION_3, 6), "the table does not change the score on position 3 at depth 6");
    check(tt_search_matches_plain(POSITION_4, 5), "the table does not change the score on position 4 at depth 5");
    check(tt_search_matches_plain(POSITION_5, 5), "the table does not change the score on position 5 at depth 5");
    check(tt_search_matches_plain(MIDDLEGAME, 6),
          "the table does not change the score on the middlegame position at depth 6");
    check(tt_search_matches_plain("8/8/1Q6/8/8/8/4K3/1k6 b - - 0 1", 8),
          "the table does not change a mated in 3 score at depth 8");
    check(tt_search_matches_plain("8/2Q5/8/8/8/8/3K4/5k2 w - - 0 1", 8),
          "the table does not change a mate in 4 score at depth 8");
    check(tt_search_matches_plain("8/2Q5/8/8/8/8/3K4/5k2 w - - 0 1", 7),
          "the table does not change a mate in 4 score");
    check(tt_search_matches_plain("8/8/1Q6/8/8/8/4K3/1k6 b - - 0 1", 7),
          "the table does not change a mated in 3 score");
    check(tt_search_matches_plain("8/8/8/8/R4K1k/8/8/8 w - - 0 1", 6),
          "the table does not change a mate in 3 score");

    {
        const char* transposition_heavy[] = {
            "1nbqkb1r/r3pppp/Pp5n/2P5/3p1P2/8/P1P1P1PP/RNBQKBNR b KQk - 1 8",
            "1r4kr/1b1n1pbp/1qp3Nn/p5p1/B3P3/P5PP/1PPPQP2/R1B1K1NR w KQ - 5 17",
            "r1bq1bnr/p1p1pppp/1pn5/4k3/4p2P/1PP2PP1/P2PPK2/RNBQ1BR1 b - - 0 9",
            "rn2k1nr/p2pp1b1/2p3p1/3b1pBp/Pp1PPQ2/1P3K1R/2P2P2/RNN5 b kq - 3 19",
            "rnb1kq1r/2p2pbp/5np1/p2p4/4p1P1/NP3P1N/P2PP2P/R1B1KB1R w KQkq - 2 14",
            "rnbq1knr/pp2p2p/5p1b/1Ppp2p1/7P/B1NPP3/P1P1BPP1/R2QK1NR w KQ - 3 9",
            "rnbqkb1r/p2p1ppp/7n/1pp1p3/8/N4P2/PPPPP1PP/R1BQKBNR w KQkq - 2 5",
            "r2qkbnr/pbpp1ppp/n7/1p2pP2/7P/8/PPPPP1PR/RNBQKBN1 w Qkq e6 0 5",
            "rnbqk1nr/pppp3p/3bp3/5pp1/1P2P3/2N5/P1PPNPPP/R1BQKB1R w KQkq - 0 5",
            "Bnbqkb2/3pp1p1/1rp2p1r/p2P4/Np2PPPp/7P/P1PKN3/R1Bn3R w - - 4 22"};
        bool all_match = true;
        for (const char* fen : transposition_heavy) {
            if (!tt_search_matches_plain(fen, 6)) all_match = false;
        }
        check(all_match, "the table does not change the score on ten positions with many transpositions");
        check(tt_search_matches_plain("1k6/7Q/8/2K5/1n6/8/8/8 b - - 0 1", 8),
              "the table keeps the mate distance when mated in 4");
    }

    {
        TranspositionTable tt(4);
        SearchResult with_tt = fixed_depth_search(MIDDLEGAME, 5, &tt);
        TranspositionTable deep_fresh(4);
        SearchResult deep_with = fixed_depth_search(MIDDLEGAME, 6, &deep_fresh);
        SearchResult deep_plain = fixed_depth_search(MIDDLEGAME, 6, nullptr);
        check(deep_with.nodes * 4 < deep_plain.nodes * 3,
              "the table cuts the nodes by a quarter or more at depth 6");

        TranspositionTable again(4);
        SearchResult repeat = fixed_depth_search(MIDDLEGAME, 5, &again);
        check(repeat.nodes == with_tt.nodes && repeat.score == with_tt.score &&
                  repeat.best == with_tt.best,
              "two searches with fresh tables give identical results");

        Board b;
        b.set_fen(MIDDLEGAME);
        Board original = b;
        SearchLimits limits;
        limits.max_depth = 4;
        search(b, limits, nullptr, {}, &tt);
        check(b == original, "searching with a table leaves the board unchanged");
    }

    {
        std::string mate_four = run_uci("position fen 8/2Q5/8/8/8/8/3K4/5k2 w - - 0 1\ngo depth 9\n");
        check(contains(mate_four, "score mate 4") &&
                  move_mates_in("8/2Q5/8/8/8/8/3K4/5k2 w - - 0 1", bestmove_of(mate_four), 4),
              "uci finds a mate in 4 using the table");
        std::string mate_three = run_uci("position fen 8/8/8/8/R4K1k/8/8/8 w - - 0 1\ngo depth 9\n");
        check(contains(mate_three, "score mate 3") &&
                  move_mates_in("8/8/8/8/R4K1k/8/8/8 w - - 0 1", bestmove_of(mate_three), 3),
              "uci finds a mate in 3 using the table");
        std::string mated_three = run_uci("position fen 8/8/1Q6/8/8/8/4K3/1k6 b - - 0 1\ngo depth 8\n");
        check(contains(mated_three, "score mate -3"), "uci reports being mated in 3 using the table");

        std::string options = run_uci("uci\n");
        check(contains(options, "option name Hash type spin default 16 min 1 max 1024"),
              "uci lists the Hash option");
        check(contains(options, "option name Clear Hash type button"), "uci lists the Clear Hash button");
        check(contains(run_uci("setoption name Hash value 1\nposition startpos\ngo depth 5\n"),
                       "hashfull"),
              "search info reports hashfull");
        std::string small = run_uci("setoption name Hash value 1\nposition startpos\ngo depth 5\n");
        check(!contains(small, "info string") &&
                  has_uci(legal_for(START_FEN), bestmove_of(small)),
              "a 1 MB table still plays a legal move");
        check(contains(run_uci("setoption name Hash value 0\n"), "info string invalid Hash value"),
              "Hash value 0 is rejected");
        check(contains(run_uci("setoption name Hash value 99999\n"), "info string invalid Hash value"),
              "an oversized Hash value is rejected");
        check(contains(run_uci("setoption name Hash value abc\n"), "info string invalid Hash value"),
              "a non-numeric Hash value is rejected");
        check(contains(run_uci("setoption name Colour value red\n"), "info string unknown option Colour"),
              "an unknown option is reported");
        check(run_uci("setoption name Clear Hash\n").empty(), "Clear Hash is accepted silently");

        std::string two_games = run_uci(
            "position startpos\ngo depth 6\nucinewgame\nposition startpos\ngo depth 6\n");
        std::size_t second = two_games.find("bestmove");
        long long first_nodes = nodes_at_depth(two_games, 6);
        long long second_nodes = nodes_at_depth(two_games.substr(second), 6);
        check(first_nodes > 0 && first_nodes == second_nodes,
              "ucinewgame clears the table so the next search starts fresh");

        std::string cleared = run_uci(
            "position startpos\ngo depth 6\nsetoption name Clear Hash\nposition startpos\ngo depth 6\n");
        long long cleared_first = nodes_at_depth(cleared, 6);
        long long cleared_second = nodes_at_depth(cleared.substr(cleared.find("bestmove")), 6);
        check(cleared_first > 0 && cleared_first == cleared_second,
              "Clear Hash empties the table so the next search starts fresh");

        int big_fill = last_hashfull(run_uci("position startpos\ngo depth 9\n"));
        int small_fill = last_hashfull(
            run_uci("setoption name Hash value 1\nposition startpos\ngo depth 9\n"));
        check(big_fill >= 0 && small_fill > big_fill + 100,
              "a smaller Hash setting gives a smaller, fuller table");

        std::string kept = run_uci("position startpos\ngo depth 6\nposition startpos\ngo depth 6\n");
        std::size_t kept_second = kept.find("bestmove");
        check(nodes_at_depth(kept.substr(kept_second), 6) * 2 < nodes_at_depth(kept, 6),
              "without ucinewgame the table carries over to the next search");
    }

    {
        Board perpetual;
        perpetual.set_fen("6k1/8/5P2/5qp1/4Qr2/8/8/6K1 w - - 0 1");
        TranspositionTable tt(4);
        SearchLimits limits;
        limits.max_depth = 6;
        SearchResult result = search(perpetual, limits, nullptr, {}, &tt);
        check(result.found && result.best.to_uci() == "e4e8" && result.score >= -50 &&
                  result.score <= 50,
              "the perpetual check is still found with the table");

        const char* winning = "4k3/8/8/8/8/8/8/3QK3 w - - 90 80";
        Board b;
        b.set_fen(winning);
        SearchLimits one;
        one.max_depth = 1;
        TranspositionTable tt2(4);
        check(search(b, one, nullptr, history_that_repeats_every_reply(winning), &tt2).score == 0,
              "repeating moves are still scored as draws with the table");
    }

    {
        check(null_move_round_trips(START_FEN), "a null move round trips from the start position");
        check(null_move_round_trips("rnbqkbnr/ppp1pppp/8/8/3pP3/8/PPPP1PPP/RNBQKBNR b KQkq e3 0 3"),
              "a null move clears the en passant square and restores it");
        check(null_move_round_trips(KIWIPETE), "a null move round trips on Kiwipete");
        check(null_move_round_trips("4k3/8/8/8/8/8/8/3QK3 b - - 57 80"),
              "a null move resets the halfmove clock and restores it");
        check(random_games_survive_null_moves(20, 120),
              "null moves keep the board and hash intact in random games");

        for (const char* fen : {MIDDLEGAME, KIWIPETE, POSITION_4, START_FEN}) {
            Board b;
            b.set_fen(fen);
            Board original = b;
            SearchLimits limits;
            limits.max_depth = 6;
            search(b, limits, nullptr);
            check(b == original && b.hash == original.hash,
                  std::string("a search with null moves leaves the board unchanged: ") + fen);
        }

        SearchResult pruned = fixed_depth_search(MIDDLEGAME, 7, nullptr, true);
        SearchResult exact = fixed_depth_search(MIDDLEGAME, 7, nullptr, false);
        check(pruned.found && pruned.nodes * 2 < exact.nodes,
              "null moves and move ordering at least halve the nodes at depth 7");
        SearchResult again = fixed_depth_search(MIDDLEGAME, 7, nullptr, true);
        check(again.nodes == pruned.nodes && again.best == pruned.best && again.score == pruned.score,
              "a search with null moves is deterministic");

        for (const char* fen : {"8/5pk1/6p1/8/3P4/6P1/5PK1/8 w - - 0 1",
                                "8/p1p5/1p1p4/3P1k2/1P3P2/P5K1/8/8 b - - 0 1",
                                "4k3/pppp4/8/8/8/8/PPPP4/4K3 w - - 0 1"}) {
            SearchResult with = fixed_depth_search(fen, 8, nullptr, true);
            SearchResult without = fixed_depth_search(fen, 8, nullptr, false);
            check(with.nodes == without.nodes && with.score == without.score,
                  std::string("pawn endings never try a null move: ") + fen);
        }

        check(fixed_depth_search("8/2Q5/8/8/8/8/3K4/5k2 w - - 0 1", 8, nullptr, true).score ==
                  fixed_depth_search("8/2Q5/8/8/8/8/3K4/5k2 w - - 0 1", 8, nullptr, false).score,
              "null moves do not change a mate in 4 score");
        check(fixed_depth_search("8/8/8/8/R4K1k/8/8/8 w - - 0 1", 6, nullptr, true).score ==
                  fixed_depth_search("8/8/8/8/R4K1k/8/8/8 w - - 0 1", 6, nullptr, false).score,
              "null moves do not change a mate in 3 score");
        check(fixed_depth_search("8/8/1Q6/8/8/8/4K3/1k6 b - - 0 1", 7, nullptr, true).score ==
                  fixed_depth_search("8/8/1Q6/8/8/8/4K3/1k6 b - - 0 1", 7, nullptr, false).score,
              "null moves do not change a mated in 3 score");

        SearchResult checked_root = fixed_depth_search(
            "rnb1kbnr/pppp1ppp/8/4p3/5PPq/8/PPPPP2P/RNBQKBNR w KQkq - 1 3", 6, nullptr, true);
        check(!checked_root.found && checked_root.score == -MATE_SCORE,
              "a checkmated root is still reported with null moves on");

        SearchResult free_queen = fixed_depth_search("4k3/8/8/3q4/8/8/8/3RK3 w - - 0 1", 6, nullptr, true);
        check(free_queen.best.to_uci() == "d1d5", "null moves do not stop a free queen being taken");

        SearchResult threat = fixed_depth_search("r1bqkbnr/pppp1ppp/2n5/4p3/2B1P3/5Q2/PPPP1PPP/RNB1K1NR w KQkq - 0 1", 5, nullptr, true);
        check(threat.found && threat.score > 500, "a null move does not hide a mate threat");

        TranspositionTable tt(4);
        SearchResult with_tt = fixed_depth_search(MIDDLEGAME, 7, &tt, true);
        check(with_tt.found && has_uci(legal_for(MIDDLEGAME), with_tt.best.to_uci()),
              "null moves and the table together return a legal move");
    }

    {
        Board winning;
        check(winning.set_fen("4k3/8/8/3q4/8/8/8/3RK3 w - - 0 1"),
              "SEE winning-capture FEN parses");
        MoveList winning_moves;
        generate_legal(winning, winning_moves);
        check(static_exchange_eval(winning, find_move(winning_moves, "d1d5")) > 0,
              "SEE recognises an undefended queen capture as winning");

        Board losing;
        check(losing.set_fen("4k3/8/4p3/3p4/8/8/8/3QK3 w - - 0 1"),
              "SEE defended-capture FEN parses");
        MoveList losing_moves;
        generate_legal(losing, losing_moves);
        check(static_exchange_eval(losing, find_move(losing_moves, "d1d5")) < 0,
              "SEE recognises a queen capture that loses to a pawn recapture");

        Board en_passant;
        check(en_passant.set_fen("4k3/8/8/3pP3/8/8/8/4K3 w - d6 0 1"),
              "SEE en-passant FEN parses");
        MoveList ep_moves;
        generate_legal(en_passant, ep_moves);
        check(static_exchange_eval(en_passant, find_move(ep_moves, "e5d6")) == 100,
              "SEE values an uncontested en-passant capture as a pawn");
    }

    {
        check(terms_match_evaluate(20, 100), "the three evaluation terms always add up to evaluate");
        check(evaluate_terms(Board()).total() == 0, "an empty board has no evaluation terms");
        EvalTerms queen = evaluate_terms([] {
            Board b;
            b.set_fen("4k3/8/8/8/8/8/8/3QK3 w - - 0 1");
            return b;
        }());
        check(queen.material == 900, "a lone queen is worth exactly 900 in the material term");
        check(piece_value(KNIGHT) == 320 && piece_value(KING) == 0, "piece values are exposed");
        check(placement_value(W_KNIGHT, sq("e4")) > placement_value(W_KNIGHT, sq("a1")),
              "a centralised knight has a better placement value than a cornered one");
        check(placement_value(B_KNIGHT, sq("e5")) == placement_value(W_KNIGHT, sq("e4")),
              "placement values are the same for both colours");

        bool unchanged = false;
        std::string queen_win = explain_text("4k3/8/8/3q4/8/8/8/3RK3 w - - 0 1", 5, &unchanged);
        check(contains(queen_win, "I chose d1d5") && contains(queen_win, "capturing a queen") &&
                  contains(queen_win, "I win a queen") && contains(queen_win, "it wins material"),
              "the explanation says the rook wins the queen");
        check(unchanged, "explaining leaves the board unchanged");

        std::string mate_text = explain_text("6k1/5ppp/8/8/8/8/8/R3K3 w - - 0 1", 4);
        check(contains(mate_text, "I chose a1a8") && contains(mate_text, "gives checkmate") &&
                  contains(mate_text, "mate in 1") && contains(mate_text, "it forces checkmate"),
              "the explanation says the move gives checkmate");

        std::string tempting = explain_text("4k3/8/4p3/3p4/8/8/8/3QK3 w - - 0 1", 5);
        check(!contains(tempting, "I chose d1d5") && contains(tempting, "d1d5 (queen d1 to d5, capturing a pawn)") &&
                  contains(tempting, "material ends") && contains(tempting, "I lose a queen"),
              "the explanation shows why the tempting pawn capture is rejected");

        std::string promotion = explain_text("8/P6k/8/8/8/8/6K1/8 w - - 0 1", 5);
        check(contains(promotion, "promoting to a queen") && contains(promotion, "promotes the pawn to a queen"),
              "the explanation mentions the promotion");

        std::string lost = explain_text("8/8/1Q6/8/8/8/4K3/1k6 b - - 0 1", 6);
        check(contains(lost, "mated in 3") && contains(lost, "holds out the longest") &&
                  contains(lost, "no better defence"),
              "the explanation says every move loses to the mate");

        check(contains(explain_text("rnb1kbnr/pppp1ppp/8/4p3/5PPq/8/PPPPP2P/RNBQKBNR w KQkq - 1 3", 3),
                       "no legal move"),
              "the explanation of a checkmated position says there is no legal move");
        check(contains(explain_text("7k/1R6/8/8/8/8/8/R6K b - - 0 1", 4), "only legal move is h8g8"),
              "the explanation of a forced move says it was the only legal move");

        std::vector<int> listed = listed_alternative_scores(explain_text(KIWIPETE, 5));
        check(listed.size() >= 2 && listed[0] >= listed[1], "the best alternatives are listed first");
        bool top_is_best = !listed.empty();
        for (int value : listed) {
            if (value > listed[0]) top_is_best = false;
        }
        check(top_is_best, "no listed alternative beats the first one");

        check(contains(explain_text("7k/8/8/8/8/8/1R6/R6K w - - 0 1", 5), "scores mate in 2 there"),
              "the recheck reports the same mate distance as the search");

        {
            Board trade;
            trade.set_fen("4k3/8/4p3/3p4/4P3/8/8/4K3 w - - 0 1");
            SearchResult manual;
            manual.found = true;
            manual.best = find_move(legal_for("4k3/8/4p3/3p4/4P3/8/8/4K3 w - - 0 1"), "e4d5");
            manual.depth = 3;
            std::string text;
            for (const std::string& line : explain_search(trade, {}, manual, nullptr, 3)) text += line + "\n";
            std::size_t stored = text.find("No longer line was stored");
            std::string stored_line = stored == std::string::npos ? "" : text.substr(stored, text.find('\n', stored) - stored);
            check(contains(stored_line, "I win a pawn") && contains(stored_line, "I lose a pawn"),
                  "captures that follow the last stored move are counted in the material result");
        }

        check(explain_text(MIDDLEGAME, 4) == explain_text(MIDDLEGAME, 4), "the explanation is deterministic");
        std::string middle = explain_text(MIDDLEGAME, 5);
        check(contains(middle, "Main reason:") && contains(middle, "Line I expect:") &&
                  contains(middle, "Why not the others?"),
              "an ordinary position gets every section of the explanation");

        std::string via_uci = run_uci("position startpos\ngo depth 4\nexplain\n");
        check(contains(via_uci, "info string explain I chose " + bestmove_of(via_uci)) &&
                  every_line_has_prefix(via_uci, "I "),
              "the explain command prints info string lines about the chosen move");
        check(contains(run_uci("explain\n"), "info string explain no search has been run yet"),
              "explain before any search says so");
        check(contains(run_uci("position startpos\ngo depth 3\nucinewgame\nexplain\n"),
                       "no search has been run yet"),
              "ucinewgame forgets the last search");
        check(contains(run_uci("position startpos\ngo depth 3\nexplain depth 1\n"),
                       "info string invalid explain command"),
              "an explain depth below 2 is rejected");
        check(contains(run_uci("position startpos\ngo depth 3\nexplain depth 3\n"), "at depth 3"),
              "explain depth sets the recheck depth");

        std::string options_text = run_uci("uci\n");
        check(contains(options_text, "option name Explain type check default false"),
              "uci lists the Explain option");
        std::string quiet = run_uci("position startpos\ngo depth 4\n");
        check(!contains(quiet, "explain"), "nothing is explained unless asked");
        std::string automatic = run_uci("setoption name Explain value true\nposition startpos\ngo depth 4\n");
        check(contains(automatic, "info string explain I chose") &&
                  automatic.find("info string explain") < automatic.find("bestmove") &&
                  bestmove_of(automatic) == bestmove_of(quiet),
              "with Explain on the reasons come before bestmove and the move is unchanged");
        check(contains(run_uci("setoption name Explain value maybe\n"), "info string invalid Explain value"),
              "a bad Explain value is rejected");
        check(run_uci("setoption name Explain value false\n").empty(), "Explain can be switched off silently");
    }

    long long elapsed = 0;
    std::string timed = timed_uci("position startpos\ngo movetime 200\n", elapsed);
    check(has_uci(legal_for(START_FEN), bestmove_of(timed)) && elapsed < 1000,
          "go movetime 200 answers in time with a legal move");
    timed = timed_uci(std::string("position fen ") + KIWIPETE + "\ngo movetime 100\n", elapsed);
    check(has_uci(legal_for(KIWIPETE), bestmove_of(timed)) && elapsed < 400,
          "go movetime 100 on a complex position stops mid-iteration");
    timed = timed_uci("position startpos\ngo wtime 1000 btime 1000\n", elapsed);
    check(has_uci(legal_for(START_FEN), bestmove_of(timed)) && elapsed < 500,
          "go with 1 second on the clock answers quickly");
    timed = timed_uci("position startpos\ngo wtime 30 btime 30\n", elapsed);
    check(has_uci(legal_for(START_FEN), bestmove_of(timed)) && elapsed < 500,
          "go with 30 ms on the clock still answers with a legal move");

    std::cout << "\n" << (failures == 0 ? "all tests passed" : "some tests failed") << "\n";
    return failures;
}
