/* ========================== Cloud 事件分派框架卡 ==========================
 * 职责：把 jcloud/下载/播放器事件变成状态转换、播放动作和 UiEvent。
 *
 * 来源（入口 4）           关键链路（本模块）                         去向（出口 4）
 * ① jcloud State/Session ─► handle_state/session ─► finish_connecting ─► 按钮状态
 * ② AiText/Server/TTS ───► handle_ai/server/tts ─► 去重/合成/普通播放 ─► 对话日志
 * ③ AUDIO_BOOK ─────────► handle_book ─► 下载/STOP/PANG ─────────────► 书状态事件
 * ④ Download/Player ─────► 等待起播/播放/暂停/失败 ───────────────► 声卡/finish
 *
 * [前置条件] Frame 只记原始帧；业务由 typed event 处理，避免一帧重复显示
 * 时序：Server 辅助事件 → AiText/Tts/Book 精确事件 → player/download 后续事件
 * 文件职责：dispatch.rs 只实现 CloudController 事件方法，不另存业务真值。
 * ======================================================================== */

use super::book::{self, BookRequest, BookStage, BookState, DownloadEvent};
use super::output::{emit_dialogue, emit_frame, emit_kind, emit_log, emit_status};
use super::{CloudController, LogLevel};
use crate::player::{PlayerEvent, TtsPlayStatus};
use jcloud::{save_config, AiTextSource, BookEvent, CloudEvent, ServerEvent, TtsEvent};
use serde_json::json;
use std::path::PathBuf;
use std::time::Instant;

impl CloudController {
    /// jcloud 统一入口；也可由离线测试或外部事件泵直接送入事件。
    pub fn handle_jcloud_event(&mut self, event: CloudEvent)
    {
        // 关闭后不再接受旧客户端或外部补发的事件。
        if self.shutdown
        {
            return;
        }
        match event
        {
            CloudEvent::Log { level, message } => emit_log(&self.events, level, message),
            CloudEvent::State { connected } => self.handle_state(connected),
            CloudEvent::Token { bot_id, .. } => self.handle_token(bot_id),
            CloudEvent::Session { ready } => self.handle_session(ready),
            CloudEvent::AiText { source, text } => self.handle_ai_text(source, &text),
            CloudEvent::Tts(event) => self.handle_tts(event),
            CloudEvent::Book(event) => self.handle_book(event),
            CloudEvent::Server(event) => self.handle_server(event),
            CloudEvent::Frame(frame) => emit_frame(&self.events, &frame),
        }
    }

    pub(crate) fn drain_download_events(&mut self)
    {
        while let Ok(event) = self.download_rx.try_recv()
        {
            self.handle_download(event);
        }
    }

    pub(crate) fn drain_player_events(&mut self)
    {
        while let Some(event) = self.player.poll_event()
        {
            self.handle_player(event);
        }
    }

    pub(crate) fn check_book_ping(&mut self)
    {
        // 未连接时不排队 PING；连接恢复后仍按原书状态继续。
        if !self.is_connected()
        {
            return;
        }
        let now = Instant::now();
        // 只有播放中的当前书到达一秒节拍才发送。
        if !self.book.as_ref().is_some_and(|book| book.is_ping_due(now))
        {
            return;
        }
        if let Some(book) = &mut self.book
        {
            book.note_ping(now);
        }
        if let Some(client) = &self.client
        {
            if let Err(error) = client.book_ping()
            {
                emit_log(&self.events, LogLevel::Warning, format!("book ping failed: {error}"));
            }
        }
    }

    pub(crate) fn cancel_book(&mut self, send_stop: bool)
    {
        let Some(book) = self.book.take() else {
            self.emit_book_state();
            return;
        };
        // 云端 STOP 明确 finish=false；disconnect/shutdown 只清理本地状态。
        if send_stop
        {
            self.send_book_stop(&book, false);
        }
        // 只停当前或待恢复书，不能误伤新书的前导 TTS。
        self.report_player(self.player.stop_book());
        self.emit_book_state();
    }

    fn handle_state(&mut self, connected: bool)
    {
        self.finish_connecting(connected);
        // 断开同时使会话就绪和在途回复失效。
        if !connected
        {
            self.chat_ready = false;
            self.reply_inflight = false;
        }
        let raw_connected = if connected { "True" } else { "False" };
        emit_log(&self.events, LogLevel::Info, format!("state: connected={raw_connected}"));
        if connected
        {
            emit_dialogue(&self.events, "sys", "JOYINSIDE 已连接");
            emit_status(&self.events, "🟢 已连接 JOYINSIDE, 等待会话就绪 ...", "busy");
        }
        else
        {
            emit_status(&self.events, "已断开", "idle");
        }
        self.emit_state();
    }

