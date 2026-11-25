/* 独立音频测试入口：root 尚未声明 mod audio 时仍由 rustc --test 编译真实模块。 */
#[path = "mod.rs"]
mod audio;
#[path = "../events.rs"]
mod events;
#[path = "../commands.rs"]
mod commands;
#[path = "../serial/mod.rs"]
mod serial;
