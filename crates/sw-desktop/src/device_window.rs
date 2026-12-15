mod diagnostics;
mod files;
mod guide;
mod install;
mod palette;
pub(crate) mod render;
#[cfg(all(test, debug_assertions))]
mod tests;
mod versions;
use crate::palette_window::PaletteEditor;
use crate::palette_window::selector::{PaletteSelected, PaletteSelector};
use crate::updater::{AppUpdate, Updates};
use crate::versions_window::VersionsWindow;
use crate::*;

use host::worker::{Command, ConnectionState, Presentation, Worker};
use install::PendingInstall;
use std::{sync::atomic::Ordering, time::Duration};

#[derive(Clone, Copy)]
pub(super) enum FileAction {
    Export,
    Report(host::report::Summary),
    Import,
    Package,
}
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub(crate) enum PendingExit {
    Quit,
    Restart,
}
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
enum ExitState {
    Running,
    Draining(PendingExit),
    Exiting(PendingExit),
}

#[derive(Clone, Copy, PartialEq, Eq)]
enum CheckFeedback {
    App,
    Firmware,
}

// Identity alone cannot distinguish two attachments to a reused port.
// Keep the epoch from the moment the user initiated an asynchronous action.
struct Attachment {
    target: host::worker::DeviceTarget,
    epoch: u64,
}

impl Attachment {
    fn current(&self, view: &StickView) -> bool {
        self.epoch == view.connection_epoch
            && view
                .state
                .connection
                .target()
                .is_some_and(|current| self.target.matches(&current))
    }
}

pub struct StickView {
    worker: Worker,
    window: AnyWindowHandle,
    pub(super) state: Presentation,
    pub(super) focus: FocusHandle,
    pub(super) palette: Entity<PaletteSelector>,
    editor: Option<(AnyWindowHandle, Entity<PaletteEditor>)>,
    _editor_subscription: Option<Subscription>,
    diagnostics: Option<AnyWindowHandle>,
    versions: Option<(AnyWindowHandle, Entity<VersionsWindow>)>,
    _versions_subscription: Option<Subscription>,
    _tasks: Vec<Task<()>>,
    #[cfg(debug_assertions)]
    pub(super) preview: Option<u8>,
    #[cfg(debug_assertions)]
    pub(super) live_state: Presentation,
    #[cfg(debug_assertions)]
    pub(super) live_update: Option<AppUpdate>,
    exit: ExitState,
    local_error: Option<String>,
    guide: Option<AnyWindowHandle>,
    device_mac: Option<String>,
    connection_epoch: u64,
    next_revision: u64,
    pending_revision: Option<u64>,
    pending_install: Option<PendingInstall>,
    latest_check: CheckFeedback,
    pub(super) updates: Updates,
    _subscriptions: Vec<Subscription>,
}
pub(super) const REPLACES_SOFTWARE: &str = "This replaces the software on the Stick.\n\n(If it runs an earlier Stickwalker, its save and settings are kept.)";

