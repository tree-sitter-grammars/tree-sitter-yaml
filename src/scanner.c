#include "tree_sitter/array.h"
#include "tree_sitter/parser.h"

#include <string.h>

#define _str(x) #x
#define _file(x) _str(schema.x.c)

#ifndef YAML_SCHEMA
#define YAML_SCHEMA core
#endif

#include _file(YAML_SCHEMA)

// Overview
//
// The scanner produces all tokens of the language. White space is only reported if it matters:
//
// - In block context, the first token on a new line is preceded by a layout token that relates its
//   indentation to the innermost open block: `INDENT` if it is deeper, `NEWLINE` if it is the same.
//   Every block that ends there is closed by a zero-width `DEDENT` at the end of its last token (or at the
//   end of the file).
//   Indicators that continue a block (`NEXT_ITEM`, `NEXT_VALUE`) include the line break instead.
// - Blocks are opened by the token that determines their indentation: `-`, `?`, `:` or the header of
//   a block scalar.
// - In flow context, line breaks are skipped; the scanner only checks the indentation.

// Must be in the same order as `externals` in grammar.js.
typedef enum {
    END_OF_FILE,

    YAML_DIRECTIVE_BEGIN,
    YAML_VERSION,
    TAG_DIRECTIVE_BEGIN,
    TAG_HANDLE,
    TAG_PREFIX,
    DIRECTIVE_NAME,
    DIRECTIVE_PARAMETER,
    DOCUMENT_START,
    DOCUMENT_END,

    INDENT,
    NEWLINE,
    DEDENT,

    FIRST_ITEM,
    NEXT_ITEM,
    EXPLICIT_KEY,
    FIRST_VALUE,
    NEXT_VALUE,
    IMPLICIT_VALUE,

    LITERAL_BEGIN,
    FOLDED_BEGIN,
    BLOCK_SCALAR_CONTENT,

    FLOW_SEQUENCE_BEGIN,
    FLOW_SEQUENCE_END,
    FLOW_MAPPING_BEGIN,
    FLOW_MAPPING_END,
    FLOW_SEPARATOR,
    FLOW_KEY,
    FLOW_VALUE_SAME_LINE,
    FLOW_VALUE,

    DOUBLE_QUOTE_BEGIN,
    DOUBLE_QUOTE_CONTENT,
    DOUBLE_QUOTE_ESCAPE,
    DOUBLE_QUOTE_END,
    SINGLE_QUOTE_BEGIN,
    SINGLE_QUOTE_CONTENT,
    SINGLE_QUOTE_ESCAPE,
    SINGLE_QUOTE_END,

    PLAIN_NULL,
    PLAIN_BOOLEAN,
    PLAIN_INTEGER,
    PLAIN_FLOAT,
    PLAIN_TIMESTAMP,
    PLAIN_STRING,

    TAG,
    ANCHOR_BEGIN,
    ALIAS_BEGIN,
    ANCHOR_NAME,

    COMMENT,

    // not used in the grammar, so only valid during error recovery
    ERROR_RECOVERY,
} TokenType;

typedef enum {
    BLOCK_ROOT,
    BLOCK_MAPPING,
    BLOCK_SEQUENCE,
    BLOCK_SCALAR,
} BlockType;

typedef struct {
    // Content must be indented by more than this, items of the block are indented by exactly this.
    int32_t column;
    BlockType type;
} Block;

// All rows are relative to the end of the previous token. This avoids any limit on the number of lines
// and allows tokens to be reused after an edit further up.
typedef struct {
    // the column at the end of the previous token
    int32_t column;
    // the first token on the current row that can be (the start of) an implicit key
    int32_t key_column;
    bool has_key;
    bool key_after_tab;
    // the white space before an `INDENT` contains tabs
    bool indent_has_tab;
    // the previous token can be followed by an adjacent `:` in flow context, as in `{"a":1}`
    bool is_json_like;
    // the layout token was emitted in front of the line break, which hence must be skipped
    bool skip_newline;
    uint32_t flow_depth;
    // The open blocks. The first entry is always the root.
    Array(Block) blocks;

    // only used while scanning a token
    int32_t row;
    int32_t end_row;
    int32_t end_column;
    int32_t key_row;
    int32_t previous;
    int8_t schema_state;
    ResultSchema schema_result;
} Scanner;

// The white space in front of a token.
typedef struct {
    int32_t indent; // the number of leading spaces on the last line
    bool has_tab;   // the last line contains tabs
} Space;

// Characters

static inline bool is_blank(int32_t c) { return c == ' ' || c == '\t'; }

static inline bool is_newline(int32_t c) { return c == '\r' || c == '\n'; }

static inline bool is_digit(int32_t c) { return c >= '0' && c <= '9'; }

static inline bool is_hex_digit(int32_t c) {
    return is_digit(c) || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F');
}

static inline bool is_word_char(int32_t c) {
    return c == '-' || is_digit(c) || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z');
}

// nb-json
static inline bool is_quoted_char(int32_t c) { return c == '\t' || (c >= 0x20 && c <= 0x10ffff); }

