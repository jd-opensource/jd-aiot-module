/* ========================== WAV 播放与 HTTP 框架卡 ==========================
 * 职责：选择/转换 WAV，以随机单路径 HTTP 提供给设备，并处理播放 RPC。
 *
 *   来源（入口 4）             关键链路（本模块）                    去向（出口 3）
 * ① select_wav ─► jaudio::select_wav ─► 源文件/临时 16k 文件 ─► play_file
 * ② play ─► start_http ─► lan_ip_for ─► start_playback RPC ─► 设备
 * ③ HTTP GET ─► SingleFileMapping::resolve ─[精确路径]─► 64KiB 写块 ─► http_bytes
 * ④ stop/设备事件 ─► stop_http ─► 有界 join ─► 关闭监听/连接
 *
 * [前置条件] 播放中禁止换文件；源 WAV 永不删除；只支持 GET，不支持 Range/HEAD
 * 时序：选择文件 → 随机端口/路径 → 本机 LAN URL → RPC → completed/stopped → 关 HTTP
 * ==================================================================== */

use crate::audio::shared::{Endpoint, Shared, emit_audio, join_bounded, lock, random_hex};
use crate::audio::ws;
use crate::audio::{AudioError, AudioResult};
use jaudio::{
    SingleFileMapping, WAV_CACHE_CONTROL, WAV_CONTENT_TYPE, WavInfo, select_wav as select_audio_wav,
};
use serde_json::{Value, json};
use std::fs::File;
use std::io::{Read, Write};
use std::net::{Ipv4Addr, Shutdown, SocketAddr, TcpListener, TcpStream, UdpSocket};
use std::path::{Path, PathBuf};
use std::sync::Arc;
use std::sync::atomic::{AtomicBool, Ordering};
use std::thread::{self, JoinHandle};
use std::time::Duration;

const HTTP_JOIN_MS: u64 = 1_000;
const HTTP_POLL_MS: u64 = 20;
const HTTP_IO_TIMEOUT_MS: u64 = 2_000;
const HTTP_BLOCK_BYTES: usize = 64 * 1024;
const HTTP_HEADER_LIMIT: usize = 16 * 1024;
const PLAY_RPC_TIMEOUT_S: u64 = 10;
const STOP_RPC_TIMEOUT_S: u64 = 5;
const ROUTE_PROBE_PORT: u16 = 9;

pub(crate) struct HttpWorker
{
    stop: Arc<AtomicBool>,
    join: JoinHandle<()>,
}

struct HttpRequestLine
{
    method: String,
    target: String,
}

/// 选择并转换 WAV；shared/path 为播放状态和用户源文件，成功后替换旧临时文件。
pub(crate) fn select_wav(shared: &Shared, path: &Path) -> AudioResult
{
    if lock(&shared.playback.http).is_some()
    {
        return Err(AudioError::Message("播放中请先停止，再选择新的 WAV".into()));
    }
    let selected = select_audio_wav(path)?;
    let source = selected.source_path().to_path_buf();
    let info = wav_info_json(selected.info());
    *lock(&shared.playback.selected) = Some(selected);
    emit_audio(
        shared,
        "play_file",
        json!
        ({
            "path": source.to_string_lossy(),
            "info": info,
        }),
    );
    Ok(())
}

/// 把 WAV 信息转为 UI JSON；info 来自 jaudio，包含可选 converted_rate。
fn wav_info_json(info: &WavInfo) -> Value
{
    json!
    ({
        "channels": info.channels,
        "sample_width": info.sample_width,
        "sample_rate": info.sample_rate,
        "frames": info.frames,
        "seconds": info.seconds,
        "converted_rate": info.converted_rate,
    })
}

/// 启动设备播放；shared/loop_playback 为状态和循环标志，失败总关 HTTP。
pub(crate) fn play(shared: &Arc<Shared>, loop_playback: bool) -> AudioResult
{
    if lock(&shared.playback.http).is_some()
    {
        return Err(AudioError::Message("正在播放，请先停止".into()));
    }
    if lock(&shared.playback.selected).is_none()
    {
        return Err(AudioError::Message("请先选择 WAV".into()));
    }
    let endpoint = lock(&shared.control)
        .endpoint
        .ok_or_else(|| AudioError::Message("设备端点未知".into()))?;
    let result = start_playback(shared, endpoint, loop_playback);
    if result.is_err()
    {
        let _ = stop_http(shared);
    }
    result
}

/// 执行 HTTP 与 RPC 播放步骤；shared/endpoint/loop_playback 为完整请求。
fn start_playback(shared: &Arc<Shared>, endpoint: Endpoint, loop_playback: bool) -> AudioResult
{
    let (port, route) = start_http(shared, endpoint.ip)?;
    let lan_ip = lan_ip_for(endpoint.ip)?;
    let url = format!("http://{lan_ip}:{port}{route}");
    ws::rpc_request(
        shared,
        "start_playback",
        json!
        ({
            "url": url,
            "loop": loop_playback,
        }),
        Duration::from_secs(PLAY_RPC_TIMEOUT_S),
    )?;
    emit_audio(
        shared,
        "play",
        json!
        ({
            "active": true,
            "url": url,
            "loop": loop_playback,
        }),
    );
    Ok(())
}