impl StickView {
    pub fn new(window: &mut Window, cx: &mut Context<Self>) -> Self {
        #[cfg(debug_assertions)]
        let worker = if cfg!(test) || std::env::args().any(|a| a == "--preview") {
            Worker::preview()
        } else {
            Worker::start()
        };
        #[cfg(not(debug_assertions))]
        let worker = Worker::start();
        let updates = Updates::new();
        cx.set_global(AppState {
            menu: MenuState {
                install_label: "No Device Connected".into(),
                update_label: updates.action_label(),
                updates_supported: updates.can_act(),
                ..Default::default()
            },
            menu_bar: None,
            editor_bar: None,
            main: cx.weak_entity(),
            about: None,
            main_window: window.window_handle(),
        });
        refresh_menus(cx);
        let menu_bar = gpui_kit::component::menu::AppMenuBar::new(cx);
        cx.global_mut::<AppState>().menu_bar = Some(menu_bar);
        let palette = cx.new(|cx| PaletteSelector::new(window, cx));
        let mut subscriptions =
            vec![
                cx.subscribe(&palette, |view, _, event: &PaletteSelected, cx| {
                    if let Some(info) = view.state.connection.info() {
                        let mut settings = info.settings;
                        settings.active_palette = event.0;
                        view.change_palette(settings, cx);
                    }
                }),
            ];
        let mut tasks = Vec::new();
        let events = worker.events.clone();
        tasks.push(cx.spawn_in(window, async move |view, cx| {
            while let Ok(state) = events.recv().await {
                if view
                    .update_in(cx, |view, w, cx| view.receive(state, w, cx))
                    .is_err()
                {
                    break;
                }
            }
        }));
        let events = updates.events.clone();
        tasks.push(cx.spawn_in(window, async move |view, cx| {
            while let Ok(event) = events.recv().await {
                if view
                    .update(cx, |view, cx| {
                        #[cfg(debug_assertions)]
                        if let Some(live) = &mut view.live_update {
                            std::mem::swap(live, &mut view.updates.state);
                            view.updates.accept(event);
                            std::mem::swap(live, &mut view.updates.state);
                            return;
                        }
                        view.updates.accept(event);
                        view.refresh_shell(cx);
                    })
                    .is_err()
                {
                    break;
                }
            }
        }));
        tasks.push(cx.spawn(async move |view, cx| {
            cx.background_executor()
                .timer(Duration::from_secs(15))
                .await;
            loop {
                if view
                    .update(cx, |view, cx| {
                        if preferences::current(cx).automatic_updates {
                            view.updates.check(true);
                            view.refresh_shell(cx);
                        }
                    })
                    .is_err()
                {
                    break;
                }
                cx.background_executor()
                    .timer(Duration::from_secs(24 * 60 * 60))
                    .await;
            }
        }));
        let owner = cx.weak_entity();
        window.on_window_should_close(cx, move |_, cx| {
            owner
                .update(cx, |view, cx| {
                    if matches!(view.exit, ExitState::Exiting(_)) {
                        return true;
                    }
                    view.request_exit(PendingExit::Quit, cx);
                    false
                })
                .unwrap_or(true)
        });
        let focus = cx.focus_handle();
        window.focus(&focus, cx);
        subscriptions.push(cx.observe_window_appearance(window, |_, w, cx| {
            if preferences::current(cx).dark.is_none() {
                Theme::change(ThemeMode::from(w.appearance()), Some(w), cx);
            }
        }));
        subscriptions
            .push(cx.observe_window_activation(window, |_, _, cx| cx.defer(refresh_menus)));
        preferences::apply(window, cx);
        Self {
            worker,
            window: window.window_handle(),
            state: Presentation::default(),
            focus,
            palette,
            editor: None,
            _editor_subscription: None,
            diagnostics: None,
            versions: None,
            _versions_subscription: None,
            _tasks: tasks,
            #[cfg(debug_assertions)]
            preview: None,
            #[cfg(debug_assertions)]
            live_state: Presentation::default(),
            #[cfg(debug_assertions)]
            live_update: None,
            exit: ExitState::Running,
            local_error: None,
            device_mac: None,
            connection_epoch: 0,
            next_revision: 0,
            pending_revision: None,
            pending_install: None,
            guide: None,
            latest_check: CheckFeedback::Firmware,
            updates,
            _subscriptions: subscriptions,
        }
    }
    pub(crate) fn request_exit(&mut self, exit: PendingExit, cx: &mut Context<Self>) {
        if self.exit != ExitState::Running || self.locked() {
            return;
        }
        self.pending_install = None;
        self.exit = ExitState::Draining(exit);
        if let Some((handle, editor)) = self.editor.clone()
            && let Ok(settings) = handle.update(cx, |_, w, cx| {
                editor.update(cx, |editor, cx| editor.take_committed_settings(w, cx))
            })
        {
            self.submit_palette(settings, cx);
        }
        self.finish_exit(cx);
    }
    fn finish_exit(&mut self, cx: &mut Context<Self>) {
        let ExitState::Draining(exit) = self.exit else {
            return;
        };
        if self.locked() || self.pending_revision.is_some() {
            return;
        }
        self.exit = ExitState::Exiting(exit);
        match exit {
            PendingExit::Quit => cx.defer(|cx| cx.quit()),
            PendingExit::Restart => {
                if !self.updates.defer_restart(cx) {
                    self.exit = ExitState::Running;
                }
            }
        }
    }
    pub(super) fn receive(&mut self, state: Presentation, w: &mut Window, cx: &mut Context<Self>) {
        #[cfg(debug_assertions)]
        {
            self.live_state = state.clone();
            if self.preview.is_some() {
                return;
            }
        }
        self.present(state, w, cx);
    }
    pub(super) fn present(
        &mut self,
        mut state: Presentation,
        w: &mut Window,
        cx: &mut Context<Self>,
    ) {
        let incoming = state.connection.info().map(|i| i.mac.clone());
        let device_changed = incoming.is_some() && self.device_mac != incoming;
        let previous = &self.state.connection;
        let attached = |c: &ConnectionState| {
            c.info().is_some() || matches!(c, ConnectionState::Unmanaged { .. })
        };
        // A replacement Stick can reuse the same USB port without reporting a serial number.
        if previous.port() != state.connection.port()
            || (device_changed && previous.info().is_some())
            || (attached(previous) && !attached(&state.connection))
        {
            self.connection_epoch += 1;
        }
        if device_changed {
            self.device_mac = incoming;
            if let Some((handle, _)) = self.editor.take() {
                self._editor_subscription = None;
                let _ = handle.update(cx, |_, w, _| w.remove_window());
            }
        }
        if device_changed
            || state.connection.info().is_none()
            || self
                .pending_revision
                .is_some_and(|r| state.acked_revision >= r || state.failed_revision == Some(r))
        {
            self.pending_revision = None;
        }
        if self.pending_revision.is_some()
            && let Some(previous) = self.state.connection.info()
            && let Some(next) = state.connection.info_mut()
        {
            next.settings.active_palette = previous.settings.active_palette;
            next.settings.slots = previous.settings.slots;
        }
        let settings = if self.pending_revision.is_none() {
            state.connection.info().map(|i| i.settings)
        } else {
            None
        };
        self.state = state;
        let enabled = self.editable();
        self.palette
            .update(cx, |editor, cx| editor.receive(settings, enabled, w, cx));
        if let Some((handle, editor)) = self.editor.clone()
            && handle
                .update(cx, |_, w, cx| {
                    editor.update(cx, |e, cx| e.receive(settings, enabled, w, cx))
                })
                .is_err()
        {
            self.editor = None;
            self._editor_subscription = None;
        }
        self.refresh_shell(cx);
    }
    pub(super) fn refresh_shell(&mut self, cx: &mut Context<Self>) {
        #[cfg(not(target_os = "macos"))]
        if !self.worker.hardware_busy.load(Ordering::SeqCst) {
            self.updates.install_downloaded();
        }
        if self.exit == ExitState::Exiting(PendingExit::Restart)
            && !matches!(self.updates.state, AppUpdate::Restarting)
        {
            self.exit = ExitState::Running;
        }
        self.resume_install();
        let access = self.state.connection.access();
        let locked = self.locked();
        let can_install = access.can_install()
            && self.pending_install.is_none()
            && !locked
            && (access == DeviceAccess::InstallOnly || self.offer_update());
        let install_label = self.install_label();
        let next = MenuState {
            locked,
            update_label: self.updates.action_label(),
            updates_supported: self.updates.can_act(),
            checking_firmware: self.state.checking_firmware,
            preparing_install: self.pending_install.is_some(),
            access,
            can_install,
            install_label,
        };
        if cx.global::<AppState>().menu.locked != next.locked {
            let enabled = next.access == DeviceAccess::Ready && !next.locked;
            self.palette.update(cx, |p, cx| p.set_enabled(enabled, cx));
            if let Some((handle, editor)) = self.editor.clone() {
                cx.defer(move |cx| {
                    let _ = handle.update(cx, |_, w, cx| {
                        editor.update(cx, |e, cx| e.receive(None, enabled, w, cx))
                    });
                });
            }
        }
        let app = cx.global_mut::<AppState>();
        if app.menu != next {
            app.menu = next;
            refresh_menus(cx);
        }
        if let Some((handle, versions)) = self.versions.clone() {
            let snapshot = self.state.clone();
            let locked = self.locked();
            cx.defer(move |cx| {
                let _ = handle.update(cx, |_, _, cx| {
                    versions.update(cx, |v, cx| v.receive(snapshot, locked, cx))
                });
            });
        }
        self.finish_exit(cx);
        cx.notify();
    }
    fn attachment(&self) -> Option<Attachment> {
        Some(Attachment {
            target: self.state.connection.target()?,
            epoch: self.connection_epoch,
        })
    }

