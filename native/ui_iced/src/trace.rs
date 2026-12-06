//! Compatible with the optional GPUI physical-viewport trace. GPU completion
//! and the displayed frame are deliberately left to the desktop recorder.
use crate::{renderer::Frame, video::Scene};
use std::{
    fs::File,
    io::{self, BufWriter, Write},
};

// Use the same clock as the bridge without changing the Windows dependency
// features of the pinned comparison cache.
#[link(name = "kernel32")]
unsafe extern "system" {
    fn QueryPerformanceCounter(counter: *mut i64) -> i32;
}

pub fn stamp(enabled: bool) -> Option<i64> {
    let mut counter = 0;
    (enabled && unsafe { QueryPerformanceCounter(&mut counter) } != 0).then_some(counter)
}

pub struct Present(BufWriter<File>);

impl Present {
    pub fn open() -> io::Result<Option<Self>> {
        let Some(path) = std::env::var_os("MEDIA_PLAYER_PRESENT_TRACE") else {
            return Ok(None);
        };
        let mut output = BufWriter::new(File::create(path)?);
        writeln!(
            output,
            "width,height,begin_qpc,render_qpc,present_qpc,commit_qpc,copied_ui_pixels,source_generation,source_width,source_height,picture_x,picture_y,picture_width,picture_height,opacity,interactive,playing,position,volume,muted"
        )?;
        Ok(Some(Self(output)))
    }

    pub fn record(
        &mut self,
        scene: Scene,
        frame: &Frame,
        times: [Option<i64>; 4],
    ) -> io::Result<()> {
        row(&mut self.0, scene, frame, times)?;
        self.0.flush()
    }
}

fn row(
    mut out: impl Write,
    scene: Scene,
    frame: &Frame,
    times: [Option<i64>; 4],
) -> io::Result<()> {
    write!(out, "{},{}", scene.width, scene.height)?;
    for time in times {
        out.write_all(b",")?;
        if let Some(t) = time {
            write!(out, "{t}")?;
        }
    }
    // Iced draws directly into a composition swap chain, with zero explicit
    // UI-copy pixels. This field says nothing about driver or DWM copies.
    out.write_all(b",0")?;
    if let (Some(source), Some(picture)) = (scene.source, scene.picture()) {
        write!(
            out,
            ",{},{},{},{},{},{},{}",
            source.generation,
            source.width,
            source.height,
            picture.x,
            picture.y,
            picture.width,
            picture.height
        )?;
    } else {
        out.write_all(b",,,,,,,")?;
    }
    write!(out, ",{},{}", scene.opacity, frame.chrome.interactive())?;
    if frame.session.is_some() {
        writeln!(
            out,
            ",{},{},{},{}",
            frame.playing, frame.position, frame.volume, frame.muted
        )
    } else {
        writeln!(out, ",,,,")
    }
}

#[test]
fn unavailable_measurements_stay_empty() {
    let mut output = vec![];
    row(
        &mut output,
        Scene {
            width: 16,
            height: 9,
            opacity: 1.,
            source: None,
        },
        &Frame::default(),
        [Some(71), None, Some(83), Some(91)],
    )
    .unwrap();
    let text = String::from_utf8(output).unwrap();
    let fields: Vec<_> = text.trim().split(',').collect();
    assert_eq!(fields.len(), 20);
    assert_eq!(&fields[..7], &["16", "9", "71", "", "83", "91", "0"]);
    assert!(
        fields[7..14]
            .iter()
            .chain(&fields[16..])
            .all(|s| s.is_empty())
    );
}
