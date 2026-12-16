#include "pgn_parser/pgn_parser.hpp"
#include "pgn_parser/san_parser.hpp"
#include "chess/board.hpp"
#include "nn/encoder.hpp"
#include <fstream>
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

// Number of TrainingSamples stored in memory before flushing to disk to minimize syscalls
constexpr std::size_t WRITE_BATCH_SIZE = 65536;
// ~8MB read buffer size
constexpr std::size_t CHUNK_SIZE = 8 * 1024 * 1024;

inline bool is_space(const char c) { return c == ' ' || c == '\t' || c == '\n' || c == '\r'; }

inline bool is_digit(const char c) { return c >= '0' && c <= '9'; }

inline void skip_spaces(const char*& ptr, const char* end)
{
    while (ptr < end && is_space(*ptr)) {
        ++ptr;
    }
}

void skip_comment(const char*& ptr, const char* end)
{
    const void* right_brace = std::memchr(ptr, '}', static_cast<std::size_t>(end - ptr));
    ptr = right_brace ? static_cast<const char*>(right_brace) + 1 : end;
}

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

class ShardWriter
{
public:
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
     * Adds a TrainingSample to batch_, and flushes it if WRITE_BATCH_SIZE is reached.
     */
    void add_sample(const TrainingSample& sample)
    {
        batch_.push_back(sample);
        if (batch_.size() >= WRITE_BATCH_SIZE) {
            flush();
        }
    }

    /**
     * Adds a vector of TrainingSamples to batch_, using 'add_sample()'.
     */
    void add_samples(const std::vector<TrainingSample>& samples)
    {
        for (const TrainingSample& s : samples) {
            add_sample(s);
        }
    }

    /**
     * Returns the number of shards written.
     */
    std::size_t total_shards() const { return shard_idx_; }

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
     * Closes the current shard and creates and opens a new one.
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
     * Writes current TrainingSamples stored in vector batch_
     * to the corresponding binary shard.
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

class PgnChunkParser
{
public:
    PgnChunkParser(std::string_view data, std::size_t min_elo, bool require_eval, std::size_t plies_to_skip)
        : ptr_(data.data()), end_(data.data() + data.size()), min_elo_(min_elo), require_eval_(require_eval),
          plies_to_skip_(plies_to_skip)
    { }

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

            int8_t white_result = 0;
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

            // Only use games where both players have, at least, min_elo
            // !valid_headers indicates an unknown result or non-standard chess
            if (!valid_headers || white_elo < min_elo_ || black_elo < min_elo_) {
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

    inline void skip_spaces() { ::skip_spaces(ptr_, end_); }
    inline void skip_comment() { ::skip_comment(ptr_, end_); }
    inline void skip_variation() { ::skip_variation(ptr_, end_); }

    /**
     * Skips until finding the beginning of the next game ('\n[')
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

        // Look for '"'
        skip_spaces();
        if (ptr_ >= end_ || *ptr_ != '"') return false;
        ++ptr_;   // Consume opening '"'

        // Read the tag value
        const char* val_start = ptr_;
        while (ptr_ < end_) {
            const void* quote = std::memchr(ptr_, '"', static_cast<std::size_t>(end_ - ptr_));
            if (quote == nullptr) return false;
            ptr_ = static_cast<const char*>(quote);
            if (*(ptr_ - 1) != '\\') break;   // Check if it is the final quote of the tag
            ++ptr_;
        }

        std::string_view val(val_start, static_cast<std::size_t>(ptr_ - val_start));
        ++ptr_;   // Consume closing '"'

        // Look for closing ']'
        const void* close_bracket = std::memchr(ptr_, ']', static_cast<std::size_t>(end_ - ptr_));
        if (close_bracket == nullptr) return false;
        ptr_ = static_cast<const char*>(close_bracket) + 1;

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

            // '*' incomplete game
            if (c == '*') {
                ++ptr_;
                break;
            }

            // Digits: It could be the move number (e.g. 1., 2., ...) or the game result (e.g. "1-0", "1/2-1/2", ...)
            if (is_digit(c)) {
                const char* token_start = ptr_;
                while (ptr_ < end_ && !is_space(*ptr_) && *ptr_ != '{' && *ptr_ != '(' && *ptr_ != '.') {
                    ++ptr_;
                }
                std::string_view token(token_start, static_cast<std::size_t>(ptr_ - token_start));

                if (token == "1-0" || token == "0-1" || token == "1/2-1/2") {
                    break;   // End of game
                }

                while (ptr_ < end_ && *ptr_ == '.') {   // Consume '.'
                    ++ptr_;
                }
                continue;
            }

            // SAN move (e.g. e4, Nf6, Reb1...)
            const char* san_start = ptr_;
            while (ptr_ < end_) {
                const char san_char = *ptr_;
                if (is_space(san_char) || san_char == '{' || san_char == ';' || san_char == '(' || san_char == '$') {
                    break;
                }
                ++ptr_;
            }

            std::string_view san_move(san_start, static_cast<std::size_t>(ptr_ - san_start));
            if (san_move.empty()) {
                ++ptr_;
                continue;
            }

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
 * Returns the number of shards written.
 */
std::size_t PgnParser::parse_file_to_shards(const std::string& pgn_path, const std::string& output_dir,
                                            const std::string& data_src, const std::size_t max_samples_per_shard,
                                            const std::size_t min_elo, const bool require_eval,
                                            const std::size_t plies_to_skip)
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

        PgnChunkParser parser(std::string_view(buffer.data(), valid_len), min_elo, require_eval, plies_to_skip);
        samples.clear();

        parser.parse_all(samples);
        writer.add_samples(samples);

        /**
         * This is the number of bytes from the end of total_bytes that belong
         * to the latest game (next game), which will be moved to the start 
         * of the buffer for the next iteration
         */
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
 * Parses PGN games from a string into out_samples (clearing it first).
 * Returns true if at least one valid sample was extracted.
 */
bool PgnParser::parse_game_string(std::string_view pgn_text, std::vector<TrainingSample>& out_samples,
                                  const std::size_t min_elo, const bool require_eval, const std::size_t plies_to_skip)
{
    out_samples.clear();
    PgnChunkParser parser(pgn_text, min_elo, require_eval, plies_to_skip);
    parser.parse_all(out_samples);
    return !out_samples.empty();
}

/**
 * Parses PGN comments (e.g. "{+0.76/26 14.20s}", "{-0.15/25 36.17s}", "{-5.56/19 12.33s white wins by adjudication}",
 * "(gxf5) [%eval #17,41] 8s" ...) and returns evaluation in centipawns.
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
    if (end - ptr >= 6 && std::memcmp(ptr, "[%eval", 6) == 0) {
        ptr += 6;
        has_eval_tag = true;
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

    /**
     * In CCRL, the evaluation is followed by '/' with the depth of search (e.g. "/24").
     * If there is no '/', it is probably not an evaluation, just a normal comment.
     * If has_eval_tag, depth is followed by ',' (e.g. ",24")
     */
    if (ptr < end && (*ptr == '/' || *ptr == ',')) {
        ++ptr;   // Consume '/' or ','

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