// ns-char
static inline bool is_nonspace(int32_t c) {
    return (c >= 0x21 && c <= 0x7e) || c == 0x85 || (c >= 0xa0 && c <= 0xd7ff) || (c >= 0xe000 && c <= 0xfefe) ||
           (c >= 0xff00 && c <= 0xfffd) || (c >= 0x10000 && c <= 0x10ffff);
}

static inline bool is_flow_indicator(int32_t c) { return c == ',' || c == '[' || c == ']' || c == '{' || c == '}'; }

static inline bool is_indicator(int32_t c) {
    switch (c) {
        case '-':
        case '?':
        case ':':
        case ',':
        case '[':
        case ']':
        case '{':
        case '}':
        case '#':
        case '&':
        case '*':
        case '!':
        case '|':
        case '>':
        case '\'':
        case '"':
        case '%':
        case '@':
        case '`':
            return true;
        default:
            return false;
    }
}

// ns-anchor-char
static inline bool is_anchor_char(int32_t c) { return is_nonspace(c) && !is_flow_indicator(c); }

// ns-tag-char, except for escapes
static inline bool is_tag_char(int32_t c) {
    switch (c) {
        case '#':
        case ';':
        case '/':
        case '?':
        case ':':
        case '@':
        case '&':
        case '=':
        case '+':
        case '$':
        case '_':
        case '.':
        case '~':
        case '*':
        case '\'':
        case '(':
        case ')':
            return true;
        default:
            return is_word_char(c);
    }
}

// ns-uri-char, except for escapes
static inline bool is_uri_char(int32_t c) {
    return is_tag_char(c) || c == ',' || c == '!' || c == '[' || c == ']';
}

static inline bool at_space(TSLexer *lexer) {
    return is_blank(lexer->lookahead) || is_newline(lexer->lookahead) || lexer->eof(lexer);
}

// Lexing

static inline void advance(Scanner *scanner, TSLexer *lexer) {
    scanner->previous = lexer->lookahead;
    if (is_newline(lexer->lookahead)) {
        scanner->row++;
        scanner->column = 0;
    } else {
        scanner->column++;
    }
    lexer->advance(lexer, false);
}

static inline void mark_end(Scanner *scanner, TSLexer *lexer) {
    scanner->end_row = scanner->row;
    scanner->end_column = scanner->column;
    lexer->mark_end(lexer);
}

// Returns a token that ends at the last call of `mark_end`.
static bool finish(Scanner *scanner, TSLexer *lexer, TokenType token) {
    scanner->column = scanner->end_column;
    scanner->has_key = scanner->has_key && scanner->key_row == scanner->end_row;
    scanner->indent_has_tab = false;
    scanner->skip_newline = false;
    if (token != COMMENT) {
        scanner->is_json_like = false;
    }
    lexer->result_symbol = (TSSymbol)token;
    return true;
}

// Returns a token that ends at the current position.
static bool finish_here(Scanner *scanner, TSLexer *lexer, TokenType token) {
    mark_end(scanner, lexer);
    return finish(scanner, lexer, token);
}

static bool finish_json_like(Scanner *scanner, TSLexer *lexer, TokenType token) {
    finish_here(scanner, lexer, token);
    scanner->is_json_like = true;
    return true;
}

static void open_block(Scanner *scanner, BlockType type, int32_t column) {
    Block block = {column, type};
    array_push(&scanner->blocks, block);
}

static bool close_block(Scanner *scanner, TSLexer *lexer) {
    if (scanner->blocks.size == 1) {
        return false;
    }
    (void)array_pop(&scanner->blocks);
    return finish(scanner, lexer, DEDENT);
}

// Remembers that the current token starts at `column` if it can be (the start of) an implicit key.
static void start_key(Scanner *scanner, int32_t column, bool after_tab) {
    if (scanner->flow_depth == 0 && !(scanner->has_key && scanner->key_row == scanner->row)) {
        scanner->has_key = true;
        scanner->key_row = scanner->row;
        scanner->key_column = column;
        scanner->key_after_tab = after_tab;
    }
}

static inline bool can_start_document_marker(Scanner *scanner, TSLexer *lexer) {
    return scanner->column == 0 && (lexer->lookahead == '-' || lexer->lookahead == '.');
}

// Skips the rest of `---` or `...` after its first character.
static bool scan_document_marker(Scanner *scanner, TSLexer *lexer) {
    int32_t marker = scanner->previous;
    for (int i = 0; i < 2; i++) {
        if (lexer->lookahead != marker) {
            return false;
        }
        advance(scanner, lexer);
    }
    return at_space(lexer);
}

// Directives, tags and anchors

static bool scan_word(Scanner *scanner, TSLexer *lexer, const char *word) {
    for (; *word; word++) {
        if (lexer->lookahead != *word) {
            return false;
        }
        advance(scanner, lexer);
    }
    return at_space(lexer);
}

