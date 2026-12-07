#include "explain.h"

#include <algorithm>
#include <cstdlib>
#include <utility>

#include "eval.h"
#include "movegen.h"

namespace {

constexpr int MATE_BOUND = MATE_SCORE - 1000;
constexpr int MAX_LINE = 10;
constexpr int SETTLE_DEPTH = 8;
constexpr int MAX_FORCED_PLY = 40;
constexpr int NOTABLE_CP = 100;
constexpr int SIMILAR_CP = 15;
constexpr int SMALL_CP = 10;
constexpr int ALTERNATIVES = 2;
constexpr int TEMPTING_CAPTURES = 2;
constexpr std::size_t EXPLAIN_TABLE_MB = 16;

const char* const PIECE_NAME[PIECE_TYPE_NB] = {"pawn", "knight", "bishop", "rook", "queen", "king"};
const char* const COUNT_WORD[] = {"no", "a", "two", "three", "four", "five", "six", "seven", "eight", "nine"};

std::string pawn_text(int cp) {
    int a = std::abs(cp);
    int cents = a % 100;
    std::string s = cp < 0 ? "-" : "+";
    s += std::to_string(a / 100) + "." + (cents < 10 ? "0" : "") + std::to_string(cents);
    return s;
}

std::string cp_text(int cp) { return (cp >= 0 ? "+" : "") + std::to_string(cp) + " cp"; }

std::string score_text(int score) {
    if (score > MATE_BOUND) return "mate in " + std::to_string((MATE_SCORE - score + 1) / 2);
    if (score < -MATE_BOUND) return "mated in " + std::to_string((MATE_SCORE + score) / 2);
    return pawn_text(score);
}

std::string verdict_text(int score) {
    if (score > MATE_BOUND) return "I have a forced win";
    if (score < -MATE_BOUND) return "I am facing a forced loss";
    int a = std::abs(score);
    if (a < 25) return "the position is about equal";
    const char* who = score > 0 ? "better" : "worse";
    if (a < 100) return std::string("I am slightly ") + who;
    if (a < 300) return std::string("I am clearly ") + who;
    return score > 0 ? "I am winning" : "I am losing";
}

std::string square_text(Square s) { return square_name(s); }

std::string describe_move(const Board& b, Move m) {
    PieceType mover = type_of(b.mailbox[m.from()]);
    if (m.flags() == KING_CASTLE) return "castles kingside";
    if (m.flags() == QUEEN_CASTLE) return "castles queenside";
    std::string s = std::string(PIECE_NAME[mover]) + " " + square_text(m.from()) + " to " +
                    square_text(m.to());
    if (m.is_capture()) {
        PieceType victim = m.flags() == EP_CAPTURE ? PAWN : type_of(b.mailbox[m.to()]);
        s += std::string(", capturing a ") + PIECE_NAME[victim];
    }
    if (m.is_promotion()) s += std::string(", promoting to a ") + PIECE_NAME[m.promotion_type()];
    return s;
}

std::string list_text(std::vector<PieceType> pieces) {
    std::sort(pieces.begin(), pieces.end(), [](PieceType a, PieceType b) { return a > b; });
    std::vector<std::string> parts;
    for (std::size_t i = 0; i < pieces.size();) {
        std::size_t j = i;
        while (j < pieces.size() && pieces[j] == pieces[i]) ++j;
        std::size_t n = j - i;
        std::string word = n < 10 ? COUNT_WORD[n] : std::to_string(n);
        parts.push_back(word + " " + PIECE_NAME[pieces[i]] + (n > 1 ? "s" : ""));
        i = j;
    }
    std::string text;
    for (std::size_t i = 0; i < parts.size(); ++i) {
        if (i > 0) text += (i + 1 == parts.size()) ? " and " : ", ";
        text += parts[i];
    }
    return text;
}

bool is_legal(Board& b, Move m) {
    MoveList list;
    generate_legal(b, list);
    for (const Move& candidate : list) {
        if (candidate == m) return true;
    }
    return false;
}

std::vector<Move> walk_table(Board b, const TranspositionTable& tt, int max_len) {
    std::vector<Move> line;
    std::vector<std::uint64_t> seen;
    seen.push_back(b.hash);
    while (static_cast<int>(line.size()) < max_len) {
        TTEntry entry;
        if (!tt.probe(b.hash, entry) || entry.move.data == 0) break;
        if (!is_legal(b, entry.move)) break;
        b.make_move(entry.move);
        if (std::find(seen.begin(), seen.end(), b.hash) != seen.end()) break;
        seen.push_back(b.hash);
        line.push_back(entry.move);
    }
    return line;
}

int settle(Board& b, int alpha, int beta, int depth, std::vector<Move>& line) {
    line.clear();
    int best = evaluate(b);
    if (depth == 0 || best >= beta) return best;
    if (best > alpha) alpha = best;

    MoveList list;
    generate_legal(b, list);
    std::vector<std::pair<int, Move>> noisy;
    for (const Move& m : list) {
        bool queening = m.is_promotion() && m.promotion_type() == QUEEN;
        if (!m.is_capture() && !queening) continue;
        int victim = 0;
        if (m.is_capture()) {
            PieceType v = m.flags() == EP_CAPTURE ? PAWN : type_of(b.mailbox[m.to()]);
            victim = piece_value(v);
        }
        int attacker = piece_value(type_of(b.mailbox[m.from()]));
        noisy.push_back({victim * 10 - attacker + (queening ? 5000 : 0), m});
    }
    std::stable_sort(noisy.begin(), noisy.end(),
                     [](const auto& a, const auto& c) { return a.first > c.first; });

    for (const auto& entry : noisy) {
        Move m = entry.second;
        Undo u = b.make_move(m);
        std::vector<Move> child;
        int score = -settle(b, -beta, -alpha, depth - 1, child);
        b.unmake_move(m, u);
        if (score > best) {
            best = score;
            line.clear();
            line.push_back(m);
            line.insert(line.end(), child.begin(), child.end());
            if (best > alpha) alpha = best;
        }
        if (alpha >= beta) break;
    }
    return best;
}

struct Outcome {
    int material = 0;
    int placement = 0;
    int king = 0;
    std::vector<PieceType> won;
    std::vector<PieceType> lost;
    bool promoted = false;
    bool mates = false;
    bool mated = false;
    bool stalemate = false;
};

Outcome measure(const Board& root, const std::vector<Move>& line) {
    Outcome o;
    Color us = root.side_to_move;
    Board b = root;

    auto apply = [&](Move m) {
        Color mover = b.side_to_move;
        if (m.is_capture()) {
            PieceType victim = m.flags() == EP_CAPTURE ? PAWN : type_of(b.mailbox[m.to()]);
            (mover == us ? o.won : o.lost).push_back(victim);
        }
        if (m.is_promotion() && mover == us) o.promoted = true;
        b.make_move(m);
    };

    for (const Move& m : line) apply(m);

    MoveList legal;
    generate_legal(b, legal);
    if (legal.count == 0) {
        if (in_check(b, b.side_to_move)) {
            (b.side_to_move == us ? o.mated : o.mates) = true;
        } else {
            o.stalemate = true;
        }
    } else {
        Board scratch = b;
        std::vector<Move> captures;
        settle(scratch, -INF_SCORE, INF_SCORE, SETTLE_DEPTH, captures);
        for (const Move& m : captures) apply(m);
    }

    EvalTerms before = evaluate_terms(root);
    EvalTerms after = evaluate_terms(b);
    int sign = b.side_to_move == us ? 1 : -1;
    o.material = sign * after.material - before.material;
    o.placement = sign * after.placement - before.placement;
    o.king = sign * after.king - before.king;
    return o;
}

std::string material_sentence(const Outcome& o, bool with_net = true) {
    std::string text;
    if (o.mates) return "the line ends in checkmate for me";
    if (o.mated) return "the line ends with me checkmated";
    if (o.stalemate) return "the line ends in stalemate, a draw";
    if (o.won.empty() && o.lost.empty()) {
        text = "no pieces are captured";
        if (o.promoted) text += ", but a pawn promotes";
        return text;
    }
    if (!o.won.empty()) text += "I win " + list_text(o.won);
    if (!o.lost.empty()) {
        if (!text.empty()) text += ", ";
        text += "I lose " + list_text(o.lost);
    }
    if (o.promoted) text += ", and a pawn promotes";
    if (with_net) text += " (net " + cp_text(o.material) + ")";
    return text;
}

struct Analysis {
    int score = 0;
    std::vector<Move> line;
};

Analysis analyse(Board& b, std::vector<std::uint64_t>& history, int depth, int ply,
                 TranspositionTable& tt) {
    Analysis a;
    MoveList list;
    generate_legal(b, list);
    if (list.count == 0) {
        a.score = in_check(b, b.side_to_move) ? -MATE_SCORE + ply : 0;
        return a;
    }
    if (ply > MAX_FORCED_PLY) return a;

    if (list.count == 1) {
        Move m = list.moves[0];
        history.push_back(b.hash);
        Undo u = b.make_move(m);
        Analysis inner = analyse(b, history, depth - 1, ply + 1, tt);
        b.unmake_move(m, u);
        history.pop_back();
        a.score = -inner.score;
        a.line.push_back(m);
        a.line.insert(a.line.end(), inner.line.begin(), inner.line.end());
        return a;
    }

    SearchLimits limits;
    limits.max_depth = std::max(1, depth);
    SearchResult r = search(b, limits, nullptr, history, &tt);
    a.score = r.score;
    if (a.score > MATE_BOUND) a.score -= ply;
    if (a.score < -MATE_BOUND) a.score += ply;
    if (r.found) {
        a.line.push_back(r.best);
        Board after = b;
        after.make_move(r.best);
        std::vector<Move> rest = walk_table(after, tt, MAX_LINE);
        a.line.insert(a.line.end(), rest.begin(), rest.end());
    }
    return a;
}

struct Candidate {
    Move move;
    int score = 0;
    std::vector<Move> line;
};

int victim_value(const Board& b, Move m) {
    if (!m.is_capture()) return 0;
    PieceType v = m.flags() == EP_CAPTURE ? PAWN : type_of(b.mailbox[m.to()]);
    return piece_value(v);
}

std::string line_text(const std::vector<Move>& line, std::size_t limit) {
    std::string text;
    for (std::size_t i = 0; i < line.size() && i < limit; ++i) {
        if (i > 0) text += ' ';
        text += line[i].to_uci();
    }
    return text;
}

std::string move_facts(const Board& root, Move m) {
    Color us = root.side_to_move;
    Piece piece = root.mailbox[m.from()];
    PieceType type = type_of(piece);
    std::vector<std::string> facts;

    if (m.flags() == KING_CASTLE || m.flags() == QUEEN_CASTLE) {
        facts.push_back(std::string("castles ") + (m.flags() == KING_CASTLE ? "kingside" : "queenside") +
                        ", getting the king to safety");
    }
    if (m.is_capture()) {
        PieceType victim = m.flags() == EP_CAPTURE ? PAWN : type_of(root.mailbox[m.to()]);
        std::string text = std::string("captures a ") + PIECE_NAME[victim] + " with the " + PIECE_NAME[type];
        if (m.flags() == EP_CAPTURE) text += " en passant";
        facts.push_back(text);
    }
    if (m.is_promotion()) {
        facts.push_back(std::string("promotes the pawn to a ") + PIECE_NAME[m.promotion_type()]);
    }

    Board after = root;
    after.make_move(m);
    MoveList replies;
    generate_legal(after, replies);
    bool checks = in_check(after, after.side_to_move);
    if (replies.count == 0) {
        facts.push_back(checks ? "gives checkmate" : "leaves the opponent stalemated");
    } else if (checks) {
        facts.push_back("gives check");
    }

    bool castles = m.flags() == KING_CASTLE || m.flags() == QUEEN_CASTLE;
    if (!castles) {
        Piece landed = m.is_promotion() ? make_piece(us, m.promotion_type()) : piece;
        int gain = placement_value(landed, m.to()) - placement_value(piece, m.from());
        if (!m.is_promotion() && gain >= SMALL_CP) {
            facts.push_back(std::string("improves the ") + PIECE_NAME[type] + "'s placement (" +
                            cp_text(gain) + ")");
        } else if (!m.is_promotion() && gain <= -SMALL_CP) {
            facts.push_back(std::string("puts the ") + PIECE_NAME[type] + " on a worse square (" +
                            cp_text(gain) + ")");
        }
    }

    if (facts.empty()) return "a quiet move with no capture, check or promotion and almost no change in piece placement";
    std::string text;
    for (std::size_t i = 0; i < facts.size(); ++i) {
        if (i > 0) text += "; ";
        text += facts[i];
    }
    return text;
}

std::string main_reason(const SearchResult& real, const Outcome& o, int lead) {
    if (real.score > MATE_BOUND) return "it forces checkmate (" + score_text(real.score) + ")";
    if (real.score < -MATE_BOUND) return "every move loses to a forced mate; this one holds out the longest";
    if (o.material >= NOTABLE_CP) return "it wins material (" + material_sentence(o) + ")";
    if (o.material <= -NOTABLE_CP) {
        return "it gives up material in the main line (" + material_sentence(o) +
               "), but the search judged every alternative worse";
    }
    if (o.placement >= SIMILAR_CP && o.placement >= o.king) {
        return "it improves piece placement (" + cp_text(o.placement) + " along the line)";
    }
    if (o.king >= SIMILAR_CP) return "it improves the king's position (" + cp_text(o.king) + " along the line)";
    if (lead >= 2 * NOTABLE_CP) {
        return "it keeps my material lead (" + cp_text(lead) + ") and the main line gives nothing back";
    }
    if (real.score < -NOTABLE_CP) return "the position is difficult and this is the least bad option";
    return "no single factor stands out; the best moves were close in value and this one led by a small margin";
}

std::string reason_against(const Outcome& chosen, const Outcome& alt, int chosen_score, int alt_score,
                           int depth) {
    int diff = chosen_score - alt_score;
    if (alt_score < -MATE_BOUND && chosen_score < -MATE_BOUND) {
        if (alt_score < chosen_score) return "it is mated sooner (" + score_text(alt_score) + ")";
        return "it loses to the mate just as fast, so there is no better defence";
    }
    if (alt_score < -MATE_BOUND) return "it walks into a forced mate (" + score_text(alt_score) + ")";
    if (chosen_score > MATE_BOUND && alt_score <= MATE_BOUND) return "it does not force the checkmate";
    if (chosen.material - alt.material >= NOTABLE_CP) {
        return "material ends " + std::to_string(chosen.material - alt.material) +
               " cp worse than in the chosen line (" + material_sentence(alt, false) + ")";
    }
    if (diff < -SIMILAR_CP) {
        return "it looked " + std::to_string(-diff) + " cp better at depth " + std::to_string(depth) +
               "; the deeper search preferred the chosen move";
    }
    if (diff <= SIMILAR_CP) return "about as good, within " + std::to_string(SIMILAR_CP) + " cp";
    int placement_gap = chosen.placement - alt.placement;
    int king_gap = chosen.king - alt.king;
    if (placement_gap >= SIMILAR_CP && placement_gap >= king_gap) {
        return "its line leaves my pieces worse placed (" + cp_text(-placement_gap) + " compared with the chosen line)";
    }
    if (king_gap >= SIMILAR_CP) {
        return "its line leaves my king worse placed (" + cp_text(-king_gap) + " compared with the chosen line)";
    }
    return "it loses about " + std::to_string(diff) + " cp through tactics deeper in the search";
}

}  // namespace

