use super::*;
pub(crate) fn refresh_menus(cx: &mut App) {
    let appearance = preferences::current(cx).dark;
    let state = cx.global::<AppState>();
    let locked = state.menu.locked;
    let state = &state.menu;
    cx.set_menus(vec![
        Menu {
            disabled: false,
            name: "Stickwalker".into(),
            items: vec![
                MenuItem::action("About Stickwalker", About),
                MenuItem::submenu(Menu::new("Appearance").items([
                    MenuItem::action("System", AppearanceSystem).checked(appearance.is_none()),
                    MenuItem::action("Light", AppearanceLight).checked(appearance == Some(false)),
                    MenuItem::action("Dark", AppearanceDark).checked(appearance == Some(true)),
                ])),
                MenuItem::action(state.update_label.clone(), CheckAppUpdates)
                    .disabled(!state.updates_supported || locked),
                MenuItem::separator(),
                MenuItem::action("Close Window", CloseWindow).disabled(
                    locked && cx.active_window() == Some(cx.global::<AppState>().main_window),
                ),
                MenuItem::action("Quit Stickwalker", Quit).disabled(locked),
            ],
        },
        Menu {
            disabled: false,
            name: "File".into(),
            items: vec![
                MenuItem::action("Import EEPROM…", ImportEeprom)
                    .disabled(!state.access.can_write_save() || locked),
                MenuItem::action("Export EEPROM…", ExportEeprom)
                    .disabled(state.access != DeviceAccess::Ready || locked),
                MenuItem::separator(),
                MenuItem::action("Import Palettes…", ImportPalettes)
                    .disabled(state.access != DeviceAccess::Ready || locked),
                MenuItem::action("Export Palettes…", ExportPalettes)
                    .disabled(state.access != DeviceAccess::Ready || locked),
            ],
        },
        Menu::new("Edit").items([
            MenuItem::action("Copy Palette", CopyPalette)
                .disabled(state.access != DeviceAccess::Ready),
            MenuItem::action("Paste Palette", PastePalette)
                .disabled(state.access != DeviceAccess::Ready || locked),
            MenuItem::action("Edit Palettes", EditPalette)
                .disabled(state.access != DeviceAccess::Ready || locked),
        ]),
        Menu {
            disabled: false,
            name: "Device".into(),
            items: vec![
                MenuItem::action("Check for Firmware Updates", CheckFirmware)
                    .disabled(locked || state.checking_firmware),
                MenuItem::action("Firmware Versions…", FirmwareVersions).disabled(locked),
                MenuItem::action("Open Firmware…", OpenPackage)
                    .disabled(!state.access.can_install() || locked),
                MenuItem::action(state.install_label.clone(), Install).disabled(!state.can_install),
                MenuItem::separator(),
                MenuItem::action("Reset Walker…", ResetWalker)
                    .disabled(!state.access.can_write_save() || locked),
                MenuItem::action("Erase and Install…", EraseInstall)
                    .disabled(!state.access.can_install() || locked || state.preparing_install),
                MenuItem::separator(),
                MenuItem::action("Diagnostics", ShowDiagnostics)
                    .disabled(!state.access.can_write_save()),
            ],
        },
    ]);
    if let Some(menus) = cx.get_menus() {
        gpui_kit::base::GlobalState::global_mut(cx).set_app_menus(menus);
    }
    if let Some(bar) = cx
        .global::<AppState>()
        .editor_bar
        .as_ref()
        .and_then(WeakEntity::upgrade)
    {
        bar.update(cx, |bar, cx| bar.reload(cx));
    }
    if let Some(bar) = cx.global::<AppState>().menu_bar.clone() {
        bar.update(cx, |bar, cx| bar.reload(cx));
    }
}

fn forward(mut root: Div, owner: AnyWindowHandle, actions: Vec<Box<dyn Action>>) -> Div {
    for action in actions {
        root = root.on_boxed_action(action.as_ref(), move |action, _, cx| {
            let _ = owner.update(cx, |_, w, cx| {
                w.activate_window();
                w.dispatch_action(action.boxed_clone(), cx);
            });
        });
    }
    root
}
pub fn forward_device_actions(root: Div, owner: AnyWindowHandle) -> Div {
    forward(
        root,
        owner,
        vec![
            Box::new(EditPalette),
            Box::new(ExportEeprom),
            Box::new(ImportEeprom),
            Box::new(ResetWalker),
            Box::new(EraseInstall),
            Box::new(CheckFirmware),
            Box::new(FirmwareVersions),
            Box::new(Install),
            Box::new(OpenPackage),
            Box::new(ShowDiagnostics),
            Box::new(CheckAppUpdates),
        ],
    )
}
pub fn utility_options(title: &'static str, width: f32, height: f32, cx: &App) -> WindowOptions {
    WindowOptions {
        window_bounds: Some(WindowBounds::Windowed(Bounds::centered(
            None,
            size(px(width), px(height)),
            cx,
        ))),
        app_id: Some(APP_ID.into()),
        is_resizable: false,
        titlebar: Some(TitlebarOptions {
            title: Some(title.into()),
            ..Default::default()
        }),
        ..Default::default()
    }
}

pub fn open_about(cx: &mut App) {
    if let Some(handle) = cx.global::<AppState>().about
        && handle.update(cx, |_, w, _| w.activate_window()).is_ok()
    {
        return;
    }
    let options = utility_options("About Stickwalker", 284., 222., cx);
    if let Ok((handle, _)) = gpui_kit::open_window(options, cx, |w, cx| {
        cx.new(|cx| {
            preferences::apply(w, cx);
            let focus = cx.focus_handle();
            w.focus(&focus, cx);
            AboutWindow(focus)
        })
    }) {
        cx.global_mut::<AppState>().about = Some(handle);
    }
}
pub fn utility_window(focus: &FocusHandle, context: &'static str, cx: &App) -> Div {
    div()
        .size_full()
        .v_flex()
        .bg(cx.theme().background)
        .text_color(cx.theme().foreground)
        .track_focus(focus)
        .key_context(context)
        .map(|root| {
            let main = cx.global::<AppState>().main_window;
            forward(
                forward_device_actions(root, main),
                main,
                vec![
                    Box::new(CopyPalette),
                    Box::new(PastePalette),
                    Box::new(ImportPalettes),
                    Box::new(ExportPalettes),
                ],
            )
        })
        .on_action(|_: &CloseWindow, w, _| w.remove_window())
        .on_action(|_: &AppearanceDark, w, cx| preferences::set_appearance(Some(true), w, cx))
        .on_action(|_: &AppearanceLight, w, cx| preferences::set_appearance(Some(false), w, cx))
        .on_action(|_: &AppearanceSystem, w, cx| preferences::set_appearance(None, w, cx))
}

struct AboutWindow(FocusHandle);
impl Render for AboutWindow {
    fn render(&mut self, _: &mut Window, cx: &mut Context<Self>) -> impl IntoElement {
        utility_window(&self.0, "Stickwalker About", cx)
            .items_center()
            .justify_center()
            .gap_2()
            .child(img("stickwalker.png").size_16())
            .child(div().font_weight(FontWeight::SEMIBOLD).child("Stickwalker"))
            .child(
                div()
                    .text_sm()
                    .child(format!("Version {}", env!("CARGO_PKG_VERSION"))),
            )
            .child(
                Button::new("source")
                    .small()
                    .ghost()
                    .label("GitHub · MIT License")
                    .on_click(|_, _, cx| cx.open_url("https://github.com/lumirth/stickwalker")),
            )
    }
}