static bool scan_directive(Scanner *scanner, TSLexer *lexer) {
    advance(scanner, lexer);
    if (lexer->lookahead == 'Y' && scan_word(scanner, lexer, "YAML")) {
        return finish_here(scanner, lexer, YAML_DIRECTIVE_BEGIN);
    }
    if (lexer->lookahead == 'T' && scan_word(scanner, lexer, "TAG")) {
        return finish_here(scanner, lexer, TAG_DIRECTIVE_BEGIN);
    }
    while (is_nonspace(lexer->lookahead)) {
        advance(scanner, lexer);
    }
    return scanner->column > 1 && at_space(lexer) && finish_here(scanner, lexer, DIRECTIVE_NAME);
}

static bool scan_digits(Scanner *scanner, TSLexer *lexer) {
    if (!is_digit(lexer->lookahead)) {
        return false;
    }
    while (is_digit(lexer->lookahead)) {
        advance(scanner, lexer);
    }
    return true;
}

static bool scan_yaml_version(Scanner *scanner, TSLexer *lexer) {
    if (!scan_digits(scanner, lexer) || lexer->lookahead != '.') {
        return false;
    }
    advance(scanner, lexer);
    return scan_digits(scanner, lexer) && finish_here(scanner, lexer, YAML_VERSION);
}

// Skips the rest of a tag handle after the initial `!`. Returns false if this turned out to be the
// start of a suffix, as in `!foo`.
static bool scan_tag_handle(Scanner *scanner, TSLexer *lexer) {
    bool is_empty = true;
    while (is_word_char(lexer->lookahead)) {
        advance(scanner, lexer);
        is_empty = false;
    }
    if (lexer->lookahead == '!') {
        advance(scanner, lexer);
        return true;
    }
    return is_empty;
}

// Skips characters that satisfy `is_valid` and escapes (`%20`). The end is marked before every escape,
// so that an invalid one is not part of the token. Returns whether there was any character; `*valid`
// is set to false after an invalid escape.
static bool scan_uri(Scanner *scanner, TSLexer *lexer, bool (*is_valid)(int32_t), bool *valid) {
    bool is_empty = true;
    *valid = true;
    for (;;) {
        if (is_valid(lexer->lookahead)) {
            advance(scanner, lexer);
        } else if (lexer->lookahead == '%') {
            mark_end(scanner, lexer);
            advance(scanner, lexer);
            for (int i = 0; i < 2; i++) {
                if (!is_hex_digit(lexer->lookahead)) {
                    *valid = false;
                    return !is_empty;
                }
                advance(scanner, lexer);
            }
        } else {
            return !is_empty;
        }
        is_empty = false;
    }
}

static bool scan_tag_prefix(Scanner *scanner, TSLexer *lexer) {
    bool valid;
    if (lexer->lookahead == '!') {
        advance(scanner, lexer);
    } else if (!scan_uri(scanner, lexer, is_tag_char, &valid)) {
        return false;
    } else if (!valid) {
        return finish(scanner, lexer, TAG_PREFIX);
    }
    scan_uri(scanner, lexer, is_uri_char, &valid);
    return valid ? finish_here(scanner, lexer, TAG_PREFIX) : finish(scanner, lexer, TAG_PREFIX);
}

static bool scan_tag(Scanner *scanner, TSLexer *lexer) {
    bool valid;
    advance(scanner, lexer);
    if (at_space(lexer) || lexer->lookahead == ',' || lexer->lookahead == ']' || lexer->lookahead == '}') {
        return finish_here(scanner, lexer, TAG); // non-specific
    }
    if (lexer->lookahead == '<') {
        advance(scanner, lexer);
        if (!scan_uri(scanner, lexer, is_uri_char, &valid) || !valid || lexer->lookahead != '>') {
            return false;
        }
        advance(scanner, lexer);
        return finish_here(scanner, lexer, TAG);
    }
    bool has_handle = scan_tag_handle(scanner, lexer);
    if (!scan_uri(scanner, lexer, is_tag_char, &valid) && has_handle) {
        return false;
    }
    return valid ? finish_here(scanner, lexer, TAG) : finish(scanner, lexer, TAG);
}

static bool scan_anchor(Scanner *scanner, TSLexer *lexer, TokenType token) {
    advance(scanner, lexer);
    return is_anchor_char(lexer->lookahead) && finish_here(scanner, lexer, token);
}

// Scalars

static bool scan_escape(Scanner *scanner, TSLexer *lexer) {
    int digits = 0;
    advance(scanner, lexer);
    switch (lexer->lookahead) {
        case '\r':
        case '\n':
            // the line break is part of the content, which checks the indentation
            return finish_here(scanner, lexer, DOUBLE_QUOTE_ESCAPE);
        case '0':
        case 'a':
        case 'b':
        case 't':
        case '\t':
        case 'n':
        case 'v':
        case 'f':
        case 'r':
        case 'e':
        case ' ':
        case '"':
        case '/':
        case '\\':
        case 'N':
        case '_':
        case 'L':
        case 'P':
            break;
        case 'x':
            digits = 2;
            break;
        case 'u':
            digits = 4;
            break;
        case 'U':
            digits = 8;
            break;
        default:
            return false;
    }
    advance(scanner, lexer);
    for (; digits > 0; digits--) {
        if (!is_hex_digit(lexer->lookahead)) {
            return false;
        }
        advance(scanner, lexer);
    }
    return finish_here(scanner, lexer, DOUBLE_QUOTE_ESCAPE);
}

