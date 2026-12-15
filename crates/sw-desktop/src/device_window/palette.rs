//! Keep the selector and the editor on the same revision while USB writes complete.
use super::*;
use crate::palette_window::{PaletteAction, PaletteChanged};

impl StickView {
    pub(super) fn change_palette(
        &mut self,
        settings: host::DeviceSettings,
        cx: &mut Context<Self>,
    ) {
        if self.editable()
            && let Some((handle, editor)) = self.editor.clone()
        {
            let _ = handle.update(cx, |_, w, cx| {
                editor.update(cx, |e, cx| e.receive(Some(settings), true, w, cx))
            });
        }
        self.submit_palette(settings, cx);
    }
    pub(super) fn issue_palette_revision(&mut self) -> u64 {
        self.next_revision += 1;
        self.pending_revision = Some(self.next_revision);
        self.next_revision
    }

    pub(super) fn submit_palette(
        &mut self,
        settings: host::DeviceSettings,
        cx: &mut Context<Self>,
    ) {
        if !self.editable()
            || self
                .state
                .connection
                .info()
                .is_none_or(|i| i.settings == settings)
        {
            return;
        }
        self.clear_local_error(cx);
        let revision = self.issue_palette_revision();
        if self.previewing() {
            self.state.acked_revision = revision;
            self.pending_revision = None;
        } else if let Err(error) = self.worker.commands.send(
            self.state.connection.target(),
            Command::SetSettings { revision, settings },
        ) {
            self.pending_revision = None;
            self.local_error = Some(error.to_string());
            cx.notify();
            return;
        }
        if let Some(info) = self.state.connection.info_mut() {
            info.settings = settings;
        }
        let picker = self.palette.clone();
        let handle = self.window;
        let owner = cx.weak_entity();
        cx.defer(move |cx| {
            let Some(entity) = owner.upgrade() else {
                return;
            };
            let view = entity.read(cx);
            if let Some(info) = view.state.connection.info() {
                let latest = info.settings;
                let enabled = view.editable();
                let _ = handle.update(cx, |_, w, cx| {
                    picker.update(cx, |p, cx| p.receive(Some(latest), enabled, w, cx))
                });
            }
        });
        cx.notify();
    }
    pub(super) fn palette_file(
        &mut self,
        action: PaletteAction,
        w: &mut Window,
        cx: &mut Context<Self>,
    ) {
        self.clear_local_error(cx);
        if !self.editable() {
            return;
        }
        let Some(attachment) = self.attachment() else {
            return;
        };
        let settings = self.state.connection.info().unwrap().settings;
        let contents = settings
            .slots
            .iter()
            .map(host::palette::format)
            .collect::<Vec<_>>()
            .join("\n");
        cx.spawn_in(w, async move |view, cx| {
            let result = crate::palette_window::palette_file(action, contents, cx).await;
            let _ = view.update(cx, |v, cx| {
                if !v.editable() || !attachment.current(v) {
                    return;
                }
                match result.and_then(|s| s.map(|s| host::palette::parse_many(&s)).transpose()) {
                    Ok(Some(palettes)) => {
                        let mut current = v.state.connection.info().unwrap().settings;
                        for (slot, p) in current.slots.iter_mut().zip(palettes) {
                            if let Some(name) = p.name {
                                slot.name = name;
                            }
                            slot.colors = p.colors;
                        }
                        v.change_palette(current, cx);
                    }
                    Err(e) => {
                        v.local_error = Some(format!("{e:#}"));
                        cx.notify();
                    }
                    Ok(None) => {}
                }
            });
        })
        .detach();
    }
    pub(super) fn open_palette(&mut self, paste: bool, cx: &mut Context<Self>) {
        self.clear_local_error(cx);
        if !self.editable() {
            return;
        }
        if let Some((handle, editor)) = self.editor.clone()
            && handle
                .update(cx, |_, w, cx| {
                    w.activate_window();
                    if paste {
                        editor.update(cx, |e, cx| e.paste(w, cx));
                    }
                })
                .is_ok()
        {
            return;
        }
        let mut settings = self.state.connection.info().unwrap().settings;
        if paste {
            let input = cx
                .read_from_clipboard()
                .and_then(|item| item.text())
                .unwrap_or_default();
            match host::palette::parse(&input) {
                Ok(p) => {
                    let slot = &mut settings.slots[settings.active_palette.index()];
                    if let Some(name) = p.name {
                        slot.name = name;
                    }
                    slot.colors = p.colors;
                    self.change_palette(settings, cx);
                }
                Err(e) => {
                    self.local_error = Some(e.to_string());
                    cx.notify();
                }
            }
            return;
        }
        let options = WindowOptions {
            window_bounds: Some(WindowBounds::Windowed(Bounds::centered(
                None,
                size(px(716.), px(464.)),
                cx,
            ))),
            app_id: Some(APP_ID.into()),
            window_min_size: Some(size(px(680.), px(430.))),
            titlebar: Some(TitlebarOptions {
                title: Some("Palettes".into()),
                ..TitleBar::title_bar_options()
            }),
            ..TitleBar::window_options()
        };
        match gpui_kit::open_window(options, cx, |w, cx| {
            cx.new(|cx| PaletteEditor::new(settings, self.window, w, cx))
        }) {
            Ok((handle, editor)) => {
                self._editor_subscription =
                    Some(cx.subscribe(&editor, |v, _, event: &PaletteChanged, cx| {
                        v.submit_palette(event.0, cx)
                    }));
                self.editor = Some((handle, editor));
            }
            Err(error) => {
                self.local_error = Some(error.to_string());
                cx.notify();
            }
        }
    }
    pub(super) fn copy_palette(&mut self, cx: &mut Context<Self>) {
        self.clear_local_error(cx);
        if let Some(info) = self.state.connection.info() {
            cx.write_to_clipboard(ClipboardItem::new_string(host::palette::format(
                &info.settings.slots[info.settings.active_palette.index()],
            )));
        }
    }
}
