use super::*;
use crate::audio::{at, playback, record, shared, ws};
use crate::events::EventBus;
use crate::serial::SerialController;
use crossbeam_channel::bounded;
use hound::{SampleFormat, WavReader, WavSpec, WavWriter};
use serde_json::{Value, json};
use std::fs;
use std::io::{Read, Write};
use std::net::{Ipv4Addr, TcpListener, TcpStream};
use std::path::{Path, PathBuf};
use std::sync::Arc;
use std::sync::atomic::Ordering;
use std::thread;
use std::time::Duration;

struct TestDir
{
    path: PathBuf,
}

impl TestDir
{
    fn new() -> Self
    {
        let root = std::env::current_dir().unwrap().join("target").join("audio-unit");
        let path = root.join(shared::random_hex());
        fs::create_dir_all(&path).unwrap();
        Self
        {
            path,
        }
    }

    fn path(&self) -> &Path
    {
        &self.path
    }
}

impl Drop for TestDir
{
    fn drop(&mut self)
    {
        let _ = fs::remove_dir_all(&self.path);
    }
}

fn test_shared(path: &Path) -> (Arc<shared::Shared>, EventBus, SerialController)
{
    let bus = EventBus::new();
    let serial = SerialController::new(bus.sender(), bus.dropped_counter());
    let shared = Arc::new(shared::Shared::new(
        path.to_path_buf(),
        serial.send_handle(),
        bus.sender(),
    ));
    (shared, bus, serial)
}

/// 建立真实音频控制器；path 为临时目录，返回控制器及保活的事件、串口对象。
fn test_controller(path: &Path) -> (AudioController, EventBus, SerialController)
{
    let bus = EventBus::new();
    let serial = SerialController::new(bus.sender(), bus.dropped_counter());
    let controller = AudioController::new(path.to_path_buf(), serial.send_handle(), bus.sender()).unwrap();
    (controller, bus, serial)
}

fn write_mono(path: &Path, rate: u32)
{
    let spec = WavSpec
    {
        channels: 1,
        sample_rate: rate,
        bits_per_sample: 16,
        sample_format: SampleFormat::Int,
    };
    let mut writer = WavWriter::create(path, spec).unwrap();
    for sample in [0_i16, 1000, -1000, 2000]
    {
        writer.write_sample(sample).unwrap();
    }
    writer.finalize().unwrap();
}

#[test]
fn at_frames_match_frozen_enable_and_disable_bytes()
{
    let enable = at::encode_at(at::AT_RECORD_ENABLE, &[1]);
    let disable = at::encode_at(at::AT_RECORD_ENABLE, &[0]);
    assert_eq!(enable, [0x41, 0x54, 0, 1, 0x0f, 0xee, 0, 1, 1, 0x95]);
    assert_eq!(disable, [0x41, 0x54, 0, 1, 0x0f, 0xee, 0, 1, 0, 0x94]);
}

#[test]
fn voice_payloads_match_fixed_big_endian_layout()
{
    let voice = VoiceParams::default();
    let default_payload = at::encode_voice_params(&voice, &CurveParams::Default).unwrap();
    assert_eq!(default_payload.len(), 22);
    assert_eq!(&default_payload[..4], &4.0_f32.to_be_bytes());
    assert_eq!(&default_payload[9..13], &120_900_i32.to_be_bytes());
    assert_eq!(&default_payload[13..17], &(-168_956_i32).to_be_bytes());
    assert_eq!(default_payload[21], 0);
    let log = CurveParams::Log
    {
        max_db: -1.0,
        min_db: -30.0,
        k: 3.0,
    };
    assert_eq!(at::encode_voice_params(&voice, &log).unwrap().len(), 34);
    let custom = CurveParams::Custom([
        -30.0, -16.94, -13.01, -10.61, -9.08, -7.81, -6.78, -5.90, -5.14, -4.48, -3.88,
    ]);
    let payload = at::encode_voice_params(&voice, &custom).unwrap();
    assert_eq!(payload.len(), 66);
    assert_eq!(&payload[22..26], &(-3000_i32).to_be_bytes());
    assert_eq!(&payload[62..66], &(-388_i32).to_be_bytes());
}

