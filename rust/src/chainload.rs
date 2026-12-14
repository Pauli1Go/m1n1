// SPDX-License-Identifier: MIT
#![deny(unsafe_op_in_unsafe_fn)]

use crate::c_size_t;
use crate::gpt;
use crate::println;
use crate::storage;
use alloc::string::String;
use alloc::vec::Vec;
use core::ffi::{c_char, c_int, c_void, CStr};
use fatfs::{FileSystem, FsOptions, Read, Seek, SeekFrom};
use uuid::Uuid;

#[derive(Debug)]
pub enum Error {
    FATError(fatfs::Error<storage::Error>),
    GPTError(gpt::Error<storage::Error>),
    BadArgs,
    PartitionNotFound,
    Unknown,
}

impl From<fatfs::Error<storage::Error>> for Error {
    fn from(err: fatfs::Error<storage::Error>) -> Error {
        Error::FATError(err)
    }
}

impl From<gpt::Error<storage::Error>> for Error {
    fn from(err: gpt::Error<storage::Error>) -> Error {
        Error::GPTError(err)
    }
}

extern "C" {
    fn chainload_buttons() -> u32;
    fn chainload_menu_clear();
    fn chainload_menu_line(row: u32, text: *const u8, len: usize, selected: bool);
    fn udelay(d: u32);
}

const BTN_UP: u32 = 1 << 0;
const BTN_DOWN: u32 = 1 << 1;
const BTN_SIDE: u32 = 1 << 2;

fn wait_buttons(pressed: bool) -> u32 {
    loop {
        let b = unsafe { chainload_buttons() };
        if (b != 0) == pressed {
            return b;
        }
        unsafe { udelay(20000) };
    }
}

fn menu(names: &[String]) -> usize {
    let mut sel = 0;
    unsafe { chainload_menu_clear() };
    loop {
        for (i, name) in names.iter().enumerate() {
            unsafe { chainload_menu_line(i as u32, name.as_ptr(), name.len(), i == sel) };
        }

        wait_buttons(false);
        let b = wait_buttons(true);
        if b & BTN_SIDE != 0 {
            unsafe { chainload_menu_clear() };
            return sel;
        }
        if b & BTN_UP != 0 && sel > 0 {
            sel -= 1;
        }
        if b & BTN_DOWN != 0 && sel + 1 < names.len() {
            sel += 1;
        }
    }
}

fn load_image(spec: &str, show_menu: bool) -> Result<Vec<u8>, Error> {
    println!("Chainloading {}", spec);

    let mut args = spec.split(';');

    let first = args.next().ok_or(Error::BadArgs)?;
    let path = args.next().ok_or(Error::BadArgs)?;

    // "a12z:<lba>" names a FAT volume at a fixed 4K block of the main
    // storage, for devices whose NVMe has no partition to spare: the volume
    // lives in a preallocated file of another filesystem. Storage is read
    // only here, so a stale block number can do no harm, but it must not boot
    // whatever happens to be there: the volume label has to match.
    let offset = if let Some(lba) = first.strip_prefix("a12z:") {
        let lba: u64 = lba.parse().or(Err(Error::BadArgs))?;
        let mut storage = storage::MainStorage::new(lba);
        let mut bs = [0u8; 64];
        storage.read_exact(&mut bs).or(Err(Error::Unknown))?;
        if &bs[43..51] != b"A12ZBOOT" {
            println!("Volume at block {} is not labelled A12ZBOOT", lba);
            return Err(Error::PartitionNotFound);
        }
        lba
    } else {
        let uuid = Uuid::parse_str(first).or(Err(Error::BadArgs))?;
        let part = {
            let storage = storage::MainStorage::new(0);
            let mut pt = gpt::GPT::new(storage)?;

            println!("Searching for partition UUID: {}", uuid);
            pt.find_by_partuuid(uuid)?.ok_or(Error::PartitionNotFound)?
        };
        part.get_starting_lba()
    };

    println!("Volume offset: {}", offset);

    let storage = storage::MainStorage::new(offset);
    let opts = FsOptions::new().update_accessed_date(false);

    let fs = FileSystem::new(storage, opts)?;

    // "*" boots the newest .bin in the root, or the one picked in the menu.
    // Ties, as when the phone's clock was never set, go to the later name.
    let mut names = Vec::new();
    if path == "*" {
        let mut bins = Vec::new();
        for e in fs.root_dir().iter() {
            let e = e?;
            let name = e.file_name();
            if e.is_file() && name.to_ascii_lowercase().ends_with(".bin") {
                let m = e.modified();
                let t = (m.date.year, m.date.month, m.date.day, m.time.hour, m.time.min, m.time.sec);
                bins.push((t, name));
            }
        }
        bins.sort();
        names = bins.into_iter().rev().map(|(_, name)| name).collect();
    } else {
        names.push(String::from(path));
    }

    let pick = if show_menu && !names.is_empty() { menu(&names) } else { 0 };
    let path = names.get(pick).ok_or(Error::BadArgs)?;
    println!("Booting {}", path);
    let mut file = fs.root_dir().open_file(path)?;

    let size = file.seek(SeekFrom::End(0))? as usize;
    file.seek(SeekFrom::Start(0))?;

    println!("File size: {}", size);

    let mut buf: Vec<u8> = vec![0; size];
    let mut slice = &mut buf[..];
    while !slice.is_empty() {
        let read = file.read(slice)?;
        slice = &mut slice[read..];
    }
    println!("File read successfully");

    Ok(buf)
}

#[no_mangle]
pub unsafe extern "C" fn rust_load_image(
    raw_spec: *const c_char,
    show_menu: bool,
    image: *mut *mut c_void,
    size: *mut c_size_t,
) -> c_int {
    let spec = unsafe { CStr::from_ptr(raw_spec).to_str().unwrap() };

    match load_image(spec, show_menu) {
        Ok(buf) => {
            unsafe {
                *size = buf.len();
                *image = buf.leak().as_mut_ptr() as *mut c_void;
            }
            0
        }
        Err(err) => {
            println!("Chainload failed: {:?}", err);
            -1
        }
    }
}