    pub(super) fn locked(&self) -> bool {
        self.state.hardware_busy
            || self.worker.hardware_busy.load(Ordering::SeqCst)
            || self.updates.blocks_hardware()
    }
    pub(super) fn editable(&self) -> bool {
        !self.locked() && self.state.connection.access() == DeviceAccess::Ready
    }
    fn clear_local_error(&mut self, cx: &mut Context<Self>) {
        if self.local_error.take().is_some() {
            cx.notify();
        }
    }

    pub(super) fn select(
        &mut self,
        port: host::usb::Port,
        _w: &mut Window,
        _cx: &mut Context<Self>,
    ) {
        self.clear_local_error(_cx);
        if self.state.connection.port() == Some(&port) || self.locked() {
            return;
        }
        self.pending_install = None;
        #[cfg(debug_assertions)]
        if self.preview == Some(8) {
            let mut next = self.state.clone();
            let Some(info) = next.connection.info().cloned() else {
                return;
            };
            next.connection = host::worker::ConnectionState::Ready {
                info: host::usb::Info {
                    mac: port.serial.clone(),
                    ..info
                },
                port,
            };
            self.present(next, _w, _cx);
            return;
        }
        self.send(Command::Select(port));
    }
    fn previewing(&self) -> bool {
        #[cfg(debug_assertions)]
        {
            self.preview.is_some()
        }
        #[cfg(not(debug_assertions))]
        {
            false
        }
    }

