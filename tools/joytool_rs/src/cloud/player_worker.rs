/* ======================== AudioPlayer worker 框架卡 ========================
 * 职责：单线程执行声卡播放、文件顶替、书恢复和临时文件删除。
 * ① Command ─► dispatch ─► play_tts/request_preview/request_book ─► Player
 * ② Player EOF ─► reap_playback ─► 释放句柄 ─► FileEnded ─► 恢复待播书
 * ③ Interrupt/StopBook/Stop ─► replace_current ─[书且需恢复]─► pending_book
 * 出口：FileStarted/FilePaused/FileEnded/FileFailed/Error 与同步命令回复。
 * ========================================================================== */
use super::*;

struct Worker {
    output: Option<MixerDeviceSink>,
    playback: Option<Playback>,
    pending_book: Option<PathBuf>,
    pending_since: Option<std::time::Instant>,
    pending_resume: bool,
    events: Sender<PlayerEvent>,
    shared: Arc<SharedTts>,
    active_stream: Arc<Mutex<Option<Arc<StreamControl>>>>,
}

impl Worker {
    /// 处理播放命令；receiver 是界面命令接收端，关闭后释放文件和声卡。
    fn run(mut self, receiver: Receiver<Command>)
    {
        loop
        {
            self.reap_playback();
            self.check_pending_timeout();
            // 只在播放中或等待恢复有声书时查结束状态和超时；完全空闲时等命令。
            let command = if self.playback.is_some() || self.pending_book.is_some()
            {
                match receiver.recv_timeout(AUDIO_POLL_INTERVAL)
                {
                    Ok(command) => command,
                    Err(RecvTimeoutError::Timeout) => continue,
                    Err(RecvTimeoutError::Disconnected) => break,
                }
            }
            else
            {
                self.output.take();
                match receiver.recv()
                {
                    Ok(command) => command,
                    Err(_) => break,
                }
            };
            // 关闭时先清理本轮临时文件，不再创建音频设备。
            if let Command::Shutdown(session) = command
            {
                self.retire_tts(session);
                break;
            }
            // 短 TTS 等到明确播放，长 TTS 达到流播门槛即可打开声卡。
            let needs_output = match &command
            {
                Command::Feed(session) => should_start_tts(session.collected(), session.has_started(), false),
                Command::Play { session, .. } => should_start_tts(session.collected(), session.has_started(), true),
                Command::PlayFile(_) | Command::PlayBook(_) => true,
                _ => false,
            };
            // 当前命令会起播且尚未打开声卡；已有播放共用当前输出。
            if needs_output && self.output.is_none()
            {
                self.output = open_output(&self.events);
            }
            self.dispatch(command);
        }
        drop(receiver);
        self.close();
    }

    fn dispatch(&mut self, command: Command)
    {
        match command
        {
            Command::Begin(session) => self.retire_tts(session),
            Command::Feed(session) => self.feed_tts(session),
            Command::Play { session, reply } =>
            {
                let _ = reply.send(self.play_tts(session));
            }
            Command::PlayFile(path) => self.request_preview(path),
            Command::PlayBook(path) => self.request_book(path),
            Command::Interrupt(reply) =>
            {
                let _ = reply.send(self.interrupt_playback());
            }
            Command::StopBook(reply) =>
            {
                let _ = reply.send(self.stop_book());
            }
            Command::Stop(reply) =>
            {
                let _ = reply.send(self.stop_all());
            }
            Command::Shutdown(session) => self.retire_tts(session),
        }
    }

    fn feed_tts(&mut self, session: Arc<TtsSession>)
    {
        if self.output.is_some() && should_start_tts(session.collected(), session.has_started(), false)
        {
            if let Err(error) = self.start_tts(session)
            {
                self.report_error(format!("播放 TTS 失败: {error}"));
            }
        }
    }

