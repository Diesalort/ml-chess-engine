/**
 * @file san_parser.cpp
 * @brief SanParser implementations.
 * 
 */

#include "pgn_parser/san_parser.hpp"
#include "chess/precomputed_move_data.hpp"
#include "chess/bit_utilities.hpp"
#include "chess/piece.hpp"

namespace
{
/**
 * @brief is_square_attacked
 * 
 * Checks whether a square is attacked by any piece of the given color.
 * 
 * @note Uses a reverse attack check from `square`.
 * 
 * @param[in] board Current chess board.
 * @param[in] square Square to check for attacks.
 * @param[in] attacker_color Color of the attacking side.
 * @param[in] all_pieces Bitboard with all the pieces on the board. Used as blockers for sliding attacks.
 * @param[in] captured_enemy_mask Bitboard mask of enemy pieces treated as captured and excluded from attackers.
 * 
 * @return bool
 * @retval true if the square is attacked by at least one piece of `attacker_color`.
 * @retval false otherwise.
 */
inline bool is_square_attacked(const Board& board, Square square, ChessColor attacker_color, uint64_t all_pieces,
                               uint64_t captured_enemy_mask)
{
    const ChessColor defender_color = opposite_color(attacker_color);
    const uint64_t not_captured_enemy_mask = ~captured_enemy_mask;

    // Pawns
    const uint64_t attacker_pawns =
        board.get_bitboard_piece(create_piece(PieceType::PAWN, attacker_color)) & not_captured_enemy_mask;

    if ((PrecomputedMoveData::pawnAttacks(square, defender_color) & attacker_pawns) != 0ULL) {
        return true;
    }

    // Knights
    const uint64_t attacker_knights =
        board.get_bitboard_piece(create_piece(PieceType::KNIGHT, attacker_color)) & not_captured_enemy_mask;

    if ((PrecomputedMoveData::knightAttacks(square) & attacker_knights) != 0ULL) {
        return true;
    }

    // King
    const uint64_t attacker_king = board.get_bitboard_piece(create_piece(PieceType::KING, attacker_color));

    if ((PrecomputedMoveData::kingAttacks(square) & attacker_king) != 0ULL) {
        return true;
    }

    // Diagonal sliders (bishops and queens)
    const uint64_t attacker_queens =
        board.get_bitboard_piece(create_piece(PieceType::QUEEN, attacker_color)) & not_captured_enemy_mask;
    const uint64_t attacker_bishops_queens =
        (board.get_bitboard_piece(create_piece(PieceType::BISHOP, attacker_color)) & not_captured_enemy_mask) |
        attacker_queens;

    if ((PrecomputedMoveData::bishopAttacks(square) & attacker_bishops_queens) != 0ULL &&
        (PrecomputedMoveData::bishopMoves(square, all_pieces) & attacker_bishops_queens) != 0ULL) {
        return true;
    }

    // Orthogonal sliders (rooks and queens)
    const uint64_t attacker_rooks_queens =
        (board.get_bitboard_piece(create_piece(PieceType::ROOK, attacker_color)) & not_captured_enemy_mask) |
        attacker_queens;

    if ((PrecomputedMoveData::rookAttacks(square) & attacker_rooks_queens) != 0ULL &&
        (PrecomputedMoveData::rookMoves(square, all_pieces) & attacker_rooks_queens) != 0ULL) {
        return true;
    }

    return false;
}

/**
 * @brief parse_castling
 * 
 * Checks whether the requested castling move is legal and returns it if so.
 * 
 * @note Validates castling rights, expected king and rook positions, empty intermediate and destination squares,
 * and that the king's origin, pass and destination squares are not under attack.
 * 
 * @param[in] board Current chess board.
 * @param[in] kingside `true` for kingside castling (`O-O`, `0-0`); `false` for queenside castling (`O-O-O`, `0-0-0`).
 * 
 * @return Corresponding castling `Move` if legal, or an invalid one otherwise.
 */
Move parse_castling(const Board& board, bool kingside)
{
    const GameState state = board.state();
    const ChessColor side_to_move = state.side_to_move();
    const ChessColor enemy_color = opposite_color(side_to_move);
    const bool white = is_white(side_to_move);

    // Check if castling rights are available
    const bool has_right = kingside ? (white ? state.castle_king_white() : state.castle_king_black())
                                    : (white ? state.castle_queen_white() : state.castle_queen_black());

    if (!has_right) return Move();

    // Check that the king and rook are on their respective squares
    const Square king_sq = white ? Square::E1 : Square::E8;
    const Square rook_sq = kingside ? (white ? Square::H1 : Square::H8) : (white ? Square::A1 : Square::A8);
    const Piece king_piece = white ? Piece::W_KING : Piece::B_KING;
    const Piece rook_piece = white ? Piece::W_ROOK : Piece::B_ROOK;

    if (board.get_piece(king_sq) != king_piece || board.get_piece(rook_sq) != rook_piece) return Move();

    // Check that the intermediate and destination squares are empty
    const Square pass_sq = kingside ? (white ? Square::F1 : Square::F8) : (white ? Square::D1 : Square::D8);
    const Square dest_sq = kingside ? (white ? Square::G1 : Square::G8) : (white ? Square::C1 : Square::C8);

    if (!board.is_empty(pass_sq) || !board.is_empty(dest_sq)) return Move();
    if (!kingside && !board.is_empty(white ? Square::B1 : Square::B8)) return Move();

    // Check that none of the squares involved are under attack
    const uint64_t all_pieces = board.get_bitboard_all();
    if (is_square_attacked(board, king_sq, enemy_color, all_pieces, 0ULL) ||
        is_square_attacked(board, pass_sq, enemy_color, all_pieces, 0ULL) ||
        is_square_attacked(board, dest_sq, enemy_color, all_pieces, 0ULL))
        return Move();

    if (kingside) return white ? Move::castle_white_king() : Move::castle_black_king();

    return white ? Move::castle_white_queen() : Move::castle_black_queen();
}
}