/// 停止设备播放；shared 为 WS/HTTP 状态，RPC 成败都会关闭 HTTP。
pub(crate) fn stop_playback(shared: &Arc<Shared>) -> AudioResult
{
    let result = ws::rpc_request(
        shared,
        "stop_playback",
        json!({}),
        Duration::from_secs(STOP_RPC_TIMEOUT_S),
    );
    if result.is_ok()
    {
        emit_audio(shared, "play", json!({ "active": false }));
    }
    let _ = stop_http(shared);
    result.map(|_| ())
}

/// 启动单文件 HTTP；shared/device_ip 为文件和事件状态，返回随机端口和路径。
pub(crate) fn start_http(shared: &Arc<Shared>, device_ip: Ipv4Addr) -> AudioResult<(u16, String)>
{
    if !stop_http(shared)
    {
        return Err(AudioError::Message("HTTP 服务线程未退出，请稍后重试".into()));
    }
    let playback = selected_playback_path(shared)?;
    let route = format!("/{}.wav", random_hex());
    let mapping = SingleFileMapping::new(&route, playback)?;
    let listener = TcpListener::bind((Ipv4Addr::UNSPECIFIED, 0))
        .map_err(|error| AudioError::Message(format!("HTTP 监听失败: {error}")))?;
    let port = listener
        .local_addr()
        .map_err(|error| AudioError::Message(format!("读取 HTTP 端口失败: {error}")))?
        .port();
    spawn_http(shared, listener, mapping, port, device_ip)?;
    Ok((port, route))
}

/// 取出实际播放文件；shared 为选择状态，返回源文件或临时 16k 文件路径。
fn selected_playback_path(shared: &Shared) -> AudioResult<PathBuf>
{
    lock(&shared.playback.selected)
        .as_ref()
        .map(|selected| selected.playback_path().to_path_buf())
        .ok_or_else(|| AudioError::Message("请先选择 WAV".into()))
}

/// 启动 HTTP 线程；listener/mapping 为已绑定资源，port/device_ip 用于事件。
fn spawn_http(
    shared: &Arc<Shared>,
    listener: TcpListener,
    mapping: SingleFileMapping,
    port: u16,
    device_ip: Ipv4Addr,
) -> AudioResult
{
    listener
        .set_nonblocking(true)
        .map_err(|error| AudioError::Message(format!("设置 HTTP 非阻塞失败: {error}")))?;
    let stop = Arc::new(AtomicBool::new(false));
    let worker_shared = shared.clone();
    let worker_stop = stop.clone();
    let join = thread::Builder::new()
        .name("joytool-audio-http".into())
        .spawn(move || http_task(worker_shared, listener, mapping, worker_stop))
        .map_err(|error| AudioError::Message(format!("创建 HTTP 线程失败: {error}")))?;
    shared.playback.http_bytes.store(0, Ordering::Release);
    *lock(&shared.playback.http) = Some(HttpWorker
    {
        stop,
        join,
    });
    emit_audio(
        shared,
        "http",
        json!
        ({
            "text": format!("0.0.0.0:{port}"),
            "device_ip": device_ip.to_string(),
        }),
    );
    Ok(())
}

/// 停止当前 HTTP；shared 为服务状态，返回线程是否结束，可重复调用。
pub(crate) fn stop_http(shared: &Shared) -> bool
{
    let worker = lock(&shared.playback.http).take();
    let Some(worker) = worker
    else
    {
        return true;
    };
    worker.stop.store(true, Ordering::Release);
    let HttpWorker
    {
        stop,
        join,
    } = worker;
    match join_bounded(join, Duration::from_millis(HTTP_JOIN_MS))
    {
        Ok(()) => true,
        Err(join) =>
        {
            *lock(&shared.playback.http) = Some(HttpWorker
            {
                stop,
                join,
            });
            false
        }
    }
}

/// 接收并处理设备 HTTP 请求；shared/listener/mapping/stop 为完整服务资源。
fn http_task(shared: Arc<Shared>, listener: TcpListener, mapping: SingleFileMapping, stop: Arc<AtomicBool>)
{
    while !stop.load(Ordering::Acquire)
    {
        match listener.accept()
        {
            Ok((stream, _)) => serve_connection(&shared, stream, &mapping),
            Err(error) if error.kind() == std::io::ErrorKind::WouldBlock =>
            {
                thread::sleep(Duration::from_millis(HTTP_POLL_MS));
            }
            Err(_) => break,
        }
    }
}