    /// 返回本轮已确定的结果，已播过但当前不在播时绝不重启。
    fn play_tts(&mut self, session: Arc<TtsSession>) -> Result<TtsPlayStatus, String>
    {
        self.reap_playback();
        if self.is_current_tts(&session)
        {
            return Ok(TtsPlayStatus::Playing);
        }
        if session.collected() == 0
        {
            return Ok(TtsPlayStatus::Empty);
        }
        if session.has_started()
        {
            return Ok(TtsPlayStatus::Stopped);
        }
        let started = self.start_tts(session)?;
        Ok(if started { TtsPlayStatus::Playing } else { TtsPlayStatus::Stopped })
    }

    fn is_current_tts(&self, session: &Arc<TtsSession>) -> bool
    {
        self.playback.as_ref().is_some_and(|playback| {
            playback.kind == PlaybackKind::Tts && playback.path == session.path
        })
    }

    fn request_preview(&mut self, path: PathBuf)
    {
        if !self.ensure_output(&path, false)
        {
            return;
        }
        let file = match self.open_file(&path, false)
        {
            Some(file) => file,
            None => return,
        };
        let cleanup = self.replace_current(true);
        self.report_cleanup(cleanup);
        match self.connect_player(file)
        {
            Ok(player) => self.install_file(player, path, PlaybackKind::Preview),
            Err(error) => self.fail_file(path, false, format!("播放音频文件失败: {error}")),
        }
        self.start_pending_book();
    }

    fn request_book(&mut self, path: PathBuf)
    {
        if self.playback.as_ref().is_some_and(|playback| playback.kind == PlaybackKind::Book)
        {
            let cleanup = self.replace_current(false);
            self.report_cleanup(cleanup);
        }
        if let Some(old) = self.pending_book.take()
        {
            self.report_cleanup(delete_temporary(&old));
        }
        if self.playback.is_some()
        {
            self.pending_book = Some(path);
            self.pending_since = Some(std::time::Instant::now());
            self.pending_resume = false;
            return;
        }
        self.start_book(path);
    }

    fn start_book(&mut self, path: PathBuf)
    {
        if !self.ensure_output(&path, true)
        {
            return;
        }
        let file = match self.open_file(&path, true)
        {
            Some(file) => file,
            None => return,
        };
        match self.connect_player(file)
        {
            Ok(player) => self.install_file(player, path, PlaybackKind::Book),
            Err(error) => self.fail_file(path, true, format!("播放有声书失败: {error}")),
        }
    }

    fn start_pending_book(&mut self)
    {
        if self.playback.is_some()
        {
            return;
        }
        if let Some(path) = self.pending_book.take()
        {
            self.pending_since = None;
            self.start_book(path);
        }
    }

    /// 首次起播最多等 15 秒，顶替恢复最多等 60 秒，超时仍继续起播。
    fn check_pending_timeout(&mut self)
    {
        let Some(since) = self.pending_since else {
            return;
        };
        let timeout = if self.pending_resume { 60 } else { 15 };
        if since.elapsed().as_secs() < timeout {
            return;
        }
        let Some(path) = self.pending_book.take() else {
            self.pending_since = None;
            return;
        };
        self.pending_since = None;
        let cleanup = self.replace_current(false);
        self.report_cleanup(cleanup);
        self.start_book(path);
    }

    fn ensure_output(&mut self, path: &Path, temporary: bool) -> bool
    {
        if self.output.is_some()
        {
            return true;
        }
        self.fail_file(path.to_path_buf(), temporary, "音频输出不可用".to_string());
        false
    }

    fn open_file(&mut self, path: &Path, temporary: bool) -> Option<File>
    {
        match File::open(path)
        {
            Ok(file) => Some(file),
            Err(error) =>
            {
                self.fail_file(
                    path.to_path_buf(),
                    temporary,
                    format!("打开音频文件失败 {}: {error}", path.display()),
                );
                None
            }
        }
    }

    fn install_file(&mut self, player: Player, path: PathBuf, kind: PlaybackKind)
    {
        self.playback = Some(Playback { player, path: path.clone(), kind, stream: None });
        self.publish(PlayerEvent::FileStarted(path));
    }

