/* ========================== jproto 框架卡 ==========================
 * 职责：只组拆串口协议和解释字段，不读写串口、不做 GUI、不管理任务。
 *
 *   来源（入口 6）                 关键链路（本模块）                       去向（出口 6）
 * ① aid + payload ──► at::encode_at_frame ─► 补校验和 ──► AT 字节流 ──► worker 发送
 * ② 串口混流 ──────► AtStreamDecoder::push ─► 找帧/拆行 ──► 文本行或 AtFrame
 * ③ payload + fmt ─► fmt::format_payload ─► 按类型解码 ──► 可读文本 ──► worker 显示
 * ④ HEX/文本输入 ──► send::parse_tx ──► 检查 HEX/补 CRLF ─► 发送字节 ──► worker 发送
 * ⑤ CIAS 字节流 ───► CiasDecoder::push ─► 拼 16 字节头/负载 ─► OTA 响应帧
 * ⑥ XModem 数据包 ─► parse_packet ─► 查互补号/CRC ─► 数据块 ──► worker 写文件
 *
 * [前置条件] 串口字节可任意分片；worker 自己管理串口、文件、超时和重试
 * 时序：读字节 → 增量拼接 → 校验 → 语义帧/文本行 → worker 消费
 * 文件职责：at.rs AT 与混流 | fmt.rs 字段格式 | send.rs 发送输入
 *           cias.rs US673 CIAS | xmodem.rs XModem 块与序号
 * ==================================================================== */

pub mod at;
pub mod cias;
pub mod fmt;
pub mod send;
pub mod xmodem;
