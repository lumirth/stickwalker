//! Both dropping a package and choosing a file go through the same
//! background loader. Recheck the attachment before showing any prompt.
use super::*;
use std::path::PathBuf;

enum Input {
    Firmware,
    Save,
}
enum Loaded {
    Firmware(Box<host::release::Package>),
    Save(host::save::EepromImage),
}

impl StickView {
    pub(super) fn files(
        &mut self,
        action: FileAction,
        window: &mut Window,
        cx: &mut Context<Self>,
    ) {
        self.clear_local_error(cx);
        let access = self.state.connection.access();
        let available = match action {
            FileAction::Package => access.can_install(),
            FileAction::Export => access == DeviceAccess::Ready,
            FileAction::Report(_) | FileAction::Import => access.can_write_save(),
        };
        if self.locked() || !available {
            return;
        }
        if matches!(action, FileAction::Package) {
            self.pending_install = None;
            self.refresh_shell(cx);
        }
        let directory = directories::UserDirs::new()
            .map(|dirs| dirs.document_dir().unwrap_or(dirs.home_dir()).to_owned())
            .unwrap_or_default();
        let Some(attachment) = self.attachment() else {
            return;
        };
        cx.spawn_in(window, async move |view, cx| {
            let result = match action {
                FileAction::Export | FileAction::Report(_) => {
                    let name = if matches!(action, FileAction::Report(_)) {
                        "stickwalker-trace.html"
                    } else {
                        "eeprom.bin"
                    };
                    let Ok(prompt) =
                        cx.update(|_, cx| cx.prompt_for_new_path(&directory, Some(name)))
                    else {
                        return;
                    };
                    prompt.await
                }
                _ => {
                    let Ok(prompt) = cx.update(|_, cx| {
                        cx.prompt_for_paths(PathPromptOptions {
                            files: true,
                            directories: false,
                            multiple: false,
                            prompt: Some(
                                match action {
                                    FileAction::Import => "Import EEPROM",
                                    _ => "Open Firmware (.swfw or firmware.json)",
                                }
                                .into(),
                            ),
                        })
                    }) else {
                        return;
                    };
                    prompt
                        .await
                        .map(|r| r.map(|p| p.and_then(|p| p.into_iter().next())))
                }
            };
            let _ = view.update_in(cx, |view, w, cx| {
                if !attachment.current(view) || view.locked() {
                    return;
                }
                match result {
                    Ok(Ok(Some(path))) => match action {
                        FileAction::Export => view.send(Command::Export(path)),
                        FileAction::Report(summary) => {
                            view.send(Command::ExportReport(path, summary))
                        }
                        FileAction::Import => view.open_file(Input::Save, path, w, cx),
                        FileAction::Package => view.open_file(Input::Firmware, path, w, cx),
                    },
                    Ok(Err(error)) => {
                        view.local_error = Some(error.to_string());
                        cx.notify();
                    }
                    _ => {}
                }
            });
        })
        .detach();
    }

    pub(super) fn handle_drop(
        &mut self,
        paths: &ExternalPaths,
        window: &mut Window,
        cx: &mut Context<Self>,
    ) {
        self.handle_dropped_paths(paths.paths(), window, cx);
    }

    pub(super) fn handle_dropped_paths(
        &mut self,
        paths: &[std::path::PathBuf],
        window: &mut Window,
        cx: &mut Context<Self>,
    ) {
        let Some(path) = paths.iter().find(|p| {
            p.file_name().and_then(|n| n.to_str()).is_some_and(|name| {
                let lower = name.to_ascii_lowercase();
                lower.ends_with(".swfw") || lower == "firmware.json"
            })
        }) else {
            return;
        };
        self.clear_local_error(cx);
        if self.locked() || !self.state.connection.access().can_install() {
            return;
        }
        self.pending_install = None;
        self.refresh_shell(cx);
        self.open_file(Input::Firmware, path.clone(), window, cx);
    }

    fn open_file(&mut self, file: Input, path: PathBuf, w: &mut Window, cx: &mut Context<Self>) {
        let Some(attachment) = self.attachment() else {
            return;
        };
        cx.spawn_in(w, async move |view, cx| {
            let name = path
                .file_name()
                .unwrap_or_default()
                .to_string_lossy()
                .into_owned();
            let loaded = cx
                .background_executor()
                .spawn(async move {
                    match file {
                        Input::Firmware => host::release::Package::open(&path)
                            .map(Box::new)
                            .map(Loaded::Firmware),
                        Input::Save => host::save::EepromImage::load(&path).map(Loaded::Save),
                    }
                })
                .await;
            let _ = view.update_in(cx, |view, window, cx| {
                if view.locked() || !attachment.current(view) {
                    return;
                }
                let access = view.state.connection.access();
                match loaded {
                    Ok(Loaded::Firmware(package)) if access.can_install() => {
                        view.confirm_firmware(install::Choice::Local(package), window, cx);
                    }
                    Ok(Loaded::Save(image)) if access.can_write_save() => {
                        view.confirm_import(&name, image, window, cx);
                    }
                    Ok(_) => {}
                    Err(error) => {
                        view.local_error = Some(error.to_string());
                        cx.notify();
                    }
                }
            });
        })
        .detach();
    }

    fn confirm_import(
        &self,
        name: &str,
        mut image: host::save::EepromImage,
        w: &mut Window,
        cx: &mut Context<Self>,
    ) {
        let Some(attachment) = self.attachment() else {
            return;
        };
        let foreign_id = self
            .state
            .connection
            .info()
            .and_then(|info| host::save::parse_mac(&info.mac))
            .filter(|mac| !host::save::is_own_device_id(image.device_id(), *mac));
        let Some(mac) = foreign_id else {
            self.confirm(
                "Replace current save?",
                &format!("Import “{name}” onto {}.", self.device_label()),
                "Import",
                Command::Import(image),
                w,
                cx,
            );
            return;
        };
        let detail = format!(
            "Import “{name}” onto {}. Keep the file's hardware ID for a backup or retail dump, or assign this Stick's ID if cloning a save across Sticks.",
            self.device_label()
        );
        let answer = w.prompt(
            PromptLevel::Warning,
            "Replace current save?",
            Some(&detail),
            &[
                gpui::PromptButton::new("Import as-is"),
                gpui::PromptButton::new("Use this Stick's ID"),
                gpui::PromptButton::cancel("Cancel"),
            ],
            cx,
        );
        cx.spawn_in(w, async move |view, cx| {
            let choice = answer.await;
            if matches!(choice, Ok(0) | Ok(1)) {
                if choice == Ok(1) {
                    image.rekey_device_id(mac);
                }
                let _ = view.update(cx, |v, _cx| {
                    if attachment.current(v) {
                        v.send(Command::Import(image));
                    }
                });
            }
        })
        .detach();
    }
}
