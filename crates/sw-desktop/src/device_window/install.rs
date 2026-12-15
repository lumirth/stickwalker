use super::{Attachment, CheckFeedback, ExitState, StickView};
use crate::AppState;
use gpui_kit::{Context, Task, Window};
use host::release::{Package, Version};
use host::worker::{Command, ConnectionState};

// The task belongs to this attachment. Dropping it cancels the install
// even when the network request continues to fill the package cache.
pub(super) struct PendingInstall {
    attachment: Attachment,
    stage: Stage,
}

enum Stage {
    Fetching { _task: Task<()> },
    Ready(Command),
}

impl PendingInstall {
    pub(super) fn status(&self) -> &'static str {
        match self.stage {
            Stage::Fetching { .. } => "Downloading firmware…",
            Stage::Ready(_) => "Waiting to install firmware…",
        }
    }
}

const DOWNLOAD_FAILED: &str =
    "Couldn’t download firmware. Check your connection or open a firmware file.";

pub(super) enum Choice {
    Catalog(Version),
    Local(Box<Package>),
}

impl StickView {
    pub(super) fn confirm_firmware(
        &mut self,
        choice: Choice,
        w: &mut Window,
        cx: &mut Context<Self>,
    ) {
        self.clear_local_error(cx);
        if self.locked() || !self.state.connection.access().can_install() {
            return;
        }
        let info = self.state.connection.info();
        let (version, same, artwork) = match &choice {
            // A local build may keep a release number while changing artwork or code.
            Choice::Local(p) => (
                &p.manifest.version,
                info.is_some_and(|i| i.build == p.build()),
                p.manifest.artwork.as_deref() == Some("rom"),
            ),
            Choice::Catalog(v) => (
                v,
                info.and_then(|i| Version::parse(&i.version).ok()).as_ref() == Some(v),
                false,
            ),
        };
        let (action, detail) = match info {
            None => ("Install", super::REPLACES_SOFTWARE.to_owned()),
            Some(i) if host::flash::is_downgrade(&i.version, version) => (
                "Downgrade",
                format!(
                    "Replaces all firmware images on version {}. Compatible SWK6 saves and settings are kept.",
                    i.version
                ),
            ),
            Some(_) if same => (
                "Reinstall",
                "This version is already installed. Your save and settings are kept.".into(),
            ),
            Some(_) => (
                if matches!(choice, Choice::Local(_)) {
                    "Install"
                } else {
                    "Update"
                },
                "Your save and settings are kept.".into(),
            ),
        };
        let prep = if matches!(action, "Update" | "Downgrade") {
            " to"
        } else {
            ""
        };
        let title = format!("{action}{prep} {version} on {}?", self.device_label());
        let detail = if artwork {
            format!("Includes custom ROM artwork. {detail}")
        } else {
            detail
        };
        let command = match choice {
            Choice::Catalog(v) => Command::InstallVersion(v),
            Choice::Local(p) => Command::InstallPackage(p),
        };
        self.confirm(&title, &detail, action, command, w, cx);
    }

    pub(super) fn install(&mut self, w: &mut Window, cx: &mut Context<Self>) {
        self.clear_local_error(cx);
        if !cx.global::<AppState>().menu.can_install {
            return;
        }
        if matches!(self.state.connection, ConnectionState::Unmanaged { .. }) {
            self.confirm(
                &format!("Install Stickwalker on {}?", self.device_label()),
                super::REPLACES_SOFTWARE,
                "Install",
                Command::Update,
                w,
                cx,
            );
            return;
        }
        self.start_install(Command::Update, cx);
    }

    pub(super) fn start_install(&mut self, command: Command, cx: &mut Context<Self>) {
        if self.exit != ExitState::Running
            || self.pending_install.is_some()
            || self.locked()
            || self.previewing()
            || !command.allowed(&self.state.connection)
        {
            return;
        }
        let Some(attachment) = self.attachment() else {
            return;
        };
        self.latest_check = CheckFeedback::Firmware;
        if let Command::InstallVersion(version) = &command {
            if self
                .state
                .catalog
                .iter()
                .any(|row| row.version == *version && row.cached)
            {
                self.ready(attachment, command);
            } else {
                let (ready, result) = async_channel::bounded(1);
                let fetch = Command::DownloadVersion {
                    version: version.clone(),
                    ready,
                };
                match self.worker.commands.send(None, fetch) {
                    Ok(()) => self.wait_for_install(
                        attachment,
                        async move {
                            result
                                .recv()
                                .await
                                .map_err(|_| DOWNLOAD_FAILED.to_owned())?
                                .map(Command::InstallPackage)
                        },
                        cx,
                    ),
                    Err(error) => self.local_error = Some(error.to_string()),
                }
            }
        } else if self.state.firmware.is_some() {
            self.ready(attachment, command);
        } else {
            let (reply, result) = async_channel::bounded(1);
            match self
                .worker
                .commands
                .send(None, Command::DownloadFirmware(reply))
            {
                Ok(()) => self.await_firmware(attachment, command, result, cx),
                Err(error) => self.local_error = Some(error.to_string()),
            }
        }
        self.refresh_shell(cx);
    }

    fn ready(&mut self, attachment: Attachment, command: Command) {
        self.pending_install = Some(PendingInstall {
            attachment,
            stage: Stage::Ready(command),
        });
    }

    pub(super) fn await_firmware(
        &mut self,
        attachment: Attachment,
        command: Command,
        result: async_channel::Receiver<()>,
        cx: &mut Context<Self>,
    ) {
        self.wait_for_install(
            attachment,
            async move {
                result
                    .recv()
                    .await
                    .map(|()| command)
                    .map_err(|_| DOWNLOAD_FAILED.to_owned())
            },
            cx,
        );
    }

    pub(super) fn wait_for_install(
        &mut self,
        attachment: Attachment,
        fetch: impl Future<Output = Result<Command, String>> + 'static,
        cx: &mut Context<Self>,
    ) {
        let task = cx.spawn(async move |view, cx| {
            let result = fetch.await;
            let _ = view.update(cx, |view, cx| {
                if let Some(pending) = &mut view.pending_install {
                    match result {
                        Ok(command) => pending.stage = Stage::Ready(command),
                        Err(error) => {
                            view.pending_install = None;
                            view.local_error = Some(error);
                        }
                    }
                }
                view.refresh_shell(cx);
            });
        });
        self.pending_install = Some(PendingInstall {
            attachment,
            stage: Stage::Fetching { _task: task },
        });
    }

    pub(super) fn resume_install(&mut self) {
        let Some(pending) = &self.pending_install else {
            return;
        };
        if self.exit != ExitState::Running
            || self.previewing()
            || !self.state.connection.access().can_install()
            || !pending.attachment.current(self)
        {
            self.pending_install = None;
            return;
        }
        if matches!(pending.stage, Stage::Fetching { .. }) || self.locked() {
            return;
        }
        if let Some(PendingInstall {
            attachment,
            stage: Stage::Ready(command),
        }) = self.pending_install.take()
            && let Err(error) = self.worker.commands.send(Some(attachment.target), command)
        {
            self.local_error = Some(error.to_string());
        }
    }
}
