/**
 * @file pgn_parser.cpp
 * @brief PgnParser implementations.
 * 
 */

#include "pgn_parser/pgn_parser.hpp"
#include "pgn_parser/san_parser.hpp"
#include "chess/board.hpp"
#include "chess/piece.hpp"
#include "nn/encoder.hpp"
#include <cstdio>
#include <filesystem>
#include <iostream>
#include <charconv>
#include <cstring>
#include <string>
#include <algorithm>
#include <cassert>
#include <stdexcept>

namespace
{

/**
 * @brief Number of TrainingSamples stored in memory before flushing to disk to minimize syscalls
 */
constexpr std::size_t WRITE_BATCH_SIZE = 65536;

/**
 * @brief ~8MB read buffer size
 */
constexpr std::size_t CHUNK_SIZE = 8 * 1024 * 1024;

/**
 * @brief To verify that the result of a PGN game is known.
 */
constexpr int8_t UNKNOWN_RESULT = -2;

inline bool is_space(const char c) { return c == ' ' || c == '\t' || c == '\n' || c == '\r'; }

inline bool is_digit(const char c) { return c >= '0' && c <= '9'; }

/**
 * @brief is_zero_castling
 * 
 * Checks if a token is zero-notation castling (`0-0`, `0-0-0`), ignoring extra symbols (`+`, `#`, `?`, `!`).
 * 
 * @param[in] token String to check for zero-notation castling.
 * 
 * @return bool
 * @retval true if `token` is zero-notation castling.
 * @retval false otherwise.
 */
inline bool is_zero_castling(std::string_view token)
{
    while (!token.empty() &&
           (token.back() == '+' || token.back() == '#' || token.back() == '?' || token.back() == '!')) {
        token.remove_suffix(1);
    }

    return token == "0-0" || token == "0-0-0";
}

inline void skip_spaces(const char*& ptr, const char* end)
{
    while (ptr < end && is_space(*ptr)) {
        ++ptr;
    }
}

/**
 * @brief skip_comment
 * 
 * Advances `ptr` past the closing brace `}`, or to `end` if not found.
 * 
 * @param[in,out] ptr Pointer to the current position in the buffer, updated after `}` or `end` is reached.
 * @param[in] end Pointer to the end of the buffer.
 */
void skip_comment(const char*& ptr, const char* end)
{
    const void* right_brace = std::memchr(ptr, '}', static_cast<std::size_t>(end - ptr));
    ptr = right_brace ? static_cast<const char*>(right_brace) + 1 : end;
}

/**
 * @brief skip_variation
 * 
 * Advances `ptr` until past a RAV variation, or to `end` if not found or malformed.
 * Skips nested variations and ordinary comments with braces (`{...}`).
 * 
 * @param[in,out] ptr Pointer to the current position in the buffer, updated after the end of the variation or `end` is reached.
 * @param[in] end Pointer to the end of the buffer.
 */
void skip_variation(const char*& ptr, const char* end)
{
    int depth = 0;   // It may be nested
    while (ptr < end) {
        if (*ptr == '(') {
            depth++;
        }
        else if (*ptr == ')') {
            depth--;
            if (depth == 0) {
                ++ptr;
                return;
            }
        }
        else if (*ptr == '{') {
            skip_comment(ptr, end);
            continue;
        }
        ++ptr;
    }
}

/**
 * @brief ShardWriter
 * 
 * Contains a buffer that flushes to disk sequentially to shard binary files.
 */
class ShardWriter
{
public:
    /**
     * @brief ShardWriter
     * 
     * Constructor of ShardWriter class.
     * 
     * @param[in] output_dir Path where the shard will be located. Used in the final shard filename.
     * @param[in] data_src Origin of the data. Used in the final shard filename.
     * @param[in] max_samples_per_shard Maximum number of samples stored in each shard.
     */
    ShardWriter(const std::string& output_dir, const std::string& data_src, std::size_t max_samples_per_shard)
        : output_dir_(output_dir), data_src_(data_src), max_samples_(max_samples_per_shard), current_shard_samples_(0),
          shard_idx_(0)
    {
        assert(max_samples_per_shard > 0);
        assert(!output_dir.empty());
        assert(!data_src.empty());

        std::filesystem::create_directories(output_dir_);
        batch_.reserve(WRITE_BATCH_SIZE);
    }