    pub(super) fn send(&self, command: Command) {
        if self.previewing() {
            return;
        }
        if (matches!(command, Command::DismissError) || !self.locked())
            && command.allowed(&self.state.connection)
        {
            let _ = self
                .worker
                .commands
                .send(self.state.connection.target(), command);
        }
    }
    pub(super) fn app_update(&mut self, cx: &mut Context<Self>) {
        self.clear_local_error(cx);
        if self.locked() {
            return;
        }
        if self.previewing() {
            return;
        }
        match self.updates.state {
            AppUpdate::ReadyToRestart { .. } => self.request_exit(PendingExit::Restart, cx),
            AppUpdate::Available(_) => self.updates.install(),
            _ => {
                self.updates.check(false);
                if matches!(
                    self.updates.state,
                    AppUpdate::Checking { background: false }
                ) {
                    self.latest_check = CheckFeedback::App;
                }
            }
        }
        self.refresh_shell(cx);
    }
    pub(super) fn reset(&mut self, erase: bool, w: &mut Window, cx: &mut Context<Self>) {
        self.clear_local_error(cx);
        let command = if erase {
            Command::CleanInstall
        } else {
            Command::Reset
        };
        if self.locked()
            || (erase && self.pending_install.is_some())
            || !command.allowed(&self.state.connection)
        {
            return;
        }
        self.confirm(
            if erase {
                "Erase and install Stickwalker?"
            } else {
                "Reset walker?"
            },
            if erase {
                "Clears the save and device settings on this StickS3."
            } else {
                "Clears this save and its DS pairing."
            },
            if erase { "Erase and Install" } else { "Reset" },
            command,
            w,
            cx,
        );
    }
    fn confirm(
        &self,
        title: &str,
        detail: &str,
        action: &str,
        command: Command,
        w: &mut Window,
        cx: &mut Context<Self>,
    ) {
        let Some(attachment) = self.attachment() else {
            return;
        };
        let answer = w.prompt(
            PromptLevel::Warning,
            title,
            Some(detail),
            &["Cancel", action],
            cx,
        );
        cx.spawn_in(w, async move |view, cx| {
            if answer.await == Ok(1) {
                let _ = view.update(cx, |v, cx| {
                    if !attachment.current(v) || v.locked() || !command.allowed(&v.state.connection)
                    {
                        return;
                    }
                    if matches!(
                        command,
                        Command::Update | Command::CleanInstall | Command::InstallVersion(_)
                    ) {
                        v.start_install(command, cx);
                    } else {
                        v.send(command);
                    }
                });
            }
        })
        .detach();
    }
    pub(super) fn offer_update(&self) -> bool {
        self.state.connection.info().is_some_and(|info| {
            self.state
                .firmware
                .as_ref()
                .is_some_and(|f| f.newer_than(&info.version))
        })
    }
    pub(super) fn device_label(&self) -> String {
        self.state
            .connection
            .port()
            .map(|p| self.state.port_label(p))
            .unwrap_or_default()
    }
    pub(super) fn install_label(&self) -> String {
        if self.state.connection.port().is_none() {
            return "No Device Connected".into();
        }
        if self.state.connection.info().is_none() {
            return self.state.firmware.as_ref().map_or_else(
                || "Install Stickwalker".into(),
                |f| format!("Install Stickwalker {}", f.version),
            );
        }
        let Some(firmware) = &self.state.firmware else {
            return "Update Firmware".into();
        };
        if self.offer_update() {
            format!("Update Firmware to {}", firmware.version)
        } else {
            "Firmware Up to Date".into()
        }
    }
}
