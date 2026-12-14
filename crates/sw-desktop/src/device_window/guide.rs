use super::*;
use gpui_kit::component::{Selectable, button::ButtonGroup};

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
enum Step {
    Trim,
    Insert,
    Fit,
}

const TABS: [(Step, &str); 3] = [
    (Step::Trim, "1. Trim"),
    (Step::Insert, "2. Insert"),
    (Step::Fit, "3. Check fit"),
];

struct Guide {
    focus: FocusHandle,
    step: Step,
}

impl StickView {
    pub(super) fn guide_button(&self, cx: &Context<Self>) -> Button {
        Button::new("diode-guide")
            .child(
                div()
                    .debug_selector(|| "open-guide".into())
                    .child("Diode Guide"),
            )
            .small()
            .on_click(cx.listener(|v, _, _, cx| v.open_guide(cx)))
    }

    fn open_guide(&mut self, cx: &mut Context<Self>) {
        if let Some(handle) = self.guide
            && handle.update(cx, |_, w, _| w.activate_window()).is_ok()
        {
            return;
        }
        let options = menus::utility_options("Diode Guide", 616., 536., cx);
        match gpui_kit::open_window(options, cx, |w, cx| {
            cx.new(|cx| {
                preferences::apply(w, cx);
                let focus = cx.focus_handle();
                w.focus(&focus, cx);
                Guide {
                    focus,
                    step: Step::Trim,
                }
            })
        }) {
            Ok((handle, _)) => self.guide = Some(handle),
            Err(error) => {
                self.local_error = Some(format!("Couldn’t open Diode Guide. {error}"));
                cx.notify();
            }
        }
    }
}

impl Render for Guide {
    fn render(&mut self, _: &mut Window, cx: &mut Context<Self>) -> impl IntoElement {
        let tabs = ButtonGroup::new("guide-tabs")
            .small()
            .children(TABS.map(|(page, label)| {
                Button::new(label)
                    .selected(page == self.step)
                    .child(div().debug_selector(move || label.into()).child(label))
                    .on_click(cx.listener(move |v, _, _, cx| {
                        v.step = page;
                        cx.notify();
                    }))
            }));
        let (diagram, photo, instructions) = match self.step {
            Step::Trim => (
                Some(("diode-trim.svg", 193.)),
                "diode-trim.webp",
                [
                    "Use a permanent marker to put a dot on the longer leg, close to the black rim.",
                    "Cut both legs 6–7 mm from the rim. This leaves a little extra so you can try the fit before trimming more.",
                ].as_slice()
            ),
            Step::Insert => (
                Some(("diode.svg", 222.)),
                "diode-insert.webp",
                [
                    "Find G5 and GND on the back of the Stick.",
                    "Put the leg beside the flat edge in G5 and the marked leg in GND.",
                ].as_slice()
            ),
            Step::Fit => (
                None,
                "diode-fit.webp",
                [
                    "The rim should sit flat against the Stick with no bare legs showing.",
                    "If the legs go all the way in and there’s still a gap, pull the diode out and trim a little off both legs.",
                    "If it feels loose, pull it out and pinch the legs slightly inward.",
                    "With Stickwalker running, hold Power for 1.5 seconds. Select Diode guide and look for Ready.",
                ].as_slice()
            ),
        };
        let (width, height) = if self.step == Step::Fit {
            (336., 314.)
        } else {
            (304., 228.)
        };
        menus::utility_window(&self.focus, "Stickwalker DiodeGuide", cx)
            .p_4()
            .gap_3()
            .text_sm()
            .child(
                div().h_flex().justify_between().child(tabs).child(
                    Button::new("guide-done")
                        .small()
                        .child(div().debug_selector(|| "guide-done".into()).child("Done"))
                        .on_click(|_, w, _| w.remove_window()),
                ),
            )
            .when_some(diagram, |root, (asset, h)| {
                root.child(img(asset).w(px(584.)).h(px(h)))
            })
            .child(
                div()
                    .h_flex()
                    .gap_4()
                    .flex_1()
                    .child(
                        img(photo)
                            .w(px(width))
                            .h(px(height))
                            .flex_shrink_0()
                            .rounded_md(),
                    )
                    .child(
                        div()
                            .v_flex()
                            .flex_1()
                            .min_w_0()
                            .gap_3()
                            .debug_selector(move || photo.into())
                            .children(instructions.iter().map(|line| div().child(*line))),
                    ),
            )
    }
}