    /**
     * @brief ~ShardWriter
     * 
     * Flushes the buffer to disk and closes the file descriptor.
     */
    ~ShardWriter()
    {
        try {
            flush();
        } catch (const std::exception& e) {
            std::cerr << "Error flushing final shard in ~ShardWriter: " << e.what() << '\n';
        }

        if (file_) std::fclose(file_);
    }

    /**
     * @brief add_sample
     * 
     * Adds a TrainingSample to the internal buffer `batch_`, and flushes it if `WRITE_BATCH_SIZE` is reached.
     * 
     * @param[in] sample TrainingSample to add to the buffer.
     */
    void add_sample(const TrainingSample& sample)
    {
        batch_.push_back(sample);
        if (batch_.size() >= WRITE_BATCH_SIZE) {
            flush();
        }
    }

    /**
     * @brief add_samples
     * 
     * Adds a vector of TrainingSamples `samples` to the internal buffer `batch_`.
     * 
     * @param[in] samples Vector of TrainingSamples to add to the buffer. 
     */
    void add_samples(const std::vector<TrainingSample>& samples)
    {
        std::size_t offset = 0;

        while (offset < samples.size()) {
            const std::size_t to_copy = std::min(samples.size() - offset, WRITE_BATCH_SIZE - batch_.size());

            const auto start = samples.data() + offset;
            batch_.insert(batch_.end(), start, start + to_copy);
            offset += to_copy;

            if (batch_.size() >= WRITE_BATCH_SIZE) {
                flush();
            }
        }
    }

    /**
     * @brief total_shards
     * 
     * @return Total number of shards written.
     */
    std::size_t total_shards() const { return shard_idx_; }

    /**
     * @brief close
     * 
     * Flushes the buffer to disk and closes the file descriptor.
     */
    void close()
    {
        flush();
        if (file_) {
            std::fclose(file_);
            file_ = nullptr;
        }
    }

private:
    const std::string output_dir_;
    const std::string data_src_;
    const std::size_t max_samples_;
    std::size_t current_shard_samples_;   // Samples written to the current shard
    std::size_t shard_idx_;               // Current shard index
    std::FILE* file_ = nullptr;           // Shard to be written

    std::vector<TrainingSample> batch_;

    /**
     * @brief open_next_shard
     * 
     * Closes the current shard file (if it exists) and creates and opens a new one.
     */
    void open_next_shard()
    {
        // Close the previous shard
        if (file_) {
            std::fclose(file_);
            file_ = nullptr;
        }

        char name[128];
        std::snprintf(name, sizeof(name), "%s_%03zu.bin", data_src_.c_str(), shard_idx_++);
        std::filesystem::path filepath = std::filesystem::path(output_dir_) / name;

        // Create the new shard
        file_ = std::fopen(filepath.string().c_str(), "wb");
        if (!file_) {
            throw std::runtime_error(std::string("Failed to open shard file: ") + filepath.string());
        }
        current_shard_samples_ = 0;
    }

