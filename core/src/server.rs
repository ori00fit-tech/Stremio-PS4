//! The streaming server: Stremio's own program, on a computer of the user in the same
//! network. It fetches torrents and gives them to us as a film over HTTP. Without one the
//! console can fetch them itself, when the user wants that: src/torrent.
use std::net::Ipv4Addr;

use http::Request;
use serde::Serialize;
use stremio_core::runtime::Env;
use stremio_core::types::resource::{Stream, StreamSource};
use stremio_core::types::streams::ConvertedStreamSource;
use url::{form_urlencoded, Host, Url};

use crate::env::{self, Console};

#[derive(Serialize, Clone, Copy, Default, PartialEq, Debug)]
#[serde(rename_all = "lowercase")]
pub enum State {
    #[default]
    None,
    Checking,
    Ready,
    Failed,
}

#[derive(Serialize, Default)]
pub struct Server {
    pub address: Option<Url>,
    pub state: State,
    version: String,
    error: String,
    /// The console fetches torrents itself. A server goes first.
    #[serde(skip)]
    pub inside: bool,
}

/// The address of a torrent for the console's own engine: src/torrent/link.h reads it.
fn link(stream: &Stream) -> Result<String, &'static str> {
    let StreamSource::Torrent { info_hash, file_idx, announce, file_must_include } = &stream.source else {
        return Err("torrent, not understood");
    };
    if file_idx.is_none() && !file_must_include.is_empty() {
        return Err("torrent, names its file in a way that is not supported yet");
    }
    let hash: String = info_hash.iter().map(|b| format!("{b:02x}")).collect();
    let file = file_idx.map_or(-1, i64::from);
    let trackers = form_urlencoded::Serializer::new(String::new()).extend_pairs(announce.iter().map(|a| ("tr", a))).finish();
    Ok(format!("torrent:{hash}/{file}?{trackers}"))
}

/// What people type: "192.168.1.5" is enough. Without encryption only an address inside
/// the network at home is accepted.
fn parse_address(text: &str) -> Result<Url, &'static str> {
    const WRONG: &str = "This is not an address. Example: 192.168.1.5";
    let text = text.trim();
    let text = if text.contains("://") { text.to_owned() } else { format!("http://{text}") };
    let mut url: Url = text.parse().map_err(|_| WRONG)?;
    if !url.username().is_empty() || url.password().is_some() {
        return Err(WRONG);
    }
    // "192.168.1" would be 192.168.0.1.
    if matches!(url.host(), Some(Host::Ipv4(ip)) if !text.contains(&ip.to_string())) {
        return Err(WRONG);
    }
    match (url.scheme(), url.host()) {
        (_, Some(Host::Ipv4(Ipv4Addr::LOCALHOST | Ipv4Addr::UNSPECIFIED))) => {
            return Err("That is this console itself. Use the address of your computer")
        }
        ("http", Some(Host::Ipv4(ip))) if ip.is_private() || ip.is_link_local() => {}
        ("http", Some(_)) => return Err("Without https only the number of a computer at home works, like 192.168.1.5"),
        ("https", Some(_)) => {}
        _ => return Err(WRONG),
    }
    if url.port().is_none() && !text.trim_end_matches('/').ends_with(":80") && !text.trim_end_matches('/').ends_with(":443") {
        let port = if url.scheme() == "http" { 11470 } else { 12470 };
        url.set_port(Some(port)).map_err(|_| WRONG)?;
    }
    url.set_path("/");
    url.set_query(None);
    url.set_fragment(None);
    Ok(url)
}

impl Server {
    /// "" for none. The answer comes with `checked`.
    pub fn set(&mut self, text: &str) {
        *self = Server { inside: self.inside, ..Server::default() };
        if text.trim().is_empty() {
            return;
        }
        match parse_address(text) {
            Ok(url) => {
                self.address = Some(url);
                self.check();
            }
            Err(error) => {
                self.state = State::Failed;
                self.error = error.to_owned();
            }
        }
    }

