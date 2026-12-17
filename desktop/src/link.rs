//! The connection to the PSP: USB through nusb (usbfs on Linux, IOKit on macOS, WinUSB on
//! Windows), or the demo PSP ("--demo").
//!
//! While a game runs with the plugin, the PSP is the USB device 054C:01C9 ("PSP Type B") with
//! one interface and two bulk endpoints. Next to PSP-Connect it is one device with PSP-Connect's
//! product ID (054C:C0E0) and two interfaces; ours is the one with subclass 1, protocol FF, and
//! the PSP numbers the endpoints itself there, so they are read from its descriptors.

use std::time::{Duration, Instant};

use nusb::transfer::{Bulk, In, Out};
use nusb::{Endpoint, MaybeFuture};

use crate::core;

/// Larger than any transfer the plugin sends, so that one read always returns exactly one
/// transfer.
pub const READ_SIZE: usize = 128 * 1024;
/// Reads kept waiting, so the PSP never waits for the computer.
const QUEUE: usize = 4;

const SHARED_PID: u16 = 0xC0E0;
/// Our interface on the shared device: class, subclass, protocol.
const OUR_INTERFACE: (u8, u8, u8) = (0xFF, 0x01, 0xFF);
/// PSP in "USB Connection" mode: older models report 01C8, newer 02D2.
const STORAGE_PIDS: [u16; 2] = [0x01C8, 0x02D2];

pub trait Link: Send {
    /// Sends a command to the PSP. False on failure or timeout.
    fn write(&mut self, data: &[u8], timeout: Duration) -> bool;
    /// Waits for the next transfer from the PSP and puts it in `into`. `Ok(false)` if nothing
    /// arrived within the timeout; an error if the connection is lost.
    fn read(&mut self, into: &mut Vec<u8>, timeout: Duration) -> Result<bool, String>;
    /// What the PSP is talked to through, for the statistics.
    fn backend(&self) -> &'static str;
}

/// What is on the USB cable.
#[derive(Debug, Clone, Copy, PartialEq, Eq, Default)]
pub struct Probe {
    /// The plugin's USB device is present.
    pub stream_device: bool,
    /// A PSP in "USB Connection" mode.
    pub storage_mode: bool,
}

/// Why the PSP could not be opened.
#[derive(Debug, Clone, PartialEq, Eq)]
pub enum OpenError {
    Gone,
    /// The system does not let this user open it (Linux without the udev rule).
    Refused,
    Other(String),
}

/// One USB device as the list shows it: IDs, and its interfaces' numbers and classes.
#[derive(Debug, Clone, PartialEq, Eq)]
pub struct Seen {
    pub vendor: u16,
    pub product: u16,
    pub interfaces: Vec<(u8, (u8, u8, u8))>,
}

impl Seen {
    fn of(d: &nusb::DeviceInfo) -> Seen {
        Seen {
            vendor: d.vendor_id(),
            product: d.product_id(),
            interfaces: d.interfaces().map(|i| (i.interface_number(), (i.class(), i.subclass(), i.protocol()))).collect(),
        }
    }

    /// The number of our interface on this device, if it is the PSP with the plugin streaming:
    /// 0 when the PSP is ours alone, found by its class next to PSP-Connect.
    pub fn our_interface(&self) -> Option<u8> {
        let p = core::protocol();
        if u32::from(self.vendor) != p.usb_vid {
            return None;
        }
        if u32::from(self.product) == p.usb_pid {
            return Some(0);
        }
        if self.product == SHARED_PID {
            return self.interfaces.iter().find(|(_, class)| *class == OUR_INTERFACE).map(|(number, _)| *number);
        }
        None
    }

    fn storage_mode(&self) -> bool {
        u32::from(self.vendor) == core::protocol().usb_vid && STORAGE_PIDS.contains(&self.product)
    }
}

pub fn probe_of(devices: &[Seen]) -> Probe {
    Probe { stream_device: devices.iter().any(|d| d.our_interface().is_some()), storage_mode: devices.iter().any(Seen::storage_mode) }
}

/// Looks at the USB devices now.
pub fn probe() -> Probe {
    match nusb::list_devices().wait() {
        Ok(list) => probe_of(&list.map(|d| Seen::of(&d)).collect::<Vec<_>>()),
        Err(_) => Probe::default(),
    }
}

