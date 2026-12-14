use crate::{
    APP_ID, AppearanceDark, AppearanceLight, AppearanceSystem, CloseWindow, menus, preferences,
};
use gpui_kit::base::StyledExt;
use gpui_kit::component::{
    ActiveTheme, Disableable, Sizable, TitleBar,
    button::{Button, ButtonVariants},
};
use gpui_kit::prelude::FluentBuilder;
use gpui_kit::*;
use host::{
    flash::is_downgrade,
    release::Version,
    worker::{FirmwareVersionInfo, Presentation},
};

pub enum VersionEvent {
    Refresh,
    OpenLocal,
    Select(Version),
}

pub struct VersionsWindow {
    owner: AnyWindowHandle,
    focus: FocusHandle,
    state: Presentation,
    locked: bool,
    #[cfg(not(target_os = "macos"))]
    menu_bar: Entity<gpui_kit::component::menu::AppMenuBar>,
}

impl EventEmitter<VersionEvent> for VersionsWindow {}

impl VersionsWindow {
    pub fn new(
        state: Presentation,
        locked: bool,
        owner: AnyWindowHandle,
        w: &mut Window,
        cx: &mut Context<Self>,
    ) -> Self {
        preferences::apply(w, cx);
        let focus = cx.focus_handle();
        w.focus(&focus, cx);
        #[cfg(not(target_os = "macos"))]
        let menu_bar = gpui_kit::component::menu::AppMenuBar::new(cx);
        Self {
            owner,
            focus,
            state,
            locked,
            #[cfg(not(target_os = "macos"))]
            menu_bar,
        }
    }

    pub fn receive(&mut self, state: Presentation, locked: bool, cx: &mut Context<Self>) {
        self.state = state;
        self.locked = locked;
        cx.notify();
    }

    fn badge(label: &str, bg: Hsla, fg: Hsla) -> Div {
        div()
            .px_1p5()
            .py_0p5()
            .rounded_sm()
            .bg(bg)
            .text_color(fg)
            .text_xs()
            .font_weight(FontWeight::MEDIUM)
            .child(label.to_owned())
    }

    fn action_label(&self, row: &FirmwareVersionInfo) -> &'static str {
        let Some(info) = self.state.connection.info() else {
            return "Install";
        };
        if Version::parse(&info.version)
            .ok()
            .is_some_and(|v| v == row.version)
        {
            "Reinstall"
        } else if is_downgrade(&info.version, &row.version) {
            "Downgrade"
        } else {
            "Update"
        }
    }

    fn row_element(&self, index: usize, row: &FirmwareVersionInfo, cx: &mut Context<Self>) -> Div {
        let installed = self
            .state
            .connection
            .info()
            .and_then(|i| Version::parse(&i.version).ok())
            .is_some_and(|v| v == row.version);
        let compatible = row.storage == "SWK6";
        let can_install = self.state.connection.access().can_install()
            && !self.locked
            && compatible
            && (!row.yanked || row.cached);
        let version = row.version.clone();
        let label = self.action_label(row);

        let mut subtitle_parts = Vec::new();
        if let Some(released) = &row.released {
            subtitle_parts.push(released.clone());
        }
        if let Some(notes) = &row.notes {
            subtitle_parts.push(notes.clone());
        }
        if !compatible {
            subtitle_parts.push(format!("Requires {} storage", row.storage));
        }
        let subtitle = subtitle_parts.join(" · ");

        div()
            .h_flex()
            .items_center()
            .gap_3()
            .px_3()
            .py_2p5()
            .border_b_1()
            .border_color(cx.theme().border)
            .child(
                div()
                    .v_flex()
                    .flex_1()
                    .min_w_0()
                    .gap_1()
                    .child(
                        div()
                            .h_flex()
                            .items_center()
                            .gap_1p5()
                            .flex_wrap()
                            .child(
                                div()
                                    .font_weight(FontWeight::MEDIUM)
                                    .child(format!("v{}", row.version)),
                            )
                            .when(installed, |d| {
                                d.child(Self::badge(
                                    "Installed",
                                    cx.theme().success.opacity(0.18),
                                    cx.theme().success,
                                ))
                            })
                            .when(row.is_latest, |d| {
                                d.child(Self::badge(
                                    "Latest",
                                    cx.theme().primary.opacity(0.18),
                                    cx.theme().primary,
                                ))
                            })
                            .when(row.cached, |d| {
                                d.child(Self::badge(
                                    "Cached",
                                    cx.theme().secondary,
                                    cx.theme().muted_foreground,
                                ))
                            })
                            .when(row.yanked, |d| {
                                d.child(Self::badge(
                                    "Yanked",
                                    cx.theme().danger.opacity(0.18),
                                    cx.theme().danger,
                                ))
                            }),
                    )
                    .when(!subtitle.is_empty(), |d| {
                        d.child(
                            div()
                                .text_xs()
                                .text_color(cx.theme().muted_foreground)
                                .truncate()
                                .child(subtitle),
                        )
                    }),
            )
            .child(
                Button::new(("install-version", index))
                    .debug_selector(move || format!("install-version-{index}"))
                    .small()
                    .when(label == "Update" && !row.yanked, |b| b.primary())
                    .label(label)
                    .disabled(!can_install)
                    .on_click(cx.listener(move |_, _, _, cx| {
                        cx.emit(VersionEvent::Select(version.clone()));
                    })),
            )
    }
}

