use std::fmt::{Display, Formatter};

/// jcloud 的统一错误类型。
#[derive(Debug)]
pub enum JcloudError {
    InvalidInput(String),
    Protocol(String),
    Transport(String),
    NotConnected,
}

pub type Result<T> = std::result::Result<T, JcloudError>;

impl JcloudError {
    pub(crate) fn protocol(message: impl Into<String>) -> Self {
        Self::Protocol(message.into())
    }

    pub(crate) fn transport(message: impl Into<String>) -> Self {
        Self::Transport(message.into())
    }
}

impl Display for JcloudError {
    fn fmt(&self, formatter: &mut Formatter<'_>) -> std::fmt::Result {
        match self {
            Self::InvalidInput(message) => write!(formatter, "invalid input: {message}"),
            Self::Protocol(message) => write!(formatter, "protocol error: {message}"),
            Self::Transport(message) => write!(formatter, "transport error: {message}"),
            Self::NotConnected => write!(formatter, "WebSocket is not connected"),
        }
    }
}

impl std::error::Error for JcloudError {}

impl From<std::io::Error> for JcloudError {
    fn from(error: std::io::Error) -> Self {
        Self::Transport(error.to_string())
    }
}

impl From<serde_json::Error> for JcloudError {
    fn from(error: serde_json::Error) -> Self {
        Self::Protocol(error.to_string())
    }
}

impl From<tungstenite::Error> for JcloudError {
    fn from(error: tungstenite::Error) -> Self {
        Self::Transport(error.to_string())
    }
}