/**
 * @brief san_to_move
 * 
 * Converts a Standard Algebraic Notation (SAN) string (e.g. "Nf3", "Bxc1", "O-O") 
 * into the corresponding legal move on the current board.
 * 
 * @note Supports check, checkmate, and annotation symbols (`+`, `#`, `?`, `!`).
 * Accepts both the letter `O` (`O-O`, `O-O-O`) and the digit `0` (`0-0`, `0-0-0`) for castling notation.
 * Returns an invalid Move if the side to move has no king on the board.
 * 
 * @param[in] board Current chess board.
 * @param[in] san Move string in Standard Algebraic Notation.
 * 
 * @return Corresponding legal Move on the board, or an invalid one if the notation is malformed, illegal or ambiguous.
 */
Move SanParser::san_to_move(const Board& board, std::string_view san)
{
    // Remove '+' (check), '#' (checkmate), and additional annotations such as '?' (usually a poor move) and '!' (usually a good move)
    while (!san.empty() && (san.back() == '+' || san.back() == '#' || san.back() == '?' || san.back() == '!')) {
        san.remove_suffix(1);
    }

    if (san.empty()) {
        return Move();
    }

    // Kingside castling ("O-O", "0-0")
    if (san == "O-O" || san == "0-0") {
        return parse_castling(board, true);
    }

    // Queenside castling ("O-O-O", "0-0-0")
    if (san == "O-O-O" || san == "0-0-0") {
        return parse_castling(board, false);
    }

    // Promotions
    PieceType promo_piece = PieceType::EMPTY;
    if (san.size() >= 2 && san[san.size() - 2] == '=') {
        switch (san.back()) {
        case 'Q': promo_piece = PieceType::QUEEN; break;
        case 'N': promo_piece = PieceType::KNIGHT; break;
        case 'B': promo_piece = PieceType::BISHOP; break;
        case 'R': promo_piece = PieceType::ROOK; break;
        default: return Move();
        }
        san.remove_suffix(2);
    }

    // Destination square (last 2 characters)
    if (san.size() < 2) return Move();

    const char col_to_char = san[san.size() - 2];
    const char row_to_char = san[san.size() - 1];

    if (col_to_char < 'a' || col_to_char > 'h' || row_to_char < '1' || row_to_char > '8') {
        return Move();
    }

    const uint8_t col_to = static_cast<uint8_t>(col_to_char - 'a');
    const uint8_t row_to = static_cast<uint8_t>(row_to_char - '1');
    const Square sq_to(row_to * 8 + col_to);

    san.remove_suffix(2);

    // Moving PieceType (PAWN by default)
    PieceType moving_piece_type = PieceType::PAWN;
    if (!san.empty() && san.front() >= 'A' && san.front() <= 'Z') {
        switch (san.front()) {
        case 'N': moving_piece_type = PieceType::KNIGHT; break;
        case 'B': moving_piece_type = PieceType::BISHOP; break;
        case 'R': moving_piece_type = PieceType::ROOK; break;
        case 'Q': moving_piece_type = PieceType::QUEEN; break;
        case 'K': moving_piece_type = PieceType::KING; break;
        default: return Move();
        }
        san.remove_prefix(1);
    }

    // Capture indicator ('x')
    bool capture = false;
    if (!san.empty() && san.back() == 'x') {
        san.remove_suffix(1);
        capture = true;
    }

    // Disambiguation
    int disambig_col = -1;
    int disambig_row = -1;
    if (san.size() > 2) return Move();
    for (char c : san) {
        if (c >= 'a' && c <= 'h' && disambig_col == -1 && disambig_row == -1) disambig_col = c - 'a';
        else if (c >= '1' && c <= '8' && disambig_row == -1)
            disambig_row = c - '1';
        else
            return Move();
    }

    if (moving_piece_type == PieceType::PAWN && capture && disambig_col == -1) {
        return Move();
    }

    const GameState state = board.state();
    const ChessColor side_to_move = state.side_to_move();
    const ChessColor enemy_color = opposite_color(side_to_move);
    const bool white = is_white(side_to_move);

    // Validate promotion
    const Row promo_row = white ? ROW_8 : ROW_1;
    if (promo_piece != PieceType::EMPTY && (moving_piece_type != PieceType::PAWN || sq_to.row() != promo_row)) {
        return Move();
    }

    if (moving_piece_type == PieceType::PAWN && sq_to.row() == promo_row && promo_piece == PieceType::EMPTY) {
        return Move();
    }

    // Check consistency between the capture flag and target square occupancy
    const Square ep_sq = state.en_passant_square();
    const bool is_en_passant =
        moving_piece_type == PieceType::PAWN && capture && board.is_empty(sq_to) && ep_sq.is_valid() && sq_to == ep_sq;

    if (capture) {
        if (!is_en_passant) {
            // Bitboard with all the enemy pieces except the king
            const uint64_t capturable_enemy = board.get_bitboard_color(enemy_color) &
                ~board.get_bitboard_piece(create_piece(PieceType::KING, enemy_color));
            if ((capturable_enemy & sq_to.mask()) == 0ULL) {
                return Move();
            }
        }
    }
    else if (!board.is_empty(sq_to)) {
        return Move();
    }

    // Reverse lookup of candidate origin squares
    const Piece expected_piece = create_piece(moving_piece_type, side_to_move);
    uint64_t expected_bb = board.get_bitboard_piece(expected_piece);
    const uint64_t all_pieces = board.get_bitboard_all();

    uint64_t candidates = 0ULL;
    switch (moving_piece_type) {
    case PieceType::PAWN:
        if (capture) {
            candidates = PrecomputedMoveData::pawnAttacks(sq_to, enemy_color);
        }
        else if (white) {
            if (sq_to.row() >= ROW_3 && sq_to.row() <= ROW_8) {
                const Square one_back_sq = sq_to.south();
                if ((expected_bb & one_back_sq.mask()) != 0ULL) {
                    candidates = one_back_sq.mask();
                }
                else if (sq_to.row() == ROW_4 && board.is_empty(one_back_sq)) {
                    const Square two_back_sq = one_back_sq.south();
                    if ((expected_bb & two_back_sq.mask()) != 0ULL) {
                        candidates = two_back_sq.mask();
                    }
                }
            }
        }
        else {
            if (sq_to.row() >= ROW_1 && sq_to.row() <= ROW_6) {
                const Square one_back_sq = sq_to.north();
                if ((expected_bb & one_back_sq.mask()) != 0ULL) {
                    candidates = one_back_sq.mask();
                }
                else if (sq_to.row() == ROW_5 && board.is_empty(one_back_sq)) {
                    const Square two_back_sq = one_back_sq.north();
                    if ((expected_bb & two_back_sq.mask()) != 0ULL) {
                        candidates = two_back_sq.mask();
                    }
                }
            }
        }
        break;
    case PieceType::KNIGHT: candidates = PrecomputedMoveData::knightAttacks(sq_to); break;
    case PieceType::BISHOP: candidates = PrecomputedMoveData::bishopMoves(sq_to, all_pieces); break;
    case PieceType::ROOK: candidates = PrecomputedMoveData::rookMoves(sq_to, all_pieces); break;
    case PieceType::QUEEN: candidates = PrecomputedMoveData::queenMoves(sq_to, all_pieces); break;
    case PieceType::KING: candidates = PrecomputedMoveData::kingAttacks(sq_to); break;
    default: return Move();
    }

    // Resolve ambiguities
    if (disambig_col != -1) expected_bb &= get_col_mask(static_cast<Col>(disambig_col));
    if (disambig_row != -1) expected_bb &= get_row_mask(static_cast<Row>(disambig_row));
    candidates &= expected_bb;

    if (candidates == 0ULL) {
        return Move();
    }

    const uint64_t friendly_king_bb = board.get_bitboard_piece(create_piece(PieceType::KING, side_to_move));
    if (friendly_king_bb == 0ULL) {
        return Move();
    }
    const Square friendly_king_sq = lsb(friendly_king_bb);

    Move matched_move;
    while (candidates) {
        const Square sq_from(pop_lsb(candidates));
        const Square new_king_sq = (moving_piece_type == PieceType::KING) ? sq_to : friendly_king_sq;

        uint64_t new_all_pieces = (all_pieces & ~sq_from.mask()) | sq_to.mask();
        uint64_t captured_enemy_mask = capture ? sq_to.mask() : 0ULL;
        if (is_en_passant) {
            const Square captured_sq(sq_from.row(), sq_to.col());
            new_all_pieces &= ~captured_sq.mask();
            captured_enemy_mask = captured_sq.mask();
        }

        if (is_square_attacked(board, new_king_sq, enemy_color, new_all_pieces, captured_enemy_mask)) {
            continue;
        }

        // If a valid move has already been found, the notation is ambiguous
        if (matched_move.is_valid()) {
            return Move();
        }

        if (is_en_passant) {
            matched_move = Move(sq_from, sq_to, MoveType::EN_PASSANT);
        }
        else if (promo_piece != PieceType::EMPTY) {
            matched_move = Move(sq_from, sq_to, MoveType::PROMOTION, promo_piece);
        }
        else {
            matched_move = Move(sq_from, sq_to);
        }
    }

    return matched_move;
}