/// True if the PSP is on the cable and the system does not let this user open it.
#[cfg_attr(not(target_os = "linux"), allow(dead_code))]
pub fn refused() -> bool {
    let Ok(mut devices) = nusb::list_devices().wait() else { return false };
    let Some(info) = devices.find(|d| Seen::of(d).our_interface().is_some()) else { return false };
    matches!(info.open().wait(), Err(e) if e.kind() == nusb::ErrorKind::PermissionDenied)
}

/// The interface's bulk IN and first bulk OUT endpoint, from the device's descriptors.
fn endpoints(device: &nusb::Device, number: u8) -> Option<(u8, u8)> {
    use nusb::descriptors::TransferType;
    use nusb::transfer::Direction;
    let config = device.active_configuration().ok()?;
    let alt = config.interface_alt_settings().find(|a| a.interface_number() == number && a.alternate_setting() == 0)?;
    let first = |dir: Direction| alt.endpoints().find(|e| e.transfer_type() == TransferType::Bulk && e.direction() == dir).map(|e| e.address());
    Some((first(Direction::In)?, first(Direction::Out)?))
}

struct UsbLink {
    ep_in: Endpoint<Bulk, In>,
    ep_out: Endpoint<Bulk, Out>,
    _iface: nusb::Interface,
    _device: nusb::Device,
}

/// Opens the PSP.
pub fn open() -> Result<Box<dyn Link>, OpenError> {
    let refused = |e: &nusb::Error| e.kind() == nusb::ErrorKind::PermissionDenied;
    let devices = nusb::list_devices().wait().map_err(|e| OpenError::Other(format!("the USB devices could not be listed: {e}")))?;
    let (info, number) = devices.filter_map(|d| Seen::of(&d).our_interface().map(|n| (d, n))).next().ok_or(OpenError::Gone)?;
    let device = info.open().wait().map_err(|e| if refused(&e) { OpenError::Refused } else { OpenError::Other(format!("open: {e}")) })?;
    let p = core::protocol();
    let (in_addr, out_addr) = endpoints(&device, number).unwrap_or((p.ep_in as u8, p.ep_out as u8));
    let iface = device
        .claim_interface(number)
        .wait()
        .map_err(|e| if refused(&e) { OpenError::Refused } else { OpenError::Other(format!("claiming interface {number}: {e}")) })?;
    let ep_in = iface.endpoint::<Bulk, In>(in_addr).map_err(|e| OpenError::Other(format!("endpoint {in_addr:#04x}: {e}")))?;
    let ep_out = iface.endpoint::<Bulk, Out>(out_addr).map_err(|e| OpenError::Other(format!("endpoint {out_addr:#04x}: {e}")))?;
    let mut link = UsbLink { ep_in, ep_out, _iface: iface, _device: device };
    for _ in 0..QUEUE {
        let buf = link.ep_in.allocate(READ_SIZE);
        link.ep_in.submit(buf);
    }
    Ok(Box::new(link))
}

impl Link for UsbLink {
    fn write(&mut self, data: &[u8], timeout: Duration) -> bool {
        self.ep_out.submit(data.to_vec().into());
        match self.ep_out.wait_next_complete(timeout) {
            Some(done) => done.status.is_ok() && done.actual_len == data.len(),
            None => {
                // Give up, and wait until the cancelled request has really finished.
                self.ep_out.cancel_all();
                while self.ep_out.pending() > 0 && self.ep_out.wait_next_complete(Duration::from_secs(2)).is_some() {}
                false
            }
        }
    }

    fn read(&mut self, into: &mut Vec<u8>, timeout: Duration) -> Result<bool, String> {
        let Some(done) = self.ep_in.wait_next_complete(timeout) else { return Ok(false) };
        if let Err(e) = done.status {
            return Err(e.to_string());
        }
        into.clear();
        into.extend_from_slice(&done.buffer[..done.actual_len.min(done.buffer.len())]);
        let mut buf = done.buffer;
        buf.clear();
        self.ep_in.submit(buf);
        Ok(true)
    }

    fn backend(&self) -> &'static str {
        if cfg!(target_os = "macos") {
            "IOKit"
        } else if cfg!(windows) {
            "WinUSB"
        } else {
            "usbfs"
        }
    }
}

