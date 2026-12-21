#pragma once

/**
 * @file training_sample.hpp
 * @brief Training sample data structure.
 * 
 * Defines the fixed-size binary structure used to store encoded chess positions and 
 * metadata for neural network training.
 */

#include <cstdint>

/**
 * @brief TrainingSample
 * 
 * Fixed-size (104 bytes) binary data structure that encodes a chess position and metadata canonicalized
 * from the side-to-move perspective.
 */
struct TrainingSample
{
    /**
     * @brief Sentinel value to indicate that no valid position evaluation is available.
     */
    static constexpr int16_t NO_EVAL = -32768;

    /**
     * @brief Initial score used to represent checkmates (in centipawns).
     */
    static constexpr int16_t MATE_SCORE = 30000;

    /**
     * @brief Bitboards for each piece from the side-to-move perspective.
     * 
     *    - `bitboards[0..5]`: Side to move's pieces (P, N, B, R, Q, K).
     *    - `bitboards[6..11]`: Opponent's pieces (p, n, b, r, q, k).
     */
    uint64_t bitboards[12];

    /**
     * @brief Castling rights relative to the side to move.
     * 
     *    - Bit 0: side-to-move short castling (kingside).
     *    - Bit 1: side-to-move long castling (queenside).
     *    - Bit 2: opponent's short castling (kingside).
     *    - Bit 3: opponent's long castling (queenside).
     */
    uint8_t castling;

    /**
     * @brief En passant square index from the side-to-move perspective.
     * 
     *    - Index in `[0..63]` if there is an en passant square.
     *    - `64` otherwise.
     */
    uint8_t en_passant_square;

    /**
     * @brief Fifty-move rule ply counter (limited to 100).
     */
    uint8_t rule50;

    /**
     * @brief Final result of the match.
     * 
     *    - `+1`: side to move wins.
     *    - `-1`: side to move loses.
     *    - `0`: draw.
     */
    int8_t game_result;

    /**
     * @brief Best move encoded in the range `[0..1857]` for the policy head.
     */
    uint16_t best_move_idx;

    /**
     * @brief Side-to-move evaluation of the chess position in centipawns for the value head.
     * 
     * @note Set to `NO_EVAL` when no valid evaluation is available.
     */
    int16_t stm_eval_cp;
};

static_assert(sizeof(TrainingSample) == 104, "TrainingSample struct size must be 104 bytes.");