/// 处理一个连接；shared/stream/mapping 为字节计数、Socket 和唯一文件映射。
fn serve_connection(shared: &Shared, mut stream: TcpStream, mapping: &SingleFileMapping)
{
    let timeout = Some(Duration::from_millis(HTTP_IO_TIMEOUT_MS));
    let _ = stream.set_read_timeout(timeout);
    let _ = stream.set_write_timeout(timeout);
    let request = read_request_line(&mut stream);
    let Some(request) = request
    else
    {
        return;
    };
    if request.method != "GET"
    {
        let _ = write_not_found(&mut stream);
        return;
    }
    match mapping.resolve(&request.target)
    {
        Some(path) => serve_wav(shared, stream, path, mapping.content_length()),
        None =>
        {
            let _ = write_not_found(&mut stream);
        }
    }
}

/// 读取 HTTP 首行；stream 为客户端，返回方法和原始请求目标，拒绝超大头。
fn read_request_line(stream: &mut TcpStream) -> Option<HttpRequestLine>
{
    let mut bytes = Vec::new();
    let mut block = [0_u8; 1024];
    while bytes.len() < HTTP_HEADER_LIMIT && !bytes.windows(4).any(|value| value == b"\r\n\r\n")
    {
        let count = stream.read(&mut block).ok()?;
        if count == 0
        {
            return None;
        }
        bytes.extend_from_slice(&block[..count]);
    }
    parse_request_line(&bytes)
}

/// 解析 HTTP 首行；bytes 为请求头，返回 GET/目标或其它方法。
fn parse_request_line(bytes: &[u8]) -> Option<HttpRequestLine>
{
    let text = std::str::from_utf8(bytes).ok()?;
    let line = text.lines().next()?;
    let mut parts = line.split_whitespace();
    let method = parts.next()?.to_string();
    let target = parts.next()?.to_string();
    Some(HttpRequestLine
    {
        method,
        target,
    })
}

/// 返回空 404；stream 为客户端，未命中方法或路径时不公开其它文件。
fn write_not_found(stream: &mut TcpStream) -> std::io::Result<()>
{
    stream.write_all(b"HTTP/1.1 404 Not Found\r\nContent-Length: 0\r\nConnection: close\r\n\r\n")
}

/// 分块发送 WAV；shared/stream/path/length 为计数、客户端、文件和长度。
fn serve_wav(shared: &Shared, mut stream: TcpStream, path: &Path, length: u64)
{
    let mut file = match File::open(path)
    {
        Ok(file) => file,
        Err(_) =>
        {
            let _ = write_not_found(&mut stream);
            return;
        }
    };
    if write_wav_headers(&mut stream, length).is_err()
    {
        return;
    }
    write_wav_blocks(shared, &mut stream, &mut file);
}

/// 写 WAV 响应头；stream/length 为客户端和实际文件大小，含三个必需头。
fn write_wav_headers(stream: &mut TcpStream, length: u64) -> std::io::Result<()>
{
    let headers = format!(
        "HTTP/1.1 200 OK\r\nContent-Type: {WAV_CONTENT_TYPE}\r\nContent-Length: {length}\r\n\
         Cache-Control: {WAV_CACHE_CONTROL}\r\nConnection: close\r\n\r\n"
    );
    stream.write_all(headers.as_bytes())
}

/// 按 64KiB 写 WAV；shared/stream/file 为计数、客户端和源文件，断连即结束。
fn write_wav_blocks(shared: &Shared, stream: &mut TcpStream, file: &mut File)
{
    let mut block = vec![0_u8; HTTP_BLOCK_BYTES];
    loop
    {
        let count = match file.read(&mut block)
        {
            Ok(0) | Err(_) => break,
            Ok(count) => count,
        };
        if stream.write_all(&block[..count]).is_err()
        {
            break;
        }
        shared
            .playback
            .http_bytes
            .fetch_add(count as u64, Ordering::Relaxed);
    }
    let _ = stream.shutdown(Shutdown::Both);
}

/// 探测设备路由对应的本机 IPv4；device_ip 来自 8FEE，不发送业务 UDP 数据。
fn lan_ip_for(device_ip: Ipv4Addr) -> AudioResult<Ipv4Addr>
{
    let probe = UdpSocket::bind((Ipv4Addr::UNSPECIFIED, 0))
        .map_err(|error| AudioError::Message(format!("创建局域网路由探测失败: {error}")))?;
    probe
        .connect(SocketAddr::from((device_ip, ROUTE_PROBE_PORT)))
        .map_err(|error| AudioError::Message(format!("局域网路由探测失败: {error}")))?;
    let address = probe
        .local_addr()
        .map_err(|error| AudioError::Message(format!("读取本机局域网地址失败: {error}")))?
        .ip();
    match address
    {
        std::net::IpAddr::V4(ip) if !ip.is_unspecified() && !ip.is_loopback() => Ok(ip),
        _ => Err(AudioError::Message("无法确定设备可访问的电脑局域网 IPv4".into())),
    }
}