    fn fail_file(&mut self, path: PathBuf, temporary: bool, error: String)
    {
        if temporary
        {
            self.report_cleanup(delete_temporary(&path));
        }
        self.publish(PlayerEvent::FileFailed { path, error });
    }

    fn start_tts(&mut self, session: Arc<TtsSession>) -> Result<bool, String>
    {
        if self.output.is_none()
        {
            return Err("音频输出不可用".to_string());
        }
        let reader = GrowingFile::open(&session)
            .map_err(|error| format!("读取 TTS 临时文件失败: {error}"))?;
        let cleanup = self.replace_current(true);
        self.report_cleanup(cleanup);
        *self.active_stream.lock().unwrap() = Some(session.control.clone());
        match self.connect_player(reader)
        {
            Ok(player) => Ok(self.install_tts_playback(session, player)),
            Err(error) =>
            {
                self.clear_active_stream();
                self.start_pending_book();
                if session.control.is_stopped()
                {
                    Ok(false)
                }
                else
                {
                    Err(error)
                }
            }
        }
    }

    fn install_tts_playback(&mut self, session: Arc<TtsSession>, player: Player) -> bool
    {
        if session.control.is_stopped()
        {
            player.stop();
            drop(player);
            self.clear_active_stream();
            self.start_pending_book();
            return false;
        }
        session.mark_started();
        self.shared.mark_played(&session.path);
        self.playback = Some(Playback {
            player,
            path: session.path.clone(),
            kind: PlaybackKind::Tts,
            stream: Some(session.control.clone()),
        });
        true
    }

    fn connect_player<R>(&self, reader: R) -> Result<Player, String>
    where
        R: Read + Seek + Send + Sync + 'static,
    {
        let output = self.output.as_ref().ok_or_else(|| "音频输出不可用".to_string())?;
        rodio::play(output.mixer(), reader).map_err(|error| error.to_string())
    }

    fn reap_playback(&mut self)
    {
        let ended = self.playback.as_ref().is_some_and(|playback| playback.player.empty());
        if !ended
        {
            return;
        }
        let playback = self.playback.take().unwrap();
        let path = playback.path.clone();
        let kind = playback.kind;
        if let Some(stream) = &playback.stream
        {
            stream.finish();
        }
        drop(playback);
        self.clear_active_stream();
        if kind != PlaybackKind::Preview
        {
            self.report_cleanup(delete_temporary(&path));
        }
        if kind != PlaybackKind::Tts
        {
            self.publish(PlayerEvent::FileEnded(path));
        }
        self.start_pending_book();
    }

    /// 先停并释放 Player，再删除临时文件；暂停书只改待恢复记录。
    fn replace_current(&mut self, pause_book: bool) -> Result<(), String>
    {
        let Some(playback) = self.playback.take() else {
            self.clear_active_stream();
            return Ok(());
        };
        if let Some(stream) = &playback.stream
        {
            stream.stop();
        }
        playback.player.stop();
        let path = playback.path.clone();
        let kind = playback.kind;
        drop(playback);
        self.clear_active_stream();
        if kind == PlaybackKind::Book && pause_book
        {
            let previous = self.pending_book.replace(path.clone());
            self.pending_since = Some(std::time::Instant::now());
            self.pending_resume = true;
            self.publish(PlayerEvent::FilePaused(path));
            if let Some(previous) = previous
            {
                return delete_temporary(&previous);
            }
            return Ok(());
        }
        if kind == PlaybackKind::Preview
        {
            return Ok(());
        }
        delete_temporary(&path)
    }

    fn interrupt_playback(&mut self) -> Result<(), String>
    {
        let current = self.replace_current(false);
        let pending = self.pending_book.take().map(|path| delete_temporary(&path));
        self.pending_since = None;
        current.and(pending.unwrap_or(Ok(())))
    }

    fn stop_book(&mut self) -> Result<(), String>
    {
        let mut current = Ok(());
        if self.playback.as_ref().is_some_and(|playback| playback.kind == PlaybackKind::Book)
        {
            current = self.replace_current(false);
        }
        let pending = self.pending_book.take().map(|path| delete_temporary(&path));
        self.pending_since = None;
        current.and(pending.unwrap_or(Ok(())))
    }

