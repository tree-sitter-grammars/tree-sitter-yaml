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
    use std::fmt::Write as _;

    #[test]
    fn test_can_load_grammar() {
        let mut parser = tree_sitter::Parser::new();
        parser
            .set_language(&super::LANGUAGE.into())
            .expect("Error loading YAML parser");
    }

    #[test]
    fn test_document_exceeding_32768_lines() {
        let mut source = String::with_capacity(400_000);
        for idx in 0..33_000 {
            let _ = writeln!(source, "k{idx}: {idx}");
        }
        let mut parser = tree_sitter::Parser::new();
        parser
            .set_language(&super::LANGUAGE.into())
            .expect("Error loading YAML parser");
        let tree = parser.parse(&source, None).expect("parse returned None");
        assert!(
            !tree.root_node().has_error(),
            "expected >32768-line YAML document to parse without errors, got: {}",
            tree.root_node().kind()
        );
    }

    #[test]
    fn test_crlf_document_exceeding_16384_lines() {
        let mut source = String::with_capacity(220_000);
        for idx in 0..17_000 {
            let _ = write!(source, "k{idx}: {idx}\r\n");
        }
        let mut parser = tree_sitter::Parser::new();
        parser
            .set_language(&super::LANGUAGE.into())
            .expect("Error loading YAML parser");
        let tree = parser.parse(&source, None).expect("parse returned None");
        assert!(
            !tree.root_node().has_error(),
            "expected >16384-line CRLF YAML document to parse without errors"
        );
    }

    #[test]
    fn test_deeply_nested_indentation_does_not_overflow_serialize_buffer() {
        let mut source = String::with_capacity(600);
        for _ in 0..260 {
            source.push_str("- ");
        }
        source.push_str("x\n");
        let mut parser = tree_sitter::Parser::new();
        parser
            .set_language(&super::LANGUAGE.into())
            .expect("Error loading YAML parser");
        let tree = parser.parse(&source, None).expect("parse returned None");
        assert!(
            !tree.root_node().has_error(),
            "expected deeply nested sequence to parse cleanly without serialize overflow"
        );

        let mut very_deep = String::with_capacity(900);
        for _ in 0..400 {
            very_deep.push_str("- ");
        }
        very_deep.push_str("x\n");
        let _ = parser.parse(&very_deep, None).expect("parse returned None");
    }
}