    /**
     * @brief flush
     * 
     * Writes current TrainingSamples stored in vector `batch_` to the current binary shard,
     * opening a new one if `max_samples_` is reached.
     */
    void flush()
    {
        if (batch_.empty()) return;
        if (!file_) {
            open_next_shard();
        }

        std::size_t offset = 0;   // Offset to know which part of batch_ has been written in the shard
        while (offset < batch_.size()) {
            std::size_t space_left = max_samples_ - current_shard_samples_;
            if (space_left == 0) {
                open_next_shard();
                space_left = max_samples_;
            }
            std::size_t samples_to_write = std::min(batch_.size() - offset, space_left);
            std::size_t written = std::fwrite(batch_.data() + offset, sizeof(TrainingSample), samples_to_write, file_);
            if (written != samples_to_write) {
                throw std::runtime_error("Failed to write samples to shard file");
            }
            current_shard_samples_ += samples_to_write;
            offset += samples_to_write;
        }
        batch_.clear();
    }
};

/**
 * @brief PgnChunkParser
 * 
 * Parses PGN games from a chunk of PGN text for extracting TrainingSamples. 
 */
class PgnChunkParser
{
public:
    /**
     * @brief PgnChunkParser
     * 
     * Constructor of PgnChunkParser class.
     * 
     * @param[in] data PGN games for parsing.
     * @param[in] min_elo Minimum elo that players of a game must have to consider it.
     * @param[in] require_eval If `true`, only the moves with a valid evaluation comment are stored.
     * @param[in] plies_to_skip Number of initial plies to skip if `require_eval` is `false` (otherwise it is ignored).
     * @param[in] eval_perspective Perspective of the evaluation comments in the PGN.
     */
    PgnChunkParser(std::string_view data, std::size_t min_elo, bool require_eval, std::size_t plies_to_skip,
                   EvalPerspective eval_perspective)
        : ptr_(data.data()), end_(data.data() + data.size()), min_elo_(min_elo), require_eval_(require_eval),
          plies_to_skip_(plies_to_skip), eval_perspective_(eval_perspective)
    { }

    /**
     * @brief parse_all
     * 
     * Parses all valid games and stores their samples in `samples`.
     * 
     * @note Games that fail SAN parsing are skipped.
     * 
     * @param[in,out] samples Vector where extracted TrainingSamples are appended.
     */
    void parse_all(std::vector<TrainingSample>& samples)
    {
        while (ptr_ < end_) {
            skip_spaces();
            if (ptr_ >= end_) break;

            // Parse headers
            if (*ptr_ != '[') {
                const void* left_bracket = std::memchr(ptr_, '[', static_cast<std::size_t>(end_ - ptr_));
                if (left_bracket == nullptr) break;
                ptr_ = static_cast<const char*>(left_bracket);
            }

            int8_t white_result = UNKNOWN_RESULT;
            std::string_view init_fen;
            std::size_t white_elo = 0;
            std::size_t black_elo = 0;
            bool valid_headers = true;

            // Read all the headers of this game
            while (ptr_ < end_ && *ptr_ == '[') {
                if (!parse_header(white_result, init_fen, white_elo, black_elo)) {
                    valid_headers = false;
                }
                skip_spaces();
            }

            // '!valid_headers' indicates an unknown result or non-standard chess
            // 'white_result == UNKNOWN_RESULT' skips games without a "Result" tag
            // Only use games where both players have, at least, min_elo
            if (!valid_headers || white_result == UNKNOWN_RESULT || white_elo < min_elo_ || black_elo < min_elo_) {
                skip_to_next_game();
                continue;
            }

            // Prepare the board for the game
            Board board;
            if (!init_fen.empty()) {
                board.load_fen(std::string(init_fen));
            }
            else {
                board.load_fen("rnbqkbnr/pppppppp/8/8/8/8/PPPPPPPP/RNBQKBNR w KQkq - 0 1");
            }

            const std::size_t initial_samples = samples.size();
            // Parse body
            if (!parse_body(board, white_result, samples)) {
                // If a game has an invalid SAN move, discards the game and continues with the next one
                samples.resize(initial_samples);
                skip_to_next_game();
                continue;
            }
        }
    }

private:
    const char* ptr_;
    const char* end_;
    const std::size_t min_elo_;
    const bool require_eval_;
    const std::size_t plies_to_skip_;
    const EvalPerspective eval_perspective_;

    inline void skip_spaces() { ::skip_spaces(ptr_, end_); }
    inline void skip_comment() { ::skip_comment(ptr_, end_); }
    inline void skip_variation() { ::skip_variation(ptr_, end_); }