/// 曲线输入先量化再校验：-0.999 与 -1.00 同为 -100，-0.994 量化后仍超限。
#[test]
fn curve_db_input_quantizes_before_limit_check()
{
    let db = at::quantize_db(-0.999).unwrap(); // Python int(round(-99.9)) = -100。
    assert_eq!((db * 100.0).round() as i32, -100);
    let curve = CurveParams::Log
    {
        max_db: db,
        min_db: -30.0,
        k: 3.0,
    };
    assert!(at::validate_curve(&curve).is_ok());
    let payload = at::encode_voice_params(&VoiceParams::default(), &curve).unwrap();
    assert_eq!(&payload[22..26], &(-100_i32).to_be_bytes());
    let tie = at::quantize_db(-0.125).unwrap(); // 半数取偶：-12.5 取 -12。
    assert_eq!((tie * 100.0).round() as i32, -12);
    let over = at::quantize_db(-0.994).unwrap(); // 量化后 -99，超过 -100 上限。
    assert!(at::validate_curve(&CurveParams::Log
    {
        max_db: over,
        min_db: -30.0,
        k: 3.0,
    })
    .is_err());
}

#[test]
fn sensitivity_payload_and_disable_validation_match_protocol()
{
    assert_eq!(at::encode_sens(-0.1, -0.3), [0xff, 0xfd]);
    assert_eq!(at::encode_sens(3.0, 1.9), [0x1e, 0x13]);
    assert!(at::validate_sens(-10.0, 10.0).is_ok());
    assert!(at::validate_sens(-10.1, 0.0).is_err());
    assert_eq!(at::validate_disabled(&[0; 8]).unwrap(), ());
    assert_eq!(
        at::validate_disabled(&[0; 7]).unwrap_err().to_string(),
        "录音测试服务关闭失败"
    );
}

/// 录音 busy 时普通 AT 仍独立下发，且音色和查询不带旧命令。
#[test]
fn ordinary_at_bypasses_recording_busy_and_sends_only_required_commands()
{
    let directory = TestDir::new();
    let (controller, _bus, _serial) = test_controller(directory.path());
    let (sender, receiver) = bounded(8);
    *shared::lock(&controller.shared.test_at_sender) = Some(sender);
    controller.shared.action_running.store(true, Ordering::Release);
    *shared::lock(&controller.shared.current_action) = "enter".into();
    let results = vec![
        controller.apply_volume(60),
        controller.apply_voice(VoiceParams::default(), CurveParams::Default),
        controller.apply_sens(3.0, 1.9),
        controller.apply_voice(VoiceParams { mic: 5.0, aec: 6.0 }, CurveParams::Custom([-10.0; 11])),
        controller.apply_voice(VoiceParams { mic: 7.0, aec: 8.0 }, CurveParams::Default),
        controller.query_all(),
    ];
    assert!(results.into_iter().all(|result| result.is_ok()));
    let sent = receiver.try_iter().collect::<Vec<_>>(); // 模拟串口记录本次动作的真实命令和负载。
    assert_eq!(sent[3].1.len(), 66);
    assert_eq!(&sent[3].1[..4], &5.0f32.to_be_bytes());
    assert_eq!(&sent[3].1[4..8], &6.0f32.to_be_bytes());
    assert_eq!(sent[3].1[21], 2);
    assert_eq!(sent[4].1.len(), 22);
    assert_eq!(&sent[4].1[..4], &7.0f32.to_be_bytes());
    assert_eq!(&sent[4].1[4..8], &8.0f32.to_be_bytes());
    let commands = sent.into_iter().map(|(aid, _)| aid).collect::<Vec<_>>();
    assert_eq!(commands, [0x0402, 0x0204, 0x041e, 0x0204, 0x0204, 0x0401]);
    assert!(controller.shared.action_running.load(Ordering::Acquire));
    assert!(matches!(
        controller.start_recording(1),
        Err(AudioError::ActionBusy(_))
    ));
    controller.shared.action_running.store(false, Ordering::Release);
}

/// 失败动作先发布完成，再发布最终错误，避免 root 用完成文本覆盖错误。
#[test]
fn action_error_is_emitted_after_completion()
{
    let directory = TestDir::new();
    let (shared, bus, _serial) = test_shared(directory.path());
    run_one_action(&shared, Action::Enter(0));
    let events = bus.receiver().try_iter().collect::<Vec<_>>();
    assert_eq!(events.len(), 3);
    assert!(matches!(&events[0], UiEvent::Task(task) if task.finished == Some(false)));
    assert!(matches!(&events[1], UiEvent::Task(task) if task.finished == Some(true)));
    assert!(matches!(&events[2], UiEvent::Audio { action, payload }
        if action == "error" && payload["action"] == "enter"));
}

