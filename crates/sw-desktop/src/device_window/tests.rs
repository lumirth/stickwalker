use super::{ExitState, FileAction, PendingExit, StickView};
use crate::updater::AppUpdate;
use gpui_kit::{AnyWindowHandle, AppContext, Entity, TestAppContext, WindowOptions};

pub(super) fn open_device(cx: &mut TestAppContext) -> (AnyWindowHandle, Entity<StickView>) {
    cx.update(|cx| {
        gpui_kit::init(cx);
        gpui_kit::open_window(WindowOptions::default(), cx, |w, cx| {
            cx.new(|cx| StickView::new(w, cx))
        })
        .unwrap()
    })
}

#[gpui_kit::test]
fn erasing_a_reused_port_requires_a_fresh_confirmation(cx: &mut TestAppContext) {
    use host::usb::Port;
    use host::worker::{ConnectionState, Presentation};

    let (window, view) = open_device(cx);
    let port = Port {
        path: "COM4".into(),
        serial: String::new(),
    };
    let connected = Presentation {
        ports: vec![port.clone()],
        connection: ConnectionState::Unmanaged { port: port.clone() },
        ..Default::default()
    };
    let present = |cx: &mut TestAppContext, state| {
        cx.update_window(window, |_, w, cx| {
            view.update(cx, |v, cx| v.receive(state, w, cx))
        })
        .unwrap();
    };
    present(cx, connected.clone());
    for gap in [
        Some(ConnectionState::Disconnected),
        Some(ConnectionState::Reconnecting { port }),
        None,
    ] {
        cx.update_window(window, |_, w, cx| {
            w.dispatch_action(Box::new(crate::EraseInstall), cx);
        })
        .unwrap();
        cx.run_until_parked();
        assert!(cx.has_pending_prompt());
        let still_attached = gap.is_none();
        if let Some(connection) = gap {
            present(
                cx,
                Presentation {
                    connection,
                    ..Default::default()
                },
            );
        }
        present(cx, connected.clone());
        cx.simulate_prompt_answer("Erase and Install");
        cx.run_until_parked();
        // The preview worker has a closed command channel. Only a valid approval reaches it.
        cx.update(|cx| {
            assert_eq!(
                view.read(cx).local_error.as_deref(),
                still_attached.then_some("The Stick connection closed.")
            )
        });
    }
}

#[gpui_kit::test]
fn importing_with_the_editor_open_survives_immediate_quit(cx: &mut TestAppContext) {
    let (handle, view) = open_device(cx);
    cx.update_window(handle, |_, w, cx| {
        view.update(cx, |v, cx| {
            v.show_state(4, w, cx);
            v.open_palette(false, cx);
            assert!(v.editor.is_some());
        });
        w.dispatch_action(Box::new(crate::ImportPalettes), cx);
    })
    .unwrap();
    cx.run_until_parked();
    let file = tempfile::NamedTempFile::new().unwrap();
    std::fs::write(file.path(), "Fern|BADA55|17320B\nDusk|FEDCBA|102030").unwrap();
    cx.simulate_path_prompt_response(|_| Some(vec![file.path().to_owned()]));
    cx.run_until_parked();
    cx.update_window(handle, |_, _, cx| {
        view.update(cx, |v, cx| {
            let imported = v.state.connection.info().unwrap().settings;
            assert_eq!(imported.slots[0].name.as_str(), "Fern");
            assert_eq!(imported.slots[1].name.as_str(), "Dusk");
            let issued = v.next_revision;
            v.request_exit(PendingExit::Quit, cx);
            assert_eq!(v.state.connection.info().unwrap().settings, imported);
            assert_eq!(
                v.next_revision, issued,
                "quit resubmitted stale editor settings"
            );
        });
    })
    .unwrap();
}