    /**
     * @brief skip_to_next_game
     * 
     * Advances `ptr_` until finding the beginning of the next game (`\n[`), or `end_` is reached.
     */
    void skip_to_next_game()
    {
        while (ptr_ < end_) {

            const void* next_game_ptr = std::memchr(ptr_, '\n', static_cast<std::size_t>(end_ - ptr_));
            if (next_game_ptr == nullptr) {   // There are no more games
                ptr_ = end_;
                return;
            }

            // A '\n' was found
            ptr_ = static_cast<const char*>(next_game_ptr) + 1;
            skip_spaces();

            // If the first char is '[', the next game has been found
            if (ptr_ < end_ && *ptr_ == '[') return;
        }
    }

    /**
     * @brief read_comment
     * 
     * Reads the text inside a comment (`{...}`) and returns it without braces.
     * 
     * @note Assumes `*ptr_` is `{`.
     * 
     * @return The text of the comment without braces.
     */
    inline std::string_view read_comment()
    {
        ++ptr_;   // Consume '{'
        const char* start = ptr_;
        const void* right_brace = std::memchr(ptr_, '}', static_cast<std::size_t>(end_ - ptr_));
        if (right_brace == nullptr) {
            ptr_ = end_;
            return {};
        }
        ptr_ = static_cast<const char*>(right_brace);
        std::string_view comment(start, static_cast<std::size_t>(ptr_ - start));
        ++ptr_;   // Consume '}'
        return comment;
    }

    /**
     * @brief parse_header
     * 
     * Parses a `[Key "Value"]` tag pair and updates the corresponding parameters.
     * 
     * @param[in,out] white_result Game result from White's side (1 for a win, 0 for a draw, -1 for a loss).
     * @param[in,out] init_fen Starting FEN string if there is a "FEN" tag.
     * @param[in,out] white_elo White's elo if there is a "WhiteElo" tag.
     * @param[in,out] black_elo Black's elo if there is a "BlackElo" tag.
     * 
     * @return bool
     * @retval true if the header is well-formed and, in the case of "Variant", it is standard chess.
     * @retval false if it is malformed, the result is unknown or the variant is non-standard chess.
     */
    bool parse_header(int8_t& white_result, std::string_view& init_fen, std::size_t& white_elo, std::size_t& black_elo)
    {
        ++ptr_;   // Consume opening '['
        skip_spaces();
        const char* key_start = ptr_;
        while (ptr_ < end_ && !is_space(*ptr_) && *ptr_ != '"' && *ptr_ != ']') {
            ++ptr_;
        }

        // Header key (e.g. "Event")
        std::string_view key(key_start, static_cast<std::size_t>(ptr_ - key_start));

        if (key.empty()) return false;

        // Look for '"'
        skip_spaces();
        if (ptr_ >= end_ || *ptr_ != '"') return false;
        ++ptr_;   // Consume opening '"'

        // Read the tag value
        const char* val_start = ptr_;
        while (ptr_ < end_) {
            const void* quote = std::memchr(ptr_, '"', static_cast<std::size_t>(end_ - ptr_));
            if (quote == nullptr) {
                ptr_ = end_;
                return false;
            }
            ptr_ = static_cast<const char*>(quote);
            if (*(ptr_ - 1) != '\\') break;   // Check if it is the final quote of the tag
            ++ptr_;
        }
        if (ptr_ >= end_) return false;

        std::string_view val(val_start, static_cast<std::size_t>(ptr_ - val_start));
        ++ptr_;   // Consume closing '"'

        // Look for closing ']'
        skip_spaces();
        if (ptr_ >= end_ || *ptr_ != ']') return false;
        ++ptr_;   // Consume closing ']'

        // Evaluate critical headers
        if (key == "Result") {
            if (val == "1-0") {
                white_result = 1;
            }
            else if (val == "0-1") {
                white_result = -1;
            }
            else if (val == "1/2-1/2") {   // Draw
                white_result = 0;
            }
            else {
                return false;   // "*" or unknown
            }
        }
        else if (key == "FEN") {
            init_fen = val;
        }
        else if (key == "WhiteElo") {
            std::from_chars(val.data(), val.data() + val.size(), white_elo);
        }
        else if (key == "BlackElo") {
            std::from_chars(val.data(), val.data() + val.size(), black_elo);
        }
        else if (key == "Variant" && val != "Standard" && val != "From Position") {
            return false;   // Skip games that are not standard chess
        }

        return true;
    }

