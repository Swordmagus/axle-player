pub(super) fn format_evidence(cause: Option<&str>, evidence: Option<i64>) -> String {
    match (cause.filter(|text| !text.is_empty()), evidence) {
        (Some(kind), Some(code)) if kind.eq_ignore_ascii_case("hresult") => {
            format!("HRESULT 0x{:08X}", code as u32)
        }
        (Some(kind), Some(code)) => format!("{kind} {code}"),
        (Some(kind), None) => kind.to_owned(),
        (None, Some(code)) => code.to_string(),
        (None, None) => String::new(),
    }
}

#[cfg(test)]
mod tests {
    use super::format_evidence;

    #[test]
    fn hresults_show_the_windows_code_for_either_integer_representation() {
        for value in [-2147467259, 2147500037] {
            assert_eq!(format_evidence(Some("hresult"), Some(value)), "HRESULT 0x80004005");
        }
        assert_eq!(format_evidence(Some("HRESULT"), Some(-2147024891)), "HRESULT 0x80070005");
    }

    #[test]
    fn other_evidence_preserves_its_domain_and_optional_value() {
        assert_eq!(format_evidence(Some("win32"), Some(5)), "win32 5");
        assert_eq!(format_evidence(Some("source unavailable"), None), "source unavailable");
        assert_eq!(format_evidence(Some(""), Some(0)), "0");
        assert_eq!(format_evidence(None, None), "");
    }
}
