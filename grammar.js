/**
 * @file YAML grammar for tree-sitter
 * @author Ika <ikatyang@gmail.com>
 * @license MIT
 */

/// <reference types="tree-sitter-cli/dsl" />

/**
 * All tokens are produced by the external scanner, which also keeps track of the indentation; see the comment at
 * the top of `src/scanner.c`. In short: the first token on a new line in block context is preceded by `_indent` or
 * `_newline`, and every block is closed by `_dedent`.
 */
export default grammar({
  name: 'yaml',

  // Must be in the same order as `TokenType` in `src/scanner.c`.
  externals: $ => [
    $._end_of_file,

    $._yaml_directive_begin,
    $.yaml_version,
    $._tag_directive_begin,
    $.tag_handle,
    $.tag_prefix,
    $.directive_name,
    $.directive_parameter,
    $._document_start,
    $._document_end,

    $._indent,
    $._newline,
    $._dedent,

    $._first_item, // `-`, opens a sequence
    $._next_item, // line break and `-`
    $._explicit_key, // `?`, opens a mapping if necessary
    $._first_value, // `:` without a key, opens a mapping
    $._next_value, // line break and `:`
    $._implicit_value, // `:` after a key on the same line, opens a mapping if necessary

    $._literal_begin,
    $._folded_begin,
    $._block_scalar_content,

    $._flow_sequence_begin,
    $._flow_sequence_end,
    $._flow_mapping_begin,
    $._flow_mapping_end,
    $._flow_separator,
    $._flow_key,
    $._flow_value_same_line, // `:` on the same line as the end of the key
    $._flow_value, // `:` on a later line

    $._double_quote_begin,
    $._double_quote_content,
    $._double_quote_escape,
    $._double_quote_end,
    $._single_quote_begin,
    $._single_quote_content,
    $._single_quote_escape,
    $._single_quote_end,

    $.null_scalar,
    $.boolean_scalar,
    $.integer_scalar,
    $.float_scalar,
    $.timestamp_scalar,
    $.string_scalar,

    $.tag,
    $._anchor_begin,
    $._alias_begin,
    $._name,

    $.comment,

    $._error_recovery,
  ],

  extras: $ => [$.comment, $._noncharacter],

  inline: $ => [$._any_properties],

  conflicts: $ => [
    // `&anchor` at the end of a line can be followed by a tag on the next line
    [$._properties, $._multiline_properties],
  ],

  rules: {
    // Documents: unless the previous document ended with `...`, the next one has to start with `---`.

    stream: $ => seq(
      optional(choice(
        seq(choice(alias($._first_document, $.document), $._open_document), optional($._after_open)),
        seq(choice(alias($._first_document_closed, $.document), $._closed_document), optional($._after_closed)),
      )),
      $._end_of_file,
    ),

    _after_open: $ => choice(
      seq(alias($._explicit_document, $.document), optional($._after_open)),
      seq(
        choice(alias($._explicit_document_closed, $.document), alias($._empty_document_closed, $.document)),
        optional($._after_closed),
      ),
    ),

    _after_closed: $ => choice(
      seq(choice(alias($._bare_document, $.document), $._open_document), optional($._after_open)),
      seq(choice(alias($._bare_document_closed, $.document), $._closed_document), optional($._after_closed)),
    ),

    _open_document: $ => choice(
      alias($._explicit_document, $.document),
      alias($._directive_document, $.document),
    ),

    _closed_document: $ => choice(
      alias($._explicit_document_closed, $.document),
      alias($._directive_document_closed, $.document),
      alias($._empty_document_closed, $.document),
    ),

    _first_document: $ => $._node_or_compact,
    _bare_document: $ => $._indented_node,
    _explicit_document: $ => seq(alias($._document_start, '---'), optional($._node)),
    _directive_document: $ => seq(
      repeat1(choice($.yaml_directive, $.tag_directive, $.reserved_directive)),
      $._explicit_document,
    ),

    _first_document_closed: $ => prec(1, seq($._first_document, $._document_end_marker)),
    _bare_document_closed: $ => prec(1, seq($._bare_document, $._document_end_marker)),
    _explicit_document_closed: $ => prec(1, seq($._explicit_document, $._document_end_marker)),
    _directive_document_closed: $ => prec(1, seq($._directive_document, $._document_end_marker)),
    _empty_document_closed: $ => $._document_end_marker,
    _document_end_marker: $ => alias($._document_end, '...'),

    yaml_directive: $ => seq($._yaml_directive_begin, $.yaml_version),
    tag_directive: $ => seq($._tag_directive_begin, $.tag_handle, $.tag_prefix),
    reserved_directive: $ => seq($.directive_name, repeat($.directive_parameter)),

    // Nodes

    _node: $ => choice($._inline_node, $._indented_node),

    // starts on the current line
    _inline_node: $ => choice(
      alias($._block_collection_with_properties, $.block_node),
      alias($._block_scalar_node, $.block_node),
      $.flow_node,
      alias($._multiline_flow_node, $.flow_node),
    ),

    // starts on a following line
    _indented_node: $ => seq(
      $._indent,
      choice($._inline_node, alias($._block_collection, $.block_node)),
    ),

    // allows a compact collection, which starts on the same line as the indicator before it
    _node_or_compact: $ => choice($._node, alias($._block_collection, $.block_node)),

    // a sequence with the same indentation as the mapping it is a value of
    _unindented_sequence_node: $ => choice(
      alias($._unindented_sequence_only, $.block_node),
      alias($._unindented_sequence_with_properties, $.block_node),
      seq($._indent, alias($._unindented_sequence_with_properties, $.block_node)),
    ),
    _unindented_sequence_only: $ => alias($._unindented_sequence, $.block_sequence),
    _unindented_sequence_with_properties: $ => seq(
      $._any_properties,
      alias($._unindented_sequence, $.block_sequence),
    ),

    _block_collection: $ => choice($.block_mapping, $.block_sequence),
    _block_collection_with_properties: $ => seq($._any_properties, $._indent, $._block_collection),

    _block_scalar_node: $ => choice(
      $.block_scalar,
      seq($._any_properties, optional($._indent), $.block_scalar),
    ),

    // can be an implicit key
    flow_node: $ => choice(
      $.alias,
      $._properties,
      seq(optional($._properties), $._flow_content),
    ),

    // has a line break after or between the properties
    _multiline_flow_node: $ => choice(
      $._multiline_properties,
      seq($._properties, $._indent, $._flow_content),
      seq($._multiline_properties, optional($._indent), $._flow_content),
    ),

    _flow_content: $ => choice(
      $.flow_sequence,
      $.flow_mapping,
      $.double_quote_scalar,
      $.single_quote_scalar,
      $.plain_scalar,
    ),

    _any_properties: $ => choice($._properties, $._multiline_properties),
    _properties: $ => choice(
      seq($.anchor, optional($.tag)),
      seq($.tag, optional($.anchor)),
    ),
    _multiline_properties: $ => choice(
      seq($.anchor, $._indent, $.tag),
      seq($.tag, $._indent, $.anchor),
    ),

    anchor: $ => seq(alias($._anchor_begin, '&'), alias($._name, $.anchor_name)),
    alias: $ => seq(alias($._alias_begin, '*'), alias($._name, $.alias_name)),

    // Block collections

    block_sequence: $ => seq(
      $.block_sequence_item,
      repeat(alias($._next_sequence_item, $.block_sequence_item)),
      $._dedent,
    ),
    _unindented_sequence: $ => seq(
      repeat1(alias($._next_sequence_item, $.block_sequence_item)),
      $._dedent,
    ),

    block_sequence_item: $ => seq(alias($._first_item, '-'), optional($._node_or_compact)),
    _next_sequence_item: $ => seq(alias($._next_item, '-'), optional($._node_or_compact)),

    block_mapping: $ => seq(
      choice($._keyed_pair, alias($._keyless_pair, $.block_mapping_pair)),
      repeat(choice(
        seq($._newline, $._keyed_pair),
        alias($._next_keyless_pair, $.block_mapping_pair),
      )),
      $._dedent,
    ),

    _keyed_pair: $ => choice(
      $.block_mapping_pair,
      alias($._explicit_pair, $.block_mapping_pair),
    ),

    block_mapping_pair: $ => seq(
      field('key', $.flow_node),
      alias($._implicit_value, ':'),
      optional(field('value', choice($._node, $._unindented_sequence_node))),
    ),
    _explicit_pair: $ => prec.right(seq(
      alias($._explicit_key, '?'),
      optional(field('key', $._explicit_node)),
      optional($._next_keyless_pair),
    )),
    _keyless_pair: $ => seq(alias($._first_value, ':'), optional(field('value', $._explicit_node))),
    _next_keyless_pair: $ => seq(alias($._next_value, ':'), optional(field('value', $._explicit_node))),
    _explicit_node: $ => choice($._node_or_compact, $._unindented_sequence_node),

    // Flow collections

    flow_sequence: $ => seq(
      alias($._flow_sequence_begin, '['),
      optional(separated($, choice(
        $.flow_node,
        alias($._same_line_flow_pair, $.flow_pair),
        $._other_flow_pair,
      ))),
      alias($._flow_sequence_end, ']'),
    ),

    flow_mapping: $ => seq(
      alias($._flow_mapping_begin, '{'),
      optional(separated($, choice(
        $.flow_node,
        $.flow_pair,
        $._other_flow_pair,
      ))),
      alias($._flow_mapping_end, '}'),
    ),

    _other_flow_pair: $ => choice(
      alias($._explicit_flow_pair, $.flow_pair),
      alias($._keyless_flow_pair, $.flow_pair),
    ),

    flow_pair: $ => seq(
      field('key', $.flow_node),
      alias(choice($._flow_value_same_line, $._flow_value), ':'),
      optional(field('value', $.flow_node)),
    ),
    // in a sequence, an implicit key has to be on the same line as its value indicator
    _same_line_flow_pair: $ => seq(
      field('key', $.flow_node),
      alias($._flow_value_same_line, ':'),
      optional(field('value', $.flow_node)),
    ),
    _explicit_flow_pair: $ => seq(
      alias($._flow_key, '?'),
      optional(choice(
        field('key', $.flow_node),
        $._keyless_flow_pair,
        seq(field('key', $.flow_node), $._keyless_flow_pair),
      )),
    ),
    _keyless_flow_pair: $ => seq(
      alias(choice($._flow_value_same_line, $._flow_value), ':'),
      optional(field('value', $.flow_node)),
    ),

    // Scalars

    block_scalar: $ => seq(
      choice(alias($._literal_begin, '|'), alias($._folded_begin, '>')),
      optional($._block_scalar_content),
      $._dedent,
    ),

    double_quote_scalar: $ => seq(
      alias($._double_quote_begin, '"'),
      repeat(choice($._double_quote_content, alias($._double_quote_escape, $.escape_sequence))),
      alias($._double_quote_end, '"'),
    ),

    single_quote_scalar: $ => seq(
      alias($._single_quote_begin, '\''),
      repeat(choice($._single_quote_content, alias($._single_quote_escape, $.escape_sequence))),
      alias($._single_quote_end, '\''),
    ),

    plain_scalar: $ => choice(
      $.null_scalar,
      $.boolean_scalar,
      $.integer_scalar,
      $.float_scalar,
      $.timestamp_scalar,
      $.string_scalar,
    ),

    // Without any internal token, the generated lexer would accept the end of the file everywhere, and an error
    // would drop the rest of the file. This character is not allowed in YAML and never needs to be matched.
    _noncharacter: _ => /\uFFFF/,
  },
});

/**
 * One or more items with separators in between, and optionally at the end
 *
 * @param {GrammarSymbols<string>} $
 * @param {RuleOrLiteral} item
 *
 * @returns {SeqRule}
 */
function separated($, item) {
  const separator = alias($._flow_separator, ',');
  return seq(item, repeat(seq(separator, item)), optional(separator));
}