    /// 处理注册返回的 bot_id；只将可用 ID 交给界面，访问令牌不进入显示队列和配置文件。
    fn handle_token(&mut self, bot_id: String)
    {
        if !is_saveable_bot_id(&bot_id) // 异常注册结果只报告，不覆盖上一次有效值。
        {
            emit_log(&self.events, LogLevel::Warning, format!("botId 异常 ({bot_id:?}), 不保存"));
            return;
        }
        self.config.joyinside.bot_id = bot_id;
        let received = &self.config.joyinside.bot_id; // 本次会话仍可使用成功获取的 ID，即使文件暂时不能写。
        emit_kind(&self.events, "token", json!({"botId": received}));
        emit_dialogue(&self.events, "MON", &format!("获取 botId 成功: {received}"));
        if let Err(error) = save_config(&self.credentials_path, &self.config) // 区分本次会话获取成功与能否在下次启动时复用。
        {
            emit_log(&self.events, LogLevel::Warning, format!("botId 仅在本次会话可用，保存失败: {error}"));
        }
    }

    fn handle_session(&mut self, ready: bool)
    {
        self.chat_ready = ready;
        if ready
        {
            emit_status(&self.events, "🟢 会话就绪, 可以发文字了", "ok");
        }
        else
        {
            self.report_player(self.player.interrupt());
            emit_dialogue(&self.events, "sys", "-- 对话结束 --");
            emit_status(&self.events, "已连接, 会话已结束", "ok");
        }
        self.emit_state();
    }

    fn handle_ai_text(&mut self, source: AiTextSource, text: &str)
    {
        if let Some(text) = self.dedup.accept(source, text)
        {
            emit_dialogue(&self.events, "ai", text);
        }
    }

    fn handle_tts(&mut self, event: TtsEvent)
    {
        match event
        {
            TtsEvent::Audio { data } => self.handle_tts_audio(&data),
            TtsEvent::SentenceStart { .. } => self.reply_inflight = true,
            TtsEvent::Complete => self.handle_tts_complete(),
            TtsEvent::ConversationComplete => self.handle_conversation_complete(),
            // CALL_AGENT_INTERRUPTED 与 INTERRUPT 的不同文案由 ServerEvent 保留。
            TtsEvent::Interrupted => {}
        }
    }

    fn handle_tts_audio(&mut self, data: &[u8])
    {
        // 合成期间所有 BINARY 都写入当前条，绝不送入普通播放器。
        if self.synth.append_audio(data, Instant::now())
        {
            return;
        }
        self.report_player(self.player.feed(data));
    }

    fn handle_tts_complete(&mut self)
    {
        // 合成只由 TTS_COMPLETE 或 5 秒超时结束当前条。
        if self.synth.is_active()
        {
            self.finish_synth();
            return;
        }
        self.reply_inflight = false;
        let result = self.player.play();
        self.report_tts_play_result(result, true);
        self.start_book();
    }

    fn handle_conversation_complete(&mut self)
    {
        // COMPLETE 在合成中明确忽略，也不能触发等待前导 TTS 的书。
        if self.synth.is_active()
        {
            return;
        }
        self.reply_inflight = false;
        let result = self.player.play();
        self.report_tts_play_result(result, false);
    }

    /// 根据音频线程的真实结果显示播放、停止、无音频或失败。
    fn report_tts_play_result(&self, result: Result<TtsPlayStatus, String>, announce: bool)
    {
        match result
        {
            Ok(status) => self.report_tts_status(status, announce),
            Err(error) =>
            {
                emit_dialogue(&self.events, "sys", format!("TTS 播放失败: {error}"));
                emit_status(&self.events, "TTS 播放失败", "err");
            }
        }
    }

    fn report_tts_status(&self, status: TtsPlayStatus, announce: bool)
    {
        if announce
        {
            self.emit_tts_log(status);
        }
        if status == TtsPlayStatus::Playing
        {
            emit_status(&self.events, "AI 回复播放中 ...", "ok");
        }
        else
        {
            emit_status(&self.events, "🟢 会话就绪, 可以发文字了", "ok");
        }
    }

    fn emit_tts_log(&self, status: TtsPlayStatus)
    {
        let text = match status
        {
            TtsPlayStatus::Playing =>
            {
                format!("(TTS 音频播放中 ... {} KB)", self.player.buffered_kb())
            }
            TtsPlayStatus::Stopped if self.player.tts_was_playing() =>
            {
                "(本轮 TTS 播放已结束)".to_string()
            }
            TtsPlayStatus::Stopped => "(本轮 TTS 音频未播放)".to_string(),
            TtsPlayStatus::Empty => "(本轮无 TTS 音频, 跳过播放)".to_string(),
        };
        emit_dialogue(&self.events, "sys", text);
    }