#[gpui_kit::test]
fn a_failed_palette_write_cannot_settle_its_retry(cx: &mut TestAppContext) {
    let (handle, view) = open_device(cx);
    cx.update_window(handle, |_, w, cx| {
        view.update(cx, |v, cx| {
            v.show_state(4, w, cx);
            let failed = v.issue_palette_revision();
            let mut snapshot = v.state.clone();
            snapshot.failed_revision = Some(failed);
            v.present(snapshot.clone(), w, cx);
            assert!(v.pending_revision.is_none());
            let retry = v.issue_palette_revision();
            assert!(retry > failed);
            v.request_exit(PendingExit::Restart, cx);
            v.present(snapshot.clone(), w, cx);
            assert_eq!(v.exit, ExitState::Draining(PendingExit::Restart));
            snapshot.failed_revision = Some(retry);
            v.present(snapshot, w, cx);
            assert!(v.pending_revision.is_none());
            assert_eq!(v.exit, ExitState::Running);
        });
    })
    .unwrap();
}

#[gpui_kit::test]
fn opening_the_firmware_picker_or_quitting_cancels_a_waiting_install(cx: &mut TestAppContext) {
    use host::worker::Command;
    let (handle, view) = open_device(cx);
    let (download, reply) = async_channel::bounded(1);
    cx.update_window(handle, |_, w, cx| {
        view.update(cx, |v, cx| {
            v.show_state(4, w, cx);
            v.preview = None;
            v.state.firmware = None;
            v.await_firmware(v.attachment().unwrap(), Command::CleanInstall, reply, cx);
            v.refresh_shell(cx);
            assert!(v.editable());
            assert!(!cx.global::<crate::AppState>().menu.can_install);
            v.files(FileAction::Package, w, cx);
        });
    })
    .unwrap();
    cx.run_until_parked();
    assert!(cx.did_prompt_for_paths());
    assert!(download.try_send(()).is_err());
    cx.simulate_path_prompt_response(|_| None);
    cx.run_until_parked();
    let (download, reply) = async_channel::bounded(1);
    cx.update_window(handle, |_, _, cx| {
        view.update(cx, |v, cx| {
            assert!(v.pending_install.is_none() && v.local_error.is_none());
            v.await_firmware(v.attachment().unwrap(), Command::Update, reply, cx);
            v.request_exit(PendingExit::Quit, cx);
            assert_eq!(v.exit, ExitState::Exiting(PendingExit::Quit));
        });
    })
    .unwrap();
    cx.run_until_parked();
    assert!(download.try_send(()).is_err());
}

#[gpui_kit::test]
fn a_failed_or_cancelled_sparkle_restart_releases_the_window(cx: &mut TestAppContext) {
    use crate::updater::UpdateEvent;
    use gpui_updater_core::{DriverEvent, ErrorKind, UpdateError};
    let (window, view) = open_device(cx);
    let failure = UpdateError::new(ErrorKind::Other, "could not relaunch");
    cx.update_window(window, |_, _, cx| {
        view.update(cx, |v, cx| {
            for event in [DriverEvent::Settled, DriverEvent::Failed(failure)] {
                v.exit = ExitState::Exiting(PendingExit::Restart);
                v.updates.state = AppUpdate::Restarting;
                v.updates.accept(UpdateEvent::Driver(Box::new(DriverEvent::Installing)));
                v.refresh_shell(cx);
                assert!(v.locked());
                let failed = matches!(event, DriverEvent::Failed(_));
                v.updates.accept(UpdateEvent::Driver(Box::new(event)));
                v.refresh_shell(cx);
                assert_eq!(v.exit, ExitState::Running);
                assert!(!v.locked());
                if failed {
                    assert!(matches!(&v.updates.state, AppUpdate::Failed(s) if s == "Couldn’t restart to update."));
                }
            }
        });
    })
    .unwrap();
}

fn click_diagnostics(cx: &mut TestAppContext, view: &Entity<StickView>, selector: &'static str) {
    cx.run_until_parked();
    assert!(
        !cx.has_pending_prompt(),
        "Open Diagnostics in its own window so the device remains usable"
    );
    let handle = cx.update(|cx| {
        view.read(cx)
            .diagnostics
            .expect("Open the Diagnostics window")
    });
    let mut window = gpui_kit::VisualTestContext::from_window(handle, cx);
    let bounds = window
        .debug_bounds(selector)
        .expect("Show the action for the selected Stick");
    window.simulate_click(bounds.center(), Default::default());
    cx.run_until_parked();
}

