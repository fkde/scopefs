//! Localize diagnostics at the client boundary. The IPC protocol, JSON
//! output and exit codes remain independent of the caller's locale.
use std::collections::BTreeMap;

const EN: &str = include_str!("../../../i18n/messages.en.json");

pub fn message(text: &str) -> String {
    let locale = ["LC_ALL", "LC_MESSAGES", "LANG"]
        .iter()
        .filter_map(|key| std::env::var(key).ok())
        .find(|value| !value.is_empty())
        .unwrap_or_default();
    if locale.split(['_', '-', '.', '@']).next() == Some("en") {
        return english(text);
    }
    text.to_owned()
}

fn english(text: &str) -> String {
    let messages: BTreeMap<String, String> =
        serde_json::from_str(EN).expect("invalid embedded diagnostic catalog");
    if let Some(value) = messages.get(text) {
        return value.clone();
    }
    for (source, translation) in &messages {
        let Some((prefix, rest)) = source.split_once("{}") else {
            continue;
        };
        let Some(body) = text.strip_prefix(prefix) else {
            continue;
        };
        let Some((before, after)) = translation.split_once("{}") else {
            continue;
        };
        if let Some((middle, suffix)) = rest.split_once("{}") {
            if let (Some((a, b)), Some((separator, end))) = (
                body.strip_suffix(suffix).and_then(|s| s.split_once(middle)),
                after.split_once("{}"),
            ) {
                return format!("{before}{a}{separator}{b}{end}");
            }
        } else if let Some(value) = body.strip_suffix(rest) {
            return format!("{before}{value}{after}");
        }
    }
    text.to_owned()
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn diagnostics_preserve_arguments() {
        assert_eq!(english("Ungültiger Name"), "Invalid name");
        assert_eq!(english("profile_id fehlt"), "profile_id is missing");
        assert_eq!(
            english("Der Projektpfad ist über „/mnt/a %1“ und „/mnt/b{}“ erreichbar. Bitte die doppelte Einbindung prüfen."),
            "The project is accessible via both “/mnt/a %1” and “/mnt/b{}”. Check the duplicate mount."
        );
        assert_eq!(english("ENOENT"), "ENOENT");
    }
}