impl Drop for UsbLink {
    fn drop(&mut self) {
        // Every request must be seen to finish before the endpoint goes.
        self.ep_in.cancel_all();
        while self.ep_in.pending() > 0 && self.ep_in.wait_next_complete(Duration::from_millis(500)).is_some() {}
        self.ep_out.cancel_all();
        while self.ep_out.pending() > 0 && self.ep_out.wait_next_complete(Duration::from_millis(500)).is_some() {}
    }
}

/// Demo mode: instead of a PSP, a built-in source delivers a test picture and tone through the
/// same packet path (native/demo.cpp). It exercises everything from the parser to the drawing
/// without hardware, and lets a share of the window be set up before the PSP is involved.
pub struct DemoLink {
    demo: core::Demo,
    started: Instant,
}

impl DemoLink {
    pub fn new() -> DemoLink {
        DemoLink { demo: core::Demo::new(), started: Instant::now() }
    }
}

impl Link for DemoLink {
    fn write(&mut self, data: &[u8], _timeout: Duration) -> bool {
        self.demo.write(data, self.started.elapsed().as_secs_f64());
        true
    }

    fn read(&mut self, into: &mut Vec<u8>, timeout: Duration) -> Result<bool, String> {
        let deadline = Instant::now() + timeout;
        loop {
            if let Some(transfer) = self.demo.read(self.started.elapsed().as_secs_f64()) {
                into.clear();
                into.extend_from_slice(transfer);
                return Ok(true);
            }
            if Instant::now() >= deadline {
                return Ok(false);
            }
            std::thread::sleep(Duration::from_millis(1));
        }
    }

    fn backend(&self) -> &'static str {
        "demo"
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    fn device(product: u16, interfaces: &[(u8, (u8, u8, u8))]) -> Seen {
        Seen { vendor: 0x054C, product, interfaces: interfaces.to_vec() }
    }

    #[test]
    fn the_psp_is_found_alone_and_next_to_psp_connect() {
        // Alone: interface 0, whatever the list knows of its interfaces.
        assert_eq!(device(0x01C9, &[]).our_interface(), Some(0));
        assert_eq!(device(0x01C9, &[(0, (0xFF, 0x01, 0xFF))]).our_interface(), Some(0));
        // Shared with PSP-Connect: ours is FF/01/FF, wherever it is.
        let shared = device(0xC0E0, &[(0, (0xFF, 0x00, 0x00)), (1, (0xFF, 0x01, 0xFF))]);
        assert_eq!(shared.our_interface(), Some(1));
        let swapped = device(0xC0E0, &[(0, (0xFF, 0x01, 0xFF)), (1, (0xFF, 0x00, 0x00))]);
        assert_eq!(swapped.our_interface(), Some(0));
        // PSP-Connect alone, PSP-Controller, another maker's device with our product ID.
        assert_eq!(device(0xC0E0, &[(0, (0xFF, 0x00, 0x00))]).our_interface(), None);
        assert_eq!(device(0xC0C1, &[(0, (0xFF, 0x01, 0xFF))]).our_interface(), None);
        assert_eq!(Seen { vendor: 0x1234, product: 0x01C9, interfaces: vec![] }.our_interface(), None);
    }

    #[test]
    fn usb_mode_is_told_from_streaming() {
        let nothing = [Seen { vendor: 0x046D, product: 0xC52B, interfaces: vec![] }];
        assert_eq!(probe_of(&nothing), Probe::default());
        assert_eq!(probe_of(&[device(0x01C8, &[])]), Probe { stream_device: false, storage_mode: true });
        assert_eq!(probe_of(&[device(0x02D2, &[])]), Probe { stream_device: false, storage_mode: true });
        assert_eq!(probe_of(&[device(0x01C9, &[])]), Probe { stream_device: true, storage_mode: false });
    }

    #[test]
    fn the_demo_psp_answers_through_the_link() {
        let mut link = DemoLink::new();
        let mut transfer = Vec::new();
        assert_eq!(link.read(&mut transfer, Duration::from_millis(5)), Ok(false), "nothing before START");
        assert!(link.write(&core::cmd_hello().bytes, Duration::from_millis(300)));
        assert_eq!(link.read(&mut transfer, Duration::from_millis(50)), Ok(true));
        assert_eq!(&transfer[..4], b"SPSP");
        assert_eq!(link.backend(), "demo");
    }
}