#[gpui_kit::test]
fn diagnostics_copies_resets_and_legacy_link_summary(cx: &mut TestAppContext) {
    use host::usb::{DeviceMode, Diagnostics, Info, Link, Port};
    use host::worker::{ConnectionState, Presentation};

    let (window, view) = open_device(cx);
    let port = Port {
        path: "COM5".into(),
        serial: "70:04:1D:DC:1A:20".into(),
    };
    let info = Info {
        version: "0.1.2".into(),
        build: "abcdef0123456789".into(),
        mac: port.serial.clone(),
        mode: DeviceMode::Ready,
        millivolts: 4120,
        settings: host::DeviceSettings::default(),
        power: 1,
        diagnostics: Some(Diagnostics {
            resets: 0,
            recent: vec![],
            report: None,
            link: Some(Link {
                outcome: "Succeeded",
                packets: 30,
                damaged: 0,
                last_command: 0x0e,
            }),
        }),
    };
    cx.update_window(window, |_, w, cx| {
        view.update(cx, |v, cx| {
            v.receive(
                Presentation {
                    ports: vec![port.clone()],
                    connection: ConnectionState::Ready { port, info },
                    ..Default::default()
                },
                w,
                cx,
            );
        });
        w.dispatch_action(Box::new(crate::ShowDiagnostics), cx);
    })
    .unwrap();
    cx.run_until_parked();
    cx.dispatch_action(window, crate::ShowDiagnostics);
    click_diagnostics(cx, &view, "copy-details");
    assert_eq!(cx.windows().len(), 2, "Reuse the open Diagnostics window");
    let copied = cx
        .read_from_clipboard()
        .and_then(|c| c.text())
        .unwrap_or_default();
    assert!(copied.contains("Unexpected restarts: 0"));
    assert!(copied.contains("Last connection: Succeeded"));
    assert!(copied.contains("Stickwalker 0.1.2"));
}

fn sample_swfw_bytes(version: &str, artwork: Option<&str>) -> Vec<u8> {
    use host::release::{AssetName, Image, ImageKind, Manifest, Package, Region, Version, hash};

    let mut app = vec![0u8; 208];
    app[0] = 0xe9;
    app[32..36].copy_from_slice(&0xabcd5432u32.to_le_bytes());
    app[48..48 + version.len()].copy_from_slice(version.as_bytes());
    let mut table = Vec::new();
    for (name, at, size) in [
        ("nvs", 0x9000u32, 0x6000u32),
        ("factory", 0x10000, 0x200000),
        ("walker2", 0x610000, 0x1f0000),
    ] {
        let mut row = [0u8; 32];
        row[..2].copy_from_slice(&[0xaa, 0x50]);
        row[4..8].copy_from_slice(&at.to_le_bytes());
        row[8..12].copy_from_slice(&size.to_le_bytes());
        row[12..12 + name.len()].copy_from_slice(name.as_bytes());
        table.extend(row);
    }
    let boot = vec![0xe9, 0x01, 0x02];
    let dir = tempfile::tempdir().unwrap();
    std::fs::write(dir.path().join("bootloader.bin"), &boot).unwrap();
    std::fs::write(dir.path().join("partition-table.bin"), &table).unwrap();
    std::fs::write(dir.path().join("stickwalker.bin"), &app).unwrap();
    let manifest = Manifest {
        schema: 1,
        product: "StickS3".into(),
        version: Version::parse(version).unwrap(),
        storage: "SWK6".into(),
        artwork: artwork.map(str::to_owned),
        state: Region {
            offset: 0x610000,
            size: 0x1f0000,
        },
        settings: Region {
            offset: 0x9000,
            size: 0x6000,
        },
        images: vec![
            Image {
                kind: ImageKind::Bootloader,
                offset: 0,
                file: AssetName::try_from("bootloader.bin".to_owned()).unwrap(),
                sha256: hash(&boot),
            },
            Image {
                kind: ImageKind::Partitions,
                offset: 0x8000,
                file: AssetName::try_from("partition-table.bin".to_owned()).unwrap(),
                sha256: hash(&table),
            },
            Image {
                kind: ImageKind::Application,
                offset: 0x10000,
                file: AssetName::try_from("stickwalker.bin".to_owned()).unwrap(),
                sha256: hash(&app),
            },
        ],
    };
    let manifest_path = dir.path().join("firmware.json");
    std::fs::write(&manifest_path, serde_json::to_vec(&manifest).unwrap()).unwrap();
    Package::open(&manifest_path)
        .unwrap()
        .to_swfw_bytes()
        .unwrap()
}

