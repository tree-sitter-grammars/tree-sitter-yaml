//! This crate provides YAML language support for the [tree-sitter] parsing library.
//!
//! Typically, you will use the [`LANGUAGE`] constant to add this language to a
//! tree-sitter [`Parser`], and then use the parser to parse some code:
//!
//! ```
//! let code = r#"
//! key: value
//! list:
//!     - item1
//!     - item2
//! "#;
//! let mut parser = tree_sitter::Parser::new();
//! let language = tree_sitter_yaml::LANGUAGE;
//! parser
//!     .set_language(&language.into())
//!     .expect("Error loading YAML parser");
//! let tree = parser.parse(code, None).unwrap();
//! assert!(!tree.root_node().has_error());
//! ```
//!
//! [`Parser`]: https://docs.rs/tree-sitter/0.25.4/tree_sitter/struct.Parser.html
//! [tree-sitter]: https://tree-sitter.github.io/

use tree_sitter_language::LanguageFn;

extern "C" {
    fn tree_sitter_yaml() -> *const ();
}

/// The tree-sitter [`LanguageFn`] for this grammar.
pub const LANGUAGE: LanguageFn = unsafe { LanguageFn::from_raw(tree_sitter_yaml) };

/// The content of the [`node-types.json`] file for this grammar.
///
/// [`node-types.json`]: https://tree-sitter.github.io/tree-sitter/using-parsers/6-static-node-types
pub const NODE_TYPES: &str = include_str!("../../src/node-types.json");

/// The highlight queries for this grammar.
pub const HIGHLIGHTS_QUERY: &str = include_str!("../../queries/highlights.scm");

#[cfg(test)]
mod tests {
    #[test]
    fn test_can_load_grammar() {
        let mut parser = tree_sitter::Parser::new();
        parser
            .set_language(&super::LANGUAGE.into())
            .expect("Error loading YAML parser");
    }

    fn parse(code: &str) -> tree_sitter::Tree {
        let mut parser = tree_sitter::Parser::new();
        parser
            .set_language(&super::LANGUAGE.into())
            .expect("Error loading YAML parser");
        parser.parse(code, None).unwrap()
    }

    #[test]
    fn test_many_lines() {
        for newline in ["\n", "\r\n"] {
            let code: String = (0..40_000).map(|i| format!("k{i}: {i}{newline}")).collect();
            assert!(!parse(&code).root_node().has_error());
        }
    }

    #[test]
    fn test_block_scalar_crlf() {
        let tree = parse("a: |\r\n    foo\r\n  # comment\r\nb: 1\r\n");
        assert!(tree.root_node().to_sexp().contains("(comment)"));
    }

    #[test]
    fn test_nul_is_not_end_of_file() {
        for code in ["a: 1\n\0b: 2\nc: 3\n", "a: \0x\nb: 2\n", "\0", "a: |\n  b\0c\n"] {
            let tree = parse(code);
            assert!(tree.root_node().has_error(), "{code:?}");
            assert_eq!(tree.root_node().end_byte(), code.len(), "{code:?}");
        }
        // open blocks must not be closed
        let tree = parse("x:\n  a: b\0c\n  d: 3\ny: 4\n");
        assert_eq!(tree.root_node().named_child_count(), 1);
    }

    #[test]
    fn test_long_lines() {
        // a comment right where a 16-bit column would overflow
        for length in 32_755..32_775 {
            let code = format!("a: \"{}\" # c\nb: 1\n", "x".repeat(length));
            assert!(!parse(&code).root_node().has_error());
        }
    }

    #[test]
    fn test_deep_nesting() {
        for depth in [250, 260, 400, 1000] {
            let sequences = "- ".repeat(depth) + "x\n";
            assert!(!parse(&sequences).root_node().has_error(), "{depth}");
        }
        let mappings: String = (0..400).map(|i| format!("{}k:\n", " ".repeat(i))).collect();
        assert!(!parse(&mappings).root_node().has_error());
        // blocks with a large indentation need more space
        let mappings: String = (0..200).map(|i| format!("{}k:\n", " ".repeat(100 * i))).collect();
        assert!(!parse(&mappings).root_node().has_error());

        // the scanner state must never exceed the serialization buffer
        for depth in [1010, 1011, 1012, 5000] {
            parse(&("- ".repeat(depth) + "x\n"));
        }
    }
}