    fn stop_all(&mut self) -> Result<(), String>
    {
        let current = self.replace_current(false);
        let pending = self.pending_book.take().map(|path| delete_temporary(&path));
        self.pending_since = None;
        current.and(pending.unwrap_or(Ok(())))
    }

    fn retire_tts(&mut self, session: Option<Arc<TtsSession>>)
    {
        let Some(session) = session else {
            return;
        };
        let active = self.playback.as_ref().is_some_and(|playback| playback.path == session.path);
        if !active
        {
            self.report_cleanup(delete_temporary(&session.path));
        }
    }

    fn clear_active_stream(&self)
    {
        *self.active_stream.lock().unwrap() = None;
    }

    /// 将 event 交给云控制器并唤醒 UI；断开云服务后的本地试听不需要周期轮询。
    fn publish(&self, event: PlayerEvent)
    {
        if self.events.send(event).is_ok() // 接收端仍在时才唤醒窗口。
        {
            crate::events::notify();
        }
    }

    fn report_error(&self, message: String)
    {
        self.publish(PlayerEvent::Error(message));
    }

    fn report_cleanup(&self, result: Result<(), String>)
    {
        if let Err(error) = result
        {
            self.report_error(error);
        }
    }

    fn close(&mut self)
    {
        let cleanup = self.stop_all();
        self.report_cleanup(cleanup);
        self.output.take();
    }
}

pub(super) fn run_audio_thread(
    receiver: Receiver<Command>,
    events: Sender<PlayerEvent>,
    shared: Arc<SharedTts>,
    active_stream: Arc<Mutex<Option<Arc<StreamControl>>>>,
)
{
    let worker = Worker {
        output: None, // 只有真正播放时才占用声卡。
        playback: None,
        pending_book: None,
        pending_since: None,
        pending_resume: false,
        events,
        shared,
        active_stream,
    };
    worker.run(receiver);
}

fn open_output(events: &Sender<PlayerEvent>) -> Option<MixerDeviceSink>
{
    match DeviceSinkBuilder::open_default_sink()
    {
        Ok(output) => Some(output),
        Err(error) =>
        {
            let _ = events.send(PlayerEvent::Error(format!("TTS 播放不可用: {error}")));
            None
        }
    }
}

pub(super) fn create_temp_file() -> io::Result<(PathBuf, File)>
{
    for _ in 0..TEMP_FILE_ATTEMPTS
    {
        let id = NEXT_TEMP_ID.fetch_add(1, Ordering::Relaxed);
        let name = format!("joyinside_tts_{}_{}.mp3", std::process::id(), id);
        let path = std::env::temp_dir().join(name);
        match OpenOptions::new().write(true).create_new(true).open(&path)
        {
            Ok(file) => return Ok((path, file)),
            Err(error) if error.kind() == io::ErrorKind::AlreadyExists => {}
            Err(error) => return Err(error),
        }
    }
    Err(io::Error::new(io::ErrorKind::AlreadyExists, "无法分配 TTS 临时文件名"))
}

/// 删除临时文件，句柄尚未释放时最多尝试五次并返回最后错误。
fn delete_temporary(path: &Path) -> Result<(), String>
{
    remove_with_retries(path, TEMP_REMOVE_ATTEMPTS, |path: &Path| std::fs::remove_file(path))
        .map_err(|error| format!("删除临时文件失败 {}: {error}", path.display()))
}

fn remove_with_retries(
    path: &Path,
    attempts: usize,
    mut remove: impl FnMut(&Path) -> io::Result<()>,
) -> io::Result<()>
{
    for attempt in 0..attempts
    {
        match remove(path)
        {
            Ok(()) => return Ok(()),
            Err(error) if error.kind() == io::ErrorKind::NotFound => return Ok(()),
            Err(error) if attempt + 1 == attempts => return Err(error),
            Err(_) => thread::sleep(TEMP_REMOVE_RETRY_INTERVAL),
        }
    }
    Ok(())
}

#[cfg(test)]
mod tests {
    use super::*;

