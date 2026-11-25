    use super::*;
    use crate::events::UiEvent;
    use std::fs;
    use std::sync::atomic::{AtomicU64, Ordering};

    static NEXT_TEST_DIR: AtomicU64 = AtomicU64::new(0);

    fn controller() -> (CloudController, crossbeam_channel::Receiver<UiEvent>, PathBuf)
    {
        let id = NEXT_TEST_DIR.fetch_add(1, Ordering::Relaxed);
        let directory = std::env::temp_dir().join(format!(
            "joytool_cloud_test_{}_{}",
            std::process::id(),
            id,
        ));
        fs::create_dir_all(&directory).expect("create controller test directory");
        let (sender, receiver) = crossbeam_channel::unbounded();
        let controller = CloudController::new(
            sender,
            directory.join("credentials.json"),
            directory.join("mp3"),
        )
        .expect("controller without network");
        (controller, receiver, directory)
    }

    #[test]
    fn token_validation_accepts_only_lowercase_32_hex()
    {
        assert!(is_saveable_bot_id("00112233445566778899aabbccddeeff"));
        assert!(!is_saveable_bot_id("00112233445566778899AABBCCDDEEFF"));
        assert!(!is_saveable_bot_id("bot-id"));
    }

    #[test]
    fn state_false_finishes_connecting_and_restores_buttons_once()
    {
        let (mut controller, receiver, directory) = controller();
        controller.connecting = true;
        controller.handle_jcloud_event(CloudEvent::State { connected: false });
        let snapshot = controller.snapshot();
        assert!(!snapshot.connecting);
        assert!(snapshot.can_connect);
        assert!(!snapshot.can_disconnect);
        controller.handle_jcloud_event(CloudEvent::State { connected: false });
        let done_count = receiver.try_iter().filter(|event| {
            matches!(event, UiEvent::Cloud(event) if event.kind == "connect_done")
        }).count();
        assert_eq!(done_count, 1);
        drop(controller);
        let _ = fs::remove_dir_all(directory);
    }

    #[test]
    fn stopped_download_is_deleted_without_calling_playback()
    {
        let (mut controller, _receiver, directory) = controller();
        let path = directory.join("late.mp3");
        fs::write(&path, [1, 2, 3]).expect("write late download");
        controller.handle_download(DownloadEvent::new(9, Ok(path.clone())));
        assert!(!path.exists());
        assert!(controller.book.is_none());
        drop(controller);
        let _ = fs::remove_dir_all(directory);
    }

    #[test]
    fn natural_file_end_finishes_current_book_after_player_cleanup()
    {
        let (mut controller, _receiver, directory) = controller();
        let path = directory.join("book.mp3");
        fs::write(&path, [1, 2, 3]).expect("write book");
        let request = BookRequest {
            book_id: "book-a".into(),
            chapter_id: "chapter-a".into(),
            audio_url: "https://example.invalid/book.mp3".into(),
            include_tts: false,
        };
        let mut book = BookState::new(1, request, Instant::now());
        assert!(book.start_download());
        book.prepare_playback(path.clone());
        book.start_playing(Instant::now());
        controller.book = Some(book);
        fs::remove_file(&path).expect("player releases and removes book before FileEnded");
        controller.handle_player(PlayerEvent::FileEnded(path.clone()));
        assert!(controller.book.is_none());
        assert!(!path.exists());
        drop(controller);
        let _ = fs::remove_dir_all(directory);
    }

    #[test]
    fn downloaded_book_waits_for_actual_start_event()
    {
        let (mut controller, _receiver, directory) = controller();
        let path = directory.join("book.mp3");
        fs::write(&path, [1, 2, 3]).expect("write book");
        let request = BookRequest {
            book_id: "book-a".into(),
            chapter_id: "chapter-a".into(),
            audio_url: "https://example.invalid/book.mp3".into(),
            include_tts: true,
        };
        let mut book = BookState::new(1, request, Instant::now());
        assert!(book.start_download());
        controller.book = Some(book);
        controller.handle_download(DownloadEvent::new(1, Ok(path.clone())));
        assert_eq!(controller.book.as_ref().unwrap().stage, BookStage::WaitingPlayback);
        controller.handle_player(PlayerEvent::FileStarted(path));
        assert_eq!(controller.book.as_ref().unwrap().stage, BookStage::Playing);
        drop(controller);
        let _ = fs::remove_dir_all(directory);
    }

    #[test]
    fn paused_book_resumes_and_never_finishes_while_waiting()
    {
        let (mut controller, _receiver, directory) = controller();
        let path = directory.join("book.mp3");
        let request = BookRequest {
            book_id: "book-a".into(),
            chapter_id: "chapter-a".into(),
            audio_url: "https://example.invalid/book.mp3".into(),
            include_tts: false,
        };
        let mut book = BookState::new(1, request, Instant::now());
        book.prepare_playback(path.clone());
        book.start_playing(Instant::now());
        controller.book = Some(book);
        controller.handle_player(PlayerEvent::FilePaused(path.clone()));
        assert_eq!(controller.book.as_ref().unwrap().stage, BookStage::WaitingPlayback);
        controller.handle_player(PlayerEvent::FileEnded(path.clone()));
        assert!(controller.book.is_some());
        controller.handle_player(PlayerEvent::FileStarted(path.clone()));
        assert_eq!(controller.book.as_ref().unwrap().stage, BookStage::Playing);
        controller.handle_player(PlayerEvent::FileEnded(path));
        assert!(controller.book.is_none());
        drop(controller);
        let _ = fs::remove_dir_all(directory);
    }

    #[test]
    fn book_file_failure_returns_idle_without_success()
    {
        let (mut controller, receiver, directory) = controller();
        let path = directory.join("bad-book.mp3");
        let request = BookRequest {
            book_id: "book-a".into(),
            chapter_id: "chapter-a".into(),
            audio_url: "https://example.invalid/book.mp3".into(),
            include_tts: false,
        };
        let mut book = BookState::new(1, request, Instant::now());
        book.prepare_playback(path.clone());
        controller.book = Some(book);
        controller.handle_player(PlayerEvent::FileFailed {
            path,
            error: "decode failed".into(),
        });
        assert!(controller.book.is_none());
        assert!(receiver.try_iter().any(|event| {
            matches!(event, UiEvent::Cloud(event) if event.kind == "book" && event.payload["stage"] == "idle")
        }));
        drop(controller);
        let _ = fs::remove_dir_all(directory);
    }

    #[test]
    fn preview_failure_never_logs_success()
    {
        let (mut controller, receiver, directory) = controller();
        controller.synth.start(
            std::collections::VecDeque::from(["hello".to_string()]),
            Default::default(),
            Instant::now(),
        );
        assert!(controller.synth.append_audio(&[1, 2, 3], Instant::now()));
        assert!(controller.synth.finish_current(&directory).is_some());
        let path = controller.synth.last_path().unwrap().to_path_buf();
        controller.preview_synthesis().unwrap();
        let early_success = receiver.try_iter().filter(|event| {
            matches!(event, UiEvent::Cloud(event) if event.kind == "dialogue"
                && event.payload["text"].as_str().is_some_and(|text| text.starts_with("试听:")))
        }).count();
        assert_eq!(early_success, 0);
        controller.handle_player(PlayerEvent::FileFailed {
            path,
            error: "decode failed".into(),
        });
        let events = receiver.try_iter().collect::<Vec<_>>();
        assert!(events.iter().any(|event| {
            matches!(event, UiEvent::Cloud(event) if event.kind == "dialogue"
                && event.payload["text"].as_str().is_some_and(|text| text.starts_with("试听失败:")))
        }));
        assert!(!events.iter().any(|event| {
            matches!(event, UiEvent::Cloud(event) if event.kind == "dialogue"
                && event.payload["text"].as_str().is_some_and(|text| text.starts_with("试听:")))
        }));
        drop(controller);
        let _ = fs::remove_dir_all(directory);
    }

    #[test]
    fn complete_without_audio_does_not_claim_playing()
    {
        let (mut controller, receiver, directory) = controller();
        controller.handle_tts_complete();
        let events = receiver.try_iter().collect::<Vec<_>>();
        assert!(events.iter().any(|event| {
            matches!(event, UiEvent::Cloud(event) if event.kind == "dialogue"
                && event.payload["text"].as_str() == Some("(本轮无 TTS 音频, 跳过播放)"))
        }));
        assert!(!events.iter().any(|event| {
            matches!(event, UiEvent::Cloud(event) if event.kind == "status"
                && event.payload["text"].as_str() == Some("AI 回复播放中 ..."))
        }));
        drop(controller);
        let _ = fs::remove_dir_all(directory);
    }

    #[test]
    fn controller_emits_only_one_dialogue_for_duplicate_ai_text()
    {
        let (mut controller, receiver, directory) = controller();
        let event = CloudEvent::AiText {
            source: AiTextSource::Agent,
            text: "相同回答".into(),
        };
        controller.handle_jcloud_event(event.clone());
        controller.handle_jcloud_event(event);
        let dialogue_count = receiver.try_iter().filter(|event| {
            matches!(event, UiEvent::Cloud(event) if event.kind == "dialogue")
        }).count();
        assert_eq!(dialogue_count, 1);
        drop(controller);
        let _ = fs::remove_dir_all(directory);
    }

    /// 走控制器的真实事件入口，长合成流只保存一次，不占用播放器，也不访问网络。
    #[test]
    fn synthesized_unicode_stream_is_saved_only_on_tts_complete()
    {
        use std::io::Read;
        let directory = tempfile::tempdir().unwrap(); // 整个控制器只访问这个隔离目录。
        let output = directory.path().join("mp3"); // 普通 COMPLETE 不应提前创建结果文件。
        let (sender, events) = crossbeam_channel::unbounded(); // 收集界面收到的结果通知。
        let mut controller = CloudController::new(sender, directory.path().join("unused.json"), &output).unwrap();
        controller.synth.start(crate::cloud::synth::prepare_single("你好"), Default::default(), Instant::now()).unwrap();
        for value in 0u8..=255 // 分 256 帧输入 4 MiB 可逐帧校验的合成数据，无音频设备参与。
        {
            controller.handle_jcloud_event(CloudEvent::Tts(TtsEvent::Audio { data: vec![value; 16 * 1024] }));
        }
        controller.handle_jcloud_event(CloudEvent::Tts(TtsEvent::ConversationComplete));
        assert!(controller.synth.is_active());
        assert!(!output.exists());
        controller.handle_jcloud_event(CloudEvent::Tts(TtsEvent::Complete));
        let expected = output.join("你好.mp3"); // 直接对照 Python 中文文件名。
        assert_eq!(controller.synth.last_path(), Some(expected.as_path()));
        assert!(!controller.synth.is_active());
        assert_eq!(controller.player.buffered_kb(), 0);
        assert!(!controller.player.tts_was_playing());
        let mut file = fs::File::open(&expected).unwrap(); // 不把整份输出重新读入内存。
        assert_eq!(file.metadata().unwrap().len(), 4 * 1024 * 1024);
        let mut chunk = [0u8; 16 * 1024]; // 单帧复用缓冲。
        for value in 0u8..=255
        {
            file.read_exact(&mut chunk).unwrap();
            assert!(chunk.iter().all(|&byte| byte == value));
        }
        let saved = events.try_iter().filter(|item| matches!(item, UiEvent::Cloud(event)
            if event.kind == "dialogue" && event.payload["text"].as_str().is_some_and(|s| s.contains("已保存:")))).count();
        assert_eq!(saved, 1);
    }

    /// 模拟注册结果：有效 ID 写入，异常结果不覆盖旧值，访问令牌不得出现在 UI 或文件中。
    #[test]
    fn registration_events_only_publish_and_store_the_valid_bot_id()
    {
        let dir = tempfile::tempdir().unwrap(); // 不读真实凭据，不创建网络连接。
        let path = dir.path().join("credentials.json"); // 测试凭据文件。
        let (sender, receiver) = crossbeam_channel::unbounded(); // 捕获真实控制器送往界面的事件。
        let mut app = CloudController::new(sender, &path, dir.path().join("mp3")).unwrap();
        let valid = "0123456789abcdef0123456789abcdef"; // 人工构造的合法格式，不是实际注册值。
        let secret = "offline-token-not-for-the-ui"; // 标记值仅用于检测不必要的数据转发。
        for bot_id in [valid, "invalid-fixture"]
        {
            app.handle_jcloud_event(CloudEvent::Token { bot_id: bot_id.into(), access_token: secret.into() });
        }
        assert_eq!(app.credentials().bot_id, valid);
        let stored = fs::read_to_string(&path).unwrap(); // 检查实际落盘结果。
        assert!(!stored.contains(secret));
        assert_eq!(jcloud::load_config(&path).joyinside.bot_id, valid);
        let mut updates = 0; // 只应有一次合法值更新。
        for item in receiver.try_iter()
        {
            if let UiEvent::Cloud(event) = item // 检查所有类型云事件，不能只检查 token 通知。
            {
                assert!(!event.payload.to_string().contains(secret));
                if event.kind == "token" // 界面只需要 botId，不携带其他注册上下文。
                {
                    assert_eq!(event.payload, json!({"botId": valid}));
                    updates += 1;
                }
            }
        }
        assert_eq!(updates, 1);
    }

    /// 首次使用保留文件 botId；四元组任一项变化才清除，其他字段变化不误清。
    #[test]
    fn credential_fingerprint_only_invalidates_for_a_different_device_or_product()
    {
        let directory = tempfile::tempdir().unwrap(); // 各轮配置存于隔离目录。
        let path = directory.path().join("credentials.json");
        let (sender, _receiver) = crossbeam_channel::unbounded(); // 只验证准备阶段，无网络 worker。
        let mut app = CloudController::new(sender, &path, directory.path().join("mp3")).unwrap();
        app.config.joyinside.sn = "device-A".into();
        app.config.joyinside.bot_id = "existing-fixture".into();
        app.prepare_connection_credentials().unwrap();
        app.config.joyinside.access_key_secret = "dummy-secret".into();
        app.config.joyinside.device_token = "dummy-device-token".into();
        app.prepare_connection_credentials().unwrap();
        assert_eq!(app.credentials().bot_id, "existing-fixture");
        for key in ["sn", "accessKeyID", "appId", "vendorId"]
        {
            app.config.joyinside.bot_id = "previous-fixture".into();
            match key
            {
                "sn" => app.config.joyinside.sn.push('B'),
                "accessKeyID" => app.config.joyinside.access_key_id.push('B'),
                "appId" => app.config.joyinside.app_id.push('B'),
                _ => app.config.joyinside.vendor_id.push('B'),
            }
            app.prepare_connection_credentials().unwrap();
            assert!(app.credentials().bot_id.is_empty());
            assert!(jcloud::load_config(&path).joyinside.bot_id.is_empty());
        }
        app.config.joyinside.sn.clear();
        assert!(app.prepare_connection_credentials().is_err());
    }
