use crate::{device_window::StickView, updater::AppUpdate};
use gpui_kit::{
    AppContext, Bounds, Point, TestAppContext, VisualTestContext, WindowBounds, WindowOptions, px,
    size,
};

#[gpui_kit::test]
fn footer_prioritizes_firmware_activity_and_blocking_app_updates(cx: &mut TestAppContext) {
    use super::FooterKind;
    use crate::device_window::tests::open_device;
    use gpui_updater_core::{Asset, Release};
    use host::worker::{Command, Presentation};

    let (window, view) = open_device(cx);
    let mut ui = VisualTestContext::from_window(window, cx);
    let release = Release::new("1.2.3".parse().unwrap(), Asset::new("Stickwalker", "", 0));
    let banner = Some((
        FooterKind::Update,
        "Stickwalker Desktop 1.2.3 is available".into(),
    ));
    ui.update(|w, cx| {
        view.update(cx, |v, cx| {
            v.show_state(4, w, cx);
            v.preview = None;
            v.state.firmware = None;
            v.updates.state = AppUpdate::Available(Box::new(release));
            assert_eq!(v.footer_message(), banner);
            v.state.checking_firmware = true;
            assert_eq!(
                v.footer_message(),
                Some((FooterKind::Status, "Checking for firmware updates…".into()))
            );
            v.state.checking_firmware = false;
            cx.notify();
        });
        w.draw(cx).clear(cx);
    });
    let banner_bounds = ui.debug_bounds("feedback-message").unwrap();
    let (_download, result) = async_channel::bounded(1);
    ui.update(|w, cx| {
        view.update(cx, |v, cx| {
            v.await_firmware(v.attachment().unwrap(), Command::Update, result, cx);
            v.refresh_shell(cx);
            assert_eq!(
                v.footer_message(),
                Some((FooterKind::Status, "Downloading firmware…".into()))
            );
        });
        w.draw(cx).clear(cx);
    });
    assert!(ui.debug_bounds("feedback-message").unwrap().size.width > banner_bounds.size.width);
    ui.update(|w, cx| {
        view.update(cx, |v, cx| {
            let available = std::mem::replace(&mut v.updates.state, AppUpdate::Installing);
            assert_eq!(
                v.footer_message(),
                Some((FooterKind::Status, "Installing app update…".into()))
            );
            v.updates.state = AppUpdate::Restarting;
            assert_eq!(
                v.footer_message(),
                Some((FooterKind::Status, "Restarting to update…".into()))
            );
            v.updates.state = available;
            v.present(Presentation::default(), w, cx);
            assert_eq!(v.footer_message(), banner);
        });
        w.draw(cx).clear(cx);
    });
    assert_eq!(ui.debug_bounds("feedback-message").unwrap(), banner_bounds);
}