    /**
     * @brief parse_body
     * 
     * Parses the movetext section of one PGN game and appends encoded positions to `samples`.
     * 
     * @param[in,out] board Starting board position, updated as moves are parsed.
     * @param[in] white_result Game result from White's side (1 for a win, 0 for a draw, -1 for a loss).
     * @param[in,out] samples Vector where extracted TrainingSamples are appended.
     * 
     * @return bool
     * @retval false if an invalid SAN move is encountered.
     * @retval true otherwise.
     */
    bool parse_body(Board& board, const int8_t white_result, std::vector<TrainingSample>& samples)
    {
        std::size_t num_plies = 0;   // Counter for the number of moves

        while (ptr_ < end_) {
            skip_spaces();
            if (ptr_ >= end_) break;

            const char c = *ptr_;

            // '[' is unexpected here, it is probably a new game and the current one has finished
            if (c == '[') {
                break;
            }

            // '{' is the beginning of a comment finished with '}'
            if (c == '{') {
                skip_comment();
                continue;
            }

            // ';' rest of line comment
            if (c == ';') {
                const void* next_line = std::memchr(ptr_, '\n', static_cast<std::size_t>(end_ - ptr_));
                ptr_ = next_line ? static_cast<const char*>(next_line) + 1 : end_;
                continue;
            }

            // '(' RAV (Recursive Annotation Variation)
            if (c == '(') {
                skip_variation();
                continue;
            }

            // '$' NAG (Numeric Annotation Glyph)
            if (c == '$') {
                ++ptr_;
                while (ptr_ < end_ && is_digit(*ptr_)) {
                    ++ptr_;
                }
                continue;
            }

            // '.' dots
            if (c == '.') {
                ++ptr_;
                continue;
            }

            // '*' incomplete game
            if (c == '*') {
                ++ptr_;
                break;
            }

            const char* token_start = ptr_;
            while (ptr_ < end_ && !is_space(*ptr_) && *ptr_ != '{' && *ptr_ != ';' && *ptr_ != '(' && *ptr_ != '$' &&
                   *ptr_ != '.') {
                ++ptr_;
            }
            std::string_view token(token_start, static_cast<std::size_t>(ptr_ - token_start));

            // Digits: It could be the move number (e.g. 1., 2., ...), the game result (e.g. "1-0", "1/2-1/2", ...),
            // or zero-notation castling ("0-0", "0-0-0")
            if (is_digit(c)) {
                if (token == "1-0" || token == "0-1" || token == "1/2-1/2") {
                    break;   // End of game
                }

                if (!is_zero_castling(token)) {
                    while (ptr_ < end_ && *ptr_ == '.') {   // Consume '.'
                        ++ptr_;
                    }
                    continue;
                }
            }

            if (token.empty()) {
                ++ptr_;
                continue;
            }

            std::string_view san_move = token;

            // Look for possible evaluation comments
            skip_spaces();
            int16_t stm_eval_cp = TrainingSample::NO_EVAL;

            while (ptr_ < end_ && (*ptr_ == '{' || *ptr_ == '(' || *ptr_ == '$')) {
                if (*ptr_ == '$') {
                    ++ptr_;
                    while (ptr_ < end_ && is_digit(*ptr_))
                        ++ptr_;
                }
                else if (*ptr_ == '(') {
                    skip_variation();
                }
                else {
                    std::string_view comment = read_comment();
                    // If an eval has not been found yet && there is a comment...
                    if (stm_eval_cp == TrainingSample::NO_EVAL && !comment.empty()) {
                        stm_eval_cp = PgnParser::parse_eval_comment(comment);
                    }
                }
                skip_spaces();
            }

            // Convert SAN to legal Move
            Move move = SanParser::san_to_move(board, san_move);
            if (!move.is_valid()) return false;

            if (eval_perspective_ == EvalPerspective::WHITE && stm_eval_cp != TrainingSample::NO_EVAL &&
                !is_white(board.state().side_to_move())) {
                stm_eval_cp = static_cast<int16_t>(-stm_eval_cp);
            }

            const bool keep_sample =
                require_eval_ ? (stm_eval_cp != TrainingSample::NO_EVAL) : (num_plies >= plies_to_skip_);

            // Encode the board before making the move
            if (keep_sample) {
                samples.push_back(Encoder::encode_board(board, move, white_result, stm_eval_cp));
            }

            // Make the move
            board.make_move(move);
            num_plies++;
        }
        return true;
    }
};


}

