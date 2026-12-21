#pragma once

/**
 * @file san_parser.hpp
 * @brief SAN parser services.
 * 
 * Standard Algebraic Notation (SAN) parser declarations.
 * 
 */

#include "chess/board.hpp"
#include <string_view>

/**
 * @brief SanParser
 * 
 * Utility class for converting Standard Algebraic Notation (SAN) strings into legal moves.
 * 
 * @note Non-instantiable utility class (all methods are static).
 * 
 */
class SanParser
{
public:
    SanParser() = delete;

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
    static Move san_to_move(const Board& board, std::string_view san);
};