    fn worker() -> (Worker, Receiver<PlayerEvent>)
    {
        let (events, receiver) = mpsc::channel();
        (Worker {
            output: None,
            playback: None,
            pending_book: None,
            pending_since: None,
            pending_resume: false,
            events,
            shared: Arc::new(SharedTts::default()),
            active_stream: Arc::new(Mutex::new(None)),
        }, receiver)
    }

    #[test]
    fn threshold_and_short_fallback_match_python()
    {
        assert!(!should_start_tts(TTS_START_THRESHOLD - 1, false, false));
        assert!(should_start_tts(TTS_START_THRESHOLD, false, false));
        assert!(!should_start_tts(0, false, true));
        assert!(should_start_tts(1, false, true));
        assert!(!should_start_tts(TTS_START_THRESHOLD, true, false));
        assert!(!should_start_tts(100, true, true));
    }

    #[test]
    fn begin_resets_buffer_and_current_round_played_flag()
    {
        let shared = SharedTts::default();
        shared.add_bytes(2047);
        let path = PathBuf::from("round-a.mp3");
        shared.begin(&path);
        shared.mark_played(&path);
        assert!(shared.was_playing());
        let next = PathBuf::from("round-b.mp3");
        shared.begin(&next);
        assert_eq!(shared.buffered_kb(), 0);
        assert!(!shared.was_playing());
        shared.mark_played(&path);
        assert!(!shared.was_playing());
        shared.mark_played(&next);
        assert!(shared.was_playing());
    }

    #[test]
    fn growing_reader_waits_only_at_unfinished_written_end()
    {
        let control = StreamControl::default();
        assert!(is_waiting_for_bytes(&control.state.lock().unwrap(), 0));
        control.add_written(3);
        assert!(!is_waiting_for_bytes(&control.state.lock().unwrap(), 0));
        assert!(is_waiting_for_bytes(&control.state.lock().unwrap(), 3));
        assert_eq!(capped_read_len(2, 8), 2);
        control.finish();
        assert!(!is_waiting_for_bytes(&control.state.lock().unwrap(), 3));
        control.stop();
        assert!(control.is_stopped());
    }

    #[test]
    fn no_sound_card_fails_book_and_deletes_download()
    {
        let (mut worker, events) = worker();
        let (path, file) = create_temp_file().unwrap();
        drop(file);
        worker.request_book(path.clone());
        assert!(!path.exists());
        assert!(matches!(
            events.try_recv(),
            Ok(PlayerEvent::FileFailed { path: failed, .. }) if failed == path
        ));
        assert!(worker.pending_book.is_none());
        assert!(events.try_recv().is_err());
    }

    #[test]
    fn stop_book_deletes_pending_file_without_natural_end_event()
    {
        let (mut worker, events) = worker();
        let (path, file) = create_temp_file().unwrap();
        drop(file);
        worker.pending_book = Some(path.clone());
        assert!(worker.stop_book().is_ok());
        assert!(!path.exists());
        assert!(events.try_recv().is_err());
    }

    #[test]
    fn play_reports_bad_audio_instead_of_enqueue_success()
    {
        let player = AudioPlayer::new().unwrap();
        player.begin().unwrap();
        player.feed(&[1, 2, 3]).unwrap();
        assert!(player.play().is_err());
        assert!(!player.tts_was_playing());
    }

    #[test]
    fn temporary_delete_retries_are_bounded()
    {
        let path = PathBuf::from("locked.mp3");
        let mut calls = 0;
        let result = remove_with_retries(&path, 3, |_| {
            calls += 1;
            Err(io::Error::new(io::ErrorKind::PermissionDenied, "locked"))
        });
        assert!(result.is_err());
        assert_eq!(calls, 3);
        let mut calls = 0;
        let result = remove_with_retries(&path, 3, |_| {
            calls += 1;
            if calls == 2
            {
                Ok(())
            }
            else
            {
                Err(io::Error::other("busy"))
            }
        });
        assert!(result.is_ok());
        assert_eq!(calls, 2);
    }
}