#[gpui_kit::test]
fn errors_and_update_notices_leave_save_actions_in_place(cx: &mut TestAppContext) {
    let (handle, view) = cx.update(|cx| {
        gpui_kit::init(cx);
        gpui_kit::open_window(
            WindowOptions {
                window_bounds: Some(WindowBounds::Windowed(Bounds::new(
                    Point::default(),
                    size(px(460.), px(310.)),
                ))),
                ..Default::default()
            },
            cx,
            |w, cx| cx.new(|cx| StickView::new(w, cx)),
        )
        .unwrap()
    });
    let mut ui = VisualTestContext::from_window(handle, cx);
    ui.update(|w, cx| {
        view.update(cx, |v, cx| v.show_state(4, w, cx));
        w.draw(cx).clear(cx);
    });
    let before = ui.debug_bounds("export-save").unwrap();
    ui.update(|w, cx| {
        view.update(cx, |v, cx| {
            v.updates
                .accept(crate::updater::UpdateEvent::Native(AppUpdate::Failed(
                    "The update feed is unavailable.".into(),
                )));
            v.state.error = Some("The selected file could not be opened. ".repeat(8));
            cx.notify();
        });
        w.draw(cx).clear(cx);
    });
    assert_eq!(ui.debug_bounds("export-save").unwrap(), before);
    assert!(before.bottom() < px(310. - 32.));
    let message = ui.update(|w, cx| {
        view.update(cx, |v, cx| {
            v.state.error = None;
            v.updates.state = AppUpdate::Checking { background: false };
            v.updates
                .accept(crate::updater::UpdateEvent::Driver(Box::new(
                    gpui_updater_core::DriverEvent::Failed(gpui_updater_core::UpdateError::new(
                        gpui_updater_core::ErrorKind::Other,
                        "An error occurred in retrieving update information.",
                    )),
                )));
            cx.notify();
        });
        w.draw(cx).clear(cx);
        let AppUpdate::Failed(text) = &view.read(cx).updates.state else {
            panic!("manual check should show feedback")
        };
        assert_eq!(text, "Couldn’t check for updates.");
        w.text_system()
            .shape_line(
                text.clone().into(),
                px(16.),
                &[w.text_style().to_run(text.len())],
                None,
            )
            .width
    });
    assert!(message <= ui.debug_bounds("feedback-message").unwrap().size.width);
}
#[gpui_kit::test]
fn device_actions_follow_the_connection(cx: &mut TestAppContext) {
    let (window, view) = cx.update(|cx| {
        gpui_kit::init(cx);
        gpui_kit::open_window(WindowOptions::default(), cx, |w, cx| {
            cx.new(|cx| StickView::new(w, cx))
        })
        .unwrap()
    });
    for (state, install, open, export, caption) in [
        (1, false, false, false, "No Device Connected"),
        (2, true, true, false, "Install Stickwalker "),
        (4, false, true, true, "Firmware Up to Date"),
        (5, true, true, true, "Update Firmware to "),
    ] {
        cx.update_window(window, |_, w, cx| {
            view.update(cx, |v, cx| v.show_state(state, w, cx));
            w.draw(cx).clear(cx);
            let menus = cx.get_menus().unwrap();
            let item = |menu_name: &str, action: &dyn gpui_kit::Action| {
                menus
                    .iter()
                    .find(|menu| menu.name.as_ref() == menu_name)
                    .unwrap()
                    .items
                    .iter()
                    .find_map(|item| match item {
                        gpui_kit::OwnedMenuItem::Action {
                            action: bound,
                            name,
                            disabled,
                            ..
                        } if bound.partial_eq(action) => Some((name.as_str(), !disabled)),
                        _ => None,
                    })
                    .unwrap()
            };
            let (name, enabled) = item("Device", &crate::Install);
            assert!(name.starts_with(caption), "{name}");
            assert_eq!(enabled, install);
            assert_eq!(item("Device", &crate::OpenPackage).1, open);
            assert_eq!(item("File", &crate::ExportEeprom).1, export);
            assert_eq!(item("Edit", &crate::EditPalette).1, export);
        })
        .unwrap();
    }
    cx.update_window(window, |_, w, cx| {
        view.update(cx, |v, cx| {
            v.show_state(4, w, cx);
            let mut state = v.state.clone();
            state.firmware = None;
            v.present(state, w, cx);
            let menu = &cx.global::<crate::AppState>().menu;
            assert!(!menu.can_install);
            assert_eq!(menu.install_label, "Update Firmware");
        });
    })
    .unwrap();
}