#[test]
fn endpoint_requires_exact_status_and_nonzero_address()
{
    let endpoint = at::parse_endpoint(&[0, 1, 192, 168, 1, 20, 0, 80]).unwrap();
    assert_eq!(endpoint.ip, Ipv4Addr::new(192, 168, 1, 20));
    assert_eq!(endpoint.port, 80);
    assert_eq!(endpoint.ws_url(), "ws://192.168.1.20:80/ws");
    assert!(
        at::parse_endpoint(&[0, 1])
            .unwrap_err()
            .to_string()
            .contains("长度错误")
    );
    assert!(at::parse_endpoint(&[1, 1, 192, 168, 1, 20, 0, 80]).is_err());
    assert!(at::parse_endpoint(&[0, 1, 0, 0, 0, 0, 0, 80]).is_err());
    assert!(at::parse_endpoint(&[0, 1, 192, 168, 1, 20, 0, 0]).is_err());
}

#[test]
fn configure_has_only_six_frozen_fields()
{
    let params = ws::configure_params(2);
    assert_eq!(params.as_object().unwrap().len(), 6);
    assert_eq!(params["channel_type"], "MRNN");
    assert_eq!(params["joytool_mode"], 2);
    assert!(params.get("volume").is_none());
}

#[test]
fn rpc_response_requires_request_id_and_command_match()
{
    let directory = TestDir::new();
    let (shared, _bus, _serial) = test_shared(directory.path());
    let (sender, receiver) = bounded(1);
    ws::register_rpc(&shared, "abc", "configure", sender);
    let mut response = json!
    ({
        "type": "response",
        "request_id": "abc",
        "command": "other",
        "ok": true,
        "state": "ok",
        "error": "",
    });
    ws::consume_text(&shared, &response.to_string());
    assert!(receiver.try_recv().is_err());
    response["command"] = json!("configure");
    ws::consume_text(&shared, &response.to_string());
    assert_eq!(receiver.recv().unwrap().unwrap()["command"], "configure");
}

#[test]
fn incomplete_rpc_response_does_not_wake_waiter()
{
    let directory = TestDir::new();
    let (shared, _bus, _serial) = test_shared(directory.path());
    let (sender, receiver) = bounded(1);
    ws::register_rpc(&shared, "abc", "configure", sender);
    ws::consume_text(
        &shared,
        r#"{"type":"response","request_id":"abc","command":"configure","ok":true}"#,
    );
    assert!(receiver.try_recv().is_err());
}

#[test]
fn pcm_queue_is_bounded_and_full_packet_marks_incomplete()
{
    let directory = TestDir::new();
    let (shared, _bus, _serial) = test_shared(directory.path());
    for _ in 0..=shared::PCM_CAPACITY
    {
        record::enqueue_pcm(&shared, vec![0_u8; 8]);
    }
    assert_eq!(shared.pcm.receiver.len(), shared::PCM_CAPACITY);
    assert_eq!(shared::lock(&shared.record.stats).incomplete_packets, 1);
    while shared.pcm.receiver.try_recv().is_ok()
    {}
}

#[test]
fn bare_2048_byte_pcm_writes_stereo_wav_and_metrics()
{
    let directory = TestDir::new();
    let (shared, _bus, _serial) = test_shared(directory.path());
    record::open_wav(&shared, 1).unwrap();
    let path = shared::lock(&shared.record.wav).as_ref().unwrap().path.clone();
    record::set_recording(&shared, true);
    record::start_pcm(&shared).unwrap();
    record::enqueue_pcm(&shared, vec![0_u8; 2048]);
    assert!(record::stop_pcm(&shared, true));
    record::close_wav(&shared, "停止");
    let stats = shared::lock(&shared.record.stats).clone();
    assert_eq!(stats.frames, 1);
    assert_eq!(stats.pcm_bytes, 1024);
    assert!(stats.is_complete());
    let reader = WavReader::open(path).unwrap();
    assert_eq!(reader.spec().channels, 2);
    assert_eq!(reader.spec().sample_rate, 16000);
    assert_eq!(reader.duration(), 256);
}

