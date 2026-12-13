//! Bias on the header contacts between conversations. The partner and
//! emitted trains take over G5 during an exchange. A reverse installation
//! is a forward clamp, including during the initial drive test.
use super::{Scene, Setup};
use esp32s3::{board::k150, bus::SocBus, Machine, Stop, S3};
use esp_soc::{Ctx, Observer, Soc, SocBus as _, Wants};
use std::{cell::Cell, rc::Rc};

unsafe extern "C" {
    fn port_bias(input: &Setup, volts: f64, load: u32, us: f64) -> f64;
}

#[derive(Clone, Copy)]
pub enum Contact {
    Empty,
    Reversed,
    Fitted(Scene),
}
pub type Socket = Rc<Cell<Contact>>;

pub fn socket(machine: &mut Machine, unit: k150::Unit) -> Socket {
    let contact = Rc::new(Cell::new(Contact::Fitted(Scene::default())));
    machine.add_observer(Box::new(Header {
        contact: contact.clone(),
        unit,
        pads: Default::default(),
        attached: false,
        clamped: false,
    }));
    contact
}

struct Header {
    contact: Socket,
    unit: k150::Unit,
    pads: [Pad; 3],
    attached: bool,
    clamped: bool,
}

#[derive(Clone, Copy, Default)]
struct Pad {
    tick: u32,
    load: u32,
    volts: f64,
    high: Option<bool>,
}

impl Observer<S3> for Header {
    fn name(&self) -> &'static str {
        "header"
    }

    fn wants(&self) -> Wants {
        Wants::INSN
    }

    fn on_insn(
        &mut self,
        _: &Ctx,
        core: usize,
        cpu: &<S3 as Soc>::Core,
        bus: &mut SocBus,
        _: u32,
    ) -> Option<Stop> {
        if core != 0 {
            return None;
        }
        // The full optical circuit takes G5 once the radio opens.
        // A clamp persists through that change of ownership.
        let radio = super::connected(bus);
        let clamp = radio && matches!(self.contact.get(), Contact::Reversed);
        if radio || bus.periph.io_mux.read(24) & 0x7200 != 0x1200 {
            if self.attached {
                for pin in 4..=6 {
                    bus.gpio_release_input(pin);
                }
                self.pads = Default::default();
                self.attached = false;
            }
            if clamp != self.clamped {
                if clamp {
                    bus.gpio_set_input(5, false);
                } else {
                    bus.gpio_release_input(5);
                }
                self.clamped = clamp;
            }
            return None;
        }
        self.attached = true;
        let scene = match self.contact.get() {
            Contact::Fitted(s) => s,
            _ => Scene::default(),
        };
        let mut setup = scene.setup(self.unit);
        for (pin, pad) in (4u8..).zip(&mut self.pads) {
            let drive = bus.periph.gpio.enable & (1 << pin) != 0;
            if drive {
                assert_eq!(pin, 5, "Leave neighboring socket contacts as inputs");
            }
            let load =
                (bus.periph.io_mux.read(4 + 4 * u32::from(pin)) >> 7 & 3) | (u32::from(drive) << 2);
            let dt = cpu.ccount.wrapping_sub(pad.tick);
            setup.bare = pin != 5 || !matches!(self.contact.get(), Contact::Fitted(_));
            if pad.high.is_some() && dt != 0 {
                pad.volts = unsafe { port_bias(&setup, pad.volts, pad.load, f64::from(dt) / 240.) };
            }
            pad.tick = cpu.ccount;
            pad.load = load;
            let threshold = if pad.high == Some(true) {
                setup.falling
            } else {
                setup.rising
            };
            let high = pad.volts >= threshold * setup.supply
                && !(pin == 5 && matches!(self.contact.get(), Contact::Reversed));
            if pad.high != Some(high) {
                bus.gpio_set_input(pin, high);
                pad.high = Some(high);
            }
        }
        None
    }
}