#[gpui_kit::test]
fn firmware_versions_window_and_downgrade_confirmation(cx: &mut TestAppContext) {
    use host::release::Version;
    use host::usb::{DeviceMode, Info, Port};
    use host::worker::{ConnectionState, FirmwareVersionInfo, Presentation};

    let (window, view) = open_device(cx);
    let port = Port {
        path: "COM6".into(),
        serial: "70:04:1D:DC:1A:21".into(),
    };
    let info = Info {
        version: "0.2.0".into(),
        build: "abcdef0123456789".into(),
        mac: port.serial.clone(),
        mode: DeviceMode::Ready,
        millivolts: 4100,
        settings: host::DeviceSettings::default(),
        power: 1,
        diagnostics: None,
    };
    let catalog = vec![
        FirmwareVersionInfo {
            version: Version::new(0, 2, 0),
            storage: "SWK6".into(),
            released: Some("2026-11-26".into()),
            notes: Some("Latest release".into()),
            yanked: false,
            is_latest: true,
            cached: true,
        },
        FirmwareVersionInfo {
            version: Version::new(0, 1, 0),
            storage: "SWK6".into(),
            released: Some("2026-10-01".into()),
            notes: Some("Initial release".into()),
            yanked: false,
            is_latest: false,
            cached: true,
        },
    ];
    cx.update_window(window, |_, w, cx| {
        view.update(cx, |v, cx| {
            v.receive(
                Presentation {
                    ports: vec![port.clone()],
                    connection: ConnectionState::Ready { port, info },
                    catalog,
                    ..Default::default()
                },
                w,
                cx,
            );
        });
        w.dispatch_action(Box::new(crate::FirmwareVersions), cx);
    })
    .unwrap();
    cx.run_until_parked();
    let versions_entity = cx.update(|cx| view.read(cx).versions.as_ref().map(|(_, e)| e.clone()));
    assert!(versions_entity.is_some());

    cx.update_window(window, |_, w, cx| {
        view.update(cx, |v, cx| {
            v.confirm_firmware(
                super::install::Choice::Catalog(Version::new(0, 1, 0)),
                w,
                cx,
            );
        });
    })
    .unwrap();
    cx.run_until_parked();
    assert!(cx.has_pending_prompt());
    cx.simulate_prompt_answer("Downgrade");
    cx.run_until_parked();
    // Preview worker command channel is closed, confirming approval reached worker dispatch.
    cx.update(|cx| {
        assert_eq!(
            view.read(cx).local_error.as_deref(),
            Some("The Stick connection closed.")
        );
    });
}

