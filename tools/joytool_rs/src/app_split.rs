/* ========================== 分栏动作框架卡 ==========================
 * 职责：把各页面手柄的鼠标事件映射到对应 Splitter。
 *
 * 来源（入口 3）          关键链路（本模块）                    去向（出口 3）
 * ① 手柄按下 ─► begin_split ─► 识别页面/方向/起点 ─► Splitter::begin_drag
 * ② 鼠标移动 ─► update_split ─► 计算像素差 ─► update_drag + 实时布局
 * ③ 松开鼠标 ─► end_split ─► end_drag ─► 用户比例长期保留
 *
 * 文件职责：factory 双分栏 | audio 双分栏 | mcu/upgrade/cloud/monitor 分栏
 * ================================================================== */

use super::*;

#[derive(Clone, Copy)]
pub enum ActiveSplit {
    FactoryOuter,
    FactoryInner,
    AudioOuter,
    AudioInner,
    Xmodem,
    Upgrade,
    Cloud,
    Monitor,
}

impl App {
    /// 初始化全部页面分栏，比例和手柄显隐一次到位。
    pub(super) fn initialize_splitters(&self) {
        for kind in [
            ActiveSplit::FactoryOuter,
            ActiveSplit::FactoryInner,
            ActiveSplit::AudioOuter,
            ActiveSplit::AudioInner,
            ActiveSplit::Xmodem,
            ActiveSplit::Upgrade,
            ActiveSplit::Cloud,
            ActiveSplit::Monitor,
        ] {
            self.apply_split(kind, None);
        }
    }

    /// 按 handle 找到分栏并捕获鼠标；离开窄手柄后移动与松手仍送回同一控件。
    pub(super) fn start_split(&self, handle: &nwg::ControlHandle)
    {
        let handles = [ // 控件和尺寸状态一一对应，拖动方向由 ActiveSplit 决定。
            (self.factory.outer_split_handle.handle, ActiveSplit::FactoryOuter),
            (self.factory.inner_split_handle.handle, ActiveSplit::FactoryInner),
            (self.audio.outer_split_handle.handle,   ActiveSplit::AudioOuter),
            (self.audio.inner_split_handle.handle,   ActiveSplit::AudioInner),
            (self.xmodem.split_handle.handle,        ActiveSplit::Xmodem),
            (self.upgrade.split_handle.handle,       ActiveSplit::Upgrade),
            (self.cloud.split_handle.handle,         ActiveSplit::Cloud),
            (self.monitor.split_handle.handle,       ActiveSplit::Monitor),
        ];
        let Some((_, kind)) = handles.into_iter().find(|(control, _)| control == handle) else { return; };
        nwg::GlobalCursor::set_capture(handle);
        let (x, y) = nwg::GlobalCursor::position(); // 按下时的鼠标位置。
        *self.split_drag.borrow_mut() = Some((kind, x, y));
        self.begin_split_drag(kind);
    }

    /// 拖动中按实际主方向像素差实时重排。
    pub(super) fn update_split(&self) {
        let drag = *self.split_drag.borrow();
        let Some((kind, start_x, start_y)) = drag else {
            return;
        };
        let (x, y) = nwg::GlobalCursor::position();
        let delta = match kind {
            ActiveSplit::FactoryInner | ActiveSplit::AudioInner | ActiveSplit::Monitor => x - start_x,
            _ => y - start_y,
        };
        self.apply_split(kind, Some(delta));
    }

    /// 松开后保留比例并结束当前拖动。
    pub(super) fn end_split(&self) {
        let kind = self.split_drag.borrow_mut().take().map(|drag| drag.0);
        if let Some(kind) = kind {
            nwg::GlobalCursor::release();
            self.end_split_drag(kind);
        }
    }

    /// 记录对应 Splitter 的起始比例。
    fn begin_split_drag(&self, kind: ActiveSplit) {
        match kind {
            ActiveSplit::FactoryOuter => self.factory.outer_split.borrow_mut().begin_drag(),
            ActiveSplit::FactoryInner => self.factory.inner_split.borrow_mut().begin_drag(),
            ActiveSplit::AudioOuter => self.audio.outer_split.borrow_mut().begin_drag(),
            ActiveSplit::AudioInner => self.audio.inner_split.borrow_mut().begin_drag(),
            ActiveSplit::Xmodem => self.xmodem.split.borrow_mut().begin_drag(),
            ActiveSplit::Upgrade => self.upgrade.split.borrow_mut().begin_drag(),
            ActiveSplit::Cloud => self.cloud.split.borrow_mut().begin_drag(),
            ActiveSplit::Monitor => self.monitor.split.borrow_mut().begin_drag(),
        }
    }

