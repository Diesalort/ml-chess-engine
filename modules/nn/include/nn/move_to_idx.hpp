#pragma once

/**
 * @file move_to_idx.hpp
 * @brief Move-to-index encoding services and implementation.
 * 
 * Declarations and implementation of constexpr lookup tables for mapping chess moves
 * to indices in `[0..1857]` from the side-to-move perspective.
 */

#include "chess/move.hpp"
#include <string_view>
#include <cstdint>
#include <cassert>

/**
 * @brief MoveToIdx
 * 
 * Utility class for mapping chess moves (`Move`, origin and destination square indices, or UCI move strings)
 * into indices in `[0..1857]` from the side-to-move perspective.
 * 
 * @note Non-instantiable utility class (all methods are static).
 */
class MoveToIdx
{
public:
    MoveToIdx() = delete;

    /**
     * @brief move_to_idx
     * 
     * Converts a `Move` object to its corresponding index in `[0..1857]` from the side-to-move perspective.
     * 
     * @note Queen promotions share the same index as normal moves. Only knight, bishop and rook underpromotions
     * use dedicated indices. When `black_to_move` is `true`, both origin and destination squares 
     * are flipped vertically (`sq ^ 56`).
     * 
     * @param[in] move Valid chess move to encode.
     * @param[in] black_to_move If `true`, flips both origin and destination squares vertically to the side-to-move perspective.
     * 
     * @return Index in `[0..1857]` of `move`, or `-1` if `move` is invalid (it is not in the lookup tables).
     */
    static inline int move_to_idx(Move move, bool black_to_move)
    {
        assert(move.is_valid());

        uint8_t sq_from = static_cast<uint8_t>(move.square_from().value());
        uint8_t sq_to = static_cast<uint8_t>(move.square_to().value());

        uint8_t promotion_type = 0;   // Nothing or promotion to Queen
        if (move.type() == MoveType::PROMOTION && move.promotion_piece() != PieceType::QUEEN) {
            // KNIGHT = 1; BISHOP = 2; ROOK = 3;
            promotion_type = static_cast<uint8_t>(move.promotion_piece());
            assert(promotion_type >= 1 && promotion_type <= 3);
        }

        return move_to_idx(sq_from, sq_to, promotion_type, black_to_move);
    }

    /**
     * @brief move_to_idx
     * 
     * Converts a move to its corresponding index in `[0..1857]` from the side-to-move perspective.
     * The move is given by its `sq_from` and `sq_to` position indices and `promotion_type` (`uint8_t`).
     * 
     * @note Queen promotions share the same index as normal moves. Only knight, bishop and rook underpromotions
     * use dedicated indices. If `black_to_move` is `true`, the vertical mirror (`sq ^ 56`) is applied to 
     * both `sq_from` and `sq_to` squares. The vertical mirror swaps the ranks so the board is oriented bottom-to-top,
     * leaving the files unchanged, so the move is always encoded from the side-to-move perspective.
     * 
     * @note `promotion_type` encoding:
     *    - `0`: Queen promotion or no promotion.
     *    - `1`: Knight underpromotion.
     *    - `2`: Bishop underpromotion.
     *    - `3`: Rook underpromotion.
     * 
     * @param[in] sq_from Origin square index in `[0..63]` (`a1 = 0`, `h8 = 63`).
     * @param[in] sq_to Destination square index in `[0..63]` (must be different from `sq_from`).
     * @param[in] promotion_type Promotion code in `[0..3]`.
     * @param[in] black_to_move If `true`, flips both squares vertically to the side-to-move perspective.
     * 
     * @return Index in `[0..1857]` of the move, or `-1` if the move is invalid (it is not in the lookup tables).
     */
    static inline int move_to_idx(uint8_t sq_from, uint8_t sq_to, uint8_t promotion_type, bool black_to_move)
    {
        assert(sq_from < 64);
        assert(sq_to < 64 && sq_from != sq_to);
        assert(promotion_type <= 3);

        if (black_to_move) {
            sq_from ^= 56;
            sq_to ^= 56;
        }

        if (promotion_type == 0) {
            return tables_.normal_move_to_idx[sq_from][sq_to];
        }

        // Check that the move is in fact a valid promotion:
        //    - 'sq_from' is in rank 6 (indexed from 0)
        //    - 'sq_to' is in rank 7   (indexed from 0)
        //    - 'promotion_type' is in [1..3]
        assert((sq_from / 8) == 6 && (sq_to / 8) == 7);
        return tables_.underpromotion_to_idx[sq_from % 8][sq_to % 8][promotion_type - 1];
    }