std::vector<std::string> explain_search(const Board& root_in, const std::vector<std::uint64_t>& history,
                                        const SearchResult& real, const TranspositionTable* real_tt,
                                        int depth_cap) {
    std::vector<std::string> out;
    Board root = root_in;
    MoveList legal;
    generate_legal(root, legal);

    if (!real.found || legal.count == 0) {
        out.push_back("There is no legal move to explain.");
        return out;
    }
    if (legal.count == 1) {
        out.push_back("The only legal move is " + real.best.to_uci() + " (" + describe_move(root, real.best) +
                      "), so there was nothing to choose between.");
        return out;
    }
    if (real.depth == 0) {
        out.push_back("The search stopped before finishing its first depth, so " + real.best.to_uci() +
                      " is just the first move generated and there is nothing to explain.");
        return out;
    }

    int depth = std::max(2, std::min({real.depth, depth_cap, EXPLAIN_MAX_DEPTH}));

    std::vector<Move> real_line;
    real_line.push_back(real.best);
    if (real_tt) {
        Board after = root;
        after.make_move(real.best);
        std::vector<Move> rest = walk_table(after, *real_tt, MAX_LINE);
        real_line.insert(real_line.end(), rest.begin(), rest.end());
    }

    TranspositionTable tt(EXPLAIN_TABLE_MB);
    std::vector<Candidate> candidates;
    for (const Move& m : legal) {
        Board child = root;
        std::vector<std::uint64_t> path = history;
        path.push_back(root.hash);
        child.make_move(m);
        Analysis a = analyse(child, path, depth - 1, 1, tt);
        Candidate c;
        c.move = m;
        c.score = -a.score;
        c.line.push_back(m);
        c.line.insert(c.line.end(), a.line.begin(), a.line.end());
        candidates.push_back(c);
    }

    std::size_t chosen = 0;
    for (std::size_t i = 0; i < candidates.size(); ++i) {
        if (candidates[i].move == real.best) chosen = i;
    }

    std::vector<std::size_t> order;
    for (std::size_t i = 0; i < candidates.size(); ++i) {
        if (i != chosen) order.push_back(i);
    }
    std::stable_sort(order.begin(), order.end(), [&](std::size_t a, std::size_t b) {
        return candidates[a].score > candidates[b].score;
    });

    std::vector<std::size_t> picks;
    for (std::size_t i : order) {
        if (static_cast<int>(picks.size()) >= ALTERNATIVES) break;
        picks.push_back(i);
    }

    std::vector<std::size_t> captures;
    for (std::size_t i : order) {
        if (victim_value(root, candidates[i].move) >= piece_value(PAWN) &&
            std::find(picks.begin(), picks.end(), i) == picks.end()) {
            captures.push_back(i);
        }
    }
    std::stable_sort(captures.begin(), captures.end(), [&](std::size_t a, std::size_t b) {
        return victim_value(root, candidates[a].move) > victim_value(root, candidates[b].move);
    });
    for (std::size_t i : captures) {
        if (static_cast<int>(picks.size()) >= ALTERNATIVES + TEMPTING_CAPTURES) break;
        picks.push_back(i);
    }

    Outcome real_outcome = measure(root, real_line);
    Outcome chosen_outcome = measure(root, candidates[chosen].line);

    out.push_back("I chose " + real.best.to_uci() + " (" + describe_move(root, real.best) + "). My search at depth " +
                  std::to_string(real.depth) + " scores it " + score_text(real.score) + " for me, so " +
                  verdict_text(real.score) + ".");
    out.push_back("What the move does: " + move_facts(root, real.best) + ".");
    out.push_back("Main reason: " + main_reason(real, real_outcome, evaluate_terms(root).material) + ".");
    if (real_line.size() > 1) {
        out.push_back("Line I expect: " + line_text(real_line, MAX_LINE) + ".");
        out.push_back("Along that line: " + material_sentence(real_outcome) + "; evaluation change for me: material " +
                      cp_text(real_outcome.material) + ", placement " + cp_text(real_outcome.placement) +
                      ", king " + cp_text(real_outcome.king) + ".");
    } else {
        out.push_back("No longer line was stored; after the move and the captures that follow: " +
                      material_sentence(real_outcome) + ".");
    }

    out.push_back("Why not the others? Rechecked every legal move at depth " + std::to_string(depth) +
                  "; the chosen move scores " + score_text(candidates[chosen].score) + " there.");
    for (std::size_t i : picks) {
        const Candidate& c = candidates[i];
        Outcome alt = measure(root, c.line);
        std::string head = "  " + c.move.to_uci() + " (" + describe_move(root, c.move) + "): " + score_text(c.score);
        if (c.score <= MATE_BOUND && c.score >= -MATE_BOUND && candidates[chosen].score <= MATE_BOUND &&
            candidates[chosen].score >= -MATE_BOUND) {
            head += " (" + cp_text(c.score - candidates[chosen].score) + " vs chosen)";
        }
        head += "; " + reason_against(chosen_outcome, alt, candidates[chosen].score, c.score, depth) + ".";
        out.push_back(head);
    }
    return out;
}