// Skips line breaks and the following white space. Returns the number of leading spaces on the last line.
static int32_t scan_line_breaks(Scanner *scanner, TSLexer *lexer) {
    int32_t indent = 0;
    while (is_newline(lexer->lookahead)) {
        advance(scanner, lexer);
        while (lexer->lookahead == ' ') {
            advance(scanner, lexer);
        }
        indent = scanner->column;
        while (is_blank(lexer->lookahead)) {
            advance(scanner, lexer);
        }
    }
    return indent;
}

static bool scan_quoted(Scanner *scanner, TSLexer *lexer, bool is_double) {
    int32_t quote = is_double ? '"' : '\'';
    if (lexer->lookahead == quote) {
        advance(scanner, lexer);
        if (!is_double && lexer->lookahead == quote) {
            advance(scanner, lexer);
            return finish_here(scanner, lexer, SINGLE_QUOTE_ESCAPE);
        }
        return finish_json_like(scanner, lexer, is_double ? DOUBLE_QUOTE_END : SINGLE_QUOTE_END);
    }
    if (is_double && lexer->lookahead == '\\') {
        return scan_escape(scanner, lexer);
    }

    while (lexer->lookahead != quote && !(is_double && lexer->lookahead == '\\')) {
        if (is_newline(lexer->lookahead)) {
            int32_t indent = scan_line_breaks(scanner, lexer);
            if (lexer->eof(lexer) || indent <= array_back(&scanner->blocks)->column) {
                return false;
            }
            if (can_start_document_marker(scanner, lexer)) {
                advance(scanner, lexer);
                if (scan_document_marker(scanner, lexer)) {
                    return false;
                }
            }
        } else if (is_quoted_char(lexer->lookahead) && !lexer->eof(lexer)) {
            advance(scanner, lexer);
        } else {
            return false;
        }
    }
    return finish_here(scanner, lexer, is_double ? DOUBLE_QUOTE_CONTENT : SINGLE_QUOTE_CONTENT);
}

static bool scan_block_scalar_header(Scanner *scanner, TSLexer *lexer, TokenType token) {
    int32_t parent = array_back(&scanner->blocks)->column;
    int32_t indent = 0;
    bool has_chomping = false;

    advance(scanner, lexer);
    for (int i = 0; i < 2; i++) {
        if (indent == 0 && lexer->lookahead >= '1' && lexer->lookahead <= '9') {
            indent = lexer->lookahead - '0';
            advance(scanner, lexer);
        } else if (!has_chomping && (lexer->lookahead == '+' || lexer->lookahead == '-')) {
            has_chomping = true;
            advance(scanner, lexer);
        }
    }
    if (!at_space(lexer)) {
        return false;
    }
    mark_end(scanner, lexer);

    int32_t column = parent;
    if (indent > 0) {
        column += indent - 1;
    } else {
        // detect the indentation from the first line that is not empty
        while (!is_newline(lexer->lookahead) && !lexer->eof(lexer)) {
            advance(scanner, lexer);
        }
        while (is_newline(lexer->lookahead)) {
            advance(scanner, lexer);
            while (lexer->lookahead == ' ') {
                advance(scanner, lexer);
            }
            if (scanner->column - 1 > column) {
                column = scanner->column - 1;
            }
        }
    }
    open_block(scanner, BLOCK_SCALAR, column);
    return finish(scanner, lexer, token);
}

// Scans everything up to the last character of the scalar that is not white space.
static bool scan_block_scalar_content(Scanner *scanner, TSLexer *lexer) {
    int32_t column = array_back(&scanner->blocks)->column;
    for (;;) {
        if (can_start_document_marker(scanner, lexer)) {
            advance(scanner, lexer);
            if (scan_document_marker(scanner, lexer)) {
                break;
            }
            mark_end(scanner, lexer);
        }
        while (is_nonspace(lexer->lookahead) || is_blank(lexer->lookahead)) {
            bool is_content = !is_blank(lexer->lookahead);
            advance(scanner, lexer);
            if (is_content) {
                mark_end(scanner, lexer);
            }
        }
        if (!is_newline(lexer->lookahead) || scan_line_breaks(scanner, lexer) <= column || lexer->eof(lexer)) {
            break;
        }
    }
    return finish(scanner, lexer, BLOCK_SCALAR_CONTENT);
}

static inline bool is_plain_char(Scanner *scanner, int32_t c) {
    return scanner->flow_depth > 0 ? is_anchor_char(c) : is_nonspace(c);
}

static inline void update_schema(Scanner *scanner) {
    scanner->schema_state = adv_sch_stt(scanner->schema_state, scanner->previous, &scanner->schema_result);
}