#[gpui_kit::test]
fn dropping_a_swfw_bundle_prompts_and_rejects_corrupt_files(cx: &mut TestAppContext) {
    use host::usb::{DeviceMode, Info, Port};
    use host::worker::{ConnectionState, Presentation};

    let (window, view) = open_device(cx);
    let port = Port {
        path: "COM7".into(),
        serial: "70:04:1D:DC:1A:22".into(),
    };
    let info = Info {
        version: "0.2.0".into(),
        build: "abcdef0123456789".into(),
        mac: port.serial.clone(),
        mode: DeviceMode::Ready,
        millivolts: 4100,
        settings: host::DeviceSettings::default(),
        power: 1,
        diagnostics: None,
    };
    cx.update_window(window, |_, w, cx| {
        view.update(cx, |v, cx| {
            v.receive(
                Presentation {
                    ports: vec![port.clone()],
                    connection: ConnectionState::Ready { port, info },
                    ..Default::default()
                },
                w,
                cx,
            );
        });
    })
    .unwrap();

    let dir = tempfile::tempdir().unwrap();
    let valid_path = dir.path().join("stickwalker-0.1.0.swfw");
    std::fs::write(&valid_path, sample_swfw_bytes("0.1.0", Some("rom"))).unwrap();
    cx.update_window(window, |_, w, cx| {
        view.update(cx, |v, cx| {
            v.handle_dropped_paths(std::slice::from_ref(&valid_path), w, cx);
        });
    })
    .unwrap();
    cx.run_until_parked();
    assert!(cx.has_pending_prompt());
    cx.simulate_prompt_answer("Cancel");
    cx.run_until_parked();
    cx.update(|cx| assert!(view.read(cx).local_error.is_none()));

    // The same USB path and identity can return while the background load
    // is still in flight. The new session never selected a package.
    cx.update_window(window, |_, w, cx| {
        view.update(cx, |v, cx| {
            let attached = v.state.clone();
            v.handle_dropped_paths(std::slice::from_ref(&valid_path), w, cx);
            v.receive(Presentation::default(), w, cx);
            v.receive(attached, w, cx);
        });
    })
    .unwrap();
    cx.run_until_parked();
    assert!(
        !cx.has_pending_prompt(),
        "Discard a dropped package after a reconnect"
    );

    let bad_path = dir.path().join("corrupt.swfw");
    std::fs::write(&bad_path, b"PK\x03\x04not-a-valid-bundle").unwrap();
    cx.update_window(window, |_, w, cx| {
        view.update(cx, |v, cx| {
            v.handle_dropped_paths(std::slice::from_ref(&bad_path), w, cx);
        });
    })
    .unwrap();
    cx.run_until_parked();
    assert!(!cx.has_pending_prompt());
    cx.update(|cx| assert!(view.read(cx).local_error.is_some()));
}

#[gpui_kit::test]
fn diagnostics_opens_the_report_picker_for_the_selected_attempt(cx: &mut TestAppContext) {
    let (window, view) = open_device(cx);
    cx.update_window(window, |_, w, cx| {
        view.update(cx, |v, cx| {
            v.show_state(4, w, cx);
            let info = v.state.connection.info_mut().unwrap();
            info.diagnostics = Some(host::usb::Diagnostics {
                resets: 0,
                recent: vec![],
                link: None,
                report: Some(host::report::Summary {
                    start_us: 54321,
                    size: 12345,
                    duration_us: 102400,
                    sent: 3,
                    received: 2,
                    idle: 0,
                    invalid: 1,
                    flags: 0,
                    result: 2,
                    fault: 0,
                }),
            });
        });
        w.dispatch_action(Box::new(crate::ShowDiagnostics), cx);
    })
    .unwrap();
    cx.run_until_parked();
    click_diagnostics(cx, &view, "copy-details");
    assert!(
        cx.read_from_clipboard()
            .unwrap()
            .text()
            .unwrap()
            .contains("2 bursts read")
    );
    click_diagnostics(cx, &view, "export-report");
    assert!(cx.did_prompt_for_new_path());
    cx.simulate_new_path_selection(|_| None);
    cx.run_until_parked();

    // A different Stick can appear on the same port while Diagnostics is open.
    cx.update_window(window, |_, w, cx| {
        view.update(cx, |v, cx| {
            let mut next = v.state.clone();
            let info = next.connection.info_mut().unwrap();
            info.mac = "70:04:1D:DC:1A:21".into();
            info.version = "1.2.3".into();
            info.diagnostics
                .as_mut()
                .unwrap()
                .report
                .as_mut()
                .unwrap()
                .size = 0;
            v.present(next, w, cx);
        });
    })
    .unwrap();
    click_diagnostics(cx, &view, "copy-details");
    let copied = cx.read_from_clipboard().unwrap().text().unwrap();
    assert!(
        copied.contains("1.2.3") && !copied.contains("2 bursts read"),
        "Refresh Diagnostics when the selected device changes"
    );
    click_diagnostics(cx, &view, "export-report");
    assert!(
        !cx.did_prompt_for_new_path(),
        "Disable export until the new Stick has a report"
    );

    let diagnostics = cx.update(|cx| view.read(cx).diagnostics.unwrap());
    cx.dispatch_action(diagnostics, crate::CloseWindow);
    cx.run_until_parked();
    assert_eq!(
        cx.windows(),
        vec![window],
        "Close only the Diagnostics window"
    );
    cx.dispatch_action(window, crate::ShowDiagnostics);
    click_diagnostics(cx, &view, "copy-details");
}

