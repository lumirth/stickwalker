//! Choose a release and describe the change before requesting an install.
use super::*;
use crate::versions_window::VersionEvent;

impl StickView {
    pub(super) fn open_versions(&mut self, cx: &mut Context<Self>) {
        self.clear_local_error(cx);
        if self.locked() {
            return;
        }
        if let Some((handle, _)) = self.versions.clone()
            && handle.update(cx, |_, w, _| w.activate_window()).is_ok()
        {
            return;
        }
        let snapshot = self.state.clone();
        let locked = self.locked();
        let owner = self.window;
        match gpui_kit::open_window(crate::versions_window::window_options(cx), cx, |w, cx| {
            cx.new(|cx| VersionsWindow::new(snapshot, locked, owner, w, cx))
        }) {
            Ok((handle, versions)) => {
                self._versions_subscription = Some(cx.subscribe(
                    &versions,
                    |v, _, event: &VersionEvent, cx| match event {
                        VersionEvent::Refresh => {
                            if !v.locked() && !v.state.checking_firmware {
                                v.clear_local_error(cx);
                                v.latest_check = CheckFeedback::Firmware;
                                v.send(Command::CheckFirmware);
                                cx.notify();
                            }
                        }
                        VersionEvent::OpenLocal => {
                            let main_window = v.window;
                            let entity = cx.weak_entity();
                            cx.defer(move |cx| {
                                let _ = main_window.update(cx, |_, w, cx| {
                                    w.activate_window();
                                    let _ = entity
                                        .update(cx, |v, cx| v.files(FileAction::Package, w, cx));
                                });
                            });
                        }
                        VersionEvent::Select(version) => {
                            let version = version.clone();
                            let main_window = v.window;
                            let entity = cx.weak_entity();
                            cx.defer(move |cx| {
                                let _ = main_window.update(cx, |_, w, cx| {
                                    w.activate_window();
                                    let _ = entity.update(cx, |v, cx| {
                                        v.confirm_firmware(install::Choice::Catalog(version), w, cx)
                                    });
                                });
                            });
                        }
                    },
                ));
                self.versions = Some((handle, versions));
                if self.state.catalog.is_empty() && !self.state.checking_firmware {
                    self.latest_check = CheckFeedback::Firmware;
                    self.send(Command::CheckFirmware);
                }
            }
            Err(error) => {
                self.local_error = Some(error.to_string());
                cx.notify();
            }
        }
    }
}