// Skips the rest of a line of a plain scalar. Returns whether the scalar can continue on the next line.
static bool scan_plain_line(Scanner *scanner, TSLexer *lexer) {
    for (;;) {
        int32_t c = lexer->lookahead;
        if (is_blank(c)) {
            advance(scanner, lexer);
            update_schema(scanner);
            continue;
        }
        if (!is_plain_char(scanner, c) || (c == '#' && !is_plain_char(scanner, scanner->previous))) {
            return is_newline(c);
        }
        advance(scanner, lexer);
        if (c == ':' && !is_plain_char(scanner, lexer->lookahead)) {
            return false; // a value indicator
        }
        mark_end(scanner, lexer);
        update_schema(scanner);
    }
}

static TokenType plain_token(ResultSchema result) {
    switch (result) {
        case RS_NULL:
            return PLAIN_NULL;
        case RS_BOOL:
            return PLAIN_BOOLEAN;
        case RS_INT:
            return PLAIN_INTEGER;
        case RS_FLOAT:
            return PLAIN_FLOAT;
#if HAS_TIMESTAMP
        case RS_TIMESTAMP:
            return PLAIN_TIMESTAMP;
#endif
        default:
            return PLAIN_STRING;
    }
}

// Scans a plain scalar that started with `first` at `column` in the current row. Up to three characters may
// already have been consumed to check for an indicator or a document marker.
static bool scan_plain(Scanner *scanner, TSLexer *lexer, int32_t first, int32_t column) {
    int32_t first_row = scanner->row;
    int32_t parent = array_back(&scanner->blocks)->column;

    if (scanner->column == column) {
        advance(scanner, lexer);
    }
    if (scanner->column == column + 1) {
        bool is_valid = first == '-' || first == '?' || first == ':' ? is_plain_char(scanner, lexer->lookahead)
                                                                     : is_nonspace(first) && !is_indicator(first);
        if (!is_valid) {
            return false;
        }
        scanner->schema_result = RS_STR;
        scanner->schema_state = adv_sch_stt(0, first, &scanner->schema_result);
    } else {
        // starts with `--` or `..`
        scanner->schema_result = RS_STR;
        scanner->schema_state = SCH_STT_FRZ;
    }
    mark_end(scanner, lexer);

    while (scan_plain_line(scanner, lexer)) {
        scan_line_breaks(scanner, lexer);
        if (lexer->eof(lexer) || scanner->column <= parent) {
            break;
        }
        if (can_start_document_marker(scanner, lexer)) {
            advance(scanner, lexer);
            if (scan_document_marker(scanner, lexer)) {
                break;
            }
            mark_end(scanner, lexer);
        }
    }
    return finish(scanner, lexer, scanner->end_row == first_row ? plain_token(scanner->schema_result) : PLAIN_STRING);
}

static bool scan_comment(Scanner *scanner, TSLexer *lexer) {
    while (!is_newline(lexer->lookahead) && !lexer->eof(lexer)) {
        advance(scanner, lexer);
    }
    return finish_here(scanner, lexer, COMMENT);
}

// Scans the content or the end of a block scalar on a new line.
static bool scan_block_scalar(Scanner *scanner, TSLexer *lexer, const bool *valid_symbols, Space space) {
    int32_t column = array_back(&scanner->blocks)->column;
    if (space.indent > column) {
        if (!valid_symbols[BLOCK_SCALAR_CONTENT]) {
            // only after a document marker ended the content of a top-level scalar
            return close_block(scanner, lexer);
        }
        if (can_start_document_marker(scanner, lexer)) {
            advance(scanner, lexer);
            if (scan_document_marker(scanner, lexer)) {
                return close_block(scanner, lexer);
            }
            mark_end(scanner, lexer);
        }
        return scan_block_scalar_content(scanner, lexer);
    }
    // less indented comments may be preceded by tabs
    return scanner->column <= column && (!space.has_tab || lexer->lookahead == '#') && close_block(scanner, lexer);
}