#[gpui_kit::test]
fn guide_works_before_usb_setup_and_after_connecting(cx: &mut TestAppContext) {
    use gpui_kit::VisualTestContext;
    let (window, view) = open_device(cx);
    let mut main = VisualTestContext::from_window(window, cx);
    let click = |ui: &mut VisualTestContext, selector| {
        ui.update(|w, cx| w.draw(cx).clear(cx));
        let bounds = ui
            .debug_bounds(selector)
            .expect("Keep the guide controls accessible");
        ui.simulate_click(bounds.center(), Default::default());
        ui.run_until_parked();
    };

    for state in [1, 4] {
        main.update(|w, cx| view.update(cx, |v, cx| v.show_state(state, w, cx)));
        click(&mut main, "open-guide");
        let guide = cx.update(|cx| view.read(cx).guide.expect("Open the diode guide"));
        let mut ui = VisualTestContext::from_window(guide, cx);
        assert!(
            ui.debug_bounds("diode-trim.webp").is_some(),
            "Start with the uncut diode"
        );
        for (tab, photo) in [
            ("3. Check fit", "diode-fit.webp"),
            ("2. Insert", "diode-insert.webp"),
            ("1. Trim", "diode-trim.webp"),
        ] {
            click(&mut ui, tab);
            let copy = ui
                .debug_bounds(photo)
                .expect("Show the photo and instructions for the selected step");
            let size = ui.update(|w, _| w.viewport_size());
            assert!(
                copy.right() <= size.width && copy.bottom() <= size.height,
                "Wrap the instructions beside the photo and leave room for the whole step"
            );
        }
        click(&mut main, "open-guide");
        assert_eq!(cx.windows().len(), 2, "Reuse the existing guide");
        click(&mut ui, "guide-done");
        assert_eq!(cx.windows(), vec![window], "Done closes only the guide");
    }
}

#[gpui_kit::test]
fn a_download_cannot_authorize_an_install_on_a_new_attachment(cx: &mut TestAppContext) {
    use host::worker::{Command, Presentation};
    let (handle, view) = open_device(cx);
    let (download, reply) = async_channel::bounded(1);
    let connected = cx
        .update_window(handle, |_, w, cx| {
            view.update(cx, |v, cx| {
                v.show_state(4, w, cx);
                v.preview = None;
                let connected = v.state.clone();
                v.wait_for_install(
                    v.attachment().unwrap(),
                    async move { reply.recv().await.map_err(|e| e.to_string()) },
                    cx,
                );
                // Complete the download while USB is busy. Approval must remain
                // cancellable until the command has actually gone to the worker.
                v.state.hardware_busy = true;
                download.try_send(Command::Update).unwrap();
                connected
            })
        })
        .unwrap();
    cx.run_until_parked();
    cx.update_window(handle, |_, w, cx| {
        view.update(cx, |v, cx| {
            assert!(v.pending_install.is_some());
            v.receive(Presentation::default(), w, cx);
            v.receive(connected, w, cx);
            assert!(
                v.pending_install.is_none() && v.local_error.is_none(),
                "Discard an install approval when its Stick disconnects"
            );
        })
    })
    .unwrap();
}