pub fn window_options(cx: &App) -> WindowOptions {
    WindowOptions {
        window_bounds: Some(WindowBounds::Windowed(Bounds::centered(
            None,
            size(px(500.), px(380.)),
            cx,
        ))),
        app_id: Some(APP_ID.into()),
        window_min_size: Some(size(px(440.), px(300.))),
        titlebar: Some(TitlebarOptions {
            title: Some("Firmware Versions".into()),
            ..TitleBar::title_bar_options()
        }),
        ..TitleBar::window_options()
    }
}

impl Render for VersionsWindow {
    fn render(&mut self, _: &mut Window, cx: &mut Context<Self>) -> impl IntoElement {
        let access = self.state.connection.access();
        let connected_summary = match self.state.connection.info() {
            Some(info) => format!("Installed on Stick: v{}", info.version),
            None if self.state.connection.port().is_some() => {
                "Stick connected (no Stickwalker firmware yet)".into()
            }
            None => "No Stick connected".into(),
        };
        let rows: Vec<_> = self
            .state
            .catalog
            .clone()
            .into_iter()
            .enumerate()
            .map(|(i, row)| self.row_element(i, &row, cx))
            .collect();
        let footer_msg = self
            .state
            .error
            .clone()
            .map(|e| (true, e))
            .or_else(|| {
                self.state
                    .checking_firmware
                    .then(|| (false, "Checking for firmware versions…".into()))
            })
            .or_else(|| self.state.firmware_feedback.clone().map(|m| (false, m)));

        div()
            .v_flex()
            .size_full()
            .bg(cx.theme().background)
            .text_color(cx.theme().foreground)
            .text_sm()
            .track_focus(&self.focus)
            .key_context("Stickwalker Versions")
            .map(|root| menus::forward_device_actions(root, self.owner))
            .on_action(|_: &CloseWindow, w, _| w.remove_window())
            .on_action(|_: &AppearanceDark, w, cx| preferences::set_appearance(Some(true), w, cx))
            .on_action(|_: &AppearanceLight, w, cx| preferences::set_appearance(Some(false), w, cx))
            .on_action(|_: &AppearanceSystem, w, cx| preferences::set_appearance(None, w, cx))
            .child(
                TitleBar::new()
                    .when(cfg!(target_os = "macos"), |bar| {
                        bar.child(div().flex_1().child("Firmware Versions"))
                    })
                    .when(!cfg!(target_os = "macos"), |bar| {
                        #[cfg(not(target_os = "macos"))]
                        {
                            bar.child(self.menu_bar.clone())
                        }
                        #[cfg(target_os = "macos")]
                        {
                            bar
                        }
                    }),
            )
            .child(
                div()
                    .h_flex()
                    .items_center()
                    .gap_2()
                    .px_3()
                    .py_2p5()
                    .border_b_1()
                    .border_color(cx.theme().border)
                    .child(
                        div()
                            .flex_1()
                            .min_w_0()
                            .text_xs()
                            .text_color(cx.theme().muted_foreground)
                            .truncate()
                            .child(connected_summary),
                    )
                    .child(
                        Button::new("refresh-versions")
                            .small()
                            .label("Refresh")
                            .disabled(self.locked || self.state.checking_firmware)
                            .on_click(cx.listener(|_, _, _, cx| {
                                cx.emit(VersionEvent::Refresh);
                            })),
                    )
                    .child(
                        Button::new("open-local-swfw")
                            .small()
                            .label("Open Local .swfw…")
                            .disabled(!access.can_install() || self.locked)
                            .on_click(cx.listener(|_, _, _, cx| {
                                cx.emit(VersionEvent::OpenLocal);
                            })),
                    ),
            )
            .child(
                div()
                    .v_flex()
                    .flex_1()
                    .min_h_0()
                    .id("versions-list")
                    .overflow_y_scroll()
                    .when(rows.is_empty(), |d| {
                        d.justify_center().items_center().p_4().child(
                            div()
                                .text_sm()
                                .text_color(cx.theme().muted_foreground)
                                .text_center()
                                .child("No firmware versions loaded yet. Click Refresh or open a local .swfw file."),
                        )
                    })
                    .children(rows),
            )
            .child(crate::device_window::render::feedback(
                footer_msg.as_ref().map(|(_, m)| m.clone()),
                footer_msg.as_ref().is_some_and(|(err, _)| *err),
                cx,
            ))
    }
}