// Scans the first token on a new line in block context.
static bool scan_layout(Scanner *scanner, TSLexer *lexer, const bool *valid_symbols, Space space) {
    Block block = *array_back(&scanner->blocks);
    Block parent = scanner->blocks.size > 1 ? *array_get(&scanner->blocks, scanner->blocks.size - 2) : block;
    int32_t c = lexer->lookahead;
    int32_t column = scanner->column;
    bool is_same = space.indent == block.column && !space.has_tab;
    bool is_deeper = space.indent > block.column;
    // a sequence with the same indentation as the mapping it is a value of
    bool is_unindented = block.type == BLOCK_SEQUENCE && block.column == parent.column;

    // The end of a block. A sequence without indentation also ends before a key.
    if (valid_symbols[DEDENT] && !space.has_tab && column <= block.column) {
        bool is_end = is_unindented ? column < block.column || c != '-'
                                    : column <= parent.column || block.type == BLOCK_SCALAR;
        if (is_end) {
            return close_block(scanner, lexer);
        }
    }

    bool is_marker = can_start_document_marker(scanner, lexer);
    if (is_marker || (is_same && (c == '-' || c == ':'))) {
        // The following characters decide whether to return a `DEDENT`, which has to end in front of the line
        // break. Hence other layout tokens can only be moved after it if no block can end here.
        bool skip_newline = valid_symbols[DEDENT];
        if (!skip_newline) {
            mark_end(scanner, lexer);
        }
        advance(scanner, lexer);
        if (is_same && at_space(lexer)) {
            if (c == '-' && valid_symbols[NEXT_ITEM]) {
                if (block.type == BLOCK_MAPPING) {
                    open_block(scanner, BLOCK_SEQUENCE, column);
                }
                return finish_here(scanner, lexer, NEXT_ITEM);
            }
            if (c == ':' && valid_symbols[NEXT_VALUE]) {
                return finish_here(scanner, lexer, NEXT_VALUE);
            }
        }
        if (is_marker && scan_document_marker(scanner, lexer)) {
            if (valid_symbols[DEDENT]) {
                return close_block(scanner, lexer);
            }
            return finish_here(scanner, lexer, c == '-' ? DOCUMENT_START : DOCUMENT_END);
        }
        if (is_same && is_unindented && valid_symbols[DEDENT]) {
            return close_block(scanner, lexer); // a key that starts with a dash
        }
        if (!(is_same && valid_symbols[NEWLINE]) && !(is_deeper && valid_symbols[INDENT])) {
            return false;
        }
        finish(scanner, lexer, is_same ? NEWLINE : INDENT);
        scanner->skip_newline = skip_newline;
        return true;
    }

    if (c == '%' && column == 0 && valid_symbols[YAML_DIRECTIVE_BEGIN]) {
        return scan_directive(scanner, lexer);
    }
    if (is_same && valid_symbols[NEWLINE]) {
        return finish_here(scanner, lexer, NEWLINE);
    }
    if (is_deeper && valid_symbols[INDENT]) {
        finish_here(scanner, lexer, INDENT);
        scanner->indent_has_tab = space.has_tab;
        return true;
    }
    return false;
}

// Scans any other token.
static bool scan_token(Scanner *scanner, TSLexer *lexer, const bool *valid_symbols, Space space) {
    int32_t block_column = array_back(&scanner->blocks)->column;
    int32_t c = lexer->lookahead;
    int32_t column = scanner->column;
    bool is_flow = scanner->flow_depth > 0;
    bool after_tab = space.has_tab || scanner->indent_has_tab;

    if (scanner->row == 0) {
        if (valid_symbols[YAML_VERSION]) {
            return scan_yaml_version(scanner, lexer);
        }
        if (valid_symbols[TAG_HANDLE]) {
            if (c != '!') {
                return false;
            }
            advance(scanner, lexer);
            return scan_tag_handle(scanner, lexer) && finish_here(scanner, lexer, TAG_HANDLE);
        }
        if (valid_symbols[TAG_PREFIX]) {
            return scan_tag_prefix(scanner, lexer);
        }
        if (valid_symbols[DIRECTIVE_PARAMETER]) {
            while (is_nonspace(lexer->lookahead)) {
                advance(scanner, lexer);
            }
            return scanner->column > column && finish_here(scanner, lexer, DIRECTIVE_PARAMETER);
        }
    }

    switch (c) {
        case '%':
            return column == 0 && valid_symbols[YAML_DIRECTIVE_BEGIN] && scan_directive(scanner, lexer);
        case '!':
            start_key(scanner, column, after_tab);
            return valid_symbols[TAG] && scan_tag(scanner, lexer);
        case '&':
            start_key(scanner, column, after_tab);
            return valid_symbols[ANCHOR_BEGIN] && scan_anchor(scanner, lexer, ANCHOR_BEGIN);
        case '*':
            start_key(scanner, column, after_tab);
            return valid_symbols[ALIAS_BEGIN] && scan_anchor(scanner, lexer, ALIAS_BEGIN);
        case '|':
            return valid_symbols[LITERAL_BEGIN] && scan_block_scalar_header(scanner, lexer, LITERAL_BEGIN);
        case '>':
            return valid_symbols[FOLDED_BEGIN] && scan_block_scalar_header(scanner, lexer, FOLDED_BEGIN);

        case '"':
        case '\'': {
            TokenType token = c == '"' ? DOUBLE_QUOTE_BEGIN : SINGLE_QUOTE_BEGIN;
            if (!valid_symbols[token]) {
                return false;
            }
            start_key(scanner, column, after_tab);
            advance(scanner, lexer);
            return finish_here(scanner, lexer, token);
        }

        case '[':
        case '{': {
            TokenType token = c == '[' ? FLOW_SEQUENCE_BEGIN : FLOW_MAPPING_BEGIN;
            if (!valid_symbols[token]) {
                return false;
            }
            start_key(scanner, column, after_tab);
            scanner->flow_depth++;
            advance(scanner, lexer);
            return finish_here(scanner, lexer, token);
        }

        case ']':
        case '}': {
            TokenType token = c == ']' ? FLOW_SEQUENCE_END : FLOW_MAPPING_END;
            if (!valid_symbols[token] || !is_flow) {
                return false;
            }
            scanner->flow_depth--;
            advance(scanner, lexer);
            return finish_json_like(scanner, lexer, token);
        }

        case ',':
            advance(scanner, lexer);
            return valid_symbols[FLOW_SEPARATOR] && finish_here(scanner, lexer, FLOW_SEPARATOR);

        case '?':
            advance(scanner, lexer);
            if (!at_space(lexer)) {
                break;
            }
            if (is_flow) {
                return valid_symbols[FLOW_KEY] && finish_here(scanner, lexer, FLOW_KEY);
            }
            if (!valid_symbols[EXPLICIT_KEY]) {
                return false;
            }
            if (column != block_column) {
                if (after_tab) {
                    return false;
                }
                open_block(scanner, BLOCK_MAPPING, column);
            }
            return finish_here(scanner, lexer, EXPLICIT_KEY);

        case ':':
            advance(scanner, lexer);
            if (is_flow) {
                bool is_same_line = scanner->row == 0 && valid_symbols[FLOW_VALUE_SAME_LINE];
                if ((is_same_line || valid_symbols[FLOW_VALUE]) &&
                    (at_space(lexer) || scanner->is_json_like || lexer->lookahead == ',' || lexer->lookahead == ']' ||
                     lexer->lookahead == '}')) {
                    return finish_here(scanner, lexer, is_same_line ? FLOW_VALUE_SAME_LINE : FLOW_VALUE);
                }
                break;
            }
            if (!at_space(lexer)) {
                break;
            }
            if (valid_symbols[IMPLICIT_VALUE] && scanner->has_key && scanner->key_row == 0 && scanner->row == 0) {
                if (scanner->key_column != block_column) {
                    if (scanner->key_after_tab) {
                        return false;
                    }
                    open_block(scanner, BLOCK_MAPPING, scanner->key_column);
                }
                return finish_here(scanner, lexer, IMPLICIT_VALUE);
            }
            if (!valid_symbols[FIRST_VALUE]) {
                return false;
            }
            if (column != block_column) {
                if (after_tab) {
                    return false;
                }
                open_block(scanner, BLOCK_MAPPING, column);
            }
            return finish_here(scanner, lexer, FIRST_VALUE);

        case '-':
        case '.': {
            bool is_marker = column == 0;
            advance(scanner, lexer);
            if (c == '-' && !is_flow && at_space(lexer)) {
                if (!valid_symbols[FIRST_ITEM] || after_tab) {
                    return false;
                }
                open_block(scanner, BLOCK_SEQUENCE, column);
                return finish_here(scanner, lexer, FIRST_ITEM);
            }
            if (is_marker && scan_document_marker(scanner, lexer)) {
                return finish_here(scanner, lexer, c == '-' ? DOCUMENT_START : DOCUMENT_END);
            }
            break;
        }

        default:
            break;
    }

    if (!valid_symbols[PLAIN_STRING]) {
        return false;
    }
    start_key(scanner, column, after_tab);
    return scan_plain(scanner, lexer, c, column);
}