/**
 * @brief parse_file_to_shards
 * 
 * Parses a PGN file and writes all the resulting TrainingSamples into fragmented binary files (shards):
 * `<output_dir>/<data_src>_000.bin`, `<output_dir>/<data_src>_001.bin`, etc.
 * 
 * @note Supports CCRL evaluation comments and the `[%eval` format. 
 * `plies_to_skip` is ignored if `require_eval` is `true`.
 * 
 * @param[in] pgn_path Path where the PGN file is located.
 * @param[in] output_dir Path where the shard will be located. Used in the final shard filename.
 * @param[in] data_src Origin of the data. Used in the final shard filename. 
 * @param[in] max_samples_per_shard Maximum number of samples stored in each shard. Default = `DEFAULT_MAX_SAMPLES_PER_SHARD`.
 * @param[in] min_elo Minimum elo that players of a game must have to consider it. Default = `DEFAULT_MIN_ELO`.
 * @param[in] require_eval If `true`, only the moves with a valid evaluation comment are stored. Default = `true`.
 * @param[in] plies_to_skip Number of initial plies to skip if `require_eval` is `false` (otherwise it is ignored). Default = `DEFAULT_PLIES_TO_SKIP_IF_NO_EVAL`.
 * @param[in] eval_perspective Perspective of the evaluation comments in the PGN. Default = `DEFAULT_EVAL_PERSPECTIVE`.
 * 
 * @return Number of shard files written (0 if `max_samples_per_shard` is 0, the file cannot be opened or is not found).
 */
std::size_t PgnParser::parse_file_to_shards(const std::string& pgn_path, const std::string& output_dir,
                                            const std::string& data_src, const std::size_t max_samples_per_shard,
                                            const std::size_t min_elo, const bool require_eval,
                                            const std::size_t plies_to_skip, const EvalPerspective eval_perspective)
{

    if (max_samples_per_shard == 0) return 0;

    // Open the PGN file
    std::FILE* file = std::fopen(pgn_path.c_str(), "rb");
    if (!file) {
        std::cerr << "Cannot open " << pgn_path << "\n";
        return 0;
    }

    ShardWriter writer(output_dir, data_src, max_samples_per_shard);
    std::vector<char> buffer(CHUNK_SIZE);
    std::size_t bytes_read = 0;
    std::size_t from_next_game = 0;
    std::vector<TrainingSample> samples;

    while ((bytes_read = std::fread(buffer.data() + from_next_game, 1, CHUNK_SIZE - from_next_game, file)) > 0 ||
           from_next_game > 0) {
        std::size_t total_bytes = from_next_game + bytes_read;

        // Valid length to read in this iteration (avoiding leaving a game incomplete)
        std::size_t valid_len = total_bytes;

        bool eof = bytes_read + from_next_game < CHUNK_SIZE;
        if (!eof && total_bytes >= 8) {
            // Look for '\n[Event ', which is the beginning of the last game
            std::size_t i = total_bytes - 8;
            while (i > 0 && !(buffer[i] == '\n' && std::memcmp(&buffer[i + 1], "[Event ", 7) == 0)) {
                i--;
            }
            if (i > 0) {
                valid_len = i + 1;
            }
        }

        PgnChunkParser parser(std::string_view(buffer.data(), valid_len), min_elo, require_eval, plies_to_skip,
                              eval_perspective);
        samples.clear();

        parser.parse_all(samples);
        writer.add_samples(samples);


        // This is the number of bytes from the end of total_bytes that belong
        // to the latest game (next game), which will be moved to the start
        // of the buffer for the next iteration
        from_next_game = total_bytes - valid_len;
        if (from_next_game > 0) {
            // Move the last bytes of 'buffer' to the beginning, so they are considered
            // again in the next iteration, with the remaining bytes of the game available
            std::memmove(buffer.data(), buffer.data() + valid_len, from_next_game);
        }
    }

    std::fclose(file);

    writer.close();
    return writer.total_shards();
}