#[test]
fn http_serves_only_exact_wav_route_and_counts_bytes()
{
    let directory = TestDir::new();
    let source = directory.path().join("source.wav");
    write_mono(&source, 16000);
    let (shared, _bus, _serial) = test_shared(directory.path());
    playback::select_wav(&shared, &source).unwrap();
    let (port, route) = playback::start_http(&shared, Ipv4Addr::LOCALHOST).unwrap();
    let mut stream = TcpStream::connect((Ipv4Addr::LOCALHOST, port)).unwrap();
    write!(stream, "GET {route} HTTP/1.1\r\nHost: localhost\r\n\r\n").unwrap();
    let mut response = Vec::new();
    stream.read_to_end(&mut response).unwrap();
    let text = String::from_utf8_lossy(&response);
    assert!(text.starts_with("HTTP/1.1 200 OK"));
    assert!(text.contains("Content-Type: audio/wav"));
    assert!(text.contains("Cache-Control: no-store"));
    assert_eq!(
        shared.playback.http_bytes.load(Ordering::Relaxed),
        fs::metadata(&source).unwrap().len()
    );
    let mut missing = TcpStream::connect((Ipv4Addr::LOCALHOST, port)).unwrap();
    write!(missing, "GET {route}?x=1 HTTP/1.1\r\nHost: localhost\r\n\r\n").unwrap();
    let mut rejected = String::new();
    missing.read_to_string(&mut rejected).unwrap();
    assert!(rejected.starts_with("HTTP/1.1 404"));
    assert!(playback::stop_http(&shared));
}

#[test]
fn ordinary_at_responses_publish_typed_audio_events()
{
    let directory = TestDir::new();
    let (shared, bus, _serial) = test_shared(directory.path());
    at::on_at_frame(&shared, 0x8401, &[50]);
    at::on_at_frame(&shared, 0x8403, &[10, 50, 0]);
    at::on_at_frame(&shared, 0x8204, &[0]);
    at::on_at_frame(&shared, 0x841e, &[1]);
    let events = bus
        .receiver()
        .try_iter()
        .map(|event|
        {
            let UiEvent::Audio
            {
                action,
                payload,
            } = event
            else
            {
                panic!("expected audio event");
            };
            (action, payload)
        })
        .collect::<Vec<_>>();
    // 8403 仍走通用 AT 监视；不能把旧音色回包中的字节当作设备音量。
    assert_eq!(events.len(), 3);
    assert_eq!(events[0].0, "volume");
    assert_eq!(events[0].1["value"], 50);
    assert_eq!(events[1].1["curve_state"], "已下发");
    assert_eq!(events[2].1["state"], "下发失败");
}

#[test]
fn synthetic_at_frames_decode_into_typed_audio_events()
{
    let directory = TestDir::new();
    let (shared, bus, _serial) = test_shared(directory.path());
    // 用设备相同的组包函数造 8401 音量回包，再走一遍拆帧和事件分派。
    let volume = jproto::at::encode_at_frame(0x8401, &[50]).unwrap();
    let frame = jproto::at::decode_at_frame(&volume).unwrap();
    at::on_at_frame(&shared, frame.aid, &frame.payload);
    // 0204 回包只有状态字节，增益和曲线取下发快照。
    let voice = jproto::at::encode_at_frame(0x8204, &[0]).unwrap();
    let frame = jproto::at::decode_at_frame(&voice).unwrap();
    at::on_at_frame(&shared, frame.aid, &frame.payload);
    // 841E 回包状态 1 表示失败。
    let sens = jproto::at::encode_at_frame(0x841E, &[1]).unwrap();
    let frame = jproto::at::decode_at_frame(&sens).unwrap();
    at::on_at_frame(&shared, frame.aid, &frame.payload);
    let events = bus
        .receiver()
        .try_iter()
        .map(|event|
        {
            let UiEvent::Audio
            {
                action,
                payload,
            } = event
            else
            {
                panic!("expected audio event");
            };
            (action, payload)
        })
        .collect::<Vec<_>>();
    assert_eq!(events.len(), 3);
    assert_eq!(events[0].0, "volume");
    assert_eq!(events[0].1["value"], 50);
    assert_eq!(events[1].0, "voice_params");
    assert_eq!(events[1].1["mic"], 4.0);
    assert_eq!(events[1].1["aec"], 4.0);
    assert_eq!(events[1].1["curve"], "default");
    assert_eq!(events[1].1["curve_state"], "已下发");
    assert_eq!(events[2].0, "sens");
    assert_eq!(events[2].1["state"], "下发失败");
}