static bool scan(Scanner *scanner, TSLexer *lexer, const bool *valid_symbols) {
    const bool is_recovering = valid_symbols[ERROR_RECOVERY];
    const int32_t end_column = scanner->column;
    scanner->row = 0;
    scanner->key_row = 0;
    scanner->previous = 0;
    mark_end(scanner, lexer);

    if (!is_recovering) {
        if (valid_symbols[DOUBLE_QUOTE_END] || valid_symbols[SINGLE_QUOTE_END]) {
            return scan_quoted(scanner, lexer, valid_symbols[DOUBLE_QUOTE_END]);
        }
        if (valid_symbols[ANCHOR_NAME]) {
            while (is_anchor_char(lexer->lookahead)) {
                advance(scanner, lexer);
            }
            return finish_here(scanner, lexer, ANCHOR_NAME);
        }
    }

    Space space = {0, false};
    for (;; lexer->advance(lexer, true)) {
        if (lexer->lookahead == ' ') {
            space.indent += !space.has_tab;
            scanner->column++;
        } else if (lexer->lookahead == '\t') {
            space.has_tab = true;
            scanner->column++;
        } else if (is_newline(lexer->lookahead)) {
            space = (Space){0, false};
            scanner->row++;
            scanner->column = 0;
        } else {
            break;
        }
    }

    bool is_new_line = scanner->row > 0;
    bool is_block_scalar = array_back(&scanner->blocks)->type == BLOCK_SCALAR;

    if (lexer->eof(lexer)) {
        // the remaining blocks extend to the end of the file
        mark_end(scanner, lexer);
        if (valid_symbols[DEDENT]) {
            return close_block(scanner, lexer);
        }
        return valid_symbols[END_OF_FILE] && finish(scanner, lexer, END_OF_FILE);
    }
    // In a block scalar, only the header can be followed by a comment.
    if (lexer->lookahead == '#' &&
        (is_block_scalar ? !is_new_line : is_new_line || scanner->column == 0 || scanner->column > end_column)) {
        return scan_comment(scanner, lexer);
    }

    bool needs_layout = is_new_line && !scanner->skip_newline;
    if (is_recovering) {
        // Skip the rest of the line and close all flow collections to continue with the next line.
        if (!needs_layout) {
            return false;
        }
        scanner->flow_depth = 0;
    }
    if (needs_layout && scanner->flow_depth == 0) {
        if (is_block_scalar && !is_recovering) {
            return scan_block_scalar(scanner, lexer, valid_symbols, space);
        }
        return scan_layout(scanner, lexer, valid_symbols, space);
    }
    if (needs_layout) {
        // Flow collections must be indented, except for the closing bracket.
        int32_t column = array_back(&scanner->blocks)->column;
        bool is_closing = lexer->lookahead == ']' || lexer->lookahead == '}';
        if (space.indent <= column && !(is_closing && space.indent == column && !space.has_tab)) {
            return false;
        }
    }
    return scan_token(scanner, lexer, valid_symbols, space);
}