#[gpui_kit::test]
fn the_editor_survives_unplugging_its_stick(cx: &mut TestAppContext) {
    use host::worker::ConnectionState;
    let (handle, view) = cx.update(|cx| {
        gpui_kit::init(cx);
        gpui_kit::open_window(WindowOptions::default(), cx, |w, cx| {
            cx.new(|cx| StickView::new(w, cx))
        })
        .unwrap()
    });
    cx.update_window(handle, |_, w, cx| {
        view.update(cx, |v, cx| {
            v.show_state(4, w, cx);
            v.open_palette(false, cx);
            let original = v.editor.as_ref().unwrap().0;
            let mut snapshot = v.state.clone();
            let ready = snapshot.connection.clone();
            snapshot.connection = ConnectionState::Disconnected;
            v.present(snapshot.clone(), w, cx);
            assert_eq!(v.editor.as_ref().unwrap().0, original);
            snapshot.connection = ready;
            v.present(snapshot.clone(), w, cx);
            assert_eq!(v.editor.as_ref().unwrap().0, original);
            snapshot.connection.info_mut().unwrap().mac = "0A:00:01:02:03:04".into();
            v.present(snapshot, w, cx);
            assert!(v.editor.is_none());
        });
    })
    .unwrap();
}

#[gpui_kit::test]
fn close_respects_the_hardware_lock_and_a_draining_restart(cx: &mut TestAppContext) {
    use crate::device_window::{ExitState, PendingExit};
    let (handle, view) = cx.update(|cx| {
        gpui_kit::init(cx);
        gpui_kit::open_window(WindowOptions::default(), cx, |w, cx| {
            cx.new(|cx| StickView::new(w, cx))
        })
        .unwrap()
    });
    cx.update_window(handle, |_, w, cx| {
        view.update(cx, |v, cx| {
            v.show_state(5, w, cx);
            v.state.hardware_busy = true;
            v.request_exit(PendingExit::Quit, cx);
            assert_eq!(v.exit, ExitState::Running);
            v.state.hardware_busy = false;
            v.pending_revision = Some(v.state.acked_revision + 1);
            v.request_exit(PendingExit::Restart, cx);
            v.request_exit(PendingExit::Quit, cx);
            assert_eq!(v.exit, ExitState::Draining(PendingExit::Restart));
        });
    })
    .unwrap();
}

#[gpui_kit::test]
fn an_invalid_save_is_rejected_before_asking_to_replace_the_walk(cx: &mut TestAppContext) {
    let (handle, view) = cx.update(|cx| {
        gpui_kit::init(cx);
        gpui_kit::open_window(WindowOptions::default(), cx, |w, cx| {
            cx.new(|cx| StickView::new(w, cx))
        })
        .unwrap()
    });
    cx.update_window(handle, |_, w, cx| {
        view.update(cx, |v, cx| v.show_state(4, w, cx));
        w.dispatch_action(Box::new(crate::ImportEeprom), cx);
    })
    .unwrap();
    cx.run_until_parked();
    let file = tempfile::NamedTempFile::new().unwrap();
    cx.simulate_path_prompt_response(|_| Some(vec![file.path().to_owned()]));
    cx.run_until_parked();
    assert!(!cx.has_pending_prompt());
    cx.update_window(handle, |_, w, cx| {
        view.update(cx, |v, cx| {
            let mut next = v.state.clone();
            next.connection.info_mut().unwrap().millivolts += 1;
            v.preview = None;
            v.receive(next, w, cx);
            assert!(
                v.local_error
                    .as_deref()
                    .unwrap()
                    .contains("Pokéwalker save")
            );
            v.copy_palette(cx);
            assert!(v.local_error.is_none());
        });
    })
    .unwrap();
}

#[gpui_kit::test]
fn file_menu_import_opens_only_the_file_picker(cx: &mut TestAppContext) {
    let (handle, view) = cx.update(|cx| {
        gpui_kit::init(cx);
        gpui_kit::open_window(WindowOptions::default(), cx, |w, cx| {
            cx.new(|cx| StickView::new(w, cx))
        })
        .unwrap()
    });
    cx.update_window(handle, |_, w, cx| {
        view.update(cx, |v, cx| v.show_state(4, w, cx));
        w.dispatch_action(Box::new(crate::ImportPalettes), cx);
    })
    .unwrap();
    cx.run_until_parked();
    assert!(cx.did_prompt_for_paths());
    cx.update(|cx| assert_eq!(cx.windows().len(), 1));
}