    pub fn check(&mut self) {
        let Some(address) = self.address.clone().filter(|_| self.state != State::Checking) else { return };
        self.state = State::Checking;
        let request = Request::get(address.join("settings").expect("address").as_str()).body(()).expect("request");
        Console::exec_concurrent(async move {
            let answer = Console::fetch::<(), serde_json::Value>(request).await;
            let result = match answer {
                Ok(json) => json["values"]["serverVersion"]
                    .as_str()
                    .map(|version| version.chars().take(20).collect())
                    .ok_or_else(|| "There is something else at this address".to_owned()),
                Err(_) => Err("No answer. Is Stremio open on the computer, and allowed in its firewall?".to_owned()),
            };
            crate::server_checked(address, result);
        });
    }

    /// False when it was about another address.
    pub fn checked(&mut self, address: &Url, result: Result<String, String>) -> bool {
        if self.address.as_ref() != Some(address) {
            return false;
        }
        let (state, version, error) = match result {
            Ok(version) => (State::Ready, version, String::new()),
            Err(error) => (State::Failed, String::new(), error),
        };
        env::log(&format!("core: streaming server: {}", if state == State::Ready { &version } else { &error }));
        (self.state, self.version, self.error) = (state, version, error);
        true
    }

    /// Where the server has the film of a torrent.
    pub fn film(&self, stream: &Stream) -> Result<String, &'static str> {
        match (self.state, &self.address) {
            (State::Ready, Some(address)) if matches!(stream.source, StreamSource::Torrent { .. }) => {
                match stream.convert(Some(address)).map(|s| s.source) {
                    Ok(ConvertedStreamSource::Torrent { url, .. }) => Ok(url.into()),
                    _ => Err("torrent, not understood"),
                }
            }
            (State::None, _) if self.inside => link(stream),
            (State::None, _) => Err("torrent, turned off: see Torrents in Settings"),
            (State::Checking, _) => Err("torrent, asking your streaming server"),
            _ => Err("torrent, your streaming server does not answer"),
        }
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn torrents_inside() {
        let stream = |json: &str| serde_json::from_str::<Stream>(json).unwrap();
        let hash = "0123456789ABCDEF012345678901234567890123";
        let with = stream(&format!(r#"{{"infoHash":"{hash}","fileIdx":3,"sources":["tracker:udp://a.b:1/x?k=1&l","dht:{hash}"]}}"#));
        let mut server = Server::default();
        assert!(server.film(&with).is_err());
        server.inside = true;
        let small = hash.to_lowercase();
        assert_eq!(server.film(&with).unwrap(), format!("torrent:{small}/3?tr=tracker%3Audp%3A%2F%2Fa.b%3A1%2Fx%3Fk%3D1%26l&tr=dht%3A{hash}"));
        assert_eq!(server.film(&stream(&format!(r#"{{"infoHash":"{hash}"}}"#))).unwrap(), format!("torrent:{small}/-1?"));
        assert!(server.film(&stream(&format!(r#"{{"infoHash":"{hash}","fileMustInclude":["E01"]}}"#))).is_err());
        // A server goes first, also when it does not answer. Without one the choice still holds.
        server.set("x");
        assert!(server.film(&with).is_err());
        server.set("");
        assert!(server.film(&with).is_ok());
    }

    #[test]
    fn addresses_of_servers() {
        let ok = |text: &str| parse_address(text).unwrap().to_string();
        for text in ["192.168.1.5", " http://192.168.1.5/ ", "192.168.1.5:11470", "http://192.168.1.5:11470/#/x?y"] {
            assert_eq!(ok(text), "http://192.168.1.5:11470/", "{text}");
        }
        assert_eq!(ok("10.0.0.2:8080"), "http://10.0.0.2:8080/");
        assert_eq!(ok("https://films.example"), "https://films.example:12470/");
        assert_eq!(ok("https://films.example:443/"), "https://films.example/");
        for text in ["x", "8.8.8.8", "http://films.example", "127.0.0.1", "ftp://192.168.1.5", "http://a:b@192.168.1.5", "192.168.1", "two words"] {
            assert!(parse_address(text).is_err(), "{text}");
        }
    }
}