// Serialization
//
// Most blocks are indented by only a few columns more than their parent, so they fit into a single byte: two bits
// for the type and six bits for the difference. This allows about 1000 nested blocks.

#define HEADER_SIZE (1 + 3 * sizeof(int32_t))
#define MAX_BLOCK_SIZE (1 + sizeof(int32_t))
#define ABSOLUTE_COLUMN 0x3f

static unsigned serialize(Scanner *scanner, char *buffer) {
    unsigned size = 0;
    buffer[size++] = (char)(scanner->has_key | scanner->key_after_tab << 1 | scanner->indent_has_tab << 2 |
                            scanner->is_json_like << 3 | scanner->skip_newline << 4);
    memcpy(&buffer[size], &scanner->column, sizeof(int32_t));
    size += sizeof(int32_t);
    memcpy(&buffer[size], &scanner->key_column, sizeof(int32_t));
    size += sizeof(int32_t);
    memcpy(&buffer[size], &scanner->flow_depth, sizeof(uint32_t));
    size += sizeof(uint32_t);

    int32_t parent = array_get(&scanner->blocks, 0)->column;
    for (uint32_t i = 1; i < scanner->blocks.size; i++) {
        Block block = *array_get(&scanner->blocks, i);
        int32_t difference = block.column - parent;
        bool is_absolute = difference < 0 || difference >= ABSOLUTE_COLUMN;
        // anything nested deeper than the buffer allows is dropped
        if (size + (is_absolute ? MAX_BLOCK_SIZE : 1) > TREE_SITTER_SERIALIZATION_BUFFER_SIZE) {
            break;
        }
        buffer[size++] = (char)((is_absolute ? ABSOLUTE_COLUMN : difference) << 2 | block.type);
        if (is_absolute) {
            memcpy(&buffer[size], &block.column, sizeof(int32_t));
            size += sizeof(int32_t);
        }
        parent = block.column;
    }
    return size;
}

static void deserialize(Scanner *scanner, const char *buffer, unsigned length) {
    scanner->blocks.size = 0;
    open_block(scanner, BLOCK_ROOT, -1);

    unsigned size = 0;
    uint8_t flags = 0;
    scanner->column = 0;
    scanner->key_column = 0;
    scanner->flow_depth = 0;
    if (length >= HEADER_SIZE) {
        flags = (uint8_t)buffer[size++];
        memcpy(&scanner->column, &buffer[size], sizeof(int32_t));
        size += sizeof(int32_t);
        memcpy(&scanner->key_column, &buffer[size], sizeof(int32_t));
        size += sizeof(int32_t);
        memcpy(&scanner->flow_depth, &buffer[size], sizeof(uint32_t));
        size += sizeof(uint32_t);
    }
    scanner->has_key = flags & 1;
    scanner->key_after_tab = flags >> 1 & 1;
    scanner->indent_has_tab = flags >> 2 & 1;
    scanner->is_json_like = flags >> 3 & 1;
    scanner->skip_newline = flags >> 4 & 1;

    int32_t column = -1;
    while (size < length) {
        uint8_t entry = (uint8_t)buffer[size++];
        if (entry >> 2 == ABSOLUTE_COLUMN) {
            memcpy(&column, &buffer[size], sizeof(int32_t));
            size += sizeof(int32_t);
        } else {
            column += entry >> 2;
        }
        open_block(scanner, (BlockType)(entry & 3), column);
    }
}

void *tree_sitter_yaml_external_scanner_create(void) {
    Scanner *scanner = ts_calloc(1, sizeof(Scanner));
    deserialize(scanner, NULL, 0);
    return scanner;
}

void tree_sitter_yaml_external_scanner_destroy(void *payload) {
    Scanner *scanner = payload;
    array_delete(&scanner->blocks);
    ts_free(scanner);
}

unsigned tree_sitter_yaml_external_scanner_serialize(void *payload, char *buffer) {
    return serialize(payload, buffer);
}

void tree_sitter_yaml_external_scanner_deserialize(void *payload, const char *buffer, unsigned length) {
    deserialize(payload, buffer, length);
}

bool tree_sitter_yaml_external_scanner_scan(void *payload, TSLexer *lexer, const bool *valid_symbols) {
    return scan(payload, lexer, valid_symbols);
}