    fn handle_server(&mut self, server: ServerEvent)
    {
        match (server.content_type.as_str(), server.event_type.as_str())
        {
            ("EVENT", "CFG_BOT_EVENT") => self.emit_learned_voice(&server),
            ("EVENT", "CALL_AGENT_START_EVENT") =>
            {
                emit_dialogue(&self.events, "sys", "AI 开始处理 ...");
            }
            ("EVENT", "CALL_AGENT_INTERRUPTED") =>
            {
                self.reply_inflight = false;
                emit_dialogue(&self.events, "sys", "-- AI 回复被打断 (服务端) --");
            }
            ("EVENT", "INTERRUPT") => self.handle_server_interrupt(),
            ("EVENT", "EMPTY_CONTENT") => emit_dialogue(&self.events, "sys", "(空回复, 无内容)"),
            ("EXCEPTION", _) => self.emit_server_exception(&server),
            ("AGENT", event_type) if !event_type.is_empty() =>
            {
                emit_dialogue(&self.events, "sys", format!("AGENT: {event_type}"));
            }
            _ => {}
        }
    }

    fn emit_learned_voice(&self, server: &ServerEvent)
    {
        let timbre = &server.content["eventData"]["timbre"];
        let voice_id = timbre["voiceId"].as_str().unwrap_or("");
        let voice_name = timbre["voiceName"].as_str().unwrap_or("");
        // 两个字段都非空才通知 UI 添加下拉项，去重由 UI 按 label 完成。
        if voice_id.is_empty() || voice_name.is_empty()
        {
            return;
        }
        emit_kind(&self.events, "voice", json!({
            "voiceId": voice_id,
            "voiceName": voice_name,
            "label": format!("{voice_name} ({voice_id})"),
        }));
    }

    fn handle_server_interrupt(&mut self)
    {
        // 只有确实存在等待中的回复才显示上轮打断。
        if self.reply_inflight
        {
            emit_dialogue(&self.events, "sys", "-- 打断上轮回复 --");
        }
        self.reply_inflight = false;
    }

    fn emit_server_exception(&self, server: &ServerEvent)
    {
        let code = server.code.map(|code| code.to_string()).unwrap_or_else(|| "None".into());
        emit_dialogue(
            &self.events,
            "sys",
            format!("服务端异常: code={code} {}", server.message),
        );
    }

    fn handle_book(&mut self, event: BookEvent)
    {
        match event
        {
            BookEvent::Play { book_id, chapter_id, audio_url, include_tts } =>
            {
                self.handle_book_play(BookRequest { book_id, chapter_id, audio_url, include_tts });
            }
            BookEvent::Stop =>
            {
                emit_dialogue(&self.events, "sys", "云端下发停止播书");
                self.stop_book();
            }
            BookEvent::Pang => {}
        }
    }

    fn handle_book_play(&mut self, request: BookRequest)
    {
        emit_dialogue(&self.events, "sys", format!(
            "云端下发播书: book={} chapter={} includeTTS={}",
            request.book_id, request.chapter_id, request.include_tts,
        ));
        self.cancel_book(false);
        self.next_book_id += 1;
        let start_now = !request.include_tts;
        self.book = Some(BookState::new(self.next_book_id, request, Instant::now()));
        self.emit_book_state();
        // includeTTS=false 立即下载；true 只由非合成 TTS_COMPLETE 启动。
        if start_now
        {
            self.start_book();
        }
    }

    fn start_book(&mut self)
    {
        let Some((id, request)) = self.claim_book_download() else {
            return;
        };
        emit_dialogue(&self.events, "sys", "开始播书: 上行 AUDIO_BOOK_PLAY, 下载章节音频 ...");
        if let Some(client) = self.client.as_ref().filter(|client| client.is_connected())
        {
            if let Err(error) = client.book_play(&request.book_id, &request.chapter_id)
            {
                emit_log(&self.events, LogLevel::Warning, format!("book play failed: {error}"));
            }
        }
        // 网络与文件写入全在独立线程，主线程只接收完成消息。
        if let Err(error) = book::spawn_download(id, request, self.download_tx.clone())
        {
            self.fail_current_book(format!("播书失败: {error}"));
            return;
        }
        self.emit_book_state();
    }

    fn claim_book_download(&mut self) -> Option<(u64, BookRequest)>
    {
        let book = self.book.as_mut()?;
        // 无 URL、已下载或已播放时不重复启动。
        if !book.start_download()
        {
            return None;
        }
        Some((book.id, book.request.clone()))
    }

    fn stop_book(&mut self)
    {
        self.cancel_book(true);
        emit_dialogue(&self.events, "sys", "有声书已停止");
    }