/**
 * @brief parse_game_string
 * 
 * Parses one or more PGN games from a string and stores their encoded boards in `out_samples`.
 * 
 * @note Clears `out_samples` before parsing. `plies_to_skip` is ignored if `require_eval` is `true`.
 * 
 * @param[in] pgn_text PGN string with one or more games.
 * @param[out] out_samples Output vector that will contain the encoded samples.
 * @param[in] min_elo Minimum elo that players of a game must have to consider it. Default = `DEFAULT_MIN_ELO`.
 * @param[in] require_eval If `true`, only the moves with a valid evaluation comment are stored. Default = `true`.
 * @param[in] plies_to_skip Number of initial plies to skip if `require_eval` is `false` (otherwise it is ignored). Default = `DEFAULT_PLIES_TO_SKIP_IF_NO_EVAL`.
 * @param[in] eval_perspective Perspective of the evaluation comments in the PGN. Default = `DEFAULT_EVAL_PERSPECTIVE`.
 * 
 * @return bool
 * @retval true if at least one valid sample was extracted.
 * @retval false otherwise.
 */
bool PgnParser::parse_game_string(std::string_view pgn_text, std::vector<TrainingSample>& out_samples,
                                  const std::size_t min_elo, const bool require_eval, const std::size_t plies_to_skip,
                                  const EvalPerspective eval_perspective)
{
    out_samples.clear();
    PgnChunkParser parser(pgn_text, min_elo, require_eval, plies_to_skip, eval_perspective);
    parser.parse_all(out_samples);
    return !out_samples.empty();
}

/**
 * @brief parse_eval_comment
 * 
 * Parses a PGN evaluation comment and returns the signed evaluation in centipawns as written.
 * 
 * @note Expects `comment` without enclosing braces.
 * Supports CCRL evaluation comments (e.g. `+1.40/26 14.25s`) and 
 * the standard with `[%eval` (e.g. `(gxf5) [%eval #17,41] 8s`).
 * Evaluations with book move indication or depth <= 1 return `TrainingSample::NO_EVAL`.
 * 
 * @param[in] comment Evaluation comment without enclosing braces.
 * 
 * @return Signed evaluation in centipawns, or `TrainingSample::NO_EVAL` if there is no valid evaluation.
 */
