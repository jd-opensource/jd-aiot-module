use std::time::{SystemTime, UNIX_EPOCH};

use rand::RngCore;

pub(crate) fn timestamp_seconds() -> i64 {
    let elapsed = SystemTime::now().duration_since(UNIX_EPOCH);
    elapsed.map_or(0, |duration| duration.as_secs() as i64)
}

pub(crate) fn timestamp_ms() -> String {
    let elapsed = SystemTime::now().duration_since(UNIX_EPOCH);
    let millis = elapsed.map_or(0, |duration| duration.as_millis());
    millis.to_string()
}

pub(crate) fn random_hex(byte_count: usize) -> String {
    let mut bytes = vec![0_u8; byte_count];
    rand::thread_rng().fill_bytes(&mut bytes);
    hex::encode(bytes)
}

pub(crate) fn random_request_id() -> String {
    uuid::Uuid::new_v4().to_string()
}