    /**
     * @brief uci_move_to_idx
     * 
     * Converts a UCI move string (e.g. `"g1f3"`) to its corresponding index in `[0..1857]`
     * from the side-to-move perspective.
     * 
     * @note Expects lowercase coordinates and promotion piece (`q`, `n`, `b`, `r`).
     * For UCI promotion strings, checks that origin and destination ranks match the expected 
     * promotion ranks for `black_to_move`.
     * 
     * @param[in] uci_move Move in UCI notation.
     * @param[in] black_to_move If `true`, validates promotion ranks for Black and encodes from Black's perspective (otherwise uses White's).
     * 
     * @return Index in `[0..1857]` of `uci_move`, or `-1` if `uci_move` is malformed, 
     * invalid, or not in the lookup tables.
     */
    static inline int uci_move_to_idx(std::string_view uci_move, bool black_to_move)
    {
        if (uci_move.size() < 4 || uci_move.size() > 5) return -1;

        if (uci_move[0] < 'a' || uci_move[0] > 'h' || uci_move[1] < '1' || uci_move[1] > '8' || uci_move[2] < 'a' ||
            uci_move[2] > 'h' || uci_move[3] < '1' || uci_move[3] > '8') {
            return -1;
        }

        uint8_t col_from = uci_move[0] - 'a';
        uint8_t row_from = uci_move[1] - '1';
        uint8_t col_to = uci_move[2] - 'a';
        uint8_t row_to = uci_move[3] - '1';

        uint8_t sq_from = row_from * 8 + col_from;
        uint8_t sq_to = row_to * 8 + col_to;

        if (sq_from == sq_to) return -1;

        uint8_t promotion_type = 0;   // Nothing or Queen
        if (uci_move.size() == 5) {   // There is a promotion
            uint8_t expected_row_from = black_to_move ? 1 : 6;
            uint8_t expected_row_to = black_to_move ? 0 : 7;
            if (row_from != expected_row_from || row_to != expected_row_to) {
                return -1;
            }

            switch (uci_move[4]) {
            case 'q': promotion_type = 0; break;
            case 'n': promotion_type = 1; break;
            case 'b': promotion_type = 2; break;
            case 'r': promotion_type = 3; break;
            default: return -1;
            }
        }

        return move_to_idx(sq_from, sq_to, promotion_type, black_to_move);
    }

private:
    /** 
     * @brief LookupTables
     * 
     * Precomputed mapping tables of moves from the side-to-move perspective (canonicalized bottom-to-top) to indices in `[0..1857]`,
     * or `-1` for invalid ones.
     */
    struct LookupTables
    {
        /**
         * @brief Lookup table for normal moves and queen promotions, excluding underpromotions (`normal_move_to_idx[sq_from][sq_to]`).
         */
        int16_t normal_move_to_idx[64][64] {};

        /**
         * @brief Lookup table for underpromotions (`underpromotion_to_idx[sq_in_rank_6 % 8][sq_in_rank_7 % 8][promotion_type]`).
         * 
         * 0-indexed file (`sq % 8`).
         * `promotion_type` can be:
         *    - `0`: Knight.
         *    - `1`: Bishop.
         *    - `2`: Rook.
         */
        int16_t underpromotion_to_idx[8][8][3] {};
    };

    /**
     * @brief abs
     * 
     * `constexpr` helper that returns the absolute value of `x`.
     * 
     * @param[in] x Integer.
     * 
     * @return Absolute value of `x`.
     */
    static constexpr int abs(int x) { return x < 0 ? -x : x; }

    /**
     * @brief init_tables
     * 
     * Builds the lookup tables at compile time, mapping every valid queen-type move (which includes bishop
     * and rook moves), knight move and underpromotion to a unique index in `[0..1857]`.
     * 
     * @note Initially, all lookup tables are initialized to `-1`, so invalid moves
     * will return that value when consulted.
     * 
     * @return Fully initialized `LookupTables` instance.
     */
    static constexpr LookupTables init_tables()
    {
        LookupTables tables {};

        int idx = 0;   // index of the movements

        for (int i = 0; i < 64; i++) {
            for (int j = 0; j < 64; j++) {
                tables.normal_move_to_idx[i][j] = -1;
            }
        }

        for (int i = 0; i < 8; i++) {
            for (int j = 0; j < 8; j++) {
                for (int k = 0; k < 3; k++) {
                    tables.underpromotion_to_idx[i][j][k] = -1;
                }
            }
        }

        for (int from = 0; from < 64; from++) {

            int row_from = from / 8;
            int col_from = from % 8;

            for (int to = 0; to < 64; to++) {
                if (from == to) continue;   // from and to square can't be the same

                int row_to = to / 8;
                int col_to = to % 8;

                // 0 if from and to share row; another value otherwise
                int row_dist = row_to - row_from;

                // 0 if from and to share col; another value otherwise
                int col_dist = col_to - col_from;

                // Queen-type move: Same row, same col or diagonally. This includes bishop's and rook's moves
                bool queen_move = !row_dist || !col_dist || abs(row_dist) == abs(col_dist);

                // Knight-type move: "L-shaped"
                bool knight_move =
                    (abs(row_dist) == 2 && abs(col_dist) == 1) || (abs(row_dist) == 1 && abs(col_dist) == 2);

                if (queen_move || knight_move) {

                    tables.normal_move_to_idx[from][to] = idx++;

                    // Check if there could be a promotion between from and to squares
                    if (row_from == 6 && row_to == 7 && abs(col_dist) <= 1) {

                        for (int k = 0; k <= 2; k++) {
                            tables.underpromotion_to_idx[col_from][col_to][k] = idx++;
                        }
                    }
                }
            }
        }

        assert(idx == 1858);

        return tables;
    }

    /**
     * @brief Compile-time precomputed lookup tables.
     */
    static const LookupTables tables_;
};

inline constexpr MoveToIdx::LookupTables MoveToIdx::tables_ = MoveToIdx::init_tables();