int16_t PgnParser::parse_eval_comment(std::string_view comment)
{
    const char* ptr = comment.data();
    const char* end = ptr + comment.size();

    // Consume spaces ' '
    skip_spaces(ptr, end);

    // Consume possible RAV (could be nested)
    if (ptr < end && *ptr == '(') {
        skip_variation(ptr, end);
    }

    // Consume spaces ' '
    skip_spaces(ptr, end);

    // Evaluation could be in '[%eval]' format (e.g. "[%eval #17,41]")
    bool has_eval_tag = false;
    std::string_view rest(ptr, static_cast<std::size_t>(end - ptr));
    std::size_t pos = 0;
    while ((pos = rest.find("[%eval")) != std::string_view::npos) {
        rest.remove_prefix(pos + 6);
        if (!rest.empty() && is_space(rest.front())) {
            ptr = rest.data() + 1;
            has_eval_tag = true;
            break;
        }
    }

    // Consume spaces ' '
    skip_spaces(ptr, end);

    if (ptr >= end) return TrainingSample::NO_EVAL;

    // Check if sign is '+' (winning) or '-' (losing)
    int sign = 1;   // '+'
    if (*ptr == '+') {
        ++ptr;   // Consume sign
    }
    else if (*ptr == '-') {
        sign = -1;
        ++ptr;   // Consume sign
    }

    if (ptr >= end) return TrainingSample::NO_EVAL;

    // Checkmate comment (e.g. "+M31", "-M12", "#3", ...)
    if (*ptr == 'M' || *ptr == '#') {
        ++ptr;

        // Optional sign after 'M' or '#' (e.g. "#-17", "#+17")
        if (ptr < end && (*ptr == '+' || *ptr == '-')) {
            if (*ptr == '-') sign = -1;
            ++ptr;
        }

        int moves_to_mate = 0;   // Engine estimate of the number of moves to checkmate
        if (ptr >= end || !is_digit(*ptr)) return TrainingSample::NO_EVAL;

        // Get the estimated moves to mate ("+M31" -> moves_to_mate = 31)
        while (ptr < end && is_digit(*ptr)) {
            moves_to_mate = moves_to_mate * 10 + (*ptr - '0');
            ++ptr;
        }

        // Ensure the mate distance is followed by a valid delimiter
        if (ptr < end && *ptr != '/' && *ptr != ',' && *ptr != ']' && !is_space(*ptr)) return TrainingSample::NO_EVAL;

        // Shorter mates score higher than longer ones.
        int score = TrainingSample::MATE_SCORE -
            std::min(moves_to_mate, 1000);   // std::min protects against malformed input ("M9999")
        return static_cast<int16_t>(sign * score);
    }

    // Evaluation in pawns
    if (!is_digit(*ptr)) return TrainingSample::NO_EVAL;

    int pawns = 0;
    while (ptr < end && is_digit(*ptr)) {
        pawns = pawns * 10 + (*ptr - '0');
        ++ptr;
    }

    int centipawns = pawns * 100;
    // Parse decimals
    if (ptr < end && *ptr == '.') {
        ++ptr;
        if (ptr < end && is_digit(*ptr)) {   // First decimal
            centipawns += (*ptr - '0') * 10;
            ++ptr;

            if (ptr < end && is_digit(*ptr)) {   // Second decimal
                centipawns += (*ptr - '0');
                ++ptr;
            }
        }
    }

    // In case any decimals remain, consume them
    while (ptr < end && is_digit(*ptr)) {
        ++ptr;
    }

    // In CCRL, the evaluation is followed by '/' with the depth of search (e.g. "/24").
    // If there is no '/', it is probably not an evaluation, just a normal comment.
    // If has_eval_tag, depth is followed by ',' (e.g. ",24")
    if (ptr < end && (*ptr == '/' || *ptr == ',')) {
        ++ptr;   // Consume '/' or ','
        skip_spaces(ptr, end);

        // If depth <= 1, it's a book move or an unevaluated move
        int depth = 0;
        while (ptr < end && is_digit(*ptr)) {
            depth = depth * 10 + (*ptr - '0');
            ++ptr;
        }

        if (depth <= 1) {
            return TrainingSample::NO_EVAL;
        }
    }
    else if (!has_eval_tag) {
        // In CCRL (e.g. {-0.15/25 36.17s}), if there is no '/depth', it's a normal text comment
        return TrainingSample::NO_EVAL;
    }

    // To avoid possible overflows caused by a big evaluation in the pgn
    int eval = std::clamp(sign * centipawns, -static_cast<int>(TrainingSample::MATE_SCORE),
                          static_cast<int>(TrainingSample::MATE_SCORE));

    assert(eval == TrainingSample::NO_EVAL ||
           (eval >= -TrainingSample::MATE_SCORE && eval <= TrainingSample::MATE_SCORE));

    return static_cast<int16_t>(eval);
}