/// 接收三项关窗 RPC；listener 为本地服务，按实际到达顺序返回命令名。
fn spawn_cleanup_server(listener: TcpListener) -> thread::JoinHandle<Vec<String>>
{
    thread::spawn(move ||
    {
        let (stream, _) = listener.accept().unwrap();
        stream.set_read_timeout(Some(Duration::from_secs(30))).unwrap();
        let mut socket = tungstenite::accept(stream).unwrap();
        let mut commands = Vec::new();
        for _ in 0..3
        {
            let request = socket.read().unwrap().into_text().unwrap();
            let data: Value = serde_json::from_str(&request).unwrap();
            let command = data["command"].as_str().unwrap().to_string();
            let response = json!
            ({
                "type": "response",
                "request_id": data["request_id"].clone(),
                "command": command,
                "ok": true,
                "state": "stopped",
                "error": "",
            });
            socket
                .send(tungstenite::Message::Text(response.to_string().into()))
                .unwrap();
            commands.push(command);
        }
        let _ = socket.read();
        commands
    })
}

/// busy 关窗不提前关闭 WS，设备仍收到固定顺序的三个清理命令。
#[test]
fn busy_shutdown_preserves_orderly_ws_cleanup()
{
    let directory = TestDir::new();
    let (controller, _bus, _serial) = test_controller(directory.path());
    let listener = TcpListener::bind((Ipv4Addr::LOCALHOST, 0)).unwrap();
    let port = listener.local_addr().unwrap().port();
    let server = spawn_cleanup_server(listener);
    let endpoint = shared::Endpoint
    {
        ip: Ipv4Addr::LOCALHOST,
        port,
    };
    ws::connect(&controller.shared, endpoint).unwrap();
    controller.shared.action_running.store(true, Ordering::Release);
    controller.shutdown();
    let commands = server.join().unwrap();
    assert_eq!(commands, ["stop_playback", "stop_recording", "exit_recording"]);
    assert!(!ws::is_connected(&controller.shared));
}

fn spawn_rpc_server(listener: TcpListener) -> thread::JoinHandle<()>
{
    thread::spawn(move ||
    {
        let (stream, _) = listener.accept().unwrap();
        stream.set_read_timeout(Some(Duration::from_secs(2))).unwrap();
        let mut socket = tungstenite::accept(stream).unwrap();
        let request = socket.read().unwrap().into_text().unwrap();
        let data: Value = serde_json::from_str(&request).unwrap();
        assert!(!request.contains(": "));
        assert_eq!(data["command"], "configure");
        assert_eq!(data["params"]["joytool_mode"], 1);
        assert_eq!(data["request_id"].as_str().unwrap().len(), 32);
        let response = json!
        ({
            "type": "response",
            "request_id": data["request_id"].clone(),
            "command": "configure",
            "ok": true,
            "state": "configured",
            "error": "",
        });
        socket
            .send(tungstenite::Message::Text(response.to_string().into()))
            .unwrap();
    })
}

#[test]
fn websocket_rpc_roundtrip_uses_compact_json_and_matching_response()
{
    let directory = TestDir::new();
    let (shared, _bus, _serial) = test_shared(directory.path());
    let listener = TcpListener::bind((Ipv4Addr::LOCALHOST, 0)).unwrap();
    let port = listener.local_addr().unwrap().port();
    let server = spawn_rpc_server(listener);
    let endpoint = shared::Endpoint
    {
        ip: Ipv4Addr::LOCALHOST,
        port,
    };
    ws::connect(&shared, endpoint).unwrap();
    let response = ws::rpc_request(
        &shared,
        "configure",
        ws::configure_params(1),
        Duration::from_secs(2),
    )
    .unwrap();
    assert_eq!(response["state"], "configured");
    ws::close_ws(&shared, "连接关闭");
    server.join().unwrap();
}