    /// 结束对应 Splitter 的拖动会话。
    fn end_split_drag(&self, kind: ActiveSplit) {
        match kind {
            ActiveSplit::FactoryOuter => self.factory.outer_split.borrow_mut().end_drag(),
            ActiveSplit::FactoryInner => self.factory.inner_split.borrow_mut().end_drag(),
            ActiveSplit::AudioOuter => self.audio.outer_split.borrow_mut().end_drag(),
            ActiveSplit::AudioInner => self.audio.inner_split.borrow_mut().end_drag(),
            ActiveSplit::Xmodem => self.xmodem.split.borrow_mut().end_drag(),
            ActiveSplit::Upgrade => self.upgrade.split.borrow_mut().end_drag(),
            ActiveSplit::Cloud => self.cloud.split.borrow_mut().end_drag(),
            ActiveSplit::Monitor => self.monitor.split.borrow_mut().end_drag(),
        }
    }

    /// 更新一组分栏，delta 为鼠标主方向位移。
    fn apply_split(&self, kind: ActiveSplit, delta: Option<i32>) {
        match kind {
            ActiveSplit::FactoryOuter => self.factory.outer_split.borrow_mut().update_drag(
                &self.factory.layout,
                &self.factory.controls_panel,
                &self.factory.outer_split_handle,
                &self.factory.lower_panel,
                delta,
                self.factory_frame.size().1 as f32,
                true,
            ),
            ActiveSplit::FactoryInner => self.factory.inner_split.borrow_mut().update_drag(
                &self.factory.lower_layout,
                &self.factory.result_panel,
                &self.factory.inner_split_handle,
                &self.factory.log_panel,
                delta,
                self.factory.lower_panel.size().0 as f32,
                true,
            ),
            ActiveSplit::AudioOuter => self.audio.outer_split.borrow_mut().update_drag(
                &self.audio.root_layout,
                &self.audio.controls_frame,
                &self.audio.outer_split_handle,
                &self.audio.display_frame,
                delta,
                self.audio_frame.size().1 as f32,
                true,
            ),
            ActiveSplit::AudioInner => self.audio.inner_split.borrow_mut().update_drag(
                &self.audio.display_layout,
                &self.audio.preview_card,
                &self.audio.inner_split_handle,
                &self.audio.state_card,
                delta,
                self.audio.display_frame.size().0 as f32,
                true,
            ),
            ActiveSplit::Xmodem => self.xmodem.split.borrow_mut().update_drag(
                &self.xmodem.layout,
                &self.xmodem.control_panel,
                &self.xmodem.split_handle,
                &self.xmodem.log_panel,
                delta,
                self.xmodem_frame.size().1 as f32,
                true,
            ),
            ActiveSplit::Upgrade => self.upgrade.split.borrow_mut().update_drag(
                &self.upgrade.layout,
                &self.upgrade.nav_panel,
                &self.upgrade.split_handle,
                &self.upgrade.detail_panel,
                delta,
                self.upgrade_frame.size().1 as f32,
                true,
            ),
            ActiveSplit::Cloud => {
                let content = self.cloud.content_height();
                let total = self.cloud.body.size().1 as f32;
                let ratio = (content as f32 / (total - 6.0).max(1.0)).clamp(0.50, 0.78);
                if !self.cloud.split.borrow().dragged() {
                    self.cloud.split.borrow_mut().set_ratio(ratio);
                }
                self.cloud.split.borrow_mut().update_drag(
                    &self.cloud.body_layout,
                    &self.cloud.controls_panel,
                    &self.cloud.split_handle,
                    &self.cloud.log_panel,
                    delta,
                    total,
                    true,
                )
            }
            ActiveSplit::Monitor => self.monitor.split.borrow_mut().update_drag(
                &self.monitor.content_layout,
                &self.monitor.log_card,
                &self.monitor.split_handle,
                &self.monitor.send_panel,
                delta,
                self.monitor.content_row.size().0 as f32,
                self.state.borrow().send_panel_visible,
            ),
        }
        if matches!(kind, ActiveSplit::Cloud) {
            self.update_cloud_scroll();
        }
    }
}