    fn handle_download(&mut self, mut event: DownloadEvent)
    {
        // 失效结果无需领取，事件 Drop 会删除晚到文件且绝不起播。
        if book::is_download_stale(self.book.as_ref(), event.book_id)
        {
            return;
        }
        match event.take_result()
        {
            Ok(path) => self.start_book_playback(path),
            Err(error) => self.fail_current_book(format!("播书失败: {error}")),
        }
    }

    fn start_book_playback(&mut self, path: PathBuf)
    {
        if let Some(book) = &mut self.book
        {
            book.prepare_playback(path.clone());
        }
        self.emit_book_state();
        if let Err(error) = self.player.play_book(&path)
        {
            book::remove_download(&path);
            self.fail_current_book(format!("播书失败: {error}"));
        }
    }

    fn handle_player(&mut self, event: PlayerEvent)
    {
        match event
        {
            PlayerEvent::Error(error) => emit_dialogue(&self.events, "sys", error),
            PlayerEvent::FileStarted(path) => self.handle_file_started(&path),
            PlayerEvent::FilePaused(path) => self.pause_book_file(&path),
            PlayerEvent::FileEnded(path) => self.finish_book_file(&path),
            PlayerEvent::FileFailed { path, error } => self.handle_file_failed(&path, error),
        }
    }

    fn handle_file_started(&mut self, path: &PathBuf)
    {
        let is_book = self.book.as_ref().is_some_and(|book| {
            book.stage == BookStage::WaitingPlayback && book.path.as_ref() == Some(path)
        });
        if is_book
        {
            if let Some(book) = &mut self.book
            {
                book.start_playing(Instant::now());
            }
            emit_dialogue(&self.events, "sys", "🎵 有声书开始或恢复播放");
            self.emit_book_state();
            return;
        }
        if self.synth.last_path() == Some(path.as_path())
        {
            emit_dialogue(&self.events, "sys", format!("试听: {}", path.display()));
        }
    }

    fn pause_book_file(&mut self, path: &PathBuf)
    {
        let Some(book) = &mut self.book else {
            return;
        };
        if book.path.as_ref() != Some(path) || book.stage != BookStage::Playing
        {
            return;
        }
        book.pause_playing();
        emit_dialogue(&self.events, "sys", "有声书暂停, 等待当前音频结束");
        self.emit_book_state();
    }

    fn handle_file_failed(&mut self, path: &PathBuf, error: String)
    {
        let is_book = self.book.as_ref().is_some_and(|book| book.path.as_ref() == Some(path));
        if is_book
        {
            self.fail_current_book(format!("播书失败: {error}"));
            return;
        }
        if self.synth.last_path() == Some(path.as_path())
        {
            emit_dialogue(&self.events, "sys", format!("试听失败: {error}"));
        }
    }

    fn fail_current_book(&mut self, error: String)
    {
        emit_log(&self.events, LogLevel::Error, error);
        if let Some(book) = self.book.take()
        {
            self.send_book_stop(&book, false);
        }
        self.emit_book_state();
    }

    fn finish_book_file(&mut self, path: &PathBuf)
    {
        // 等待起播或被顶替都不是自然播完，绝不能误报 finish=true。
        let is_current = self.book.as_ref().is_some_and(|book| {
            book.stage == BookStage::Playing && book.path.as_ref() == Some(path)
        });
        if !is_current
        {
            return;
        }
        let book = self.book.take().expect("current book checked");
        self.send_book_stop(&book, true);
        emit_dialogue(&self.events, "sys", "有声书播放结束");
        self.emit_book_state();
    }

    fn send_book_stop(&self, book: &BookState, finish: bool)
    {
        let Some(client) = self.client.as_ref().filter(|client| client.is_connected()) else {
            return;
        };
        let result = client.book_stop(&book.request.book_id, &book.request.chapter_id, 0, finish);
        if let Err(error) = result
        {
            emit_log(&self.events, LogLevel::Warning, format!("book stop failed: {error}"));
        }
    }

    fn emit_book_state(&self)
    {
        let (stage, request, path) = match &self.book
        {
            Some(book) => (
                book.stage.as_str(),
                Some(&book.request),
                book.path.as_ref().map(|path| path.display().to_string()),
            ),
            None => ("idle", None, None),
        };
        emit_kind(&self.events, "book", json!({
            "active": self.book.is_some(),
            "stage": stage,
            "bookId": request.map(|request| &request.book_id),
            "chapterId": request.map(|request| &request.chapter_id),
            "path": path,
        }));
    }
}

fn is_saveable_bot_id(bot_id: &str) -> bool
{
    bot_id.len() == 32 && bot_id.bytes().all(|byte| byte.is_ascii_digit() || (b'a'..=b'f').contains(&byte))
}

#[cfg(test)]
mod tests {
    include!("dispatch_tests.rs");
}