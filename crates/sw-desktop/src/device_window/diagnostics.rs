use super::*;

struct Diagnostics {
    device: Entity<StickView>,
    focus: FocusHandle,
}

pub(super) fn open(cx: &mut App) {
    let Some(device) = cx.global::<AppState>().main.upgrade() else {
        return;
    };
    if let Some(handle) = device.read(cx).diagnostics
        && handle.update(cx, |_, w, _| w.activate_window()).is_ok()
    {
        return;
    }
    let options = WindowOptions {
        window_bounds: Some(WindowBounds::Windowed(Bounds::centered(
            None,
            size(px(380.), px(230.)),
            cx,
        ))),
        app_id: Some(APP_ID.into()),
        is_resizable: false,
        titlebar: Some(TitlebarOptions {
            title: Some("Diagnostics".into()),
            ..Default::default()
        }),
        ..Default::default()
    };
    match gpui_kit::open_window(options, cx, |w, cx| {
        cx.new(|cx| {
            preferences::apply(w, cx);
            let focus = cx.focus_handle();
            w.focus(&focus, cx);
            cx.observe(&device, |_, _, cx| cx.notify()).detach();
            Diagnostics {
                device: device.clone(),
                focus,
            }
        })
    }) {
        Ok((handle, _)) => device.update(cx, |v, _| v.diagnostics = Some(handle)),
        Err(error) => device.update(cx, |v, cx| {
            v.local_error = Some(format!("Couldn’t open Diagnostics. {error}"));
            cx.notify();
        }),
    }
}

impl Render for Diagnostics {
    fn render(&mut self, _: &mut Window, cx: &mut Context<Self>) -> impl IntoElement {
        let device = self.device.read(cx);
        let connection = &device.state.connection;
        let root = menus::utility_window(&self.focus, "Stickwalker Diagnostics", cx)
            .text_sm()
            .p_4()
            .gap_2();
        let Some(info) = connection.info() else {
            return root
                .justify_center()
                .items_center()
                .child(if connection.port().is_some() {
                    "Diagnostics unavailable"
                } else {
                    "No device connected"
                });
        };
        let row = |label: &'static str, value: String| {
            div()
                .h_flex()
                .gap_2()
                .child(
                    div()
                        .w(px(115.))
                        .text_color(cx.theme().muted_foreground)
                        .child(label),
                )
                .child(div().flex_1().child(value))
        };
        let mut root = root
            .child(row("Device", device.device_label()))
            .child(row("Firmware", info.version.clone()));
        if matches!(connection, ConnectionState::LinkingInGame { .. }) {
            return root.child(row("Connect", "In progress…".into()));
        }
        let Some(d) = &info.diagnostics else {
            return root.child("Diagnostics unavailable on this firmware.");
        };
        let summary = d.report.filter(|s| s.size > 0);
        if let Some(s) = d.report {
            root = root.child(row("Last connection", s.outcome().into()));
        } else if let Some(link) = &d.link {
            root = root.child(row("Last connection", link.outcome.into()));
        }
        if let Some(s) = summary {
            root = root.child(row(
                "Duration",
                format!("{:.2} s", s.duration_us as f64 / 1e6),
            ));
        }
        if d.resets > 0 {
            root = root.child(row("Restarts", d.resets.to_string()));
        }
        let epoch = device.connection_epoch;
        let details = format_diagnostics(info, d);
        root.child(div().flex_1()).child(
            div()
                .h_flex()
                .justify_end()
                .gap_2()
                .child(
                    div().debug_selector(|| "copy-details".into()).child(
                        Button::new("copy").small().label("Copy Details").on_click(
                            move |_, _, cx| {
                                cx.write_to_clipboard(ClipboardItem::new_string(details.clone()))
                            },
                        ),
                    ),
                )
                .when(d.report.is_some(), |bar| {
                    bar.child(
                        div().debug_selector(|| "export-report".into()).child(
                            Button::new("export")
                                .small()
                                .label("Export Report…")
                                .disabled(device.locked() || summary.is_none())
                                .on_click(cx.listener(move |this, _, w, cx| {
                                    this.device.update(cx, |v, cx| {
                                        if let Some(s) = summary
                                            && epoch == v.connection_epoch
                                        {
                                            v.files(FileAction::Report(s), w, cx);
                                        }
                                    });
                                })),
                        ),
                    )
                }),
        )
    }
}

fn format_diagnostics(info: &host::usb::Info, diagnostics: &host::usb::Diagnostics) -> String {
    let mut lines = Vec::new();
    if let Some(s) = diagnostics.report {
        lines.push(format!("Last connection: {}", s.outcome()));
        if s.size > 0 {
            lines.push(format!(
                "{:.2} s · {} sends · {} bursts read · {} quiet · {} unreadable",
                s.duration_us as f64 / 1e6,
                s.sent,
                s.received,
                s.idle,
                s.invalid
            ));
        }
        lines.push(String::new());
    } else if let Some(link) = &diagnostics.link {
        lines.push(format!(
            "Last connection: {} ({} packets received, {} damaged, last command 0x{:02X}).",
            link.outcome, link.packets, link.damaged, link.last_command
        ));
    }
    lines.push(format!("Unexpected restarts: {}", diagnostics.resets));
    for reset in &diagnostics.recent {
        lines.push(format!(
            "  {} while {}, {} s after starting",
            reset.cause, reset.activity, reset.uptime_s
        ));
    }
    let power = if info.power != 0 {
        "External power"
    } else {
        "Battery"
    };
    let build: String = info.build.chars().take(12).collect();
    lines.push(format!(
        "Stickwalker {} ({}) · {} {} mV",
        info.version, build, power, info.millivolts
    ));
    lines.join("\n")
}
