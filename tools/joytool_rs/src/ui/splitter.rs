/* ========================== 分栏框架卡 ==========================
 * 职责：保存一组两栏比例、最小值和拖动状态，并重排 Flexbox 子项。
 *
 * 来源（入口 3）          关键链路（本模块）                    去向（出口 2）
 * ① 鼠标按下 ─► begin_drag ─► 记住比例与起点 ─► 拖动会话
 * ② 鼠标移动 ─► update_drag ─► 最小值夹取 + apply ─► 实时两栏布局
 * ③ 松开/收起 ─► end_drag/apply ─[second 不可见]─► 保持比例或 first 铺满
 *
 * [前置条件] 比例按可用主方向尺寸计算，手柄固定 6px，用户拖过不再自动改比例
 * ================================================================== */

use native_windows_gui as nwg;
use nwg::stretch::{geometry::Size, style::{Dimension as D, Style}};

#[derive(Clone, Copy, Debug, PartialEq)]
pub enum SplitDirection {
    Horizontal,
    Vertical,
}

/// 一组分栏的尺寸和拖动状态；ratio 始终是 first 的比例。
#[derive(Debug)]
pub struct Splitter {
    direction: SplitDirection,
    ratio: f32,
    min_first: f32,
    min_second: f32,
    dragged: bool,
    drag_origin: f32,
}

impl Default for Splitter {
    fn default() -> Self {
        Self::new(SplitDirection::Horizontal, 0.5, 48.0, 48.0)
    }
}

impl Splitter {
    /// 建立分栏参数，min_first/min_second 为逻辑像素下限。
    pub fn new(direction: SplitDirection, ratio: f32, min_first: f32, min_second: f32) -> Self {
        Self {
            direction,
            ratio,
            min_first,
            min_second,
            dragged: false,
            drag_origin: ratio,
        }
    }

    /// 记录一次拖动的起始比例。
    pub fn begin_drag(&mut self) {
        self.drag_origin = self.ratio;
    }

    /// 按主方向像素差更新比例并立即重排。
    pub fn update_drag(&mut self, layout: &nwg::FlexboxLayout, first: &nwg::Frame,
        handle: &nwg::Frame, second: &nwg::Frame, delta: Option<i32>, total: f32, visible: bool) {
        if let Some(delta) = delta.filter(|_| total > 6.0) // 只有鼠标拖动且可用尺寸足够时才改用户比例。
        {
            self.ratio = (self.drag_origin + delta as f32 / (total - 6.0)).clamp(0.0, 1.0);
            self.dragged = true;
        }
        self.apply(layout, first, handle, second, total, visible);
    }

    /// 结束拖动；dragged 保持 true，后续窗口变化不再自动改比例。
    pub fn end_drag(&mut self) {
        self.drag_origin = self.ratio;
    }

    /// 按当前比例重排；second 不可见时 first 铺满且手柄移出布局。
    pub fn apply(&mut self, layout: &nwg::FlexboxLayout, first: &nwg::Frame,
        handle: &nwg::Frame, second: &nwg::Frame, total: f32, visible: bool) {
        self.clamp_ratio(total);
        if layout.has_child(first) {
            layout.remove_child(first);
        }
        if layout.has_child(handle) {
            layout.remove_child(handle);
        }
        if layout.has_child(second) {
            layout.remove_child(second);
        }
        let (first_ratio, second_ratio) = if visible { (self.ratio, 1.0 - self.ratio) } else { (1.0, 0.0) };
        let _ = layout.add_child(first, self.size_style(first_ratio));
        handle.set_visible(visible);
        if visible {
            let _ = layout.add_child(handle, self.handle_style());
            let _ = layout.add_child(second, self.size_style(second_ratio));
        }
        else {
            second.set_visible(false);
        }
        let _ = layout.fit();
    }

    /// 返回当前比例对应的子项尺寸。
    fn size_style(&self, ratio: f32) -> Style {
        let size = match self.direction {
            SplitDirection::Horizontal => Size { width: D::Percent(ratio), height: D::Percent(1.0) },
            SplitDirection::Vertical => Size { width: D::Percent(1.0), height: D::Percent(ratio) },
        };
        Style { size, ..Default::default() }
    }

    /// 返回固定 6px 手柄尺寸。
    fn handle_style(&self) -> Style {
        let size = match self.direction {
            SplitDirection::Horizontal => Size { width: D::Points(6.0), height: D::Percent(1.0) },
            SplitDirection::Vertical => Size { width: D::Percent(1.0), height: D::Points(6.0) },
        };
        Style { size, ..Default::default() }
    }

    /// 限制比例，保证两侧都达到最小逻辑像素。
    pub fn clamp_ratio(&mut self, total: f32) {
        if total <= 6.0 {
            return;
        }
        let usable = total - 6.0;
        let minimum = (self.min_first / usable).clamp(0.0, 1.0);
        let maximum = (1.0 - self.min_second / usable).clamp(0.0, 1.0);
        let lower = minimum.min(maximum);
        let upper = minimum.max(maximum);
        self.ratio = self.ratio.clamp(lower, upper);
    }

    /// 设置尚未被用户拖动时的初始比例。
    pub fn set_ratio(&mut self, ratio: f32) {
        if !self.dragged {
            self.ratio = ratio;
            self.drag_origin = ratio;
        }
    }

    /// 返回是否已被用户拖过。
    pub fn dragged(&self) -> bool {
        self.dragged
    }
}
