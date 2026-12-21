#pragma once

/**
 * @file encoder.hpp
 * @brief Board encoder services.
 * 
 * Declarations and implementation for encoding chess positions into TrainingSamples.
 *  
 */

#include "chess/board.hpp"
#include "nn/training_sample.hpp"
#include "nn/move_to_idx.hpp"
#include <algorithm>
#include <cassert>
#include <cstdint>
#ifdef _MSC_VER
#include <intrin.h>   // for _byteswap_uint64
#endif

/**
 * @brief Encoder
 * 
 * Utility class for encoding a chess position and associated metadata into a `TrainingSample`.
 * 
 * @note Non-instantiable utility class (all methods are static).
 */
class Encoder
{
public:
    Encoder() = delete;

    /**
     * @brief encode_board
     * 
     * Encodes a board state, game result, chosen move and evaluation into a `TrainingSample` 
     * from the side-to-move perspective.
     * 
     * @note When it is Black's turn, piece bitboards, castling rights, en passant square, game result 
     * and move index are mapped to Black's perspective (flipping the board vertically across ranks, 
     * leaving the files as they are). `stm_eval_cp` is stored as it is provided and is expected to be
     * from the side-to-move perspective (or `TrainingSample::NO_EVAL` if no evaluation is provided). 
     * 
     * @note Details of the encoding:
     *    - `bitboards[0..5]`: side-to-move pieces; `[6..11]`: opponent pieces.
     *    - `castling`: 4 bits that encode side-to-move kingside, side-to-move queenside, 
     *                  opponent kingside and opponent queenside, respectively. 
     *    - `en_passant_square`: stores square index in `[0..63]` or `64` if there is no en passant.
     *    - `rule50`: limited to 100.
     * 
     * @param[in] board Current chess board.
     * @param[in] chosen_move Move played in the position (encoded as an index in `[0..1857]`).
     * @param[in] white_result Game result from White's perspective (1 for a win, 0 for a draw, -1 for a loss).
     * @param[in] stm_eval_cp Position evaluation in centipawns from the side-to-move perspective (or `TrainingSample::NO_EVAL`).
     * 
     * @return Encoded `TrainingSample` with the board and metadata information from the side-to-move perspective.
     */
    static inline TrainingSample encode_board(const Board& board, const Move& chosen_move, int8_t white_result,
                                              int16_t stm_eval_cp)
    {
        assert(white_result >= -1 && white_result <= 1);

        TrainingSample ts {};

        const GameState& state = board.state();
        const bool black_turn = state.side_to_move() == ChessColor::BLACK;

        // 1. Piece bitboards: [0..5]: side-to-move pieces; [6..11]: Opponent pieces
        for (int i = 0; i < 6; i++) {

            const uint64_t white_piece_bb = board.get_bitboard_piece(static_cast<Piece>(i));
            const uint64_t black_piece_bb = board.get_bitboard_piece(static_cast<Piece>(i + 6));
            if (!black_turn) {
                // White's turn
                ts.bitboards[i] = white_piece_bb;
                ts.bitboards[i + 6] = black_piece_bb;
            }
            else {
                // Black's turn
                ts.bitboards[i] = flip_vertical(black_piece_bb);
                ts.bitboards[i + 6] = flip_vertical(white_piece_bb);
            }
        }

        // 2. Castlings relative to side to move
        uint8_t castling = 0U;
        if (!black_turn) {
            if (state.castle_king_white()) castling |= 1U << 0;
            if (state.castle_queen_white()) castling |= 1U << 1;
            if (state.castle_king_black()) castling |= 1U << 2;
            if (state.castle_queen_black()) castling |= 1U << 3;
        }
        else {
            if (state.castle_king_black()) castling |= 1U << 0;
            if (state.castle_queen_black()) castling |= 1U << 1;
            if (state.castle_king_white()) castling |= 1U << 2;
            if (state.castle_queen_white()) castling |= 1U << 3;
        }
        ts.castling = castling;

        // 3. En passant square ([0..63] relative to side to move; 64 if none)
        Square ep_sq = state.en_passant_square();
        if (ep_sq.is_valid()) {
            uint8_t ep_sq_value = ep_sq.value();
            ts.en_passant_square = black_turn ? (ep_sq_value ^ 56U) : ep_sq_value;
        }
        else {
            ts.en_passant_square = 64U;
        }

        // 4. Fifty-move rule
        ts.rule50 = std::min<uint8_t>(state.fifty_move_rule_counter(), 100U);

        // 5. Game result
        ts.game_result = black_turn ? -white_result : white_result;

        // 6. Best move idx [0..1857] for Policy head
        int move_idx = MoveToIdx::move_to_idx(chosen_move, black_turn);
        assert(move_idx >= 0 && move_idx <= 1857);
        ts.best_move_idx = static_cast<uint16_t>(move_idx);

        // 7. Evaluation of the position in centipawns for Value head
        ts.stm_eval_cp = stm_eval_cp;

        return ts;
    }

private:
    /**
     * @brief flip_vertical
     * 
     * Flips a bitboard vertically (rank 1 <-> rank 8, rank 2 <-> rank 7, ...).
     * The files (columns) are preserved.
     * 
     * @param[in] bb Bitboard to flip vertically.
     * 
     * @return Vertically flipped bitboard.
     */
    static inline uint64_t flip_vertical(uint64_t bb) noexcept
    {
#ifdef _MSC_VER
        return _byteswap_uint64(bb);
#else
        return __builtin_bswap64(bb);
#endif
    }
};